/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * Sampling allocation tracer for MorphOS, off unless PF_ALLOCTRACE=<file>.
 *
 * about:memory cannot see the heap here (no heap-allocated reporter), so this
 * answers "which call sites hold the memory".  The browser link wraps the
 * allocator (-Wl,--wrap, basilisk/app/moz.build); one allocation per
 * PF_AT_PERIOD bytes is recorded with its call stack and removed when freed.
 * Every PF_AT_STEP bytes of growth the largest live sites are appended to the
 * file as raw return addresses for offline symbolization against the build's
 * nm list.
 *
 * The wrappers themselves are in basilisk/app/MorphOSAllocWrap.c, which only
 * the browser link contains; links that do not wrap never call in here.
 */

#if defined(XP_MORPHOS) || defined(PF_ALLOCTRACE_HOST_TEST)

#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(XP_MORPHOS)
#include <exec/memory.h>
#include <exec/semaphores.h>
#include <proto/exec.h>
/* A static exec semaphore, not a pthread mutex: libnix frees memory after
 * the pthread layer is torn down at exit, and a semaphore also nests if the
 * dump's write() ever allocates. */
static struct SignalSemaphore sLock;
#define PF_LOCK() ObtainSemaphore(&sLock)
#define PF_UNLOCK() ReleaseSemaphore(&sLock)
#else
#include <pthread.h>
static pthread_mutex_t sLock = PTHREAD_MUTEX_INITIALIZER;
#define PF_LOCK() pthread_mutex_lock(&sLock)
#define PF_UNLOCK() pthread_mutex_unlock(&sLock)
#endif

#define PF_AT_FRAMES 16
#define PF_AT_SITES 65536u            /* power of two; 5.5 MiB when enabled */
#define PF_AT_PTRS (1u << 19)         /* power of two; 6 MiB when enabled */
#define PF_AT_PERIOD (32u * 1024u)    /* bytes between samples */
#define PF_AT_STEP (48u * 1024u * 1024u)
#define PF_AT_TOP 40

typedef struct {
  uint32_t used;
  uint32_t depth;
  uint32_t pc[PF_AT_FRAMES];
  int64_t live;
  uint32_t samples;
} PFSite;

typedef struct {
  void* ptr;
  uint32_t site;
  uint32_t weight;
} PFPtr;

volatile int gMorphOSAllocTraceOn;
static PFSite* sSites;
static PFPtr* sPtrs;
static uint32_t sPtrCount;
static int sFd = -1;
static uint32_t sPending;   /* bytes allocated since the last sample */
static int64_t sLive;       /* sum of live sample weights */
static int64_t sNextDump = PF_AT_STEP;
static uint32_t sDumps;

static unsigned
PFWalk(uint32_t* pc)
{
  unsigned n = 0;
#if defined(__powerpc__) || defined(__ppc__) || defined(__PPC__)
  /* PPC SysV: word 0 of a frame is the caller's frame, word 1 of the caller's
   * frame is where this function's return address was saved.  JIT frames do
   * not follow this; the monotonic and distance checks end the walk there. */
  uint32_t* fp = (uint32_t*)__builtin_frame_address(0);
  while (n < PF_AT_FRAMES) {
    uint32_t* up = (uint32_t*)fp[0];
    if (up <= fp || ((uintptr_t)up & 3) ||
        (uintptr_t)up - (uintptr_t)fp > 0x40000) {
      break;
    }
    pc[n++] = up[1];
    fp = up;
  }
#else
  pc[n++] = (uint32_t)(uintptr_t)__builtin_return_address(0);
#endif
  return n;
}

static uint32_t
PFPtrSlot(void* ptr)
{
  return (uint32_t)((((uintptr_t)ptr >> 3) * 2654435761u) >> 13) &
         (PF_AT_PTRS - 1);
}

/* Linear probing with backward-shift delete, so misses stay short. */
static void
PFPtrRemove(void* ptr)
{
  uint32_t i = PFPtrSlot(ptr);
  while (sPtrs[i].ptr && sPtrs[i].ptr != ptr) {
    i = (i + 1) & (PF_AT_PTRS - 1);
  }
  if (!sPtrs[i].ptr) {
    return;
  }
  sPtrCount--;
  sSites[sPtrs[i].site].live -= sPtrs[i].weight;
  sLive -= sPtrs[i].weight;
  for (;;) {
    uint32_t j = i;
    for (;;) {
      j = (j + 1) & (PF_AT_PTRS - 1);
      if (!sPtrs[j].ptr) {
        sPtrs[i].ptr = NULL;
        return;
      }
      uint32_t home = PFPtrSlot(sPtrs[j].ptr);
      /* movable if its home is not cyclically in (i, j] */
      if (i <= j ? (home <= i || home > j) : (home <= i && home > j)) {
        break;
      }
    }
    sPtrs[i] = sPtrs[j];
    i = j;
  }
}

static uint32_t
PFSiteFor(const uint32_t* pc, unsigned depth)
{
  uint32_t h = depth, i;
  for (i = 0; i < depth; i++) {
    h = (h ^ pc[i]) * 16777619u;
  }
  h &= PF_AT_SITES - 1;
  /* Slot 0 collects everything once the table is full. */
  for (i = 0; i < PF_AT_SITES - 1; i++) {
    PFSite* s = &sSites[h ? h : 1];
    if (!s->used) {
      s->used = 1;
      s->depth = depth;
      memcpy(s->pc, pc, depth * sizeof(uint32_t));
      return (uint32_t)(s - sSites);
    }
    if (s->depth == depth && !memcmp(s->pc, pc, depth * sizeof(uint32_t))) {
      return (uint32_t)(s - sSites);
    }
    h = (h + 1) & (PF_AT_SITES - 1);
  }
  return 0;
}

/* No stdio here: this runs inside malloc with sLock held. */
static char* PFNum(char* p, uint64_t v, unsigned base)
{
  char tmp[24];
  int n = 0;
  do {
    tmp[n++] = "0123456789abcdef"[v % base];
    v /= base;
  } while (v);
  while (n) {
    *p++ = tmp[--n];
  }
  return p;
}

static char* PFStr(char* p, const char* s)
{
  while (*s) {
    *p++ = *s++;
  }
  return p;
}

static void
PFDump(void)
{
  char line[64 + PF_AT_FRAMES * 10];
  char* p = PFStr(line, "PFAT dump=");
  uint32_t top, i;
  int64_t below = INT64_MAX;

  p = PFNum(p, ++sDumps, 10);
  p = PFStr(p, " live=");
  p = PFNum(p, (uint64_t)sLive, 10);
#if defined(XP_MORPHOS)
  p = PFStr(p, " avail=");
  p = PFNum(p, AvailMem(MEMF_ANY), 10);
#endif
  /* The symbolizer subtracts this from nm's address of the same function. */
  p = PFStr(p, " anchor=");
  p = PFNum(p, (uintptr_t)&PFDump, 16);
  *p++ = '\n';
  write(sFd, line, (size_t)(p - line));

  for (top = 0; top < PF_AT_TOP; top++) {
    PFSite* best = NULL;
    for (i = 0; i < PF_AT_SITES; i++) {
      PFSite* s = &sSites[i];
      if (s->live > 0 && s->live < below && (!best || s->live > best->live)) {
        best = s;
      }
    }
    if (!best) {
      break;
    }
    below = best->live;   /* equal sizes print once; fine for a top list */
    p = PFStr(line, "S live=");
    p = PFNum(p, (uint64_t)best->live, 10);
    p = PFStr(p, " n=");
    p = PFNum(p, best->samples, 10);
    p = PFStr(p, " pc=");
    for (i = 0; i < best->depth; i++) {
      p = PFNum(p, best->pc[i], 16);
      *p++ = ' ';
    }
    *p++ = '\n';
    write(sFd, line, (size_t)(p - line));
  }
}

void
MorphOSAllocTraceForget(void* ptr)
{
  if (!gMorphOSAllocTraceOn || !ptr) {
    return;
  }
  PF_LOCK();
  if (gMorphOSAllocTraceOn && sPtrs) {
    PFPtrRemove(ptr);
  }
  PF_UNLOCK();
}

void
MorphOSAllocTraceNote(void* ptr, size_t size)
{
  uint32_t pc[PF_AT_FRAMES];
  uint32_t i, weight;

  if (!gMorphOSAllocTraceOn || !ptr) {
    return;
  }
  PF_LOCK();
  if (!gMorphOSAllocTraceOn || !sPtrs) {
    PF_UNLOCK();
    return;
  }
  /* calloc/realloc reach malloc again inside libnix: keep one entry. */
  PFPtrRemove(ptr);
  sPending += size > 0x7fffffffu ? 0x7fffffffu : (uint32_t)size;
  if (sPending >= PF_AT_PERIOD) {
    weight = sPending;
    sPending = 0;
    if (sPtrCount < PF_AT_PTRS - 1) {
      i = PFPtrSlot(ptr);
      while (sPtrs[i].ptr) {
        i = (i + 1) & (PF_AT_PTRS - 1);
      }
      sPtrs[i].ptr = ptr;
      sPtrs[i].weight = weight;
      sPtrs[i].site = PFSiteFor(pc, PFWalk(pc));
      sPtrCount++;
      sSites[sPtrs[i].site].live += weight;
      sSites[sPtrs[i].site].samples++;
      sLive += weight;
      if (sLive >= sNextDump) {
        PFDump();
        sNextDump = sLive + PF_AT_STEP;
      }
    }
  }
  PF_UNLOCK();
}

#if defined(XP_MORPHOS)
/* exec does not take AllocVec memory back when the task ends (losing 12 MB
 * per traced run without explicit cleanup). */
static void
PFShutdown(void)
{
  PF_LOCK();
  gMorphOSAllocTraceOn = 0;
  FreeVec(sSites);
  FreeVec(sPtrs);
  sSites = NULL;
  sPtrs = NULL;
  sPtrCount = 0;
  if (sFd >= 0) {
    close(sFd);
    sFd = -1;
  }
  PF_UNLOCK();
}
#endif

/* Called once from main(), before other threads exist. */
void
MorphOSAllocTraceInit(void)
{
  const char* path = getenv("PF_ALLOCTRACE");
  if (!path || !*path || gMorphOSAllocTraceOn) {
    return;
  }
  sFd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
  if (sFd < 0) {
    return;
  }
#if defined(XP_MORPHOS)
  /* Straight from exec, so the tables are not in the heap being traced. */
  sSites = (PFSite*)AllocVec(PF_AT_SITES * sizeof(PFSite), MEMF_ANY | MEMF_CLEAR);
  sPtrs = (PFPtr*)AllocVec(PF_AT_PTRS * sizeof(PFPtr), MEMF_ANY | MEMF_CLEAR);
#else
  sSites = (PFSite*)calloc(PF_AT_SITES, sizeof(PFSite));
  sPtrs = (PFPtr*)calloc(PF_AT_PTRS, sizeof(PFPtr));
#endif
  if (!sSites || !sPtrs) {
#if defined(XP_MORPHOS)
    if (sSites) {
      FreeVec(sSites);
    }
    if (sPtrs) {
      FreeVec(sPtrs);
    }
#else
    free(sSites);
    free(sPtrs);
#endif
    sSites = NULL;
    sPtrs = NULL;
    close(sFd);
    sFd = -1;
    return;
  }
#if defined(XP_MORPHOS)
  InitSemaphore(&sLock);
  atexit(PFShutdown);
#endif
  gMorphOSAllocTraceOn = 1;
}

#endif
