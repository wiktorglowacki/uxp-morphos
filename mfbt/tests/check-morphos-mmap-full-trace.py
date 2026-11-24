#!/usr/bin/env python3
"""Run the shipped mmap slot table until it is full and read the new trace.

JS GC chunks are 1 MB and take one slot each, so a full table refuses the
chunk and SpiderMonkey retries: this is the diagnostic that says whether the
table is what caps the GC heap.  The section is compiled as it ships (4096
slots); mmap()/munmap() are renamed only to avoid colliding with the host's
declarations.
"""

import subprocess
import sys
import tempfile
from pathlib import Path

here = Path(__file__).resolve().parent
source = Path(sys.argv[1]) if len(sys.argv) > 1 else here.parent / "MorphOSCompat.c"
text = source.read_text()
start = text.index("#define MORPHOS_MMAP_SLOTS")
tail = text.index("* mprotect() -- no-op success", start)
section = text[start:tail]
section = section[: section.rindex("/*")]
section = section.replace("\nmmap(", "\ntest_mmap(").replace(
    "\nmunmap(", "\ntest_munmap("
)

prelude = r"""
#define _DEFAULT_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>
typedef uint32_t ULONG;
typedef int32_t LONG;
#define MEMF_ANY 0
#define MEMF_CLEAR 0
#define MORPHOS_PAGE_SIZE 4096
#define MAP_ANON 2
#define MAP_FAILED ((void*)-1)
static char sTrace[64 * 1024];
static size_t sTraceLength;
static void* AllocVec(ULONG size, ULONG flags) { (void)flags; return calloc(1, size); }
static void FreeVec(void* block) { free(block); }
void MorphOSAllocTraceNote(void* ptr, size_t size) { (void)ptr; (void)size; }
void MorphOSAllocTraceForget(void* ptr) { (void)ptr; }
static void* MorphOSNativeAllocVecAligned(ULONG size, ULONG flags, ULONG alignment) {
  void* block = NULL; (void)flags;
  if (posix_memalign(&block, alignment, size)) return NULL;
  memset(block, 0, size);
  return block;
}
static void MorphOSTraceFile(const char* file, const char* format, ...) {
  va_list ap;
  (void)file;
  va_start(ap, format);
  sTraceLength += (size_t)vsnprintf(sTrace + sTraceLength,
                                    sizeof(sTrace) - sTraceLength, format, ap);
  va_end(ap);
  if (sTraceLength < sizeof(sTrace) - 1) sTrace[sTraceLength++] = '\n';
}
static int occurrences(const char* needle) {
  int count = 0;
  const char* at = sTrace;
  while ((at = strstr(at, needle)) != NULL) { ++count; at += strlen(needle); }
  return count;
}
"""

checks = r"""
int main(void) {
  static void* slots[MORPHOS_MMAP_SLOTS];
  int i, refusals;
  for (i = 0; i < MORPHOS_MMAP_SLOTS; ++i) {
    slots[i] = test_mmap(0, 4096, 3, MAP_ANON, -1, 0);
    if (slots[i] == MAP_FAILED) { printf("slot %d refused\n", i); return 1; }
  }
  if (occurrences("mmap-table-full") != 0) { puts("traced a partial table"); return 1; }
  if (test_mmap(0, 4096, 3, MAP_ANON, -1, 0) != MAP_FAILED || errno != ENOMEM) {
    puts("no ENOMEM on a full table");
    return 1;
  }
  if (!strstr(sTrace, "mmap-table-full slots=4096 largest=4096 len=4096")) {
    printf("unexpected trace: %s", sTrace);
    return 1;
  }
  for (refusals = 1; refusals < 12; ++refusals)
    if (test_mmap(0, 4096, 3, MAP_ANON, -1, 0) != MAP_FAILED) { puts("table not full"); return 1; }
  /* a slot freed in the middle is found again, and exit cleanup frees the rest once */
  if (test_munmap(slots[2000], 4096)) { puts("munmap failed"); return 1; }
  slots[2000] = test_mmap(0, 4096, 3, MAP_ANON, -1, 0);
  if (slots[2000] == MAP_FAILED) { puts("freed slot not reused"); return 1; }
  MorphOSReleaseRemainingMappings();
  for (i = 0; i < MORPHOS_MMAP_SLOTS; ++i)
    if (sMappings[i].raw) { puts("exit cleanup left a mapping"); return 1; }
  printf("refusals=%d traced=%d\n", refusals, occurrences("mmap-table-full"));
  return occurrences("mmap-table-full") == 8 ? 0 : 1;
}
"""

with tempfile.TemporaryDirectory() as scratch:
    path = Path(scratch) / "mmap-full.c"
    path.write_text(prelude + section + checks)
    binary = Path(scratch) / "mmap-full"
    build = subprocess.run(
        ["cc", "-std=c99", "-Wall", "-o", str(binary), str(path)],
        capture_output=True,
        text=True,
    )
    if build.returncode:
        sys.exit("mmap section did not build:\n" + build.stderr)
    run = subprocess.run([str(binary)], capture_output=True, text=True)
sys.stdout.write(run.stdout + run.stderr)
if run.returncode:
    sys.exit("mmap-full trace check FAILED")
print("mmap-full host check PASS")
