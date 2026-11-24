#!/usr/bin/env python3
"""Compile the production native disk-space helper with controlled DOS replies."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / "mfbt/MorphOSCompat.c").read_text()
start = source.index("int\nMorphOSGetDiskSpaceAvailable(")
end = source.index("\n/* After a libnix primitive", start)
helper = source[start:end]

harness = r"""
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int32_t LONG;
typedef uintptr_t BPTR;
enum { ACCESS_READ = -2 };
struct InfoData { LONG id_NumBlocks, id_NumBlocksUsed, id_BytesPerBlock; };
static struct InfoData reply;
static LONG lockError, infoError, currentError;
static int locks, releases;
static BPTR Lock(const char* path, LONG mode) {
  assert(path && *path && mode == ACCESS_READ);
  ++locks;
  currentError = lockError;
  return lockError ? 0 : 123;
}
static LONG Info(BPTR lock, struct InfoData* info) {
  assert(lock == 123 && (uintptr_t)info % 4 == 0);
  currentError = infoError;
  if (infoError) return 0;
  *info = reply;
  return -1; /* Native DOSTRUE is not the integer 1. */
}
static void UnLock(BPTR lock) { assert(lock == 123); ++releases; currentError = 999; }
static LONG IoErr(void) { return currentError; }
/* The path guard has its own check in test_morphos_compat.py; here only that
 * a refused path never reaches Lock(). */
static int MorphOSPathIsSafe(const char* path, const char* what) {
  assert(!strcmp(what, "diskspace"));
  if (*path != 1) return 1;
  errno = ENOENT;
  return 0;
}
static int MorphOSErrnoFromIoErr(LONG error) {
  return error == 205 ? ENOENT : error == 222 ? EACCES : EIO;
}
"""

checks = r"""
static void reset(void) {
  reply = (struct InfoData){100, 20, 512};
  lockError = infoError = currentError = 0;
  locks = releases = 0;
}
int main(void) {
  int64_t available;
  reset(); available = -1;
  assert(!MorphOSGetDiskSpaceAvailable("Work:directory/file", &available));
  assert(available == 80*512 && locks == 1 && releases == 1);
  reset(); reply = (struct InfoData){2000000000, 1, 4096};
  assert(!MorphOSGetDiskSpaceAvailable("SYS:", &available));
  assert(available == INT64_C(1999999999)*4096);
  reset(); reply = (struct InfoData){-1, 1, 4096};
  assert(!MorphOSGetDiskSpaceAvailable("SYS:", &available));
  assert(available == INT64_C(4294967294)*4096); /* Logical unsigned DOS counts. */
  reset(); reply.id_NumBlocksUsed = reply.id_NumBlocks;
  assert(!MorphOSGetDiskSpaceAvailable("Work:", &available) && available == 0);
  reset(); available = 73; lockError = 205;
  assert(MorphOSGetDiskSpaceAvailable("Work:missing", &available) == -1);
  assert(errno == ENOENT && available == 73 && locks == 1 && releases == 0);
  reset(); available = 73; infoError = 222;
  assert(MorphOSGetDiskSpaceAvailable("Work:", &available) == -1);
  assert(errno == EACCES && available == 73 && releases == 1); /* Before UnLock overwrites IoErr. */
  for (int bad = 0; bad < 3; ++bad) {
    reset(); available = 73;
    if (bad == 0) reply.id_NumBlocksUsed = 101;
    else reply.id_BytesPerBlock = bad == 1 ? 0 : -1;
    assert(MorphOSGetDiskSpaceAvailable("Work:", &available) == -1);
    assert(errno == EIO && available == 73 && releases == 1);
  }
  reset();
  assert(MorphOSGetDiskSpaceAvailable(NULL, &available) == -1 && errno == EINVAL);
  assert(MorphOSGetDiskSpaceAvailable("", &available) == -1 && errno == EINVAL);
  assert(MorphOSGetDiskSpaceAvailable("Work:", NULL) == -1 && errno == EINVAL);
  assert(locks == 0 && releases == 0);
  assert(MorphOSGetDiskSpaceAvailable("\x01\x02:x", &available) == -1 && errno == ENOENT);
  assert(locks == 0 && releases == 0);
  puts("MorphOS native disk-space helper PASS");
}
"""

with tempfile.TemporaryDirectory(prefix="morphos-disk-space-") as directory:
    c = Path(directory) / "test.c"
    binary = Path(directory) / "test"
    c.write_text(harness + helper + checks)
    subprocess.run([os.environ.get("CC", "cc"), "-std=c99", "-Wall", "-Wextra",
                    "-Werror", str(c), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
