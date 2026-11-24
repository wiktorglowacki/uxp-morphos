#!/usr/bin/env python3
"""Run production pump/select code against concurrent, socket-aware DOS mocks."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / 'MorphOSCompat.c').read_text()
start = source.index('struct MorphOSPumpWake {')
end = source.index('/*\n * poll() --', start)
production = source[start:end].replace('\nselect(', '\ntest_select(')

prelude = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
typedef uint32_t ULONG;
typedef int8_t BYTE;
typedef struct MorphOSPumpWake MorphOSPumpWake;
void MorphOSPumpWakeSignal(MorphOSPumpWake* wake);
static MorphOSPumpWake* injectWake;
struct Task {
  pthread_mutex_t lock;
  ULONG allocated, pending;
  int notify, alive;
  atomic_int waits;
};
static _Thread_local struct Task* currentTask;
static struct Task* sWakeTask;
static BYTE sWakeSigBit = -1;
static int sWakePending;
static int failAlloc, failSet, failMemory;
static void initTask(struct Task* task) {
  memset(task, 0, sizeof(*task));
  assert(!pthread_mutex_init(&task->lock, 0));
  task->notify = eventfd(0, EFD_NONBLOCK); assert(task->notify >= 0);
  task->alive = 1;
}
static struct Task* FindTask(void* unused) {
  (void)unused; assert(currentTask); return currentTask;
}
static int AllocSignal(int ignored) {
  int bit; (void)ignored;
  if (failAlloc) return -1;
  pthread_mutex_lock(&currentTask->lock);
  for (bit = 0; bit < 31; bit++) if (!(currentTask->allocated & (1U << bit))) break;
  assert(bit < 31); currentTask->allocated |= 1U << bit;
  pthread_mutex_unlock(&currentTask->lock); return bit;
}
static void FreeSignal(int bit) {
  pthread_mutex_lock(&currentTask->lock);
  assert(currentTask->alive && (currentTask->allocated & (1U << bit)));
  currentTask->allocated &= ~(1U << bit); currentTask->pending &= ~(1U << bit);
  pthread_mutex_unlock(&currentTask->lock);
}
static ULONG SetSignal(ULONG value, ULONG mask) {
  ULONG old;
  pthread_mutex_lock(&currentTask->lock);
  old = currentTask->pending;
  currentTask->pending = (old & ~mask) | (value & mask);
  pthread_mutex_unlock(&currentTask->lock); return old;
}
static void Signal(struct Task* task, ULONG mask) {
  uint64_t one = 1;
  pthread_mutex_lock(&task->lock);
  /* Detect signalling a freed task/bit during concurrent owner teardown. */
  assert(task->alive && (task->allocated & mask) == mask);
  task->pending |= mask;
  assert(write(task->notify, &one, sizeof(one)) == sizeof(one));
  pthread_mutex_unlock(&task->lock);
}
static int WaitSelect(int nfds, fd_set* reads, fd_set* writes, fd_set* excepts,
                      struct timeval* timeout, ULONG* signals) {
  struct pollfd fds[FD_SETSIZE + 1];
  int count = 1, fd, result, ready, i;
  int msec = timeout ? timeout->tv_sec * 1000 + (timeout->tv_usec + 999) / 1000 : -1;
  ULONG wanted = signals ? *signals : 0;
  fd_set inputReads, inputWrites, inputExcepts;
  size_t bytes = ((nfds + sizeof(long) * 8 - 1) / (sizeof(long) * 8)) * sizeof(long);
  FD_ZERO(&inputReads); FD_ZERO(&inputWrites); FD_ZERO(&inputExcepts);
  if (reads) memcpy(&inputReads, reads, bytes);
  if (writes) memcpy(&inputWrites, writes, bytes);
  if (excepts) memcpy(&inputExcepts, excepts, bytes);
  fds[0] = (struct pollfd){currentTask->notify, POLLIN, 0};
  for (fd = 0; fd < nfds; fd++) {
    short events = 0;
    if (reads && FD_ISSET(fd, &inputReads)) events |= POLLIN;
    if (writes && FD_ISSET(fd, &inputWrites)) events |= POLLOUT;
    if (excepts && FD_ISSET(fd, &inputExcepts)) events |= POLLPRI;
    if (events) fds[count++] = (struct pollfd){fd, events, 0};
  }
  atomic_fetch_add(&currentTask->waits, 1);
  if (injectWake) {
    MorphOSPumpWakeSignal(injectWake);
    injectWake = 0;
  }
  for (;;) {
    ULONG arrived;
    pthread_mutex_lock(&currentTask->lock);
    arrived = currentTask->pending & wanted;
    currentTask->pending &= ~arrived;
    pthread_mutex_unlock(&currentTask->lock);
    result = poll(fds, count, arrived ? 0 : msec); assert(result >= 0);
    if (fds[0].revents) {
      uint64_t value;
      while (read(currentTask->notify, &value, sizeof(value)) > 0) {}
    }
    pthread_mutex_lock(&currentTask->lock);
    arrived |= currentTask->pending & wanted;
    currentTask->pending &= ~arrived;
    pthread_mutex_unlock(&currentTask->lock);
    /* Exercise a signal-only native return that leaves input sets alone. */
    if (!arrived || result > 1) {
      if (reads) memset(reads, 0, bytes);
      if (writes) memset(writes, 0, bytes);
      if (excepts) memset(excepts, 0, bytes);
    }
    ready = 0;
    for (i = 1; i < count; i++) {
      if (reads && (fds[i].revents & POLLIN)) { FD_SET(fds[i].fd, reads); ready++; }
      if (writes && (fds[i].revents & POLLOUT)) { FD_SET(fds[i].fd, writes); ready++; }
      if (excepts && (fds[i].revents & POLLPRI)) { FD_SET(fds[i].fd, excepts); ready++; }
    }
    if (signals) *signals = arrived;
    if (arrived || ready || !result) return ready;
  }
}
static int testKeyCreate(pthread_key_t* key, void (*destroy)(void*)) {
#ifdef FAIL_KEY
  (void)key; (void)destroy; return EAGAIN;
#else
  return pthread_key_create(key, destroy);
#endif
}
static int testSetSpecific(pthread_key_t key, const void* value) {
  if (failSet) return ENOMEM;
  return pthread_setspecific(key, value);
}
static void* testCalloc(size_t count, size_t size) {
  return failMemory ? 0 : calloc(count, size);
}
#define pthread_key_create testKeyCreate
#define pthread_setspecific testSetSpecific
#define calloc testCalloc
'''

checks = r'''
#undef pthread_key_create
#undef pthread_setspecific
#undef calloc
static void woke(void* context) { ++*(int*)context; }
static void emptyWait(void) {
  assert(!test_select(0, 0, 0, 0, 0));
}
struct Owner {
  MorphOSPumpWake* wake;
  struct Task task;
  atomic_int done;
};
static void* ownerThread(void* context) {
  struct Owner* owner = context;
  MorphOSPumpWake* previous;
  currentTask = &owner->task;
  assert(!MorphOSPumpWakeEnter(owner->wake, &previous) && !previous);
  emptyWait();
  assert(!MorphOSPumpWakeLeave(owner->wake, previous));
  assert(!currentTask->allocated);
  pthread_mutex_lock(&currentTask->lock);
  currentTask->alive = 0;
  pthread_mutex_unlock(&currentTask->lock);
  atomic_store(&owner->done, 1);
  return 0;
}
static void waitUntil(atomic_int* value) {
  while (!atomic_load(value)) usleep(100);
}
struct Poster { MorphOSPumpWake* wake; atomic_int stop; };
static void* postingThread(void* context) {
  struct Poster* poster = context;
  while (!atomic_load(&poster->stop)) MorphOSPumpWakeSignal(poster->wake);
  return 0;
}
int main(void) {
  struct Task mainTask;
  MorphOSPumpWake *a, *b, *outer, *middle, *inner;
  int aCount = 0, bCount = 0, fds[2], i;
  fd_set reads, writes, excepts;
  struct timeval timeout;
  initTask(&mainTask); currentTask = &mainTask;
#ifdef FAIL_KEY
  assert(!MorphOSPumpWakeCreate(woke, &aCount) && errno == EAGAIN);
  puts("MORPHOS-PUMP-WAKE:PASS key allocation failure"); return 0;
#endif
  failMemory = 1; assert(!MorphOSPumpWakeCreate(woke, &aCount)); failMemory = 0;
  a = MorphOSPumpWakeCreate(woke, &aCount);
  b = MorphOSPumpWakeCreate(woke, &bCount); assert(a && b);
  failAlloc = 1;
  assert(MorphOSPumpWakeEnter(a, &outer) == -1 && errno == EAGAIN);
  failAlloc = 0; failSet = 1;
  assert(MorphOSPumpWakeEnter(a, &outer) == -1 && errno == ENOMEM);
  assert(!mainTask.allocated); failSet = 0;
  MorphOSPumpWakeSignal(a); /* Post before Run, while no task owns a signal. */
  assert(!MorphOSPumpWakeEnter(a, &outer) && !outer);
  assert(MorphOSPumpWakeDestroy(a) == -1 && errno == EBUSY);
  FD_ZERO(&reads); FD_SET(7, &reads); writes = excepts = reads;
  assert(!test_select(8, &reads, &writes, &excepts, 0));
  assert(aCount == 1 && !FD_ISSET(7, &reads) && !FD_ISSET(7, &writes) && !FD_ISSET(7, &excepts));
  { struct { unsigned long bits; unsigned long canary; } small = {1UL << 7, 0x12345678UL};
    MorphOSPumpWakeSignal(a);
    assert(!test_select(8, (fd_set*)&small.bits, 0, 0, 0));
    assert(!small.bits && small.canary == 0x12345678UL);
    assert(aCount == 2);
  }
  assert(!MorphOSPumpWakeEnter(b, &middle) && middle == a);
  assert(!MorphOSPumpWakeEnter(a, &inner) && inner == b);
  MorphOSPumpWakeSignal(a); emptyWait(); assert(aCount == 3 && !bCount);
  assert(!MorphOSPumpWakeLeave(a, inner));
  MorphOSPumpWakeSignal(b); emptyWait(); assert(bCount == 1);
  assert(!MorphOSPumpWakeLeave(b, middle));
  MorphOSPumpWakeSignal(a); emptyWait(); assert(aCount == 4);
  assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, fds));
  assert(write(fds[1], "x", 1) == 1);
  FD_ZERO(&reads); FD_SET(fds[0], &reads); timeout = (struct timeval){1, 0};
  assert(test_select(fds[0] + 1, &reads, 0, 0, &timeout) == 1);
  assert(FD_ISSET(fds[0], &reads) && aCount == 4);
  /* Simultaneous native signal and socket readiness preserve the socket. */
  injectWake = a;
  assert(test_select(fds[0] + 1, &reads, 0, 0, &timeout) == 1);
  assert(FD_ISSET(fds[0], &reads) && aCount == 5);
  { char byte; assert(read(fds[0], &byte, 1) == 1); }
  { struct { unsigned long bits; unsigned long canary; } smallRead, smallExcept;
    assert(fds[0] < (int)(sizeof(long) * 8));
    smallRead.bits = 1UL << fds[0]; smallRead.canary = 0x12345678UL;
    smallExcept = smallRead;
    injectWake = a;
    assert(!test_select(fds[0] + 1, (fd_set*)&smallRead.bits, 0,
                        (fd_set*)&smallExcept.bits, 0));
    assert(!smallRead.bits && !smallExcept.bits && aCount == 6);
    assert(smallRead.canary == 0x12345678UL && smallExcept.canary == 0x12345678UL);
  }
  timeout = (struct timeval){0, 20000};
  { struct timespec before, after;
    clock_gettime(CLOCK_MONOTONIC, &before);
    assert(!test_select(0, 0, 0, 0, &timeout));
    clock_gettime(CLOCK_MONOTONIC, &after);
    assert((after.tv_sec - before.tv_sec) * 1000000000L + after.tv_nsec - before.tv_nsec >= 15000000L);
    assert(aCount == 6);
  }
  assert(!MorphOSPumpWakeLeave(a, outer) && !mainTask.allocated);
  /* Independent owner tasks truly block, and one wake cannot release the other. */
  { struct Owner owners[2] = {{.wake = a}, {.wake = b}}; pthread_t threads[2];
    for (i = 0; i < 2; i++) {
      initTask(&owners[i].task); assert(!pthread_create(&threads[i], 0, ownerThread, &owners[i]));
      waitUntil(&owners[i].task.waits);
    }
    MorphOSPumpWakeSignal(a); waitUntil(&owners[0].done); assert(!atomic_load(&owners[1].done));
    MorphOSPumpWakeSignal(b);
    for (i = 0; i < 2; i++) assert(!pthread_join(threads[i], 0));
    /* Their task resources are gone; these posts must only latch pending. */
    for (i = 0; i < 1000; i++) { MorphOSPumpWakeSignal(a); MorphOSPumpWakeSignal(b); }
  }
  /* Race repeated owner entry/free against arbitrary posting threads. */
  { struct Poster poster = {.wake = a}; pthread_t thread;
    assert(!pthread_create(&thread, 0, postingThread, &poster));
    for (i = 0; i < 1000; i++) {
      assert(!MorphOSPumpWakeEnter(a, &outer));
      assert(!MorphOSPumpWakeLeave(a, outer));
    }
    atomic_store(&poster.stop, 1); assert(!pthread_join(thread, 0));
  }
  assert(!mainTask.allocated);
  assert(sPumpWakeActiveCount == 0);
  assert(!MorphOSPumpWakeDestroy(a) && !MorphOSPumpWakeDestroy(b));
  puts("MORPHOS-PUMP-WAKE:PASS pending, nesting, blocking, readiness, deadlines, teardown");
  return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='morphos-pump-') as directory:
    path = Path(directory)
    (path / 'check.c').write_text(prelude + production + checks)
    for flags in ([], ['-DFAIL_KEY']):
        subprocess.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                        '-pthread'] + flags + [str(path / 'check.c'), '-o', str(path / 'check')],
                       check=True)
        subprocess.run([str(path / 'check')], check=True, timeout=10)
