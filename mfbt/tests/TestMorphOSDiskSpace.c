/* Native geometry probe; link against the actual production MorphOSCompat.o. */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <inttypes.h>
#include <fcntl.h>
#include <unistd.h>
#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <proto/dos.h>
#include "MorphOSDiskSpace.h"

unsigned long __stack = 1024*1024;

static int probe(FILE* out, const char* path)
{
  struct InfoData info __attribute__((aligned(4)));
  int64_t available = -1;
  BPTR lock = Lock(path, ACCESS_READ), ram;
  LONG result, error, same = -1;
  QUAD blocks = -1, used = -1;
  LONG blocksOK, blocksError, usedOK, usedError;
  int rc, savedErrno;
  if (!lock) {
    fprintf(out, "FAIL Lock path=%s err=%ld\n", path, (long)IoErr());
    return 1;
  }
  memset(&info, 0, sizeof(info));
  result = Info(lock, &info); error = result ? 0 : IoErr();
  ram = Lock("RAM:", ACCESS_READ);
  if (ram) { same = SameLock(lock, ram); UnLock(ram); }
  UnLock(lock);
  fprintf(out, "INFO path=%s result=%ld err=%ld total=%lu used=%lu bytes=%ld type=%08lx sameRAM=%ld publicFree=%lu\n",
          path, (long)result, (long)error, (unsigned long)(uint32_t)info.id_NumBlocks,
          (unsigned long)(uint32_t)info.id_NumBlocksUsed, (long)info.id_BytesPerBlock,
          (unsigned long)info.id_DiskType, (long)same, (unsigned long)AvailMem(MEMF_PUBLIC));
  /* A filesystem name is the documented GetFileSysAttr input. File paths
   * below still exercise Info and the production helper, without assuming
   * that GetFileSysAttr accepts more than a volume name. */
  if (path[0] && path[strlen(path)-1] == ':') {
    blocksOK = GetFileSysAttr(path, FQA_NumBlocks, &blocks, sizeof(blocks));
    blocksError = blocksOK ? 0 : IoErr();
    usedOK = GetFileSysAttr(path, FQA_NumBlocksUsed, &used, sizeof(used));
    usedError = usedOK ? 0 : IoErr();
    fprintf(out, "FQA path=%s totalOK=%ld err=%ld total=%lld usedOK=%ld err=%ld used=%lld\n",
            path, (long)blocksOK, (long)blocksError, (long long)blocks,
            (long)usedOK, (long)usedError, (long long)used);
  }
  errno = 0;
  rc = MorphOSGetDiskSpaceAvailable(path, &available); savedErrno = errno;
  fprintf(out, "HELPER path=%s rc=%d errno=%d available=%lld\n", path, rc, savedErrno,
          (long long)available);
  fflush(out);
  return !result || rc || available < 0;
}

int main(int argc, char** argv)
{
  const char* roots[] = {"RAM:", "SYS:", "Work:"};
  /* RAM: stays in the roots[] list: it is measured read-only, not written. */
  FILE* out = fopen(argc > 1 ? argv[1] : "PROGDIR:disk-space-probe.txt", "w");
  int failures = 0;
  unsigned i;
  if (!out) return 2;
  for (i = 0; i < sizeof(roots)/sizeof(roots[0]); ++i) {
    char path[256];
    int fd;
    failures += probe(out, roots[i]);
    snprintf(path, sizeof(path), "%spf-disk-space-probe-%lx", roots[i],
             (unsigned long)FindTask(NULL));
    fd = open(path, O_CREAT|O_EXCL|O_WRONLY, 0600);
    if (fd < 0) { fprintf(out, "FAIL create %s errno=%d\n", path, errno); ++failures; continue; }
    if (write(fd, "disk-space", 10) != 10) ++failures;
    fprintf(out, "OPEN-FILE fd=%d path=%s\n", fd, path);
    failures += probe(out, path);
    close(fd);
    failures += probe(out, path);
    if (unlink(path)) { fprintf(out, "FAIL remove %s errno=%d\n", path, errno); ++failures; }
  }
  for (i = 2; i < (unsigned)argc; ++i) failures += probe(out, argv[i]);
  fprintf(out, "MORPHOS-DISK-SPACE:%s failures=%d\n", failures ? "FAIL" : "PASS", failures);
  fclose(out);
  return failures ? 3 : 0;
}
