/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* Standalone fault-injection check of the actual tracer core and app wrappers.
 * cc -std=c11 -D_POSIX_C_SOURCE=200809L -pthread \
 *   -DPF_ALLOC_WRAP_SOURCE='"/path/to/app/basilisk/app/MorphOSAllocWrap.c"' \
 *   mfbt/tests/TestMorphOSAllocTrace.c -o /tmp/test-alloctrace
 * /tmp/test-alloctrace initialization && /tmp/test-alloctrace realloc && \
 * /tmp/test-alloctrace nested
 * The realloc stub models the SDK libnix realloc.o: failed positive resize
 * retains old; size zero frees old and returns NULL. No native VM claim. */
#include <assert.h>
#include <fcntl.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fail_open, fail_table, table_calls, live_tables, opens, closes;
static int trace_open(const char* path, int flags, ...)
{
  ++opens;
  return fail_open ? -1 : open(path, flags, 0600);
}
static void* trace_calloc(size_t count, size_t size)
{
  void* p = ++table_calls == fail_table ? NULL : calloc(count, size);
  if (p) ++live_tables;
  return p;
}
static void trace_free(void* p)
{
  if (p) --live_tables;
  free(p);
}
static int trace_close(int fd) { ++closes; return close(fd); }
#define PF_ALLOCTRACE_HOST_TEST
#define open trace_open
#define calloc trace_calloc
#define free trace_free
#define close trace_close
#ifndef PF_ALLOC_TRACE_SOURCE
#define PF_ALLOC_TRACE_SOURCE "../MorphOSAllocTrace.c"
#endif
#include PF_ALLOC_TRACE_SOURCE
#undef open
#undef calloc
#undef free
#undef close

static unsigned char old_block[65536], new_block[65536];
static void* resize_result;
static int resize_failed, resize_freed, in_resize;
void* __wrap_malloc(size_t);
void __wrap_free(void*);
void* __real_malloc(size_t n)
{
  if (!in_resize) return malloc(n);
  if (resize_failed) { errno = ENOMEM; return NULL; }
  return resize_result;
}
void* __real_calloc(size_t n, size_t s) { return calloc(n, s); }
void __real_free(void* p)
{
  if (in_resize) { resize_freed = p != NULL; return; }
  free(p);
}
void* __real_realloc(void* old, size_t size)
{
  void* p = NULL;
  resize_freed = 0;
  in_resize = 1;
  /* Exact SDK control flow, including linker-wrapped nested malloc/free. */
  if (size) p = __wrap_malloc(size);
  if (old && (p || !size)) __wrap_free(old);
  in_resize = 0;
  return p;
}
int __real_posix_memalign(void** p, size_t a, size_t s) { return posix_memalign(p, a, s); }
void* __real_memalign(size_t a, size_t s)
{
  void* p; return posix_memalign(&p, a, s) ? NULL : p;
}
void* __real_aligned_alloc(size_t a, size_t s) { return aligned_alloc(a, s); }
#include PF_ALLOC_WRAP_SOURCE

static int sampled(void* ptr)
{
  uint32_t slot = PFPtrSlot(ptr);
  while (sPtrs[slot].ptr && sPtrs[slot].ptr != ptr) slot = (slot + 1) & (PF_AT_PTRS - 1);
  return sPtrs[slot].ptr == ptr;
}
static void initialization(void)
{
  unsetenv("PF_ALLOCTRACE");
  MorphOSAllocTraceInit();
  assert(!sOn && !opens && !table_calls);
  setenv("PF_ALLOCTRACE", "/dev/null", 1);
  fail_open = 1;
  MorphOSAllocTraceInit();
  assert(!sOn && sFd == -1 && !sSites && !sPtrs);
  assert(!table_calls && !live_tables && !closes);
  fail_open = 0;
  for (int failure = 1; failure <= 2; ++failure) {
    table_calls = 0; fail_table = failure;
    MorphOSAllocTraceInit();
    assert(!sOn && sFd == -1 && !sSites && !sPtrs && !live_tables);
    assert(closes == failure);
  }
  fail_table = 0;
  MorphOSAllocTraceInit();
  assert(sOn && sFd >= 0 && sSites && sPtrs && live_tables == 2);
  int before = opens;
  MorphOSAllocTraceInit();
  assert(opens == before); /* Successful init remains idempotent. */
}
static void realloc_tracking(void)
{
  setenv("PF_ALLOCTRACE", "/dev/null", 1);
  MorphOSAllocTraceInit();
  assert(sOn);
  old_block[0] = 73;
  MorphOSAllocTraceNote(old_block, PF_AT_PERIOD);
  assert(sampled(old_block) && sLive == PF_AT_PERIOD);
  resize_failed = 1;
  errno = 0;
  assert(__wrap_realloc(old_block, 65536) == NULL && errno == ENOMEM);
  assert(!resize_freed && old_block[0] == 73);
  assert(sampled(old_block) && sLive == PF_AT_PERIOD);
  resize_failed = 0;
  resize_result = new_block;
  assert(__wrap_realloc(old_block, 65536) == new_block);
  assert(resize_freed && !sampled(old_block) && sampled(new_block) && sLive == 65536);
  assert(__wrap_realloc(new_block, 0) == NULL);
  assert(resize_freed && !sampled(new_block) && sLive == 0);
  assert(__wrap_realloc(NULL, PF_AT_PERIOD) == new_block);
  assert(!resize_freed && sampled(new_block) && sLive == PF_AT_PERIOD);
  assert(__wrap_realloc(new_block, 0) == NULL);
  assert(__wrap_realloc(NULL, 0) == NULL && sLive == 0);
}
static void nested_realloc(void)
{
  setenv("PF_ALLOCTRACE", "/dev/null", 1);
  MorphOSAllocTraceInit();
  assert(sOn);
  resize_result = new_block;
  /* A 20KiB allocation stays below the 32KiB threshold: no outer double charge. */
  sPending = 0;
  assert(__wrap_realloc(NULL, 20000) == new_block);
  assert(!sampled(new_block) && sLive == 0 && sPending == 20000);
  assert(__wrap_realloc(new_block, 0) == NULL && resize_freed);
  sPending = 0;
}
int main(int argc, char** argv)
{
  assert(argc == 2);
  if (!strcmp(argv[1], "initialization")) initialization();
  else if (!strcmp(argv[1], "realloc")) realloc_tracking();
  else { assert(!strcmp(argv[1], "nested")); nested_realloc(); }
  sOn = 0; trace_free(sSites); trace_free(sPtrs); trace_close(sFd);
  assert(!live_tables);
  puts("PASS: actual tracer initialization/realloc failure accounting");
  return 0;
}
