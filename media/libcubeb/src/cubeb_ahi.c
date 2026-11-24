/*
 * Copyright (c) 2026
 *
 * This program is made available under an ISC-style license. See LICENSE.
 */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <exec/system.h>
#include <exec/tasks.h>
#include "cubeb/cubeb.h"
#include "cubeb-internal.h"
#include <devices/ahi.h>
#include <proto/exec.h>

static struct cubeb_ops const ahi_ops;

/* Queue shape.  AHI plays our linked requests back to back and the pump
   thread refills each one as it completes, so everything queued behind the
   playing request is slack against a late refill.  The requested latency is
   the queue depth; it is split into requests of about AHI_CHUNK_FRAMES so a
   deep queue does not make the data callback bursty.  Each queued request
   holds one AHI unit sound slot (128 per unit, shared with other programs),
   hence the cap.  AHI_GRAPH_LATENCY_MS is the Web Audio default: it is what
   ahi_min_latency reports and MediaStreamGraph uses unless the user sets
   media.cubeb_latency_msg_frames. */
#define AHI_CHUNK_FRAMES 512      /* 4 MediaStreamGraph render quanta */
#define AHI_MAX_REQUESTS 16
#define AHI_GRAPH_LATENCY_MS 185

/* Pump priority.  The pump renders the Web Audio graph, so at priority 1 no
   ordinary priority-0 work can starve it -- but a graph that needs more CPU
   than the core has then locks the browser's main thread out completely.  A
   token bucket bounds the time the pump holds priority 1: it earns
   AHI_BOOST_SHARE percent of wall time and spends the wall time of every
   render it runs boosted.  With no tokens left it renders at its own
   priority (normally 0, round-robin with the main thread), so an overloaded
   graph drops out instead of freezing the browser.  A full bucket allows
   AHI_BOOST_BURST_MS of continuous boost.  Below the share nothing changes.
   BLUEFOX_AHI_BOOST=<percent> overrides the share; 100 keeps priority 1
   always. */
#define AHI_BOOST_SHARE 65
#define AHI_BOOST_BURST_MS 120

struct ahi_pace {
  double share;  /* long-run fraction of wall time at priority 1; >= 1: always */
  double cap;    /* bucket size, ms */
  double tokens; /* ms of priority-1 time in hand */
  double last;   /* ms timestamp of the last decision */
};

static void
ahi_pace_init(struct ahi_pace * p, double share, double now)
{
  p->share = share;
  /* Spending 1 ms per ms while earning `share` empties the bucket after
     cap / (1 - share) ms: that is the longest continuous boost. */
  p->cap = share < 1 ? AHI_BOOST_BURST_MS * (1 - share) : 0;
  p->tokens = p->cap;
  p->last = now;
}

/* Before a render: may it run at priority 1? */
static int
ahi_pace_boost(struct ahi_pace * p, double now)
{
  if (p->share >= 1)
    return 1;
  p->tokens += p->share * (now - p->last);
  if (p->tokens > p->cap)
    p->tokens = p->cap;
  p->last = now;
  return p->tokens > 0;
}

/* After a render that ran at priority 1 for `ms` of wall time. */
static void
ahi_pace_spend(struct ahi_pace * p, double ms)
{
  if (p->share < 1)
    p->tokens -= ms;
}

static double
ahi_now_ms(void)
{
  static double sMsPerTick = 0.0;
  static int sTbInit = 0;
  if (!__atomic_load_n(&sTbInit, __ATOMIC_ACQUIRE)) {
    double ms = 0.0;
    ULONG tbFreq = 0;
    if (NewGetSystemAttrsA(&tbFreq, sizeof(tbFreq),
                           SYSTEMINFOTYPE_TBCLOCKFREQUENCY, NULL) == sizeof(tbFreq) &&
        tbFreq > 0) {
      ms = 1000.0 / (double)tbFreq;
    }
    Forbid();
    if (!sTbInit) {
      sMsPerTick = ms;
      __atomic_store_n(&sTbInit, 1, __ATOMIC_RELEASE);
    }
    Permit();
  }
  if (sMsPerTick > 0.0) {
    return (double)__builtin_ppc_get_timebase() * sMsPerTick;
  }
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

struct cubeb {
  struct cubeb_ops const * ops;
};

struct cubeb_stream {
  cubeb * context;
  pthread_t thread;
  pthread_mutex_t mutex;
  pthread_cond_t condition;
  struct Task * task;
  ULONG wake_mask;
  int ready, result, requested, shutdown;
  uint64_t command, acknowledged;
  uint32_t rate, channels, frames, count;
  cubeb_sample_format format;
  Fixed volume;
  uint64_t position;
  uint32_t queued_frames;
  void * input;
  int16_t * samples; /* count buffers of frames * channels */
  cubeb_data_callback data_cb;
  cubeb_state_callback state_cb;
  void * user;
  /* Pump thread only: priority pacing and the figures behind its PFAHI line. */
  struct ahi_pace pace;
  int boosted;
  unsigned renders, switches, late;
  double render_ms, boost_ms, min_queued_ms;
};

/* The stream whose pump runs on the calling thread, for MorphOSAHIStatsLine. */
static pthread_key_t ahi_pump_key;
static pthread_once_t ahi_pump_once = PTHREAD_ONCE_INIT;
static int ahi_pump_key_ok;

static void
ahi_pump_key_init(void)
{
  ahi_pump_key_ok = !pthread_key_create(&ahi_pump_key, NULL);
}

static double
ahi_queued_ms(cubeb_stream const * s)
{
  return s->queued_frames * 1000.0 / s->rate;
}

/* One PFAHI line for pfgraph.log.  MediaStreamGraph's statistics call this
   from inside the data callback, i.e. on the pump thread, which owns every
   figure here; on any other thread it returns 0.  Starts a new interval. */
size_t
MorphOSAHIStatsLine(char * buf, size_t len)
{
  cubeb_stream * s;
  int n;
  if (!ahi_pump_key_ok || !(s = pthread_getspecific(ahi_pump_key)))
    return 0;
  n = snprintf(buf, len,
               "PFAHI prio=%d share=%.0f%% queued=%.0fms min=%.0fms renders=%u "
               "render=%.0fms boost=%.0fms tokens=%.1fms switches=%u late=%u",
               FindTask(NULL)->tc_Node.ln_Pri, s->pace.share * 100,
               ahi_queued_ms(s), s->min_queued_ms, s->renders, s->render_ms,
               s->boost_ms, s->pace.tokens, s->switches, s->late);
  s->renders = s->switches = s->late = 0;
  s->render_ms = s->boost_ms = 0;
  s->min_queued_ms = ahi_queued_ms(s);
  return n > 0 && (size_t)n < len ? (size_t)n : 0;
}

static int
ahi_open(ULONG unit, struct MsgPort ** port, struct AHIRequest ** request)
{
  *port = CreateMsgPort();
  if (!*port)
    return CUBEB_ERROR;
  *request = (struct AHIRequest *)CreateIORequest(*port, sizeof(**request));
  if (!*request) {
    DeleteMsgPort(*port);
    *port = NULL;
    return CUBEB_ERROR;
  }
  (*request)->ahir_Version = 4;
  if (OpenDevice(AHINAME, unit, (struct IORequest *)*request, 0)) {
    DeleteIORequest((struct IORequest *)*request);
    DeleteMsgPort(*port);
    *port = NULL;
    *request = NULL;
    return CUBEB_ERROR_DEVICE_UNAVAILABLE;
  }
  return CUBEB_OK;
}

static int
ahi_valid_params(cubeb_stream_params const * params)
{
  return params && params->rate >= 1000 && params->rate <= 192000 &&
    params->channels >= 1 && params->channels <= 2 &&
    (params->format == CUBEB_SAMPLE_FLOAT32NE ||
     params->format == CUBEB_SAMPLE_S16NE);
}

static void
ahi_convert(int16_t * output, void const * input, size_t samples,
            cubeb_sample_format format)
{
  size_t i;
  if (format == CUBEB_SAMPLE_S16NE) {
    memcpy(output, input, samples * sizeof(*output));
    return;
  }
  for (i = 0; i < samples; ++i) {
    float value = ((float const *)input)[i];
    output[i] = value != value ? 0 : value >= 1.0f ? 32767 :
      value <= -1.0f ? -32768 : (int16_t)(value * 32768.0f);
  }
}

static void
ahi_acknowledge(cubeb_stream * s, uint64_t command)
{
  pthread_mutex_lock(&s->mutex);
  s->acknowledged = command;
  pthread_cond_broadcast(&s->condition);
  pthread_mutex_unlock(&s->mutex);
}

static void
ahi_abort(struct AHIRequest ** request, uint32_t * pending, uint32_t count,
          uint32_t last)
{
  uint32_t i, k;
  /* CMD_FLUSH would also stop other applications. Abort only our requests,
     oldest first: AHI's AbortIO clears the voice of the playing request and
     ends every request linked after it in one locked step.  Aborting a later
     link first would free a request the voice still holds as QueuedRequest
     (MorphOS 3.20 ahi.device, devcommands.c/device.c).  The remaining calls
     find already replied requests and only collect them. */
  for (k = 0; k < count; ++k) {
    i = (last + 1 + k) % count;
    if (pending[i]) {
      AbortIO((struct IORequest *)request[i]);
      WaitIO((struct IORequest *)request[i]);
      pending[i] = 0;
    }
  }
}

static void *
ahi_thread(void * arg)
{
  cubeb_stream * s = arg;
  struct MsgPort * port = NULL;
  struct AHIRequest * request[AHI_MAX_REQUESTS] = { NULL };
  uint32_t pending[AHI_MAX_REQUESTS] = { 0 };
  uint32_t inflight = 0, last = s->count - 1;
  uint32_t queued_frames = 0;
  uint64_t acknowledged = 0;
  int running = 0, draining = 0, primed = 0;
  BYTE wake_bit = -1;
  ULONG wait_mask = 0;
  int result = ahi_open(AHI_DEFAULT_UNIT, &port, &request[0]);
  uint32_t i;
  struct Task * task = FindTask(NULL);
  int old_priority = task->tc_Node.ln_Pri;
  /* Only a pump that starts below 1 is ever boosted; priorities change on
     this thread's own task only, between renders. */
  int boostable = old_priority < 1;
  /* Shown in TaskList; libnix names its own pthreads. */
  pthread_setname_np(pthread_self(), "cubeb AHI pump");
  pthread_once(&ahi_pump_once, ahi_pump_key_init);
  if (ahi_pump_key_ok)
    pthread_setspecific(ahi_pump_key, s);
  ahi_pace_init(&s->pace, s->pace.share, ahi_now_ms());
  s->min_queued_ms = s->count * s->frames * 1000.0 / s->rate;
  /* Refill the audio requests before ordinary UI work can starve them. */
  if (boostable) {
    SetTaskPri(task, 1);
    s->boosted = 1;
  }

  for (i = 1; result == CUBEB_OK && i < s->count; ++i) {
    request[i] = (struct AHIRequest *)CreateIORequest(port, sizeof(*request[i]));
    if (!request[i])
      result = CUBEB_ERROR;
    else
      memcpy(request[i], request[0], sizeof(*request[i]));
  }
  if (result == CUBEB_OK) {
    wake_bit = AllocSignal(-1);
    if (wake_bit < 0)
      result = CUBEB_ERROR;
  }
  pthread_mutex_lock(&s->mutex);
  s->result = result;
  s->ready = 1;
  if (result == CUBEB_OK) {
    s->task = task;
    s->wake_mask = 1UL << wake_bit;
    wait_mask = (1UL << port->mp_SigBit) | s->wake_mask;
  }
  pthread_cond_broadcast(&s->condition);
  pthread_mutex_unlock(&s->mutex);
  if (result != CUBEB_OK)
    goto cleanup;

  for (;;) {
    int requested, shutdown, failed = 0;
    uint64_t command;
    pthread_mutex_lock(&s->mutex);
    requested = s->requested;
    shutdown = s->shutdown;
    command = s->command;
    pthread_mutex_unlock(&s->mutex);
    if (shutdown)
      break;

    {
      uint64_t done_pos = 0;
      uint32_t done_queued = 0;
      for (i = 0; i < s->count; ++i) {
        if (pending[i] && CheckIO((struct IORequest *)request[i])) {
          struct IOStdReq * io = &request[i]->ahir_Std;
          uint32_t bytes = pending[i] * s->channels * sizeof(int16_t);
          int error = WaitIO((struct IORequest *)request[i]);
          if (error || io->io_Actual != bytes)
            failed = 1;
          done_queued += pending[i];
          if (!error && io->io_Actual <= bytes &&
              io->io_Actual % (s->channels * sizeof(int16_t)) == 0)
            done_pos += io->io_Actual / (s->channels * sizeof(int16_t));
          pending[i] = 0;
          --inflight;
        }
      }
      if (done_queued) {
        queued_frames -= done_queued;
        __atomic_store_n(&s->queued_frames, queued_frames, __ATOMIC_RELEASE);
      }
      if (done_pos) {
        pthread_mutex_lock(&s->mutex);
        s->position += done_pos;
        pthread_mutex_unlock(&s->mutex);
      }
    }

    if (!requested) {
      /* Pause drops the queued audio instead of replaying it on restart, but
         counts it as played: AudioStream maps the position onto the frames
         it wrote, so leaving them out would make A/V sync lag by the dropped
         queue after every pause. */
      ahi_abort(request, pending, s->count, last);
      inflight = 0;
      if (queued_frames) {
        pthread_mutex_lock(&s->mutex);
        s->position += queued_frames;
        pthread_mutex_unlock(&s->mutex);
        queued_frames = 0;
        __atomic_store_n(&s->queued_frames, 0, __ATOMIC_RELEASE);
      }
      if (running)
        s->state_cb(s, s->user, CUBEB_STATE_STOPPED);
      running = 0;
      if (command != acknowledged) {
        ahi_acknowledge(s, command);
        acknowledged = command;
      }
      {
        int should_wait;
        pthread_mutex_lock(&s->mutex);
        should_wait = !s->shutdown && s->command == s->acknowledged;
        pthread_mutex_unlock(&s->mutex);
        if (should_wait)
          Wait(wait_mask);
      }
      continue;
    }
    if (failed)
      goto error;

    if (!running) {
      running = 1;
      draining = 0;
      primed = 0;
      s->state_cb(s, s->user, CUBEB_STATE_STARTED);
    }
    if (command != acknowledged) {
      ahi_acknowledge(s, command);
      acknowledged = command;
    }

    if (draining && !inflight) {
      pthread_mutex_lock(&s->mutex);
      if (s->command == command)
        __atomic_store_n(&s->requested, 0, __ATOMIC_RELEASE);
      pthread_mutex_unlock(&s->mutex);
      running = 0;
      s->state_cb(s, s->user, CUBEB_STATE_DRAINED);
      continue;
    }

    /* Completions arrive in send order, so the free slots always follow the
       newest request: fill them in ring order until the queue is full. */
    while (!draining && !pending[(last + 1) % s->count]) {
      struct IOStdReq * io;
      int16_t * buffer;
      long frames;
      double start, took;
      requested = __atomic_load_n(&s->requested, __ATOMIC_ACQUIRE) &&
                  !__atomic_load_n(&s->shutdown, __ATOMIC_ACQUIRE);
      if (!requested)
        break;
      i = (last + 1) % s->count;
      start = ahi_now_ms();
      if (boostable && ahi_pace_boost(&s->pace, start) != s->boosted) {
        s->boosted = !s->boosted;
        /* Dropping to the old priority puts this task behind the ready
           priority-0 tasks at once: Exec reschedules on SetTaskPri. */
        SetTaskPri(task, s->boosted ? 1 : old_priority);
        ++s->switches;
      }
      frames = s->data_cb(s, s->user, NULL, s->input, s->frames);
      if (frames < 0 || (unsigned long)frames > s->frames)
        goto error;
      draining = (unsigned long)frames < s->frames;
      if (!frames)
        break;
      buffer = s->samples + (size_t)i * s->frames * s->channels;
      ahi_convert(buffer, s->input, frames * s->channels, s->format);
      took = ahi_now_ms() - start;
      ++s->renders;
      s->render_ms += took;
      if (s->boosted) {
        ahi_pace_spend(&s->pace, took);
        s->boost_ms += took;
      }
      if (ahi_queued_ms(s) < s->min_queued_ms)
        s->min_queued_ms = ahi_queued_ms(s);
      /* The previous request already finished: AHI plays this one after a
         gap.  Counted for the PFAHI line. */
      if (primed && (!pending[last] || CheckIO((struct IORequest *)request[last])))
        ++s->late;
      primed = 1;
      io = &request[i]->ahir_Std;
      io->io_Command = CMD_WRITE;
      io->io_Data = buffer;
      io->io_Length = frames * s->channels * sizeof(int16_t);
      io->io_Actual = io->io_Offset = 0;
      request[i]->ahir_Type = s->channels == 1 ? AHIST_M16S : AHIST_S16S;
      request[i]->ahir_Frequency = s->rate;
      request[i]->ahir_Position = 0x8000;
      request[i]->ahir_Volume = __atomic_load_n(&s->volume, __ATOMIC_ACQUIRE);
      queued_frames += frames;
      __atomic_store_n(&s->queued_frames, queued_frames, __ATOMIC_RELEASE);
      request[i]->ahir_Link = pending[last] ? request[last] : NULL;
      pending[i] = frames;
      ++inflight;
      SendIO((struct IORequest *)request[i]);
      last = i;
    }
    if (draining && !inflight)
      continue;
    {
      int should_wait;
      pthread_mutex_lock(&s->mutex);
      should_wait = !s->shutdown && s->command == s->acknowledged;
      pthread_mutex_unlock(&s->mutex);
      if (should_wait)
        Wait(wait_mask);
    }
    continue;

error:
    ahi_abort(request, pending, s->count, last);
    inflight = 0;
    queued_frames = 0;
    __atomic_store_n(&s->queued_frames, 0, __ATOMIC_RELEASE);
    pthread_mutex_lock(&s->mutex);
    if (s->command == command)
      __atomic_store_n(&s->requested, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&s->mutex);
    running = 0;
    s->state_cb(s, s->user, CUBEB_STATE_ERROR);
    if (command != acknowledged) {
      ahi_acknowledge(s, command);
      acknowledged = command;
    }
  }

cleanup:
  pthread_mutex_lock(&s->mutex);
  s->task = NULL;
  s->wake_mask = 0;
  pthread_mutex_unlock(&s->mutex);
  if (wake_bit >= 0)
    FreeSignal(wake_bit);
  if (s->boosted)
    SetTaskPri(task, old_priority);
  ahi_abort(request, pending, s->count, last);
  if (request[0])
    CloseDevice((struct IORequest *)request[0]);
  for (i = s->count; i-- > 0;) {
    if (request[i])
      DeleteIORequest((struct IORequest *)request[i]);
  }
  if (port)
    DeleteMsgPort(port);
  return NULL;
}

int
ahi_init(cubeb ** context, char const * context_name)
{
  struct MsgPort * port = NULL;
  struct AHIRequest * request = NULL;
  cubeb * ctx;
  int result = ahi_open(AHI_DEFAULT_UNIT, &port, &request);
  (void)context_name;
  if (result != CUBEB_OK)
    return result;
  CloseDevice((struct IORequest *)request);
  DeleteIORequest((struct IORequest *)request);
  DeleteMsgPort(port);
  ctx = calloc(1, sizeof(*ctx));
  if (!ctx)
    return CUBEB_ERROR;
  ctx->ops = &ahi_ops;
  *context = ctx;
  return CUBEB_OK;
}

static char const * ahi_backend_id(cubeb * ctx) { (void)ctx; return "ahi"; }
static void ahi_destroy(cubeb * ctx) { free(ctx); }
static int ahi_max_channels(cubeb * ctx, uint32_t * channels) {
  (void)ctx; *channels = 2; return CUBEB_OK;
}
static int ahi_preferred_rate(cubeb * ctx, uint32_t * rate) {
  /* A client-rate hint, not a hardware query. AHI mixes each request's rate
     through Unit 0; AHI_DEFAULT_ID would query the unrelated Music unit. */
  (void)ctx; *rate = 44100; return CUBEB_OK;
}
static int ahi_min_latency(cubeb * ctx, cubeb_stream_params params, uint32_t * frames) {
  (void)ctx;
  if (!ahi_valid_params(&params)) return CUBEB_ERROR_INVALID_FORMAT;
  /* Not a device limit: the Web Audio queue, 8192 frames (16 requests of
     512, ~174 ms of refill slack) at 44.1 kHz.  It was rate/50, two 10 ms
     requests, which left 10 ms of slack on a scheduler with no realtime
     class. */
  *frames = (params.rate * AHI_GRAPH_LATENCY_MS / 1000 + AHI_CHUNK_FRAMES - 1) /
            AHI_CHUNK_FRAMES * AHI_CHUNK_FRAMES;
  return CUBEB_OK;
}

static int
ahi_stream_init(cubeb * context, cubeb_stream ** stream, char const * name,
                cubeb_devid input_device, cubeb_stream_params * input_params,
                cubeb_devid output_device, cubeb_stream_params * output_params,
                unsigned int latency, cubeb_data_callback data_callback,
                cubeb_state_callback state_callback, void * user)
{
  cubeb_stream * s;
  size_t samples;
  int result = CUBEB_ERROR;
  (void)name;
  if (input_device || output_device)
    return CUBEB_ERROR_DEVICE_UNAVAILABLE;
  if (input_params || !ahi_valid_params(output_params))
    return CUBEB_ERROR_INVALID_FORMAT;
  if (!data_callback || !state_callback || !latency || latency > 96000)
    return CUBEB_ERROR_INVALID_PARAMETER;
  s = calloc(1, sizeof(*s));
  if (!s)
    return CUBEB_ERROR;
  s->context = context;
  s->rate = output_params->rate;
  s->channels = output_params->channels;
  s->format = output_params->format;
  /* Up to 1024 frames keeps the old two half-latency requests. */
  s->count = (latency + AHI_CHUNK_FRAMES - 1) / AHI_CHUNK_FRAMES;
  if (s->count < 2) s->count = 2;
  if (s->count > AHI_MAX_REQUESTS) s->count = AHI_MAX_REQUESTS;
  s->frames = (latency + s->count - 1) / s->count;
  if (s->frames < 128) s->frames = 128;
  s->volume = (Fixed)(1.0f * 65536.0f);
  {
    static int boost_init = 0;
    static double boost_share = 0.0;
    if (!__atomic_load_n(&boost_init, __ATOMIC_ACQUIRE)) {
      char const * boost = getenv("BLUEFOX_AHI_BOOST");
      if (!boost)
        boost = getenv("POWERFOX_AHI_BOOST");
      double share = (boost && *boost ? atoi(boost) : AHI_BOOST_SHARE) / 100.0;
      if (share < 0.0)
        share = 0.0;
      Forbid();
      if (!boost_init) {
        boost_share = share;
        __atomic_store_n(&boost_init, 1, __ATOMIC_RELEASE);
      }
      Permit();
    }
    s->pace.share = boost_share;
  }
  s->data_cb = data_callback;
  s->state_cb = state_callback;
  s->user = user;
  samples = s->frames * s->channels;
  s->input = malloc(samples * sizeof(float));
  s->samples = malloc(s->count * samples * sizeof(int16_t));
  if (!s->input || !s->samples)
    goto fail;
  if (pthread_mutex_init(&s->mutex, NULL))
    goto fail;
  if (pthread_cond_init(&s->condition, NULL)) {
    pthread_mutex_destroy(&s->mutex);
    goto fail;
  }
  {
    pthread_attr_t attr;
    int create_rc;

    pthread_attr_init(&attr);
    /* MorphOS: libnix pthread_attr_init() copies the creating task's PPC
       stack, which here is the browser's 16 MiB main stack.  This feeder
       renders the same graph as the 512 KiB GraphDriver thread, so its
       budget is 1 MiB, not the main task's. */
    if (pthread_attr_setstacksize(&attr, 1024 * 1024)) {
      /* Rejected: libnix has left the inherited 16 MiB in place, which is the
         one outcome this must not accept silently.  Nothing better to do than
         say so -- a refusal here would stop audio entirely -- so the thread
         runs on the inherited stack and the trace says which one. */
      MorphOSTraceFile("bluefox-ahi.log",
                       "pthread_attr_setstacksize(1 MiB) refused, "
                       "feeder inherits the creating task's stack");
    }
    create_rc = pthread_create(&s->thread, &attr, ahi_thread, s);
    pthread_attr_destroy(&attr);
    if (create_rc) {
      pthread_cond_destroy(&s->condition);
      pthread_mutex_destroy(&s->mutex);
      goto fail;
    }
  }
  pthread_mutex_lock(&s->mutex);
  while (!s->ready)
    pthread_cond_wait(&s->condition, &s->mutex);
  pthread_mutex_unlock(&s->mutex);
  if (s->result != CUBEB_OK) {
    result = s->result;
    pthread_join(s->thread, NULL);
    pthread_cond_destroy(&s->condition);
    pthread_mutex_destroy(&s->mutex);
    goto fail;
  }
  *stream = s;
  return CUBEB_OK;
fail:
  free(s->samples); free(s->input); free(s);
  return result;
}

static int
ahi_set_running(cubeb_stream * s, int running)
{
  uint64_t command;
  if (pthread_equal(pthread_self(), s->thread))
    return CUBEB_ERROR;
  pthread_mutex_lock(&s->mutex);
  while (s->command != s->acknowledged)
    pthread_cond_wait(&s->condition, &s->mutex);
  __atomic_store_n(&s->requested, running, __ATOMIC_RELEASE);
  command = ++s->command;
  Signal(s->task, s->wake_mask);
  while (s->acknowledged < command)
    pthread_cond_wait(&s->condition, &s->mutex);
  pthread_mutex_unlock(&s->mutex);
  return CUBEB_OK;
}

static int ahi_stream_start(cubeb_stream * s) { return ahi_set_running(s, 1); }
static int ahi_stream_stop(cubeb_stream * s) { return ahi_set_running(s, 0); }

static void
ahi_stream_destroy(cubeb_stream * s)
{
  pthread_mutex_lock(&s->mutex);
  __atomic_store_n(&s->shutdown, 1, __ATOMIC_RELEASE);
  Signal(s->task, s->wake_mask);
  pthread_mutex_unlock(&s->mutex);
  pthread_join(s->thread, NULL);
  pthread_cond_destroy(&s->condition);
  pthread_mutex_destroy(&s->mutex);
  free(s->samples); free(s->input); free(s);
}

static int
ahi_position(cubeb_stream * s, uint64_t * position)
{
  pthread_mutex_lock(&s->mutex);
  *position = s->position;
  pthread_mutex_unlock(&s->mutex);
  return CUBEB_OK;
}

static int
ahi_latency(cubeb_stream * s, uint32_t * latency)
{
  *latency = __atomic_load_n(&s->queued_frames, __ATOMIC_ACQUIRE);
  return CUBEB_OK;
}

static int
ahi_volume(cubeb_stream * s, float volume)
{
  if (!(volume >= 0.0f && volume <= 1.0f))
    return CUBEB_ERROR_INVALID_PARAMETER;
  pthread_mutex_lock(&s->mutex);
  __atomic_store_n(&s->volume, (Fixed)(volume * 65536.0f), __ATOMIC_RELEASE);
  pthread_mutex_unlock(&s->mutex);
  return CUBEB_OK;
}

static struct cubeb_ops const ahi_ops = {
  .init = ahi_init,
  .get_backend_id = ahi_backend_id,
  .get_max_channel_count = ahi_max_channels,
  .get_min_latency = ahi_min_latency,
  .get_preferred_sample_rate = ahi_preferred_rate,
  .destroy = ahi_destroy,
  .stream_init = ahi_stream_init,
  .stream_destroy = ahi_stream_destroy,
  .stream_start = ahi_stream_start,
  .stream_stop = ahi_stream_stop,
  .stream_get_position = ahi_position,
  .stream_get_latency = ahi_latency,
  .stream_set_volume = ahi_volume
};
