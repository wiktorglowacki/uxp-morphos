#define _GNU_SOURCE /* pthread_setname_np, as libnix provides on MorphOS */
#include <assert.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <time.h>
/* The Gecko build force-includes MorphOSCompat.h for this. */
static void MorphOSTraceFile(char const * file, char const * fmt, ...)
{
  (void)file; (void)fmt;
}
#include "../../src/cubeb_ahi.c"

/* The actual backend runs against a task-owned, linked-request AHI model.
   Requests play back to back in real time: one finishes when its audio has
   played, and a send that finds the queue already run dry is an underrun. */
struct mock_request {
  struct AHIRequest request;
  struct mock_request * next;
  int sent, complete, aborted;
  unsigned sequence;
  double end;
};
static int initial_priority;
static unsigned priority_raises, priority_restores;
static pthread_mutex_t mock_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct mock_request * requests, * last_sent;
static struct Library library;
static _Thread_local struct Task * current_task;
static unsigned sequence, sends, waits, aborts, opens, ports, allocations;
static unsigned fail_open, fail_request, io_error, hold_io, missing_music;
static unsigned underruns, inflight, max_inflight;
static double timeline_end;
static int primed;
static Fixed observed_volume;
static int16_t observed_sample, marked_sample;
static unsigned mark_sends;

static double now(void)
{
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec + t.tv_nsec / 1e9;
}

static void owner(struct MsgPort * port)
{
  assert(pthread_equal(pthread_self(), port->task->owner));
}

struct Task * FindTask(char const * name)
{
  (void)name;
  if (!current_task) {
    current_task = calloc(1, sizeof(*current_task));
    assert(current_task);
    current_task->tc_Node.ln_Pri = initial_priority;
    current_task->owner = pthread_self();
    assert(!pthread_mutex_init(&current_task->mutex, NULL));
    assert(!pthread_cond_init(&current_task->condition, NULL));
  }
  return current_task;
}

signed char SetTaskPri(struct Task * task, long priority)
{
  signed char old;
  assert(task == FindTask(NULL) && initial_priority < 1);
  old = task->tc_Node.ln_Pri;
  if (old == initial_priority && priority == 1)
    ++priority_raises;
  else {
    assert(old == 1 && priority == initial_priority);
    ++priority_restores;
  }
  task->tc_Node.ln_Pri = priority;
  return old;
}

struct MsgPort * CreateMsgPort(void)
{
  struct MsgPort * port = calloc(1, sizeof(*port));
  assert(port);
  port->mp_SigBit = 7;
  port->task = FindTask(NULL);
  pthread_mutex_lock(&mock_mutex);
  ++ports;
  pthread_mutex_unlock(&mock_mutex);
  return port;
}

void DeleteMsgPort(struct MsgPort * port)
{
  struct Task * task = port->task;
  owner(port);
  pthread_mutex_lock(&mock_mutex);
  assert(ports);
  --ports;
  pthread_mutex_unlock(&mock_mutex);
  /* Audio worker must restore before releasing its owned device/port. */
  assert(task->tc_Node.ln_Pri == initial_priority);
  free(port);
  pthread_cond_destroy(&task->condition);
  pthread_mutex_destroy(&task->mutex);
  free(task);
  current_task = NULL;
}

void * CreateIORequest(struct MsgPort * port, size_t size)
{
  struct mock_request * request;
  assert(size == sizeof(struct AHIRequest));
  owner(port);
  pthread_mutex_lock(&mock_mutex);
  if (fail_request && !--fail_request) {
    pthread_mutex_unlock(&mock_mutex);
    return NULL;
  }
  request = calloc(1, sizeof(*request));
  assert(request);
  request->request.ahir_Std.port = port;
  request->next = requests;
  requests = request;
  ++allocations;
  pthread_mutex_unlock(&mock_mutex);
  return request;
}

void DeleteIORequest(struct IORequest * io)
{
  struct mock_request * request = (struct mock_request *)io;
  struct mock_request ** next;
  owner(io->port);
  assert(!request->sent);
  pthread_mutex_lock(&mock_mutex);
  for (next = &requests; *next != request; next = &(*next)->next)
    assert(*next);
  *next = request->next;
  if (last_sent == request)
    last_sent = NULL;
  --allocations;
  pthread_mutex_unlock(&mock_mutex);
  free(request);
}

int OpenDevice(char const * name, ULONG unit, struct IORequest * io, ULONG flags)
{
  (void)flags;
  owner(io->port);
  assert(!strcmp(name, AHINAME));
  assert(unit == AHI_DEFAULT_UNIT || unit == AHI_NO_UNIT);
  assert(((struct AHIRequest *)io)->ahir_Version == 4);
  if (fail_open) return -1;
  pthread_mutex_lock(&mock_mutex);
  ++opens;
  pthread_mutex_unlock(&mock_mutex);
  io->io_Device = &library;
  return 0;
}

void CloseDevice(struct IORequest * io)
{
  owner(io->port);
  assert(io->io_Device == &library);
  pthread_mutex_lock(&mock_mutex);
  assert(opens);
  --opens;
  pthread_mutex_unlock(&mock_mutex);
}

void Signal(struct Task * task, ULONG mask)
{
  assert(task);
  pthread_mutex_lock(&task->mutex);
  task->signals |= mask;
  pthread_cond_signal(&task->condition);
  pthread_mutex_unlock(&task->mutex);
}

/* Call with mock_mutex held. */
static int finished(struct mock_request * r)
{
  if (!r->complete && !hold_io && now() >= r->end) {
    r->complete = 1;
    r->request.ahir_Std.io_Actual = r->request.ahir_Std.io_Length;
    /* AHI promises io_Actual, but may trash io_Length on completion. */
    r->request.ahir_Std.io_Length = 0;
  }
  return r->complete;
}

ULONG Wait(ULONG mask)
{
  struct Task * task = FindTask(NULL);
  ULONG signals;
  pthread_mutex_lock(&task->mutex);
  while (!(task->signals & mask)) {
    struct mock_request * r, * first = NULL;
    struct timespec deadline;
    pthread_mutex_lock(&mock_mutex);
    for (r = requests; r; r = r->next) {
      if (r->request.ahir_Std.port->task == task && r->sent && !r->complete &&
          (!first || r->sequence < first->sequence))
        first = r;
    }
    if (first && finished(first)) {
      pthread_mutex_unlock(&mock_mutex);
      task->signals |= mask;
      break;
    }
    if (!first || hold_io) {
      pthread_mutex_unlock(&mock_mutex);
      pthread_cond_wait(&task->condition, &task->mutex);
      continue;
    }
    /* Sleep until the oldest request has played, unless signalled first. */
    clock_gettime(CLOCK_REALTIME, &deadline);
    {
      long long ns = deadline.tv_nsec + (long long)((first->end - now()) * 1e9) + 100000;
      deadline.tv_sec += (time_t)(ns / 1000000000LL);
      deadline.tv_nsec = (long)(ns % 1000000000LL);
    }
    pthread_mutex_unlock(&mock_mutex);
    pthread_cond_timedwait(&task->condition, &task->mutex, &deadline);
  }
  signals = task->signals & mask;
  task->signals &= ~mask;
  pthread_mutex_unlock(&task->mutex);
  return signals;
}

void SendIO(struct IORequest * io)
{
  struct mock_request * r = (struct mock_request *)io;
  struct AHIRequest * ahi = &r->request;
  double t = now();
  unsigned frame = ahi->ahir_Type == AHIST_S16S ? 4 : 2;
  owner(io->port);
  assert(io->io_Device == &library && !r->sent);
  assert(ahi->ahir_Std.io_Command == CMD_WRITE);
  assert(ahi->ahir_Std.io_Length && ahi->ahir_Position == 0x8000);
  assert(ahi->ahir_Frequency == 44100);
  int idle;
  pthread_mutex_lock(&mock_mutex);
  idle = !last_sent || !last_sent->sent || finished(last_sent);
  /* Gapless queueing: link to the newest request while it is still queued,
     never start a second chain beside one that is still playing. */
  if (ahi->ahir_Link)
    assert(last_sent && ahi->ahir_Link == &last_sent->request && last_sent->sent);
  else
    assert(idle);
  if (!primed || timeline_end < t) {
    if (primed)
      ++underruns;
    timeline_end = t;
    primed = 1;
  }
  timeline_end += (double)(ahi->ahir_Std.io_Length / frame) / ahi->ahir_Frequency;
  r->end = timeline_end;
  r->sent = 1;
  r->complete = r->aborted = 0;
  r->sequence = ++sequence;
  last_sent = r;
  ++sends;
  if (++inflight > max_inflight)
    max_inflight = inflight;
  observed_volume = ahi->ahir_Volume;
  observed_sample = ((int16_t *)ahi->ahir_Std.io_Data)[0];
  if (sends == mark_sends + 1)
    marked_sample = observed_sample;
  pthread_mutex_unlock(&mock_mutex);
}

struct IORequest * CheckIO(struct IORequest * io)
{
  struct mock_request * r = (struct mock_request *)io;
  int done;
  owner(io->port);
  assert(r->sent);
  pthread_mutex_lock(&mock_mutex);
  done = finished(r);
  pthread_mutex_unlock(&mock_mutex);
  return done ? io : NULL;
}

int WaitIO(struct IORequest * io)
{
  struct mock_request * r = (struct mock_request *)io;
  owner(io->port);
  assert(r->sent && r->complete);
  r->sent = 0;
  pthread_mutex_lock(&mock_mutex);
  ++waits;
  --inflight;
  pthread_mutex_unlock(&mock_mutex);
  return r->aborted || io_error ? -1 : 0;
}

void AbortIO(struct IORequest * io)
{
  struct mock_request * r = (struct mock_request *)io, * q;
  owner(io->port);
  assert(r->sent);
  pthread_mutex_lock(&mock_mutex);
  /* As ahi.device: AbortIO ends this request and every one linked after it.
     Starting anywhere but at the oldest live request leaves AHI's voice
     holding a request that has already been replied and freed. */
  for (q = requests; q; q = q->next)
    assert(q == r || !q->sent || q->complete || q->request.ahir_Std.port != io->port ||
           q->sequence > r->sequence);
  if (!r->complete) {
    for (q = requests; q; q = q->next) {
      if (q->sent && !q->complete && q->request.ahir_Std.port == io->port &&
          q->sequence >= r->sequence)
        q->complete = q->aborted = 1;
    }
  }
  primed = 0;
  ++aborts;
  pthread_mutex_unlock(&mock_mutex);
}

struct AHIAudioCtrl * mock_alloc(struct TagItem * tags, struct Library * base)
{
  assert(base == &library && tags[0].ti_Tag == AHIA_AudioID);
  if (missing_music) return NULL;
  return calloc(1, sizeof(struct AHIAudioCtrl));
}
void mock_free(struct AHIAudioCtrl * ctrl, struct Library * base)
{
  assert(base == &library);
  free(ctrl);
}
ULONG mock_control(struct AHIAudioCtrl * ctrl, struct TagItem * tags, struct Library * base)
{
  assert(ctrl && base == &library && tags[0].ti_Tag == AHIC_MixFreq_Query);
  *(ULONG *)tags[0].ti_Data = 44100;
  return 0;
}

struct fixture {
  pthread_mutex_t mutex;
  pthread_cond_t condition;
  long remaining;
  unsigned callbacks, started, stopped, drained, errors;
  /* Pump-side faults: stall_ms in callback stall_at; callback block_at waits
     for stop, or for destroy when block_destroy is set. */
  unsigned stall_at, stall_ms, block_at;
  int block_destroy;
  uint64_t written;
  int stamp, checked_thread;
  long drain_position;
};

/* The pump runs boosted to 1 while its pacing budget allows, otherwise at
   the priority it started with; one that starts at 1 or above never changes. */
static void check_priority(void)
{
  int p = FindTask(NULL)->tc_Node.ln_Pri;
  assert(p == initial_priority || (initial_priority < 1 && p == 1));
}

static int stream_flag(cubeb_stream * s, int shutdown)
{
  int value;
  pthread_mutex_lock(&s->mutex);
  value = shutdown ? s->shutdown : !s->requested;
  pthread_mutex_unlock(&s->mutex);
  return value;
}

static long data(cubeb_stream * s, void * user, void const * input, void * output, long frames)
{
  check_priority();
  struct fixture * f = user;
  struct timespec ms = { 0, 1000000 };
  long n, i;
  unsigned index;
  int block, until_destroy;
  assert(s && !input);
  pthread_mutex_lock(&f->mutex);
  index = ++f->callbacks;
  if (!f->checked_thread) {
    char name[16];
    pthread_attr_t attr;
    size_t stack;
    assert(!pthread_getname_np(pthread_self(), name, sizeof(name)));
    assert(!strcmp(name, "cubeb AHI pump"));
    assert(!pthread_getattr_np(pthread_self(), &attr));
    assert(!pthread_attr_getstacksize(&attr, &stack) && stack == 1024 * 1024);
    pthread_attr_destroy(&attr);
    f->checked_thread = 1;
  }
  n = f->remaining == -2 ? frames + 1 :
    f->remaining < frames ? f->remaining : frames;
  if (n >= 0 && n <= frames) {
    float value = f->stamp ? (float)(index % 32768) / 32768.0f : 0.5f;
    for (i = 0; i < n * 2; ++i) ((float *)output)[i] = value;
    f->remaining -= n;
    f->written += n;
  }
  block = f->block_at == index;
  until_destroy = f->block_destroy;
  if (f->stall_at == index) {
    struct timespec stall = { 0, f->stall_ms * 1000000L };
    pthread_mutex_unlock(&f->mutex);
    nanosleep(&stall, NULL);
  } else
    pthread_mutex_unlock(&f->mutex);
  /* Hold this callback until the controller has asked to stop or destroy,
     so the request is filled across that command. */
  while (block && !stream_flag(s, until_destroy))
    nanosleep(&ms, NULL);
  return n;
}

static void state(cubeb_stream * s, void * user, cubeb_state value)
{
  check_priority();
  struct fixture * f = user;
  assert(s);
  if (value == CUBEB_STATE_DRAINED) {
    /* Drained only once the last queued request has played. */
    pthread_mutex_lock(&s->mutex);
    assert(!s->queued_frames);
    pthread_mutex_lock(&f->mutex);
    f->drain_position = (long)s->position;
    pthread_mutex_unlock(&f->mutex);
    pthread_mutex_unlock(&s->mutex);
  }
  pthread_mutex_lock(&f->mutex);
  switch (value) {
    case CUBEB_STATE_STARTED: ++f->started; break;
    case CUBEB_STATE_STOPPED: ++f->stopped; break;
    case CUBEB_STATE_DRAINED: ++f->drained; break;
    case CUBEB_STATE_ERROR: ++f->errors; break;
  }
  pthread_cond_broadcast(&f->condition);
  pthread_mutex_unlock(&f->mutex);
}

static void await(struct fixture * f, unsigned * counter, unsigned target)
{
  struct timespec deadline;
  clock_gettime(CLOCK_REALTIME, &deadline);
  deadline.tv_sec += 5;
  pthread_mutex_lock(&f->mutex);
  while (*counter < target)
    assert(!pthread_cond_timedwait(&f->condition, &f->mutex, &deadline));
  pthread_mutex_unlock(&f->mutex);
}

static void await_callbacks(struct fixture * f, unsigned target)
{
  struct timespec ms = { 0, 1000000 };
  unsigned i, n = 0;
  for (i = 0; i < 5000; ++i) {
    pthread_mutex_lock(&f->mutex);
    n = f->callbacks;
    pthread_mutex_unlock(&f->mutex);
    if (n >= target)
      return;
    nanosleep(&ms, NULL);
  }
  assert(n >= target);
}

static unsigned callbacks(struct fixture * f)
{
  unsigned n;
  pthread_mutex_lock(&f->mutex);
  n = f->callbacks;
  pthread_mutex_unlock(&f->mutex);
  return n;
}

static void reset(struct fixture * f, long remaining)
{
  pthread_mutex_lock(&f->mutex);
  f->remaining = remaining;
  f->callbacks = f->started = f->stopped = f->drained = f->errors = 0;
  f->stall_at = f->stall_ms = f->block_at = 0;
  f->block_destroy = 0;
  f->written = 0;
  f->stamp = 0;
  f->drain_position = -1;
  pthread_mutex_unlock(&f->mutex);
  pthread_mutex_lock(&mock_mutex);
  underruns = max_inflight = 0;
  primed = 0;
  pthread_mutex_unlock(&mock_mutex);
}

static void clean(void)
{
  assert(!requests && !opens && !ports && !allocations && !inflight);
  assert(sends == waits);
}

static void * commands(void * arg)
{
  cubeb_stream * stream = arg;
  unsigned i;
  for (i = 0; i < 20; ++i) {
    assert(ahi_stream_start(stream) == CUBEB_OK);
    assert(ahi_stream_stop(stream) == CUBEB_OK);
  }
  return NULL;
}

/* Play until `total` callbacks with one 100 ms pump stall; return underruns. */
static unsigned stall_run(cubeb * ctx, struct fixture * f, uint32_t latency)
{
  cubeb_stream_params params = { CUBEB_SAMPLE_FLOAT32NE, 44100, 2 };
  cubeb_stream * s;
  unsigned result, total;
  reset(f, 1L << 30);
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, latency, data, state, f) == CUBEB_OK);
  total = s->count + 40;
  pthread_mutex_lock(&f->mutex);
  f->stall_at = s->count + 20; /* well after the queue is primed */
  f->stall_ms = 100;
  pthread_mutex_unlock(&f->mutex);
  assert(ahi_stream_start(s) == CUBEB_OK);
  await_callbacks(f, total);
  assert(ahi_stream_stop(s) == CUBEB_OK);
  ahi_stream_destroy(s);
  clean();
  pthread_mutex_lock(&mock_mutex);
  result = underruns;
  pthread_mutex_unlock(&mock_mutex);
  return result;
}

/* Single-CPU model of the pump against the browser's main thread, using the
   real ahi_pace_* code.  Exec rules as modelled: the highest-priority ready
   task runs; equal priorities share round-robin in quanta, and a task that
   becomes ready does not preempt an equal one; SetTaskPri on the running
   task requeues it behind the ready tasks of its new priority.  The main
   thread always wants the CPU (on the X5000 BassoonTracker's main task used
   everything the pump left, idle ~0-1 %).  AHI plays 16 requests of 512
   frames; the pump may render whenever a slot is free and decides its
   priority only when it actually runs, as the backend does.  Not modelled:
   other tasks, interrupts, cache effects, lock waits inside the graph. */
struct model {
  double cost, cost2, cost_switch_s, share, quantum, seconds;
  int fill_only;                        /* the queue-fill alternative */
  double main_pct, pump_pct, boost_pct, lockout_ms, gap_ms, switches_per_s;
  unsigned underruns;
};

static void model_run(struct model * m)
{
  const double dt = 0.05, chunk = 512 * 1000.0 / 44100, depth = 16 * chunk;
  struct ahi_pace pace;
  double t, queued = 0, work = 0, start = 0, lock = 0, slice = 0;
  double main_ms = 0, pump_ms = 0, boost_ms = 0;
  int ready = 0, decided = 0, boosted = 1, holder_pump = 1, started = 0;
  unsigned switches = 0;
  ahi_pace_init(&pace, m->share, 0);
  m->lockout_ms = m->gap_ms = 0;
  m->underruns = 0;
  for (t = 0; t < m->seconds * 1000; t += dt) {
    double cost = t < m->cost_switch_s * 1000 ? m->cost : m->cost2;
    int pump;
    if (queued > 0)
      queued = queued > dt ? queued - dt : 0;
    else if (started)
      m->gap_ms += dt;
    if (!ready && queued <= depth - chunk) {
      ready = 1;
      decided = 0;
      work = cost * chunk;
    }
    if (!ready) {
      pump = 0;
      if (holder_pump) {                /* blocked: main holds the CPU */
        holder_pump = 0;
        slice = 0;
      }
    } else if (boosted)
      pump = 1;                         /* priority 1 preempts main */
    else {
      if (slice >= m->quantum) {        /* round-robin at priority 0 */
        holder_pump = !holder_pump;
        slice = 0;
      }
      pump = holder_pump;
    }
    if (pump && !decided) {
      int boost;
      decided = 1;
      start = t;
      if (m->fill_only)
        boost = queued < 50 || (boosted && queued < 100);
      else
        boost = ahi_pace_boost(&pace, t);
      if (boost != boosted) {
        switches += t >= 1000;           /* start-up prefill excluded */
        boosted = boost;
        if (!boosted) {                 /* requeued behind main */
          holder_pump = 0;
          slice = 0;
          pump = 0;
        }
      }
    }
    if (pump) {
      pump_ms += dt;
      boost_ms += boosted ? dt : 0;
      work -= dt;
      if (!boosted)
        slice += dt;
      lock += dt;
      if (lock > m->lockout_ms)
        m->lockout_ms = lock;
      if (work <= 0) {
        if (started && queued <= 0)
          ++m->underruns;
        queued += chunk;
        started = 1;
        ready = 0;
        if (boosted)
          ahi_pace_spend(&pace, t + dt - start);
      }
    } else {
      main_ms += dt;
      lock = 0;
      if (!holder_pump)
        slice += dt;
    }
  }
  m->main_pct = 100 * main_ms / (m->seconds * 1000);
  m->pump_pct = 100 * pump_ms / (m->seconds * 1000);
  m->boost_pct = 100 * boost_ms / (m->seconds * 1000);
  m->switches_per_s = switches / (m->seconds - 1);
}

static struct model model(char const * name, double cost, double cost2,
                          double share, int fill_only, double quantum, int print)
{
  struct model m = { cost, cost2, 10, share, quantum, 20, fill_only, 0, 0, 0, 0, 0, 0, 0 };
  model_run(&m);
  if (print)
    printf("  %-34s main %5.1f%%  pump %5.1f%% (boost %5.1f%%)  lockout %6.0f ms  "
           "underruns %4u  gap %6.0f ms  switches %5.1f/s\n", name, m.main_pct,
           m.pump_pct, m.boost_pct, m.lockout_ms, m.underruns, m.gap_ms,
           m.switches_per_s);
  fflush(stdout);
  return m;
}

static void model_checks(int print)
{
  const double r64 = 1, paced = AHI_BOOST_SHARE / 100.0;
  struct model a, b, c;
  double q[] = { 4, 20, 80 };
  unsigned i;
  if (print)
    puts("Scheduler model, 20 s, main thread always runnable, quantum 20 ms unless noted; "
         "switches counted after the first second:");
  /* Light load: the budget is never touched; nothing changes from R64. */
  a = model("R64 fixed 1, cost 35%", 0.35, 0.35, r64, 0, 20, print);
  b = model("paced, cost 35%", 0.35, 0.35, paced, 0, 20, print);
  c = model("paced, cost 35%, quantum 80 ms", 0.35, 0.35, paced, 0, 80, print);
  assert(!b.underruns && !c.underruns && !b.switches_per_s && !c.switches_per_s);
  assert(b.main_pct > a.main_pct - 0.5 && b.lockout_ms <= a.lockout_ms);
  /* Moderate load: still no dropouts whatever the quantum. */
  for (i = 0; i < 3; ++i) {
    char name[64];
    snprintf(name, sizeof(name), "paced, cost 60%%, quantum %.0f ms", q[i]);
    b = model(name, 0.60, 0.60, paced, 0, q[i], print);
    assert(!b.underruns && b.lockout_ms < 150);
  }
  /* Heavy but feasible: R64 keeps up and starves main (share, and long
     waits while it repays any deficit); paced gives main a floor and a
     bounded wait, and pays with dropouts. */
  a = model("R64 fixed 1, cost 85%", 0.85, 0.85, r64, 0, 20, print);
  b = model("paced, cost 85%", 0.85, 0.85, paced, 0, 20, print);
  assert(a.main_pct < 16 && a.lockout_ms > 900 && b.main_pct > 18 && b.lockout_ms < 150);
  a = model("R64 fixed 1, cost 90%", 0.90, 0.90, r64, 0, 20, print);
  b = model("paced, cost 90%", 0.90, 0.90, paced, 0, 20, print);
  assert(a.main_pct < 11 && b.main_pct > 18 && b.lockout_ms < 150);
  /* The X5000 failure: a dense passage above real time, then a lighter one. */
  for (i = 0; i < 3; ++i) {
    char name[64];
    snprintf(name, sizeof(name), "R64 fixed 1, 110%% 10 s then 85%%, q%.0f", q[i]);
    a = model(name, 1.10, 0.85, r64, 0, q[i], print);
    snprintf(name, sizeof(name), "paced, 110%% 10 s then 85%%, q%.0f", q[i]);
    b = model(name, 1.10, 0.85, paced, 0, q[i], print);
    assert(a.lockout_ms > 10000 && a.main_pct < 8);
    assert(b.lockout_ms < 150 && b.main_pct > 18);
  }
  /* Following queue fill alone (the first idea) does not bound it. */
  a = model("queue-fill only, 110% then 85%", 1.10, 0.85, r64, 1, 20, print);
  assert(a.lockout_ms > 1000);
}

/* Real threads: renders slower than real time empty the budget and the pump
   drops to its own priority; BLUEFOX_AHI_BOOST=100 keeps R64's fixed 1. */
static struct {
  pthread_mutex_t mutex;
  unsigned calls, low, stats_ok;
} slow_seen = { PTHREAD_MUTEX_INITIALIZER, 0, 0, 0 };

static long slow(cubeb_stream * s, void * user, void const * in, void * out, long frames)
{
  struct timespec t = { 0, 20000000 }; /* 20 ms for 11.6 ms of audio */
  char line[256];
  int p = FindTask(NULL)->tc_Node.ln_Pri;
  (void)s; (void)user; (void)in;
  check_priority();
  memset(out, 0, (size_t)frames * 2 * sizeof(float));
  nanosleep(&t, NULL);
  pthread_mutex_lock(&slow_seen.mutex);
  ++slow_seen.calls;
  slow_seen.low += p == initial_priority && initial_priority < 1;
  slow_seen.stats_ok += MorphOSAHIStatsLine(line, sizeof(line)) > 0 &&
                        !strncmp(line, "PFAHI prio=", 11);
  pthread_mutex_unlock(&slow_seen.mutex);
  return frames;
}

static unsigned slow_run(cubeb * ctx, struct fixture * f, char const * boost)
{
  cubeb_stream_params params = { CUBEB_SAMPLE_FLOAT32NE, 44100, 2 };
  cubeb_stream * s;
  struct timespec ms = { 0, 1000000 };
  unsigned calls = 0, low;
  if (boost)
    setenv("POWERFOX_AHI_BOOST", boost, 1);
  else
    unsetenv("POWERFOX_AHI_BOOST");
  pthread_mutex_lock(&slow_seen.mutex);
  slow_seen.calls = slow_seen.low = slow_seen.stats_ok = 0;
  pthread_mutex_unlock(&slow_seen.mutex);
  reset(f, 0);
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, 8192, slow, state, f) == CUBEB_OK);
  assert(ahi_stream_start(s) == CUBEB_OK);
  while (calls < 30) {
    nanosleep(&ms, NULL);
    pthread_mutex_lock(&slow_seen.mutex);
    calls = slow_seen.calls;
    pthread_mutex_unlock(&slow_seen.mutex);
  }
  assert(ahi_stream_stop(s) == CUBEB_OK);
  ahi_stream_destroy(s);
  clean();
  unsetenv("POWERFOX_AHI_BOOST");
  pthread_mutex_lock(&slow_seen.mutex);
  low = slow_seen.low;
  assert(slow_seen.stats_ok == slow_seen.calls);
  pthread_mutex_unlock(&slow_seen.mutex);
  return low;
}

int main(int argc, char ** argv)
{
  initial_priority = argc > 1 ? atoi(argv[1]) : 0;
  cubeb * ctx;
  cubeb_stream * s;
  cubeb_stream_params params = { CUBEB_SAMPLE_FLOAT32NE, 44100, 2 };
  struct fixture f = { .mutex = PTHREAD_MUTEX_INITIALIZER,
                       .condition = PTHREAD_COND_INITIALIZER, .remaining = 600 };
  float input[] = { NAN, INFINITY, -INFINITY, 1, -1, .5f, -.5f, 0 };
  int16_t output[8], expected[] = { 0, 32767, -32768, 32767, -32768, 16384, -16384, 0 };
  uint32_t rate, latency, queued;
  uint64_t position, written;
  unsigned before, aborted, old_underruns, new_underruns;
  pthread_t callers[2];
  ahi_convert(output, input, 8, CUBEB_SAMPLE_FLOAT32NE);
  assert(!memcmp(output, expected, sizeof(output)));
  memset(output, 0, sizeof(output));
  ahi_convert(output, expected, 8, CUBEB_SAMPLE_S16NE);
  assert(!memcmp(output, expected, sizeof(output)));
  fail_open = 1;
  assert(ahi_init(&ctx, NULL) == CUBEB_ERROR_DEVICE_UNAVAILABLE);
  fail_open = 0;
  clean();
  /* A usable Unit 0 must not depend on the separate Music unit. */
  missing_music = 1;
  assert(ahi_init(&ctx, NULL) == CUBEB_OK);
  assert(ahi_preferred_rate(ctx, &rate) == CUBEB_OK && rate == 44100);
  assert(ahi_stream_init(ctx, &s, NULL, NULL, &params, NULL, &params, 512, data, state, &f) == CUBEB_ERROR_INVALID_FORMAT);
  params.channels = 3;
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, 512, data, state, &f) == CUBEB_ERROR_INVALID_FORMAT);
  params.channels = 2;
  params.format = CUBEB_SAMPLE_FLOAT32NE == CUBEB_SAMPLE_FLOAT32LE ?
    CUBEB_SAMPLE_FLOAT32BE : CUBEB_SAMPLE_FLOAT32LE;
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, 512, data, state, &f) == CUBEB_ERROR_INVALID_FORMAT);
  params.format = CUBEB_SAMPLE_FLOAT32NE;
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, (cubeb_devid)1, &params, 512, data, state, &f) == CUBEB_ERROR_DEVICE_UNAVAILABLE);
  /* Every worker initialization failure still restores the owning priority. */
  fail_open = 1;
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, 512, data, state, &f) == CUBEB_ERROR_DEVICE_UNAVAILABLE);
  fail_open = 0;
  clean();
  fail_request = 1;
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, 512, data, state, &f) == CUBEB_ERROR);
  clean();
  fail_request = 2;
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, 512, data, state, &f) == CUBEB_ERROR);
  clean();
  /* The last of a deep queue's requests failing frees all the others. */
  fail_request = 16;
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, 8192, data, state, &f) == CUBEB_ERROR);
  clean();
  /* Small latencies keep the old shape: two half-latency requests. */
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, 512, data, state, &f) == CUBEB_OK);
  assert(s->count == 2 && s->frames == 256);
  assert(ahi_volume(s, NAN) == CUBEB_ERROR_INVALID_PARAMETER);
  assert(ahi_volume(s, .25f) == CUBEB_OK);
  assert(ahi_stream_start(s) == CUBEB_OK);
  await(&f, &f.drained, 1);
  assert(ahi_position(s, &position) == CUBEB_OK && position == 600);
  assert(f.callbacks == 3 && sends == 3 && observed_volume == 0x4000 && observed_sample == 16384);
  assert(ahi_stream_stop(s) == CUBEB_OK);

  /* Held hardware requests must be abortable by stop and destroy. */
  pthread_mutex_lock(&mock_mutex);
  hold_io = 1;
  pthread_mutex_unlock(&mock_mutex);
  pthread_mutex_lock(&f.mutex);
  f.remaining = 100000;
  pthread_mutex_unlock(&f.mutex);
  assert(ahi_stream_start(s) == CUBEB_OK);
  assert(ahi_stream_start(s) == CUBEB_OK);
  assert(ahi_stream_stop(s) == CUBEB_OK);
  before = f.callbacks;
  assert(ahi_stream_stop(s) == CUBEB_OK);
  assert(f.callbacks == before && f.stopped == 1);
  assert(!pthread_create(&callers[0], NULL, commands, s));
  assert(!pthread_create(&callers[1], NULL, commands, s));
  assert(!pthread_join(callers[0], NULL));
  assert(!pthread_join(callers[1], NULL));
  assert(ahi_stream_start(s) == CUBEB_OK);
  ahi_stream_destroy(s);
  clean();
  assert(aborts > 0);

  /* Web Audio default: a queue of 16 linked 512-frame requests (185 ms),
     not the old two 441-frame ones (20 ms). Gecko's 100 ms media latency
     becomes nine requests of 490 frames. */
  assert(ahi_min_latency(ctx, params, &latency) == CUBEB_OK && latency == 8192);
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, 4410, data, state, &f) == CUBEB_OK);
  assert(s->count == 9 && s->frames == 490);
  ahi_stream_destroy(s);
  clean();
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, 96000, data, state, &f) == CUBEB_OK);
  assert(s->count == AHI_MAX_REQUESTS && s->frames == 6000);
  ahi_stream_destroy(s);
  clean();
  params.rate = 48000;
  assert(ahi_min_latency(ctx, params, &latency) == CUBEB_OK && latency == 9216);
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, latency, data, state, &f) == CUBEB_OK);
  assert(s->count == AHI_MAX_REQUESTS && s->frames == 576);
  ahi_stream_destroy(s);
  clean();
  params.rate = 44100;
  assert(ahi_min_latency(ctx, params, &latency) == CUBEB_OK && latency == 8192);
  reset(&f, 1L << 30);
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, latency, data, state, &f) == CUBEB_OK);
  assert(s->count == 16 && s->frames == 512);
  assert(ahi_stream_start(s) == CUBEB_OK);
  await_callbacks(&f, 16);
  nanosleep(&(struct timespec){ 0, 30000000 }, NULL);
  /* Primes the whole queue at once, chained, and no further. */
  pthread_mutex_lock(&mock_mutex);
  assert(max_inflight == 16);
  pthread_mutex_unlock(&mock_mutex);
  assert(callbacks(&f) == 16);
  assert(ahi_latency(s, &queued) == CUBEB_OK && queued == 8192);
  aborted = aborts;
  assert(ahi_stream_stop(s) == CUBEB_OK);
  assert(aborts - aborted == 16);
  /* Stop drops the queue but counts it, keeping AudioStream's frame map. */
  assert(ahi_position(s, &position) == CUBEB_OK && position == 8192);
  assert(ahi_latency(s, &queued) == CUBEB_OK && queued == 0);
  ahi_stream_destroy(s);
  clean();
  pthread_mutex_lock(&mock_mutex);
  hold_io = 0;
  pthread_mutex_unlock(&mock_mutex);

  /* A 100 ms pump stall underruns the old 20 ms queue, not the default. */
  old_underruns = stall_run(ctx, &f, 882);
  new_underruns = stall_run(ctx, &f, latency);
  assert(old_underruns > 0 && new_underruns == 0);

  /* Pause/resume: no stale queued audio is replayed, position stays mapped
     to the frames written, and no callback runs after stop returns. */
  reset(&f, 1L << 30);
  f.stamp = 1;
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, latency, data, state, &f) == CUBEB_OK);
  assert(ahi_stream_start(s) == CUBEB_OK);
  await_callbacks(&f, 30);
  assert(ahi_stream_stop(s) == CUBEB_OK);
  before = callbacks(&f);
  pthread_mutex_lock(&f.mutex);
  written = f.written;
  pthread_mutex_unlock(&f.mutex);
  assert(ahi_position(s, &position) == CUBEB_OK && position == written);
  nanosleep(&(struct timespec){ 0, 30000000 }, NULL);
  assert(callbacks(&f) == before);
  pthread_mutex_lock(&mock_mutex);
  mark_sends = sends;
  marked_sample = -1;
  pthread_mutex_unlock(&mock_mutex);
  assert(ahi_stream_start(s) == CUBEB_OK);
  await_callbacks(&f, before + 40);
  /* The first request after restart carries the first new callback. */
  pthread_mutex_lock(&mock_mutex);
  assert(marked_sample == (int16_t)(before + 1));
  pthread_mutex_unlock(&mock_mutex);
  assert(ahi_stream_stop(s) == CUBEB_OK);
  pthread_mutex_lock(&f.mutex);
  written = f.written;
  pthread_mutex_unlock(&f.mutex);
  assert(ahi_position(s, &position) == CUBEB_OK && position == written);
  ahi_stream_destroy(s);
  clean();

  /* Stop arriving while a request is being filled. */
  reset(&f, 1L << 30);
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, latency, data, state, &f) == CUBEB_OK);
  f.block_at = 25;
  assert(ahi_stream_start(s) == CUBEB_OK);
  await_callbacks(&f, 25);
  assert(ahi_stream_stop(s) == CUBEB_OK);
  before = callbacks(&f);
  assert(before == 25);
  pthread_mutex_lock(&f.mutex);
  written = f.written;
  pthread_mutex_unlock(&f.mutex);
  assert(ahi_position(s, &position) == CUBEB_OK && position == written);
  pthread_mutex_lock(&mock_mutex);
  assert(!inflight);
  pthread_mutex_unlock(&mock_mutex);
  ahi_stream_destroy(s);
  clean();

  /* Destroy arriving while a request is being filled. */
  reset(&f, 1L << 30);
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, latency, data, state, &f) == CUBEB_OK);
  f.block_at = 25;
  f.block_destroy = 1;
  assert(ahi_stream_start(s) == CUBEB_OK);
  await_callbacks(&f, 25);
  ahi_stream_destroy(s);
  clean();

  /* Drain through a deep queue: exactly the returned frames, then DRAINED. */
  reset(&f, 3000);
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, latency, data, state, &f) == CUBEB_OK);
  aborted = aborts;
  assert(ahi_stream_start(s) == CUBEB_OK);
  await(&f, &f.drained, 1);
  assert(f.drain_position == 3000 && f.callbacks == 6 && aborts == aborted);
  nanosleep(&(struct timespec){ 0, 20000000 }, NULL);
  assert(callbacks(&f) == 6 && f.drained == 1);
  assert(ahi_stream_stop(s) == CUBEB_OK);
  ahi_stream_destroy(s);
  clean();

  reset(&f, -1);
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, 512, data, state, &f) == CUBEB_OK);
  assert(ahi_stream_start(s) == CUBEB_OK);
  await(&f, &f.errors, 1);
  assert(ahi_stream_stop(s) == CUBEB_OK);
  ahi_stream_destroy(s);
  clean();

  reset(&f, -2);
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, 512, data, state, &f) == CUBEB_OK);
  assert(ahi_stream_start(s) == CUBEB_OK);
  await(&f, &f.errors, 1);
  ahi_stream_destroy(s);
  clean();

  /* Pacing: the model, then real threads with slow renders. */
  model_checks(initial_priority == 0);
  {
    char line[256];
    assert(!MorphOSAHIStatsLine(line, sizeof(line))); /* not a pump thread */
  }
  if (initial_priority < 1) {
    assert(slow_run(ctx, &f, NULL) > 0);   /* budget spent: drops to its own priority */
    setenv("BLUEFOX_AHI_BOOST", "100", 1);
    assert(slow_run(ctx, &f, "0") == 0);
    unsetenv("BLUEFOX_AHI_BOOST");
    assert(slow_run(ctx, &f, "100") == 0); /* R64: always 1 */
  } else
    assert(slow_run(ctx, &f, NULL) == 0);  /* already high: never touched */

  reset(&f, 100000);
  io_error = 1;
  assert(ahi_stream_init(ctx, &s, NULL, NULL, NULL, NULL, &params, 512, data, state, &f) == CUBEB_OK);
  assert(ahi_stream_start(s) == CUBEB_OK);
  await(&f, &f.errors, 1);
  /* io_Actual is undefined on error; the mock leaves its old byte count. */
  assert(ahi_position(s, &position) == CUBEB_OK && position == 0);
  ahi_stream_destroy(s);
  ahi_destroy(ctx);
  clean();
  assert(priority_raises == priority_restores);
  assert(initial_priority < 1 ? priority_raises >= 7 : priority_raises == 0);
  printf("AHI host checks passed: conversion, preferred-rate hint, Music independence, validation, owner task, thread name/stack, queue depth, stall tolerance (100 ms stall: %u underruns at 882 frames, %u at default), pause/resume position, stop/destroy during fill, deep drain, restart, stop/destroy abort and errors, priority pacing\n",
         old_underruns, new_underruns);
  return 0;
}
