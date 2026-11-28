/* -*- Mode: C; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * MorphOS / libnix POSIX compat layer -- implementations.
 *
 * The whole file is XP_MORPHOS-guarded, so it can be listed unconditionally
 * in moz.build and simply compiles to an empty object elsewhere.
 *
 * Real implementations: sysconf(), getpagesize(), anonymous mmap()/munmap()
 * over exec.library, pread()/pwrite(), readv()/writev(), flock() (in-process
 * arbitration), fcntl() record locking (F_GETLK/F_SETLK/F_SETLKW over
 * dos.library LockRecord(), other commands forwarded to libnix), ioctl() for
 * FIONBIO/FIONREAD, getrlimit()/setrlimit(), a select()-based poll(),
 * sigemptyset()/sigaddset() over libnix's bitset sigset_t,
 * putenv()/setenv()/unsetenv() over the DOS environment (so they agree with
 * libnix's getenv()), uname(), and a TCP-loopback pipe()/socketpair().
 * environ is a single empty static array: there is no DOS variable vector to
 * expose.
 * strerror_r() is the XSI form; inet_ntop()/inet_pton() are the full IPv4
 * and IPv6 text conversions (the socket layer has no IPv6, but live code
 * formats and parses such addresses).  realpath() resolves through
 * dos.library NameFromLock(); valloc() is malloc-backed (see the header);
 * tcgetattr()/tcsetattr() are documented no-ops.
 * Documented no-ops: mprotect(), madvise(), msync(), fsync(), utimes(),
 * sigaction(), sigprocmask().
 * Documented failure stubs: writable/MAP_SHARED file-backed mmap(), readlink() (no symbolic
 * links on MorphOS), fork(), execve()/execv()/execvp(), waitpid(), kill()
 * (except self-probes).
 * Each function carries its own comment; MORPHOS-COMPAT-INTEGRATION.md lists
 * the cross-cutting caveats.
 */

#if defined(XP_MORPHOS)

#include "MorphOSCompat.h"
#include "MorphOSDiskSpace.h"
#include "MorphOSPumpWake.h"

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <malloc.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The SDK's <pthread.h> wraps pread()/pwrite()/fsync()/read()/... in
 * pthread cancellation points via function-like macros.  This translation
 * unit defines some of those functions itself, so the wrapping must stay
 * off. */
#define __PTHREAD_NOCANCELWRAP
#include <pthread.h>

#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <sys/filio.h>
#include <utime.h>

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/tasks.h>
#include <proto/exec.h>
#include <dos/var.h>
#include <dos/record.h>
#include <dos/dosextens.h>
#include <clib/dos_protos.h>
#include <clib/socket_protos.h>
#include <utility/hooks.h>
#include <emul/emulregs.h>

static int MorphOSErrnoFromIoErr(LONG err);

/* Fixed answers reported to the tree.  MorphOS uses 4 KiB pages, the timer
 * tick is 100 Hz, and libnix's own fd limit is 256. */
#define MORPHOS_PAGE_SIZE 4096
#define MORPHOS_CLK_TCK 100
#define MORPHOS_OPEN_MAX 256
#define MORPHOS_STACK_LIMIT (16 * 1024 * 1024) /* matches __stack in the app */

/*
 * sysconf() -- fixed answers for the _SC_* names the tree asks for (the
 * constants themselves are in MorphOSCompat.h).  Unknown names fail with
 * EINVAL rather than inventing a value; callers that need real hardware
 * numbers (RAM size, SMP CPU count) must ask exec.library.
 */
long
sysconf(int name)
{
  switch (name) {
    case _SC_PAGESIZE:
#if _SC_PAGE_SIZE != _SC_PAGESIZE
    case _SC_PAGE_SIZE:
#endif
      return MORPHOS_PAGE_SIZE;
    case _SC_NPROCESSORS_CONF:
    case _SC_NPROCESSORS_ONLN:
      return 1;
    case _SC_CLK_TCK:
      return MORPHOS_CLK_TCK;
    case _SC_OPEN_MAX:
      return MORPHOS_OPEN_MAX;
    case _SC_PHYS_PAGES:
      return (long)(AvailMem(MEMF_TOTAL) / MORPHOS_PAGE_SIZE);
    case _SC_AVPHYS_PAGES:
      return (long)(AvailMem(MEMF_ANY) / MORPHOS_PAGE_SIZE);
    default:
      errno = EINVAL;
      return -1;
  }
}

/*
 * getpagesize() -- one of the page-size consumers (sqlite's _BSD_SOURCE
 * path) asks for this instead of sysconf().
 */
int
getpagesize(void)
{
  return MORPHOS_PAGE_SIZE;
}

/*
 * Anonymous mmap()/munmap() backed by exec.library AllocVec().
 *
 * MorphOS has no virtual memory or page protection; a "mapping" is a plain
 * allocation whose base is rounded up to a page boundary (wasting at most
 * one page), remembered in a fixed-size table so that munmap() can return
 * the original AllocVec() pointer to FreeVec().  Allocations use
 * MEMF_CLEAR, so anonymous memory is zero-filled like the real thing.
 * Table overflow is treated as out-of-memory instead of leaking.
 *
 * Who takes slots: every 1 MiB JS GC chunk, nursery chunks included
 * (MorphOSMapAlignedMemory), every SharedArrayBuffer and mapped ArrayBuffer
 * content, the JIT's executable region and ICU's data file (one each).
 * malloc does not come through here.  4096 slots are one per MiB of a 32-bit
 * address space, so the GC heap can no longer run into the table (512 slots
 * capped it near 500 MB, and a refused chunk during a minor GC is an abort);
 * what bounds the GC heap is javascript.options.mem.max.  The table is 48 KB
 * of BSS; a linear scan of it costs far less than clearing the megabyte that
 * a new chunk brings.
 *
 * File-backed mappings are emulated by reading the requested range into the
 * fresh allocation (keeping the file offset unchanged, as mmap() does).  The
 * mapping is private and read-only in practice -- which is what ICU's data
 * loader (u_init -> icudt*.dat) needs, and it is why this exists at all: with
 * ENOSYS from this call, JS_InitWithFailureDiagnostic() fails with
 * "u_init() failed" and NS_InitXPCOM2 aborts.
 *
 * Deliberate deviations, all observable by callers:
 *   - file-backed mappings are a one-shot copy, not shared with the file;
 *   - addr is ignored: MAP_FIXED is not honoured and the address is a hint
 *     that cannot be satisfied, so "map at address, verify, retry in a
 *     loop" code (JS GC's MapMemoryAt) never succeeds and must fall back;
 *   - prot is ignored: PROT_NONE still allocates readable/writable memory;
 *   - munmap() retains trimmed head/tail storage until the surviving interval
 *     is unmapped; interior holes are unsupported and fail with EINVAL.
 */
#define MORPHOS_MMAP_SLOTS 4096

typedef struct MorphOSMapping {
  void* raw;  /* the AllocVec() pointer */
  void* user; /* start of the surviving interval */
  size_t len; /* length of the surviving interval */
} MorphOSMapping;

static MorphOSMapping sMappings[MORPHOS_MMAP_SLOTS];
static pthread_mutex_t sMappingsLock = PTHREAD_MUTEX_INITIALIZER;
static void* MorphOSNativeAllocVecAligned(ULONG len, ULONG flags, ULONG alignment);
/* MorphOSAllocTrace.c; both do nothing unless PF_ALLOCTRACE is set. */
void MorphOSAllocTraceNote(void* ptr, size_t size);
void MorphOSAllocTraceForget(void* ptr);

static caddr_t
MorphOSRegisterMapping(void* raw, void* user, size_t len)
{
  int i;
  pthread_mutex_lock(&sMappingsLock);
  for (i = 0; i < MORPHOS_MMAP_SLOTS; i++) {
    if (!sMappings[i].raw) {
      sMappings[i].raw = raw;
      sMappings[i].user = user;
      sMappings[i].len = len;
      pthread_mutex_unlock(&sMappingsLock);
      MorphOSAllocTraceNote(raw, len);
      return (caddr_t)user;
    }
  }
  pthread_mutex_unlock(&sMappingsLock);
  /* Not expected with one slot per MiB of address space: it takes thousands
   * of live small mappings (SharedArrayBuffers).  Report the table state on
   * the first few refusals.  The table is full by construction here (the
   * scan above found no free slot), so the line reports only the largest
   * mapping in it.
   */
  {
    static int sFullLogged;
    if (sFullLogged < 8) {
      size_t largest = 0;
      ++sFullLogged;
      pthread_mutex_lock(&sMappingsLock);
      for (i = 0; i < MORPHOS_MMAP_SLOTS; i++) {
        if (sMappings[i].raw && sMappings[i].len > largest) {
          largest = sMappings[i].len;
        }
      }
      pthread_mutex_unlock(&sMappingsLock);
      MorphOSTraceFile("bluefox-mmap.log",
                       "mmap-table-full slots=%d largest=%lu len=%lu",
                       MORPHOS_MMAP_SLOTS, (unsigned long)largest,
                       (unsigned long)len);
    }
  }
  FreeVec(raw);
  errno = ENOMEM;
  return (caddr_t)MAP_FAILED;
}

caddr_t
MorphOSMapAlignedMemory(size_t len, size_t alignment)
{
  void* raw;
  if (!len || alignment < MORPHOS_PAGE_SIZE ||
      alignment > UINT32_MAX || (alignment & (alignment - 1)) ||
      len > UINT32_MAX - (alignment - 1)) {
    errno = EINVAL;
    return (caddr_t)MAP_FAILED;
  }
  raw = MorphOSNativeAllocVecAligned((ULONG)len, MEMF_ANY | MEMF_CLEAR,
                                    (ULONG)alignment);
  if (!raw) {
    errno = ENOMEM;
    return (caddr_t)MAP_FAILED;
  }
  return MorphOSRegisterMapping(raw, raw, len);
}

caddr_t
mmap(caddr_t addr, size_t len, int prot, int flags, int fd, off_t offset)
{
  void* raw;
  uintptr_t user;

  (void)addr;   /* hint only, MAP_FIXED is not supported */
  (void)prot;   /* PROT_NONE still allocates; no page protection */
  (void)offset;

  if (len == 0 || len > UINT32_MAX - MORPHOS_PAGE_SIZE) {
    errno = EINVAL;
    return (caddr_t)MAP_FAILED;
  }

#ifdef MAP_FIXED
  if (flags & MAP_FIXED) {
    /* There is no virtual memory: a fixed mapping can never be honoured, and
     * pretending otherwise is worse than failing.  SpiderMonkey's
     * GetNewChunk() extends a GC chunk with MAP_FIXED; the honest failure
     * makes it fall through to MapAlignedPagesSlow(), which overallocates
     * and trims -- the path that works with this shim. */
    errno = ENOMEM;
    return (caddr_t)MAP_FAILED;
  }
#endif

  raw = AllocVec((ULONG)(len + MORPHOS_PAGE_SIZE), MEMF_ANY | MEMF_CLEAR);
  if (!raw) {
    errno = ENOMEM;
    return (caddr_t)MAP_FAILED;
  }
  user = ((uintptr_t)raw + (MORPHOS_PAGE_SIZE - 1)) &
         ~(uintptr_t)(MORPHOS_PAGE_SIZE - 1);

  if (!(flags & MAP_ANON) && fd >= 0) {
    /* No VM here: emulate the file mapping by reading it in.  The file
     * position is left untouched, like mmap().  A short file only fills
     * what exists; the rest stays zero (MEMF_CLEAR). */
    off_t saved = lseek(fd, 0, SEEK_CUR);
    if (saved == (off_t)-1 || lseek(fd, offset, SEEK_SET) == (off_t)-1) {
      FreeVec(raw);
      errno = EINVAL;
      return (caddr_t)MAP_FAILED;
    }
    size_t total = 0;
    while (total < len) {
      ssize_t n = read(fd, (char*)user + total, len - total);
      if (n <= 0) {
        break;
      }
      total += (size_t)n;
    }
    lseek(fd, saved, SEEK_SET);
    if (total == 0) {
      FreeVec(raw);
      errno = EIO;
      return (caddr_t)MAP_FAILED;
    }
  }

  return MorphOSRegisterMapping(raw, (void*)user, len);
}

/*
 * munmap() -- look the address up in the table and FreeVec() what mmap()
 * allocated once the surviving interval is gone. Edge trims update that
 * interval without freeing storage still in use by the caller.
 */
int
munmap(caddr_t addr, size_t len)
{
  int i;

  if (!addr || !len) {
    errno = EINVAL;
    return -1;
  }

  pthread_mutex_lock(&sMappingsLock);
  for (i = 0; i < MORPHOS_MMAP_SLOTS; i++) {
    MorphOSMapping* mapping = &sMappings[i];
    uintptr_t start = (uintptr_t)mapping->user;
    uintptr_t unmap = (uintptr_t)addr;
    if (!mapping->raw || unmap < start ||
        unmap - start > mapping->len ||
        len > mapping->len - (unmap - start)) {
      continue;
    }
    if (unmap == start) {
      if (len < mapping->len) {
        mapping->user = (char*)mapping->user + len;
        mapping->len -= len;
        pthread_mutex_unlock(&sMappingsLock);
        return 0;
      }
      void* raw = mapping->raw;
      memset(mapping, 0, sizeof(*mapping));
      pthread_mutex_unlock(&sMappingsLock);
      MorphOSAllocTraceForget(raw);
      FreeVec(raw);
      return 0;
    }
    if (unmap - start + len == mapping->len) {
      mapping->len -= len;
      pthread_mutex_unlock(&sMappingsLock);
      return 0;
    }
    break;
  }
  pthread_mutex_unlock(&sMappingsLock);

  errno = EINVAL;
  return -1;
}

/* libnix: The malloc handler at -79 calls final SystemTLS destructors and DeletePool.
 * Run at -78 using only the BSS ledger and native FreeVec; no locks or libc. */
static void
MorphOSReleaseRemainingMappings(void)
{
  unsigned i;
  /* One pass: a backing has exactly one entry (MorphOSRegisterMapping fills an
   * empty slot, munmap() only shrinks or clears one), so there is no alias to
   * look for, and a quadratic search over 4096 slots would not be free. */
  for (i = 0; i < MORPHOS_MMAP_SLOTS; ++i) {
    void* raw = sMappings[i].raw;
    if (!raw)
      continue;
    sMappings[i].raw = NULL;
    sMappings[i].user = NULL;
    sMappings[i].len = 0;
    FreeVec(raw);
  }
}


/*
 * mprotect() -- no-op success.  MorphOS has no user-visible page
 * protection, so PROT_NONE does not make anything inaccessible; code that
 * relies on a protection fault (JS GC's guard pages, mfbt's poison area)
 * will not get one.
 */
int
mprotect(caddr_t addr, size_t len, int prot)
{
  (void)addr;
  (void)len;
  (void)prot;
  return 0;
}

/*
 * madvise() -- no-op success.  Nothing can be decommitted or read ahead;
 * MADV_DONTNEED keeps the pages allocated (memory is never given back to
 * the OS), and MADV_WILLNEED is a hint that can be ignored safely.
 */
int
madvise(caddr_t addr, size_t len, int advice)
{
  (void)addr;
  (void)len;
  (void)advice;
  return 0;
}

/*
 * msync() -- no-op success.  The shim only has anonymous and read-only
 * file-backed mappings, and file data is written through to dos.library as it
 * is produced, so there is nothing pending to flush (note: libnix's msync()
 * has no flags argument).
 */
int
msync(caddr_t addr, size_t len)
{
  (void)addr;
  (void)len;
  return 0;
}

/*
 * fsync() -- no-op success.  libnix exposes no public fd -> BPTR mapping,
 * so dos.library's Flush() cannot be called here without relying on the
 * undocumented __get_handle() internal; fd writes are handed to dos.library
 * as they are produced (only stdio buffers in the process), which is as
 * much durability as can be promised.  Callers that use fsync() to order
 * data against a crash (sqlite journals) get success without the guarantee.
 */
int
fsync(int fd)
{
  (void)fd;
  return 0;
}

/*
 * utimes() -- success without effect.  libnix declares the call (with a
 * single-timeval-pointer prototype, repeated in MorphOSCompat.h) but
 * implements nothing, and no other libnix library provides it.  MorphOS
 * could set the file date through dos.library's SetFileDate(), but that
 * model has no access time and its resolution is 1/50 s in local civil
 * time, so it would honor at most half of a POSIX utimes() request; the
 * shim stays a documented no-op instead.  The known caller, sqlite's
 * dotlock touch, passes NULL (meaning "now") and ignores the result;
 * callers that set a specific timestamp silently keep the old one.
 */
int
utimes(const char* path, const struct timeval* tv)
{
  (void)path;
  (void)tv;
  return 0;
}

/*
 * readlink() -- always fails with ENOSYS: MorphOS filesystems have no
 * symbolic links and libnix implements neither link() nor symlink(), so no
 * path can ever be one and there is nothing to resolve (POSIX's EINVAL
 * would claim the path was checked and found not to be a link).  Both
 * callers take the failure as "not a link / could not resolve": sqlite's
 * unixFullPathname() only reaches readlink() after lstat() reported
 * S_ISLNK (impossible here), and NSS's loader_GetOriginalPathname() falls
 * back to loading the library by name.
 */
int
readlink(const char* path, char* buf, int bufsiz)
{
  (void)path;
  (void)buf;
  (void)bufsiz;
  errno = ENOSYS;
  return -1;
}

/*
 * pread()/pwrite() -- lseek()+read()/write(), made atomic against each
 * other by one global mutex, with the file offset restored afterwards.
 * Plain read()/write()/lseek() calls from other threads can still observe
 * the temporary offset, so callers must not mix positioned I/O with
 * offset-based I/O on the same fd across threads.
 */
static pthread_mutex_t sSeekLock = PTHREAD_MUTEX_INITIALIZER;

ssize_t
pread(int fd, void* buf, size_t count, off_t offset)
{
  off_t saved;
  ssize_t n = -1;

  pthread_mutex_lock(&sSeekLock);
  saved = lseek(fd, 0, SEEK_CUR);
  if (saved != (off_t)-1 && lseek(fd, offset, SEEK_SET) != (off_t)-1) {
    n = read(fd, buf, count);
    if (lseek(fd, saved, SEEK_SET) == (off_t)-1) {
      n = -1;
    }
  }
  pthread_mutex_unlock(&sSeekLock);
  return n;
}

ssize_t
pwrite(int fd, const void* buf, size_t count, off_t offset)
{
  off_t saved;
  ssize_t n = -1;

  pthread_mutex_lock(&sSeekLock);
  saved = lseek(fd, 0, SEEK_CUR);
  if (saved != (off_t)-1 && lseek(fd, offset, SEEK_SET) != (off_t)-1) {
    n = write(fd, buf, count);
    if (lseek(fd, saved, SEEK_SET) == (off_t)-1) {
      n = -1;
    }
  }
  pthread_mutex_unlock(&sSeekLock);
  return n;
}

/*
 * readv() -- read into the iovec list in order, stopping early if the
 * kernel returns a short read (POSIX allows readv() to return less than
 * the full count).  Errors after some data was transferred report the
 * partial count, which is also how real implementations behave.
 */
int
readv(int fd, const struct iovec* iov, int iovcnt)
{
  int total = 0;
  int i;

  for (i = 0; i < iovcnt; i++) {
    ssize_t n;
    if (iov[i].iov_len <= 0) {
      continue;
    }
    n = read(fd, iov[i].iov_base, (size_t)iov[i].iov_len);
    if (n < 0) {
      return total > 0 ? total : -1;
    }
    total += (int)n;
    if (n < iov[i].iov_len) {
      break; /* short read */
    }
  }
  return total;
}

/*
 * writev() -- gather-write the whole iovec list.  Short writes are
 * continued until the list is exhausted; an error after some data was
 * written reports the partial count.
 */
int
writev(int fd, const struct iovec* iov, int iovcnt)
{
  int total = 0;
  int i;

  for (i = 0; i < iovcnt; i++) {
    const char* p = iov[i].iov_base;
    int left = iov[i].iov_len;
    while (left > 0) {
      ssize_t n = write(fd, p, (size_t)left);
      if (n < 0) {
        return total > 0 ? total : -1;
      }
      if (n == 0) {
        return total;
      }
      total += (int)n;
      p += n;
      left -= (int)n;
    }
  }
  return total;
}

/*
 * flock() -- advisory locks arbitrated inside this process only.
 *
 * There is no way to take an OS-level lock through a libnix fd (and no
 * reliable other-process guarantee), so the shim keeps a small table of
 * held locks and blocks on a condition variable while a conflicting one is
 * held; other processes are not excluded.  This is enough for the callers
 * that matter (sqlite's within-process locking, nsProfileLock's
 * single-instance check as long as only one browser instance is started).
 *
 * Entries are per fd, but conflicts are decided with the bound file's
 * (st_dev, st_ino) from fstat(): two different files never block each
 * other (locking file A exclusively does not delay file B), at the price
 * of dup()ed descriptors of one file looking like two holders.  A lock
 * stays in the table until LOCK_UN or process exit; close() is not
 * intercepted, so descriptors that were never unlocked leave stale slots
 * (a reused fd number inherits them until the next flock() updates the
 * slot).
 */
typedef struct MorphOSFlock {
  int used;
  int fd;
  int exclusive;
  int hasId;
  dev_t dev;
  ino_t ino;
} MorphOSFlock;

#define MORPHOS_FLOCK_SLOTS 32

static MorphOSFlock sFlocks[MORPHOS_FLOCK_SLOTS];
static pthread_mutex_t sFlocksLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sFlocksCond = PTHREAD_COND_INITIALIZER;

/* Call with sFlocksLock held.  An entry for the same file held through a
 * different fd conflicts with a new exclusive lock, and with a new shared
 * lock only if it is exclusive; entries whose file is unknown never block
 * anyone. */
static int
FlockConflictsLocked(int fd, int exclusive, int hasId, dev_t dev, ino_t ino)
{
  int i;

  for (i = 0; i < MORPHOS_FLOCK_SLOTS; i++) {
    MorphOSFlock* lock = &sFlocks[i];
    if (!lock->used || lock->fd == fd) {
      continue;
    }
    if (!lock->hasId || !hasId) {
      continue;
    }
    if (lock->dev == dev && lock->ino == ino &&
        (exclusive || lock->exclusive)) {
      return 1;
    }
  }
  return 0;
}

/* Call with sFlocksLock held.  Finds the entry for fd, creating one if a
 * free slot exists; returns NULL when the table is full. */
static MorphOSFlock*
FlockEntryLocked(int fd)
{
  int i;
  int freeSlot = -1;

  for (i = 0; i < MORPHOS_FLOCK_SLOTS; i++) {
    if (sFlocks[i].used && sFlocks[i].fd == fd) {
      return &sFlocks[i];
    }
    if (!sFlocks[i].used && freeSlot < 0) {
      freeSlot = i;
    }
  }
  if (freeSlot < 0) {
    return NULL;
  }
  memset(&sFlocks[freeSlot], 0, sizeof(sFlocks[freeSlot]));
  sFlocks[freeSlot].used = 1;
  sFlocks[freeSlot].fd = fd;
  return &sFlocks[freeSlot];
}

int
flock(int fd, int op)
{
  struct stat st;
  int mode = op & ~LOCK_NB;
  int hasId = 0;
  dev_t dev = 0;
  ino_t ino = 0;
  MorphOSFlock* lock;
  int i;

  if (fd < 0) {
    errno = EBADF;
    return -1;
  }
  if (mode != LOCK_SH && mode != LOCK_EX && mode != LOCK_UN) {
    errno = EINVAL;
    return -1;
  }
  if (mode != LOCK_UN && fstat(fd, &st) == 0) {
    hasId = 1;
    dev = st.st_dev;
    ino = st.st_ino;
  }

  pthread_mutex_lock(&sFlocksLock);

  if (mode == LOCK_UN) {
    for (i = 0; i < MORPHOS_FLOCK_SLOTS; i++) {
      if (sFlocks[i].used && sFlocks[i].fd == fd) {
        sFlocks[i].used = 0;
        break;
      }
    }
    pthread_cond_broadcast(&sFlocksCond);
    pthread_mutex_unlock(&sFlocksLock);
    return 0;
  }

  for (;;) {
    if (!FlockConflictsLocked(fd, mode == LOCK_EX, hasId, dev, ino)) {
      lock = FlockEntryLocked(fd);
      if (!lock) {
        pthread_mutex_unlock(&sFlocksLock);
        errno = ENOLCK;
        return -1;
      }
      lock->exclusive = (mode == LOCK_EX);
      lock->hasId = hasId;
      lock->dev = dev;
      lock->ino = ino;
      pthread_mutex_unlock(&sFlocksLock);
      return 0;
    }
    if (op & LOCK_NB) {
      pthread_mutex_unlock(&sFlocksLock);
      errno = EWOULDBLOCK;
      return -1;
    }
    pthread_cond_wait(&sFlocksCond, &sFlocksLock);
  }
}

/*
 * fcntl() -- exact DOS record acquisitions with a byte-range table. Handlers
 * without record packets use process-local exclusion; they do not exclude a
 * second browser process. Native type conversions and overlapping GETLK
 * probes fail with ENOTSUP rather than dropping or changing an owned lock.
 * LockRecord offsets/lengths are 32-bit; unrepresentable ranges fail.
 * The wrapper name avoids libnix open.o's strong fcntl definition.
 */

/* libnix internal (open.o): BPTR for a DOS-backed fd, 0 for anything else. */
extern BPTR __get_handle(int fd);

/* Renamed by -Dfcntl=MorphOS_fcntl; this is the real libc symbol. */
#undef fcntl
extern int fcntl(int fd, int cmd, ...);

typedef struct MorphOSRecord {
  int used;
  int fd;
  BPTR handle;
  dev_t dev;
  ino_t ino;
  long long start;
  long long length;
  int type;
  int native; /* 1: exact DOS acquisition, 0: process-local fallback */
} MorphOSRecord;

#define MORPHOS_RECORD_SLOTS 128
#define MORPHOS_FD_CACHE_SLOTS 256
typedef struct MorphOSFdInfo {
  BPTR handle;
  dev_t dev;
  ino_t ino;
  signed char dosSupport; /* 0: unknown, 1: native DOS LockRecord, -1: fallback */
} MorphOSFdInfo;
static MorphOSRecord sRecords[MORPHOS_RECORD_SLOTS];
static MorphOSFdInfo sFdInfo[MORPHOS_FD_CACHE_SLOTS];
static pthread_mutex_t sRecordsLock = PTHREAD_MUTEX_INITIALIZER;
static int sRecordLockDosTrace;
static int sRecordLockFallbackTrace;

static void
RecordCacheDosSupport(int fd, BPTR handle, int native)
{
  if (fd >= 0 && fd < MORPHOS_FD_CACHE_SLOTS &&
      sFdInfo[fd].handle == handle && native >= 0) {
    sFdInfo[fd].dosSupport = native ? 1 : -1;
  }
}

static int
RecordOverlap(const MorphOSRecord* rec, long long start, long long length)
{
  return rec->start < start + length && start < rec->start + rec->length;
}

static int
RecordFreeSlot(void)
{
  int i;
  for (i = 0; i < MORPHOS_RECORD_SLOTS; i++) {
    if (!sRecords[i].used) return i;
  }
  errno = ENOLCK;
  return -1;
}

/* Closed DOS handles release their native records; discard stale fd entries.
 * No DOS call here: rec->fd belongs to another thread, which may be closing it
 * (fstat() on it crashed in dos.library with sRecordsLock held, hanging every
 * SQLite user). MorphOS_close() drops records under the lock; this only catches
 * descriptors closed by plain close().
 * ponytail: a plain close() whose fd number and BPTR are both reused keeps a
 * stale record; route that caller through MorphOS_close() if one appears. */
static void
RecordForgetClosed(void)
{
  int i;
  for (i = 0; i < MORPHOS_RECORD_SLOTS; i++) {
    MorphOSRecord* rec = &sRecords[i];
    if (rec->used && __get_handle(rec->fd) != rec->handle) {
      rec->used = 0;
    }
  }
}

static int
RecordSameFile(const MorphOSRecord* rec, const MorphOSRecord* request)
{
  return rec->used && rec->dev == request->dev && rec->ino == request->ino;
}

static int
RecordRange(int fd, const struct flock* fl, ULONG* offset, ULONG* length)
{
  off_t base = 0;
  off_t start;
  off_t len = fl->l_len;
  if (fl->l_whence == SEEK_CUR) {
    base = lseek(fd, 0, SEEK_CUR);
    if (base < 0) return -1;
  } else if (fl->l_whence == SEEK_END) {
    struct stat st;
    if (fstat(fd, &st) < 0) return -1;
    base = st.st_size;
  } else if (fl->l_whence != SEEK_SET) {
    errno = EINVAL;
    return -1;
  }
  if (fl->l_start > 0 && base > LLONG_MAX - fl->l_start) {
    errno = EOVERFLOW;
    return -1;
  }
  start = base + fl->l_start;
  if (len < 0) {
    if (len == LLONG_MIN || start < -len) {
      errno = EINVAL;
      return -1;
    }
    start += len;
    len = -len;
  }
  if (start < 0) {
    errno = EINVAL;
    return -1;
  }
  if (start >= UINT32_MAX || len > UINT32_MAX - start) {
    errno = EOVERFLOW;
    return -1;
  }
  *offset = (ULONG)start;
  *length = len ? (ULONG)len : UINT32_MAX - (ULONG)start;
  return 0;
}

/* Only an unsupported packet may fall back; collisions and I/O errors fail. */
static int
RecordLockDos(const MorphOSRecord* rec)
{
  ULONG mode = rec->type == F_WRLCK ? REC_EXCLUSIVE_IMMED : REC_SHARED_IMMED;
  LONG err;
  if (LockRecord(rec->handle, (ULONG)rec->start, (ULONG)rec->length, mode, 0)) {
    if (!sRecordLockDosTrace) {
      sRecordLockDosTrace = 1;
      MorphOSTrace("fcntl: record locks via dos.library LockRecord");
    }
    return 1;
  }
  err = IoErr();
  if (err == ERROR_ACTION_NOT_KNOWN || err == ERROR_NOT_IMPLEMENTED) {
    if (!sRecordLockFallbackTrace) {
      sRecordLockFallbackTrace = 1;
      MorphOSTrace("fcntl: no DOS record locks (err=%ld), using range table",
                   (long)err);
    }
    return 0;
  }
  errno = err == ERROR_LOCK_COLLISION || err == ERROR_LOCK_TIMEOUT ? EACCES :
          err == ERROR_BAD_NUMBER ? EINVAL : MorphOSErrnoFromIoErr(err);
  return -1;
}

static int
RecordUnlockDos(const MorphOSRecord* rec)
{
  if (!rec->native || UnLockRecord(rec->handle, (ULONG)rec->start,
                                  (ULONG)rec->length)) {
    return 0;
  }
  errno = EIO;
  return -1;
}

static int
RecordAcquire(MorphOSRecord* rec)
{
  int native;
  if (rec->native == 0) return 0;
  native = RecordLockDos(rec);
  if (native < 0) return -1;
  if (!native && rec->native == 1) {
    errno = EIO; /* A previously working handler must not lose OS exclusion. */
    return -1;
  }
  rec->native = native;
  return 0;
}

/* An acquisition stays registered if a failed rollback cannot release it. */
static int
RecordRollback(const int* slots, int count)
{
  int failed = 0;
  while (count) {
    MorphOSRecord* rec = &sRecords[slots[--count]];
    if (RecordUnlockDos(rec) < 0) failed = 1;
    else rec->used = 0;
  }
  return failed;
}

/* Caller holds sRecordsLock; construct and acquire the replacement before
 * releasing each exact old record. Failures retain the original locks. */
static int
RecordReplace(const MorphOSRecord* request)
{
  /* RecordFcntl holds sRecordsLock; no plan pointer escapes this call. */
  static MorphOSRecord plan[MORPHOS_RECORD_SLOTS * 2];
  MorphOSRecord* old;
  MorphOSRecord* next;
  MorphOSRecord owner = *request;
  int indices[MORPHOS_RECORD_SLOTS];
  int acquired[MORPHOS_RECORD_SLOTS];
  int oldCount = 0, nextCount = 0, acquiredCount = 0;
  int freeCount = 0, native = request->native, i, error;
  long long end = request->start + request->length;
  old = plan;
  next = plan + MORPHOS_RECORD_SLOTS;
  for (i = 0; i < MORPHOS_RECORD_SLOTS; i++) {
    MorphOSRecord* rec = &sRecords[i];
    if (!rec->used) { freeCount++; continue; }
    if (!RecordSameFile(rec, request)) continue;
    native = rec->native;
    /* fcntl locks belong to the process/file, not its caller's descriptor.
     * Keep DOS acquisitions on the original handle across SQLite readers. */
    if (rec->native) {
      owner.fd = rec->fd;
      owner.handle = rec->handle;
    }
    if (!RecordOverlap(rec, request->start, request->length)) continue;
    /* DOS cannot atomically convert a record, nor distinguish equal-range
     * duplicates by type. Preserve the old kernel lock instead of guessing. */
    if (rec->native && request->type != F_UNLCK && rec->type != request->type) {
      errno = ENOTSUP;
      goto fail;
    }
    old[oldCount] = *rec;
    indices[oldCount++] = i;
    if (rec->start < request->start) {
      if (nextCount == MORPHOS_RECORD_SLOTS) { errno = ENOLCK; goto fail; }
      next[nextCount] = *rec;
      next[nextCount++].length = request->start - rec->start;
    }
    if (rec->start + rec->length > end) {
      if (nextCount == MORPHOS_RECORD_SLOTS) { errno = ENOLCK; goto fail; }
      next[nextCount] = *rec;
      next[nextCount].start = end;
      next[nextCount++].length = rec->start + rec->length - end;
    }
  }
  if (request->type != F_UNLCK) {
    if (nextCount == MORPHOS_RECORD_SLOTS) { errno = ENOLCK; goto fail; }
    next[nextCount] = owner;
    next[nextCount++].native = native;
  }
  if (oldCount == 1 && nextCount == 1 && old[0].start == next[0].start &&
      old[0].length == next[0].length && old[0].type == next[0].type) {
    return 0;
  }
  if (nextCount > freeCount) { errno = ENOLCK; goto fail; }
  for (i = 0; i < nextCount; i++) {
    int slot = RecordFreeSlot();
    if (RecordAcquire(&next[i]) < 0) {
      error = errno;
      if (error == EACCES && oldCount && native == 1) error = ENOTSUP;
      if (RecordRollback(acquired, acquiredCount)) error = EIO;
      errno = error;
      goto fail;
    }
    sRecords[slot] = next[i];
    RecordCacheDosSupport(next[i].fd, next[i].handle, next[i].native);
    RecordCacheDosSupport(request->fd, request->handle, next[i].native);
    acquired[acquiredCount++] = slot;
  }
  for (i = 0; i < oldCount; i++) {
    if (RecordUnlockDos(&old[i]) < 0) {
      int j, restored = 1;
      for (j = 0; j < i; j++) {
        if (RecordAcquire(&old[j]) < 0) restored = 0;
        else sRecords[indices[j]] = old[j];
      }
      if (restored) RecordRollback(acquired, acquiredCount);
      errno = EIO;
      goto fail;
    }
    sRecords[indices[i]].used = 0;
  }
  return 0;
fail:
  return -1;
}

static int
RecordFcntl(int fd, int cmd, struct flock* fl)
{
  MorphOSRecord request;
  struct stat st;
  BPTR handle;
  dev_t dev;
  ino_t ino;
  signed char dosSupport;
  ULONG offset, length;
  int i, result, error;
  if (!fl) { errno = EFAULT; return -1; }
  if ((fl->l_type != F_RDLCK && fl->l_type != F_WRLCK &&
       fl->l_type != F_UNLCK) ||
      (cmd == F_GETLK && fl->l_type == F_UNLCK)) {
    errno = EINVAL;
    return -1;
  }
  handle = __get_handle(fd);
  if (!handle) {
    if (fstat(fd, &st) < 0) return -1;
    errno = ENOTSUP;
    return -1;
  }
  if (RecordRange(fd, fl, &offset, &length) < 0) return -1;

  pthread_mutex_lock(&sRecordsLock);
  if (fd >= 0 && fd < MORPHOS_FD_CACHE_SLOTS && sFdInfo[fd].handle == handle) {
    dev = sFdInfo[fd].dev;
    ino = sFdInfo[fd].ino;
    dosSupport = sFdInfo[fd].dosSupport;
  } else {
    pthread_mutex_unlock(&sRecordsLock);
    if (fstat(fd, &st) < 0) return -1;
    dev = st.st_dev;
    ino = st.st_ino;
    dosSupport = 0;
    pthread_mutex_lock(&sRecordsLock);
    if (fd >= 0 && fd < MORPHOS_FD_CACHE_SLOTS && __get_handle(fd) == handle) {
      if (sFdInfo[fd].handle != handle) {
        sFdInfo[fd].handle = handle;
        sFdInfo[fd].dev = dev;
        sFdInfo[fd].ino = ino;
        sFdInfo[fd].dosSupport = 0;
      } else {
        dosSupport = sFdInfo[fd].dosSupport;
      }
    }
  }
  memset(&request, 0, sizeof(request));
  request.used = 1;
  request.fd = fd;
  request.handle = handle;
  request.dev = dev;
  request.ino = ino;
  request.start = offset;
  request.length = length;
  request.type = fl->l_type;
  request.native = dosSupport < 0 ? 0 : -1;

retry:
  RecordForgetClosed();
  if (cmd == F_GETLK) {
    for (i = 0; i < MORPHOS_RECORD_SLOTS; i++) {
      MorphOSRecord* rec = &sRecords[i];
      if (!RecordSameFile(rec, &request)) continue;
      request.native = rec->native;
      if (rec->native && RecordOverlap(rec, request.start, request.length)) {
        errno = ENOTSUP; /* A probe must not remove a caller's exact record. */
        result = -1;
        goto done;
      }
    }
    if (request.native == 0) {
      fl->l_type = F_UNLCK;
      fl->l_pid = 0;
      result = 0;
      goto done;
    }
    i = RecordFreeSlot();
    if (i < 0) { result = -1; goto done; }
    result = RecordAcquire(&request);
    if (result == 0) {
      RecordCacheDosSupport(fd, handle, request.native);
      if (RecordUnlockDos(&request) < 0) {
        sRecords[i] = request;
        result = -1;
      } else {
        fl->l_type = F_UNLCK;
        fl->l_pid = 0;
      }
    } else if (errno == EACCES) {
      fl->l_type = F_WRLCK;
      fl->l_pid = -1;
      result = 0;
    }
    goto done;
  }
  result = RecordReplace(&request);
  if (result < 0 && errno == EACCES && cmd == F_SETLKW) {
    pthread_mutex_unlock(&sRecordsLock);
    usleep(10000);
    pthread_mutex_lock(&sRecordsLock);
    goto retry;
  }
done:
  error = errno;
  pthread_mutex_unlock(&sRecordsLock);
  errno = error;
  return result;
}

int
MorphOS_fcntl(int fd, int cmd, ...)
{
  va_list ap;

  if (cmd == F_GETLK || cmd == F_SETLK || cmd == F_SETLKW) {
    void* arg;
    va_start(ap, cmd);
    arg = va_arg(ap, void*);
    va_end(ap);
    return RecordFcntl(fd, cmd, (struct flock*)arg);
  }

  /* The remaining commands libnix implements; forward them unchanged.
   * F_DUPFD, F_SETFD, F_SETFL and F_SETOWN take an int argument. */
  switch (cmd) {
    case F_DUPFD:
    case F_SETFD:
    case F_SETFL:
#ifdef F_SETOWN
    case F_SETOWN:
#endif
    {
      int arg;
      va_start(ap, cmd);
      arg = va_arg(ap, int);
      va_end(ap);
      return fcntl(fd, cmd, arg);
    }
    default:
      return fcntl(fd, cmd);
  }
}

/* close() for descriptors that may hold fcntl() records (SQLite's "close"
 * syscall). Drops only this fd's and DOS handle's records, which DOS Close()
 * releases. POSIX would drop every lock the process holds on the file, but
 * SQLite defers closing a lock-holding fd until its inode holds no locks
 * (pending fds), so for SQLite the two match. Doing both under sRecordsLock
 * keeps RecordFcntl() on another thread from making DOS calls on a handle
 * being freed.
 * ponytail: dup'd fds share one DOS handle; closing one dup drops the table
 * records while DOS keeps the locks until the last dup closes (later locks on
 * that range then collide with them). No caller dups a locked fd; unlock the
 * native records here first if one does. */
int
MorphOS_close(int fd)
{
  BPTR handle;
  int i, result, error;
  pthread_mutex_lock(&sRecordsLock);
  handle = __get_handle(fd);
  for (i = 0; i < MORPHOS_RECORD_SLOTS; i++) {
    MorphOSRecord* rec = &sRecords[i];
    if (rec->used && (rec->fd == fd || (handle && rec->handle == handle))) {
      rec->used = 0;
    }
  }
  if (fd >= 0 && fd < MORPHOS_FD_CACHE_SLOTS) {
    sFdInfo[fd].handle = 0;
  }
  result = close(fd);
  error = errno;
  pthread_mutex_unlock(&sRecordsLock);
  errno = error;
  return result;
}

/*
 * ioctl() -- the two socket ioctls NSPR needs, forwarded to
 * bsdsocket.library's IoctlSocket(): FIONBIO (blocking mode) and FIONREAD
 * (bytes available).  The fd must be a socket fd; libnix file descriptors
 * and bsdsocket sockets live in separate fd tables, and anything other
 * than these two requests fails with ENOTTY.  errno on failure comes from
 * the bsdsocket stub.
 */
int
ioctl(int fd, unsigned long request, ...)
{
  void* arg;
  va_list ap;

  va_start(ap, request);
  arg = va_arg(ap, void*);
  va_end(ap);

  switch (request) {
    case FIONBIO:
    case FIONREAD:
      return IoctlSocket((LONG)fd, (ULONG)request, (char*)arg) ? -1 : 0;
    default:
      errno = ENOTTY;
      return -1;
  }
}

/*
 * sigaction() -- success, but nothing is ever delivered: MorphOS has no
 * POSIX signal layer.  The reported previous action is SIG_DFL with an
 * empty mask, so classic save/install/restore sequences end up restoring
 * "do nothing".  Signal-dependent features (crash reporter, profile-lock
 * cleanup, dump handlers) install their handlers successfully and simply
 * never see them run.
 */
int
sigaction(int sig, const struct sigaction* act, struct sigaction* oact)
{
  (void)sig;
  (void)act;
  if (oact) {
    memset(oact, 0, sizeof(*oact));
  }
  return 0;
}

/*
 * sigprocmask() -- success, and no signal is ever reported as blocked.
 */
int
sigprocmask(int how, const sigset_t* set, sigset_t* oldset)
{
  (void)how;
  (void)set;
  if (oldset) {
    *oldset = 0;
  }
  return 0;
}

/*
 * sigemptyset()/sigaddset() -- libnix declares the sigset_t family
 * (<signal.h>) but implements neither, and libnix's sigset_t is a plain
 * "unsigned int" bitset whose bits the header's sigmask() macro defines as
 * "1 << (signo - 1)" (valid signal numbers 1..32, i.e. below _NSIG).
 * These two calls therefore manipulate the real representation: empty is
 * 0, adding signal N sets bit N-1.  No signal is ever delivered (there is
 * no signal layer; sigaction()/sigprocmask() above are no-ops), so the
 * sets these functions build are only ever inspected, never acted on.
 * The rest of the family (sigfillset/sigdelset/sigismember) is still
 * missing; add it here if something starts referencing it.
 */
int
sigemptyset(sigset_t* set)
{
  if (!set) {
    errno = EINVAL;
    return -1;
  }
  *set = 0;
  return 0;
}

int
sigaddset(sigset_t* set, int signo)
{
  if (!set || signo < 1 || signo >= _NSIG) {
    errno = EINVAL;
    return -1;
  }
  *set |= 1u << (signo - 1);
  return 0;
}

/*
 * getrlimit() -- fixed answers for the limits the tree looks at: the fd
 * table is 256 entries (libnix's own limit) and the stack is reported as
 * 4 MiB.  Every other resource reads back as 0.
 */
int
getrlimit(int resource, struct rlimit* rlp)
{
  if (!rlp) {
    errno = EFAULT;
    return -1;
  }
  switch (resource) {
    case RLIMIT_NOFILE:
      rlp->rlim_cur = rlp->rlim_max = MORPHOS_OPEN_MAX;
      break;
    case RLIMIT_STACK:
      rlp->rlim_cur = rlp->rlim_max = MORPHOS_STACK_LIMIT;
      break;
    default:
      rlp->rlim_cur = rlp->rlim_max = 0;
      break;
  }
  return 0;
}

/*
 * setrlimit() -- success and no effect; nothing here can be raised or
 * lowered at runtime.
 */
int
setrlimit(int resource, const struct rlimit* rlp)
{
  (void)resource;
  (void)rlp;
  return 0;
}

/*
 * fork()/execve()/execv()/execvp()/waitpid() -- MorphOS has no processes:
 * programs are started with SystemTagList()/CreateNewProc() and do not
 * inherit the address space, so these fail with ENOSYS.  Process-based features
 * (nsIProcess, external protocol handlers, the updater, NSPR's uxproces)
 * link and report failure instead of pretending to work.  execv() is the
 * absent libnix wrapper of execve() and simply forwards to it with
 * environ.
 */
pid_t
fork(void)
{
  errno = ENOSYS;
  return -1;
}

int
execve(const char* path, char* const argv[], char* const envp[])
{
  (void)path;
  (void)argv;
  (void)envp;
  errno = ENOSYS;
  return -1;
}

int
execv(const char* path, char* const argv[])
{
  return execve(path, argv, environ);
}

int
execvp(const char* file, char* const argv[])
{
  (void)file;
  (void)argv;
  errno = ENOSYS;
  return -1;
}

pid_t
waitpid(pid_t pid, int* status, int options)
{
  (void)pid;
  (void)status;
  (void)options;
  errno = ENOSYS;
  return -1;
}

/*
 * kill() -- there are no POSIX signals to deliver, but the two "does this
 * process exist" probes that code uses on itself, kill(0, 0) and
 * kill(getpid(), 0), report success because this process does exist.
 * Everything else fails with ENOSYS so callers take their error path.
 */
int
kill(pid_t pid, int sig)
{
  if (sig == 0 && (pid == 0 || pid == (pid_t)getpid())) {
    return 0;
  }
  errno = ENOSYS;
  return -1;
}

/*
 * environ / putenv() / setenv() / unsetenv() -- the process environment
 * lives in the DOS environment, not in a C vector.
 *
 * There is no "char **" of DOS variables to expose: DOS variables are
 * addressed by name through dos.library (GetVar()/SetVar()/DeleteVar()),
 * so environ points at a single static NULL element.  Code that walks it
 * sees an empty environment: NSPR's PR_DuplicateEnvironment() (prenv.c)
 * duplicates an empty vector, and environment dumping prints nothing.  The
 * other known consumer, child-process creation, cannot run at all -- fork()
 * and execve() fail with ENOSYS -- so no child could inherit it anyway.
 *
 * getenv() is libnix's own implementation; it reads the DOS environment
 * with GetVar(), trying the local variable first and the global ENV: one
 * second, with GVF_BINARY_VAR.  putenv()/setenv()/unsetenv() below write
 * through the same interface, so the three agree with getenv():
 *
 *   - setenv()/putenv() set a *local* DOS variable (GVF_LOCAL_ONLY): the
 *     per-process CLI environment.  Global ENV:/ENVARC: variables are never
 *     touched, so the user's system environment is not modified.
 *   - The value is copied into the DOS variable store at call time.  Unix's
 *     putenv() keeps the caller's buffer as the storage, so later edits to
 *     that string change the environment; here they do not, and the caller
 *     may reuse or free the string afterwards.
 *   - Values are stored as ordinary text variables -- DOS local variables
 *     are always text -- with their exact byte length, so a getenv() of one
 *     of them returns exactly those bytes.  (A variable set by other
 *     software in ENV: may carry a trailing newline, which libnix's
 *     GVF_BINARY_VAR lookup would return as part of the value.)
 *   - unsetenv() deletes only the local variable (also GVF_LOCAL_ONLY): a
 *     global variable of the same name was shadowed, not overwritten, and
 *     becomes visible again.  DOS has two levels where POSIX has one.
 *   - libnix's getenv() allocates a fresh buffer per call and never caches
 *     one, so code that polls it leaks; that is libnix's behaviour, not
 *     this shim's.  The functions below do not call getenv().
 *   - A failed SetVar() does not translate IoErr() here, so setenv()/putenv()
 *     report ENOMEM for any DOS refusal (the usual cause is the variable
 *     store running out of memory).
 *   - Names are DOS names (filesystem syntax): GetVar/SetVar open the name
 *     relative to ENV:, so a name with a ':' would be a path with a volume
 *     of its own.  Such a name is refused and logged (MorphOSEnvNameIsSafe);
 *     beyond that only '=' and the empty string are rejected, as POSIX asks.
 */
static char* sEmptyEnviron[] = { NULL };
char** environ = sEmptyEnviron;

/* Call GetVar() just to learn whether the name is defined in the
 * environment getenv() would search.  A one-byte buffer answers the
 * existence question: GetVar() returns -1 only when the variable is not
 * there, and a value >= 0 otherwise (0 for an empty variable).  The flags
 * match libnix getenv()'s so that a value starting with '\n' is not
 * mistaken for "empty". */
static int
EnvVarExists(const char* name)
{
  char byte;
  if (!MorphOSEnvNameIsSafe(name, "getenv")) {
    return 0;
  }
  return GetVar((CONST_STRPTR)name, &byte, 1, GVF_BINARY_VAR) != -1;
}

int
setenv(const char* name, const char* value, int overwrite)
{
  if (!name || !*name || !value || strchr(name, '=')) {
    errno = EINVAL;
    return -1;
  }
  if (!MorphOSEnvNameIsSafe(name, "setenv")) {
    errno = EINVAL;
    return -1;
  }
  if (!overwrite && EnvVarExists(name)) {
    return 0;
  }
  if (!SetVar((CONST_STRPTR)name, (CONST_STRPTR)value, (LONG)strlen(value),
              GVF_LOCAL_ONLY)) {
    errno = ENOMEM;
    return -1;
  }
  return 0;
}

int
putenv(const char* string)
{
  const char* eq;
  char* name;
  size_t nameLen;
  int rc;

  if (!string) {
    errno = EINVAL;
    return -1;
  }
  eq = strchr(string, '=');
  if (!eq || eq == string) {
    errno = EINVAL; /* not a NAME=value assignment, or an empty name */
    return -1;
  }

  /* SetVar() takes a NUL-terminated name, so the name part is copied out
   * of the assignment; the value can be passed in place. */
  nameLen = (size_t)(eq - string);
  name = malloc(nameLen + 1);
  if (!name) {
    errno = ENOMEM;
    return -1;
  }
  memcpy(name, string, nameLen);
  name[nameLen] = '\0';
  rc = setenv(name, eq + 1, 1);
  free(name);
  return rc;
}

void
unsetenv(const char* name)
{
  if (!name || !*name || strchr(name, '=')) {
    return; /* cannot name a DOS variable; nothing to delete */
  }
  if (!MorphOSEnvNameIsSafe(name, "unsetenv")) {
    return;
  }
  DeleteVar((CONST_STRPTR)name, GVF_LOCAL_ONLY);
}

int
MorphOSEnvValueIsOne(const char* value)
{
  size_t len;

  if (!value) {
    return 0;
  }
  len = strlen(value);
  while (len && (value[len - 1] == '\n' || value[len - 1] == '\r' ||
                 value[len - 1] == ' ' || value[len - 1] == '\t')) {
    --len;
  }
  return len == 1 && value[0] == '1';
}

/* Same trim, kept separate on purpose: mfbt/tests/check-morphos-env-is-one.py
 * extracts IsOne's body by name, so its text must not move into a helper. */
int
MorphOSEnvValueIsZero(const char* value)
{
  size_t len;

  if (!value) {
    return 0;
  }
  len = strlen(value);
  while (len && (value[len - 1] == '\n' || value[len - 1] == '\r' ||
                 value[len - 1] == ' ' || value[len - 1] == '\t')) {
    --len;
  }
  return len == 1 && value[0] == '0';
}

/* Pref/env precedence for the GPU lane.  Each of the three functions is
 * extracted by name (mfbt/tests/check-morphos-gpu-lane.py), so the trim above
 * stays where it is and this rule stays readable on its own. */
int
MorphOSGPULaneRequested(int aPrefEnabled, const char* aEnvValue)
{
  if (MorphOSEnvValueIsOne(aEnvValue)) {
    return 1;
  }
  if (MorphOSEnvValueIsZero(aEnvValue)) {
    return 0;
  }
  return aPrefEnabled != 0;
}

/*
 * uname() -- fixed identity, nodename from the DOS environment.
 *
 * MorphOS keeps no utsname record; the four fields that do not change are
 * compile-time constants: sysname "MorphOS", release "3.x", version
 * "unknown", machine "ppc".  The release string is deliberately not the
 * running OS version -- software that gates features on it is expected to
 * be patched or disabled, not to be told a made-up version number.
 * nodename is the HOSTNAME DOS variable (how the TCP/IP stack, or the
 * user, names the machine): GetVar() looks in the local environment first
 * and in global ENV: second, and its text mode stops at '\n', the line
 * terminator ENV: files use.  Without HOSTNAME, "localhost" is reported.
 */
static void
UnameField(char* field, size_t size, const char* value)
{
  strncpy(field, value, size - 1);
  field[size - 1] = '\0';
}

int
uname(struct utsname* name)
{
  if (!name) {
    errno = EFAULT;
    return -1;
  }
  UnameField(name->sysname, sizeof(name->sysname), "MorphOS");
  UnameField(name->release, sizeof(name->release), "3.x");
  UnameField(name->version, sizeof(name->version), "unknown");
  UnameField(name->machine, sizeof(name->machine), "ppc");
  if (GetVar("HOSTNAME", name->nodename, (LONG)sizeof(name->nodename), 0) < 0) {
    UnameField(name->nodename, sizeof(name->nodename), "localhost");
  }
  return 0;
}

/*
 * The C++ spelling of uname().  libnix's <sys/utsname.h> declares uname()
 * outside __BEGIN_DECLS, so a C++ translation unit (nsHttpHandler.cpp
 * calls uname() in its XP_UNIX code) declares it with C++ linkage and the
 * linker asks for the mangled name instead of "uname".  Emitting that name
 * as an alias makes both the C and the C++ callers resolve to the function
 * above.  The spelling is the Itanium C++ ABI name GCC produces for
 * "int uname(struct utsname *)" ("uname(utsname *)" mangles identically);
 * if the SDK header ever gains __BEGIN_DECLS, the alias is merely unused.
 */
extern int MorphOSUnameCxxAlias(struct utsname* name)
  __asm__("_Z5unameP7utsname") __attribute__((alias("uname")));

/*
 * MakeLoopbackPair() -- a connected pair of TCP sockets on 127.0.0.1.
 *
 * bsdsocket.library has no AF_UNIX, so the only way to produce two
 * connected descriptors is a real TCP connection over the loopback
 * address: a listener bound to INADDR_LOOPBACK:0 (an ephemeral port), one
 * connect() to the port it was assigned, and an accept().  The pair is
 * returned as (fds[0], fds[1]) = (connected client, accepted server),
 * both ordinary bidirectional blocking TCP sockets.  Shared by pipe() and
 * socketpair().
 *
 * The descriptors are bsdsocket descriptors, NOT libnix file descriptors.
 * libnix's read()/write()/close() resolve a descriptor through libnix's own
 * fd table (__get_handle()) and know nothing about sockets, so these fds
 * must be driven through the bsdsocket API, exactly like the sockets in
 * NSPR and netwerk: recv()/send() for data, CloseSocket() to release them,
 * IoctlSocket() (the ioctl() above) for FIONBIO/FIONREAD, and
 * select()/poll() (WaitSelect()) for readiness.  That is a caveat for the
 * in-tree pipe consumers, whose portable code calls read()/write()/close()
 * on pipe fds: NSPR's PR_CreatePipe() and libevent's thread-notification
 * pipe (event.c) would need those calls routed through the socket API, or
 * the shim would need to grow socket-aware read()/write()/close(), before
 * pipes are usable at runtime.
 *
 * Failures cannot report the stack's error: nothing in this port calls
 * SetErrnoPtr() (the call that points bsdsocket.library at the program's
 * errno), so no socket error is visible to libc errno.  Every socket is
 * CloseSocket()d on the way out; pipe()/socketpair() report a constant.
 */
static int
MakeLoopbackPair(int fds[2])
{
  struct sockaddr_in addr;
  struct sockaddr_in peer;
  LONG listener;
  LONG client;
  LONG server;
  LONG addrlen;
  LONG peerlen;

  /* memset() also clears sin_len, which the stack must see as zero: the
   * bsdsocket sockaddr_in is the AmiTCP one, which has no sin_len and
   * reads the family from the first two bytes, so sin_len must not leak
   * into sin_family. */
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = INADDR_LOOPBACK; /* 0x7f000001, network order */
  addr.sin_port = 0;                      /* ephemeral */

  listener = socket(AF_INET, SOCK_STREAM, 0);
  if (listener < 0) {
    return -1;
  }
  if (bind(listener, (struct sockaddr*)&addr, (LONG)sizeof(addr)) < 0 ||
      listen(listener, 1) < 0) {
    CloseSocket(listener);
    return -1;
  }

  addrlen = (LONG)sizeof(addr);
  if (getsockname(listener, (struct sockaddr*)&addr, &addrlen) < 0) {
    CloseSocket(listener);
    return -1;
  }

  client = socket(AF_INET, SOCK_STREAM, 0);
  if (client < 0) {
    CloseSocket(listener);
    return -1;
  }
  if (connect(client, (struct sockaddr*)&addr, addrlen) < 0) {
    CloseSocket(client);
    CloseSocket(listener);
    return -1;
  }

  peerlen = (LONG)sizeof(peer);
  server = accept(listener, (struct sockaddr*)&peer, &peerlen);
  if (server < 0) {
    CloseSocket(client);
    CloseSocket(listener);
    return -1;
  }

  CloseSocket(listener);
  fds[0] = (int)client;
  fds[1] = (int)server;
  return 0;
}

/*
 * pipe() -- a TCP-loopback pipe (MakeLoopbackPair()); libnix declares
 * pipe() but implements nothing.  fds[0] is the read end, fds[1] the write
 * end: bytes written to fds[1] arrive at fds[0], and closing one end makes
 * the other end read EOF, so the traffic pattern matches a real pipe.  The
 * stream is not a message pipe, though: a write larger than the socket
 * buffer can be delivered to the reader in several chunks and concurrent
 * writers can interleave, so POSIX's PIPE_BUF write atomicity does not
 * hold.  The descriptors are blocking, and they are socket descriptors --
 * see MakeLoopbackPair() for what that means for read()/write()/close().
 * Requires bsdsocket.library (a running TCP/IP stack); without one every
 * step fails and pipe() reports EIO, not the stack's error (see the helper
 * comment).
 */
int
pipe(int* fds)
{
  if (!fds) {
    errno = EFAULT;
    return -1;
  }
  if (MakeLoopbackPair(fds) < 0) {
    errno = EIO;
    return -1;
  }
  {
    /* One-shot self test: the pollable events depend on this pair carrying
     * bytes in both directions.  A failure here means the loopback pair is
     * not usable at all, which has to be fixed in MakeLoopbackPair(). */
    static int sChecked = 0;
    if (!sChecked) {
      char ch = 'x';
      char back = 0;
      sChecked = 1;
      int wr = send(fds[1], &ch, 1, 0);
      int rd = recv(fds[0], &back, 1, 0);
      MorphOSTrace("pipe-selftest fds=%d/%d send=%d recv=%d ch=%d errno=%d",
                   fds[0], fds[1], wr, rd, (int)back, (int)Errno());
    }
  }
  return 0;
}

/*
 * socketpair() -- bsdsocket.library has no AF_UNIX, so AF_UNIX (the domain
 * every caller in the tree asks for) is emulated with the same TCP
 * loopback pair as pipe(): two equal, bidirectional peer sockets.  AF_INET
 * is accepted too and produced the same way; any other domain fails with
 * EAFNOSUPPORT, and a non-STREAM type or a protocol other than
 * 0/IPPROTO_TCP fails with EPROTONOSUPPORT.  What is not there is
 * everything only a real Unix-domain pair has: sockaddr_un addresses
 * (get/setsockname()), credential passing, and peer-death semantics.  On
 * success sv[0]/sv[1] are fresh socket descriptors with the same caveats
 * as pipe()'s.
 */
int
socketpair(int domain, int type, int protocol, int sv[2])
{
  if (domain != AF_UNIX && domain != AF_INET) {
    errno = EAFNOSUPPORT;
    return -1;
  }
  if (type != SOCK_STREAM || (protocol != 0 && protocol != IPPROTO_TCP)) {
    errno = EPROTONOSUPPORT;
    return -1;
  }
  if (!sv) {
    errno = EFAULT;
    return -1;
  }
  if (MakeLoopbackPair(sv) < 0) {
    errno = EIO;
    return -1;
  }
  return 0;
}

/*
 * Cross-task wakeup for the pollable events (see select() below).  The
 * signal bit belongs to the transport thread's task; any task can Signal()
 * it.  The bit is allocated per owner task: a PollableEvent recreated after
 * a repair may run on a different task, and a bit allocated in the old task
 * means nothing in the new one.  The old bit is abandoned (FreeSignal only
 * acts on the calling task); one bit per transport thread lifetime is cheap.
 */
static struct Task* sWakeTask;
static BYTE sWakeSigBit = -1;
static int sWakePending;

int
MorphOSWakeInstall(void)
{
  struct Task* me = FindTask(NULL);
  if (me != __atomic_load_n(&sWakeTask, __ATOMIC_RELAXED) ||
      __atomic_load_n(&sWakeSigBit, __ATOMIC_RELAXED) < 0) {
    Forbid();
    __atomic_store_n(&sWakeTask, NULL, __ATOMIC_RELEASE);
    __atomic_store_n(&sWakePending, 0, __ATOMIC_RELEASE);
    Permit();
    BYTE bit = AllocSignal(-1);
    if (bit < 0) {
      __atomic_store_n(&sWakeSigBit, -1, __ATOMIC_RELEASE);
      return -1;
    }
    __atomic_store_n(&sWakeSigBit, bit, __ATOMIC_RELEASE);
    __atomic_store_n(&sWakeTask, me, __ATOMIC_RELEASE);
  }
  return (int)__atomic_load_n(&sWakeSigBit, __ATOMIC_ACQUIRE);
}

void
MorphOSWakeUninstall(void)
{
  /* Called on the transport task before it exits: stop anyone from
   * signalling a Task that is about to be freed, then release its bit. */
  struct Task* me = FindTask(NULL);
  BYTE bit = -1;
  Forbid();
  if (__atomic_load_n(&sWakeTask, __ATOMIC_ACQUIRE) == me) {
    __atomic_store_n(&sWakeTask, NULL, __ATOMIC_RELEASE);
    bit = __atomic_load_n(&sWakeSigBit, __ATOMIC_ACQUIRE);
    __atomic_store_n(&sWakeSigBit, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&sWakePending, 0, __ATOMIC_RELEASE);
  }
  Permit();
  if (bit >= 0) {
    FreeSignal(bit);
  }
}

void
MorphOSWakeSignal(void)
{
  if (__atomic_exchange_n(&sWakePending, 1, __ATOMIC_ACQ_REL) != 0) {
    return;
  }
  Forbid();
  struct Task* task = __atomic_load_n(&sWakeTask, __ATOMIC_ACQUIRE);
  BYTE bit = __atomic_load_n(&sWakeSigBit, __ATOMIC_ACQUIRE);
  if (task && bit >= 0) {
    Signal(task, 1UL << bit);
  } else {
    __atomic_store_n(&sWakePending, 0, __ATOMIC_RELEASE);
  }
  Permit();
}

/* Pump wakes cannot use the transport's singleton: each I/O loop waits on
 * its own task.  The mutex protects Signal against owner-task teardown;
 * pending also retains posts made before Run has allocated its signal. */
struct MorphOSPumpWake {
  pthread_mutex_t lock;
  struct Task* task;
  int bit;
  unsigned int depth;
  int pending;
  void (*callback)(void*);
  void* context;
};

static pthread_once_t sPumpWakeOnce = PTHREAD_ONCE_INIT;
static pthread_key_t sPumpWakeKey;
static int sPumpWakeKeyError;
static int sPumpWakeKeyReady;
static int sPumpWakeActiveCount;

static void
MorphOSPumpWakeInitKey(void)
{
  sPumpWakeKeyError = pthread_key_create(&sPumpWakeKey, NULL);
  if (!sPumpWakeKeyError) {
    __atomic_store_n(&sPumpWakeKeyReady, 1, __ATOMIC_RELEASE);
  }
}

MorphOSPumpWake*
MorphOSPumpWakeCreate(void (*callback)(void*), void* context)
{
  MorphOSPumpWake* wake;
  int error = pthread_once(&sPumpWakeOnce, MorphOSPumpWakeInitKey);
  if (!error) {
    error = sPumpWakeKeyError;
  }
  if (error) {
    errno = error;
    return NULL;
  }
  wake = (MorphOSPumpWake*)calloc(1, sizeof(*wake));
  if (!wake) {
    return NULL;
  }
  error = pthread_mutex_init(&wake->lock, NULL);
  if (error) {
    free(wake);
    errno = error;
    return NULL;
  }
  wake->bit = -1;
  wake->callback = callback;
  wake->context = context;
  return wake;
}

int
MorphOSPumpWakeEnter(MorphOSPumpWake* wake, MorphOSPumpWake** previous)
{
  int error;
  pthread_mutex_lock(&wake->lock);
  if (wake->depth && wake->task != FindTask(NULL)) {
    pthread_mutex_unlock(&wake->lock);
    errno = EBUSY;
    return -1;
  }
  if (!wake->depth) {
    wake->bit = AllocSignal(-1);
    if (wake->bit < 0) {
      pthread_mutex_unlock(&wake->lock);
      errno = EAGAIN;
      return -1;
    }
  }
  *previous = (MorphOSPumpWake*)pthread_getspecific(sPumpWakeKey);
  error = pthread_setspecific(sPumpWakeKey, wake);
  if (error) {
    if (!wake->depth) {
      FreeSignal(wake->bit);
      wake->bit = -1;
    }
    pthread_mutex_unlock(&wake->lock);
    errno = error;
    return -1;
  }
  wake->task = FindTask(NULL);
  wake->depth++;
  __atomic_add_fetch(&sPumpWakeActiveCount, 1, __ATOMIC_RELEASE);
  pthread_mutex_unlock(&wake->lock);
  return 0;
}

int
MorphOSPumpWakeLeave(MorphOSPumpWake* wake, MorphOSPumpWake* previous)
{
  int error;
  pthread_mutex_lock(&wake->lock);
  if (!wake->depth || wake->task != FindTask(NULL) ||
      pthread_getspecific(sPumpWakeKey) != wake) {
    pthread_mutex_unlock(&wake->lock);
    errno = EINVAL;
    return -1;
  }
  error = pthread_setspecific(sPumpWakeKey, previous);
  if (error) {
    pthread_mutex_unlock(&wake->lock);
    errno = error;
    return -1;
  }
  __atomic_sub_fetch(&sPumpWakeActiveCount, 1, __ATOMIC_RELEASE);
  if (!--wake->depth) {
    /* No posting task can Signal this bit after it has been released. */
    wake->task = NULL;
    FreeSignal(wake->bit);
    wake->bit = -1;
  }
  pthread_mutex_unlock(&wake->lock);
  return 0;
}

void
MorphOSPumpWakeSignal(MorphOSPumpWake* wake)
{
  pthread_mutex_lock(&wake->lock);
  wake->pending = 1;
  if (wake->task) {
    Signal(wake->task, 1UL << wake->bit);
  }
  pthread_mutex_unlock(&wake->lock);
}

int
MorphOSPumpWakeDestroy(MorphOSPumpWake* wake)
{
  pthread_mutex_lock(&wake->lock);
  if (wake->depth) {
    pthread_mutex_unlock(&wake->lock);
    errno = EBUSY;
    return -1;
  }
  pthread_mutex_unlock(&wake->lock);
  pthread_mutex_destroy(&wake->lock);
  free(wake);
  return 0;
}

static int
MorphOSPumpWakeTakePending(MorphOSPumpWake* wake)
{
  int pending;
  pthread_mutex_lock(&wake->lock);
  pending = wake->pending;
  wake->pending = 0;
  /* Clearing under the posting lock cannot erase an unconsumed post. */
  SetSignal(0, 1UL << wake->bit);
  pthread_mutex_unlock(&wake->lock);
  return pending;
}

static void
MorphOSPumpWakeClearFds(int nfds, fd_set* readfds, fd_set* writefds,
                       fd_set* exceptfds)
{
  int fd;
  /* libevent allocates sets sized to nfds, smaller than sizeof(fd_set). */
  for (fd = 0; fd < nfds; fd++) {
    if (readfds) FD_CLR(fd, readfds);
    if (writefds) FD_CLR(fd, writefds);
    if (exceptfds) FD_CLR(fd, exceptfds);
  }
}

/*
 * select() -- real symbol.  libnix only offers the _static_inline_select
 * wrapper (macro), which port builds disable; this is the direct
 * WaitSelect call for everybody else.
 *
 * bsdsocket.library keeps its descriptor table per task, so a socket created
 * on the socket transport thread is invisible (EBADF) to every other task and
 * the upstream "write a byte to the wakeup pipe" cannot work.  The wakeup is
 * therefore an exec signal owned by the transport thread (MorphOSWakeInstall
 * below); wait on that bit here so any task can interrupt the wait.
 *
 * Caveat: the bit is per task, so any other select() running in that same
 * task (NSPR uses select for blocking I/O continuations too) can consume a
 * pending wake and see a 0 return.  The transport's own sockets are
 * non-blocking, so this only delays a wake, never loses one.
 */
int
select(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds,
       struct timeval *timeout)
{
  MorphOSPumpWake* wake = NULL;
  if (__atomic_load_n(&sPumpWakeActiveCount, __ATOMIC_ACQUIRE) > 0 &&
      __atomic_load_n(&sPumpWakeKeyReady, __ATOMIC_ACQUIRE)) {
    wake = (MorphOSPumpWake*)pthread_getspecific(sPumpWakeKey);
  }
  if (wake) {
    ULONG bit = 1UL << wake->bit;
    ULONG signals = bit;
    int result;
    if (MorphOSPumpWakeTakePending(wake)) {
      /* libevent's select backend scans these even after a zero return. */
      MorphOSPumpWakeClearFds(nfds, readfds, writefds, exceptfds);
      wake->callback(wake->context);
      return 0;
    }
    result = WaitSelect(nfds, readfds, writefds, exceptfds, timeout, &signals);
    if (result >= 0 && (signals & bit)) {
      MorphOSPumpWakeTakePending(wake);
      if (!result) {
        MorphOSPumpWakeClearFds(nfds, readfds, writefds, exceptfds);
      }
      /* A zero return alone would make EVLOOP_ONCE wait again. */
      wake->callback(wake->context);
    }
    return result;
  }
  if (sWakeTask && sWakeTask == FindTask(NULL) && sWakeSigBit >= 0) {
    ULONG mask = 1UL << sWakeSigBit;
    int rv;
    __atomic_store_n(&sWakePending, 0, __ATOMIC_SEQ_CST);
    ULONG pending = SetSignal(0, mask);
    if (pending & mask) {
      /* A wakeup arrived while the caller was busy: do not block, it will
       * re-check its queues.  A signal that arrives after this clear stays
       * pending and ends the wait below, so no wakeup is lost. */
      return 0;
    }
    /* WaitSelect() returns 0 (not -1/EINTR) when a signal in *sigmp arrives,
     * and rewrites *sigmp with the arrived bits, so it has to be a fresh
     * local on every call.  NSPR's poll then treats the 0 as "nothing ready"
     * and returns to the transport loop, which runs its queue. */
    rv = WaitSelect(nfds, readfds, writefds, exceptfds, timeout, &mask);
    __atomic_store_n(&sWakePending, 0, __ATOMIC_SEQ_CST);
    return rv;
  }
  return WaitSelect(nfds, readfds, writefds, exceptfds, timeout, NULL);
}

/*
 * poll() -- select()/WaitSelect() emulation for code that is not NSPR
 * (NSPR defines and links its own poll()).  The mapping matches NSPR's:
 * POLLIN/POLLRDNORM select readability, POLLOUT/POLLWRNORM writability,
 * POLLPRI/POLLRDBAND the exception set; POLLERR and POLLHUP are never
 * reported (select() cannot see them), and fds at or beyond FD_SETSIZE are
 * reported POLLNVAL.  Only socket fds work, because WaitSelect only knows
 * bsdsocket's fd table.
 *
 * The definition is weak on purpose: NSPR's unix.o defines a strong poll()
 * with the same signature, and marking this one weak lets the linker
 * prefer NSPR's without a duplicate-definition error, while non-NSPR links
 * still get a working poll().
 */
#if !defined(_PR_PTHREADS)

__attribute__((weak))
int
poll(struct pollfd* fds, nfds_t nfds, int timeout)
{
  fd_set readSet;
  fd_set writeSet;
  fd_set exceptSet;
  struct timeval tv;
  struct timeval* tvp = NULL;
  nfds_t i;
  int invalid = 0;
  int maxfd = -1;
  int count = 0;
  int rv;

  FD_ZERO(&readSet);
  FD_ZERO(&writeSet);
  FD_ZERO(&exceptSet);

  for (i = 0; i < nfds; i++) {
    int fd = fds[i].fd;
    int events = fds[i].events;

    fds[i].revents = 0;
    if (fd < 0) {
      continue; /* POSIX: ignored */
    }
    if (fd >= FD_SETSIZE) {
      fds[i].revents = POLLNVAL;
      invalid++;
      continue;
    }
    if (events & (POLLIN | POLLRDNORM)) {
      FD_SET(fd, &readSet);
    }
    if (events & (POLLOUT | POLLWRNORM)) {
      FD_SET(fd, &writeSet);
    }
    if (events & (POLLPRI | POLLRDBAND)) {
      FD_SET(fd, &exceptSet);
    }
    if (fd > maxfd) {
      maxfd = fd;
    }
  }

  if (invalid) {
    return invalid; /* POLLNVAL is an immediate condition */
  }

  if (timeout < 0) {
    tvp = NULL; /* wait forever */
  } else {
    tv.tv_sec = timeout / 1000;
    tv.tv_usec = (timeout % 1000) * 1000;
    tvp = &tv;
  }

  if (maxfd < 0) {
    /* Nothing valid to watch: poll() degenerates to a delay. */
    if (timeout == 0) {
      return 0;
    }
    rv = select(0, NULL, NULL, NULL, tvp);
    return rv < 0 ? -1 : 0;
  }

  rv = select(maxfd + 1, &readSet, &writeSet, &exceptSet, tvp);
  if (rv < 0) {
    return -1;
  }
  if (rv == 0) {
    return 0; /* timeout */
  }

  for (i = 0; i < nfds; i++) {
    int fd = fds[i].fd;
    if (fd < 0 || fd >= FD_SETSIZE) {
      continue;
    }
    fds[i].revents = 0;
    if ((fds[i].events & (POLLIN | POLLRDNORM)) && FD_ISSET(fd, &readSet)) {
      fds[i].revents |= (fds[i].events & (POLLIN | POLLRDNORM));
    }
    if ((fds[i].events & (POLLOUT | POLLWRNORM)) && FD_ISSET(fd, &writeSet)) {
      fds[i].revents |= (fds[i].events & (POLLOUT | POLLWRNORM));
    }
    if ((fds[i].events & (POLLPRI | POLLRDBAND)) && FD_ISSET(fd, &exceptSet)) {
      fds[i].revents |= (fds[i].events & (POLLPRI | POLLRDBAND));
    }
    if (fds[i].revents) {
      count++;
    }
  }
  return count;
}

#endif /* !_PR_PTHREADS */

/*
 * lockf() -- libnix has no record locking.  The whole-file cases used by
 * the tree (sqlite's shared-memory file, chromium's SharedMemory) map onto
 * the compat flock(), which is process-cooperative only
 * (see MORPHOS-COMPAT-INTEGRATION.md).
 */
int
lockf(int fd, int cmd, off_t len)
{
  (void)len;

  switch (cmd) {
    case F_ULOCK:
      return flock(fd, LOCK_UN);
    case F_LOCK:
      return flock(fd, LOCK_EX);
    case F_TLOCK:
      return flock(fd, LOCK_EX | LOCK_NB);
    case F_TEST: {
      int rv = flock(fd, LOCK_EX | LOCK_NB);
      if (rv == 0) {
        flock(fd, LOCK_UN);
        return 0;
      }
      if (errno == EWOULDBLOCK) {
        errno = EACCES;
      }
      return -1;
    }
    default:
      break;
  }
  errno = EINVAL;
  return -1;
}

/*
 * mkdtemp() -- create a directory from a template with six trailing X's.
 * libnix has neither mktemp() nor mkdtemp(); the suffix is filled from a
 * clock/getpid-seeded LCG, retrying while the name collides.
 */
char*
mkdtemp(char* template_name)
{
  static const char kAlnum[] =
      "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
  static uint32_t counter;
  size_t len = strlen(template_name);
  char* x;
  struct timespec ts;
  uint64_t seed;
  int attempt, i;

  if (len < 6) {
    errno = EINVAL;
    return NULL;
  }
  x = template_name + len - 6;
  for (i = 0; i < 6; i++) {
    if (x[i] != 'X') {
      errno = EINVAL;
      return NULL;
    }
  }

  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
    ts.tv_sec = 0;
    ts.tv_nsec = 0;
  }
  seed = (uint64_t)ts.tv_nsec ^ ((uint64_t)ts.tv_sec << 16) ^
         ((uint64_t)getpid() << 32) ^
         ((uint64_t)__atomic_fetch_add(&counter, 1, __ATOMIC_RELAXED) *
          2654435761ULL);

  for (attempt = 0; attempt < 100; attempt++) {
    uint64_t v = seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    for (i = 0; i < 6; i++) {
      x[i] = kAlnum[v % (sizeof(kAlnum) - 1)];
      v /= sizeof(kAlnum) - 1;
    }
    if (mkdir(template_name, 0700) == 0) {
      return template_name;
    }
    if (errno != EEXIST) {
      return NULL;
    }
  }
  errno = EEXIST;
  return NULL;
}

/*
 * pthread_mutexattr_setpshared(): libnix declares it but does not implement
 * it; there are no shared mutexes over process boundaries here, so accept
 * and ignore the request (same treatment as setprotocol()).
 */
int
pthread_mutexattr_setpshared(pthread_mutexattr_t* attr, int pshared)
{
  (void)attr;
  (void)pshared;
  return 0;
}

/*
 * sigfillset(): fills the libnix bitset (bit N-1 means signal N).
 */
int
sigfillset(sigset_t* set)
{
  if (!set) {
    errno = EFAULT;
    return -1;
  }
  *set = (sigset_t)~0u;
  return 0;
}

/*
 * symlink(): MorphOS has no symbolic links.
 */
int
symlink(const char* target, const char* linkpath)
{
  (void)target;
  (void)linkpath;
  errno = ENOSYS;
  return -1;
}

/*
 * sync(): libnix exposes no filesystem flush; do nothing.
 */
void
sync(void)
{
}

/*
 * vswprintf(): libnix declares it (wchar.h) but does not implement it.
 * A subset sufficient for the tree's uses (ipc/chromium's wide
 * StringPrintf): flags, width, precision and the h/l/ll/z/j length
 * modifiers over d/i/u/o/x/X, c, s (wide), p and %%.
 */
int
vswprintf(wchar_t* s, size_t n, const wchar_t* fmt, va_list ap)
{
  wchar_t* out = s;
  wchar_t* end = (n > 0) ? s + n - 1 : s;
  int written = 0;

  while (*fmt) {
    if (*fmt != L'%') {
      if (out < end) {
        *out = *fmt;
      }
      out++;
      written++;
      fmt++;
      continue;
    }

    fmt++; /* skip '%' */
    if (*fmt == L'%') {
      if (out < end) {
        *out = L'%';
      }
      out++;
      written++;
      fmt++;
      continue;
    }

    /* flags */
    while (*fmt == L'-' || *fmt == L'+' || *fmt == L'0' || *fmt == L' ' ||
           *fmt == L'#') {
      fmt++;
    }
    /* width (digits or '*') */
    int width = 0;
    if (*fmt == L'*') {
      width = va_arg(ap, int);
      fmt++;
    } else {
      while (*fmt >= L'0' && *fmt <= L'9') {
        width = width * 10 + (*fmt - L'0');
        fmt++;
      }
    }
    /* precision */
    int precision = -1;
    if (*fmt == L'.') {
      fmt++;
      precision = 0;
      if (*fmt == L'*') {
        precision = va_arg(ap, int);
        fmt++;
      } else {
        while (*fmt >= L'0' && *fmt <= L'9') {
          precision = precision * 10 + (*fmt - L'0');
          fmt++;
        }
      }
    }
    /* length modifiers (only their effect on the argument size matters) */
    int isLongLong = 0, isLong = 0;
    if (*fmt == L'l') {
      fmt++;
      isLong = 1;
      if (*fmt == L'l') {
        fmt++;
        isLongLong = 1;
      }
    } else if (*fmt == L'h') {
      fmt++;
      if (*fmt == L'h') {
        fmt++;
      }
    } else if (*fmt == L'j') {
      fmt++;
      isLongLong = 1;
    } else if (*fmt == L'z' || *fmt == L't') {
      fmt++;
      isLong = 1;
    }

    wchar_t tmp[64];
    const wchar_t* emit = tmp;
    int len = 0;
    wchar_t conv = *fmt;
    if (conv) {
      fmt++;
    }

    switch (conv) {
    case L'd':
    case L'i': {
      long long v = isLongLong ? va_arg(ap, long long)
                               : (isLong ? (long long)va_arg(ap, long)
                                         : (long long)va_arg(ap, int));
      unsigned long long uv = (v < 0) ? (unsigned long long)(-v)
                                      : (unsigned long long)v;
      if (v < 0) {
        tmp[len++] = L'-';
      }
      wchar_t digits[24];
      int nd = 0;
      do {
        digits[nd++] = (wchar_t)(L'0' + (uv % 10));
        uv /= 10;
      } while (uv);
      while (nd > 0) {
        tmp[len++] = digits[--nd];
      }
      break;
    }
    case L'u':
    case L'o':
    case L'x':
    case L'X': {
      unsigned long long v = isLongLong ? va_arg(ap, unsigned long long)
                                        : (isLong ? (unsigned long long)va_arg(ap, unsigned long)
                                                  : (unsigned long long)va_arg(ap, unsigned int));
      unsigned base = (conv == L'o') ? 8 : ((conv == L'u') ? 10 : 16);
      wchar_t digits[24];
      int nd = 0;
      do {
        unsigned d = (unsigned)(v % base);
        digits[nd++] = (wchar_t)(d < 10 ? (L'0' + d)
                                        : ((conv == L'X' ? L'A' : L'a') + d - 10));
        v /= base;
      } while (v);
      while (nd > 0) {
        tmp[len++] = digits[--nd];
      }
      break;
    }
    case L'c': {
      tmp[len++] = (wchar_t)va_arg(ap, int);
      break;
    }
    case L's': {
      const wchar_t* str = va_arg(ap, const wchar_t*);
      if (!str) {
        str = L"(null)";
      }
      while (str[len] && (precision < 0 || len < precision)) {
        len++;
      }
      emit = str;
      break;
    }
    case L'p': {
      unsigned long long v = (unsigned long long)(uintptr_t)va_arg(ap, void*);
      tmp[len++] = L'0';
      tmp[len++] = L'x';
      wchar_t digits[24];
      int nd = 0;
      do {
        unsigned d = (unsigned)(v % 16);
        digits[nd++] = (wchar_t)(d < 10 ? (L'0' + d) : (L'a' + d - 10));
        v /= 16;
      } while (v);
      while (nd > 0) {
        tmp[len++] = digits[--nd];
      }
      break;
    }
    default:
      /* unknown conversion: emit it literally */
      tmp[len++] = L'%';
      if (conv) {
        tmp[len++] = conv;
      }
      break;
    }

    for (int pad = width - len; pad > 0; pad--) {
      if (out < end) {
        *out = L' ';
      }
      out++;
      written++;
    }
    for (int i = 0; i < len; i++) {
      if (out < end) {
        *out = emit[i];
      }
      out++;
      written++;
    }
  }

  if (n > 0) {
    if (out <= end) {
      *out = L'\0';
    } else {
      *end = L'\0';
    }
  }
  /* POSIX/C99: a negative return means the output was truncated. */
  return (out > end) ? -1 : written;
}

/*
 * tzname[]/tzset(): libnix's <time.h> declares both but defines neither.
 * There is no timezone database on MorphOS, so the names are UTC and tzset()
 * does nothing.  (No `timezone` variable: libnix declares timezone() as a BSD
 * function, and ICU was steered away from it in putilimp.h.)
 */
char* tzname[2] = { (char*)"UTC", (char*)"UTC" };

void
tzset(void)
{
}

/*
 * utime(): like utimes(), a documented no-op success -- libnix provides
 * neither and file timestamps are not settable through this API.
 */
int
utime(const char* path, const struct utimbuf* times)
{
  (void)path;
  (void)times;
  return 0;
}

/*
 * The BSD random() family: libnix declares all four but defines none.  They
 * are implemented over rand()/srand(); initstate() ignores the state buffer
 * (its callers, e.g. nsUUIDGenerator, only care about the API shape).  The
 * sequences are not the BSD ones -- nothing in the tree depends on that.
 */
long
random(void)
{
  return (long)rand();
}

void
srandom(unsigned seed)
{
  srand(seed);
}

char*
initstate(unsigned seed, char* state, int n)
{
  (void)n;
  srand(seed);
  return state;
}

char*
setstate(char* state)
{
  return state;
}

/*
 * getrusage(): no resource accounting in libnix.  Fail with ENOSYS; the
 * memory reporter treats that as "RSS not available".
 */
int
getrusage(int who, struct rusage* usage)
{
  (void)who;
  (void)usage;
  errno = ENOSYS;
  return -1;
}

/*
 * mkfifo(): MorphOS has no FIFOs (nsDumpUtils is the only caller).
 */
int
mkfifo(const char* path, mode_t mode)
{
  (void)path;
  (void)mode;
  errno = ENOSYS;
  return -1;
}

/*
 * C++ static initialisers.  GCC emits them into the standard .ctors section
 * (with the usual leading -1 word and the __CTOR_LIST__/__CTOR_END__ bounds
 * that the linker script defines), but libnix's crt0 walks only the SDK's
 * .ctdt table (the one libauto's library-opening stubs use).  This entry is
 * registered in .ctdt itself and walks the standard lists, so the engine's
 * constructors and destructors run before/after main() as intended.
 * The trace calls around the walk double as startup probes.
 */
typedef void (*MorphOSInitFn)(void);
static void MorphOSRunFini(void);
/* Defined by GCC's crtbegin/crtend, which only exist when the startup files
 * are linked in; the ET_REL blob link uses -nostartfiles, so the references
 * must be weak (and the walk must cope with a missing list). */
extern MorphOSInitFn __CTOR_LIST__[] __attribute__((weak));
extern MorphOSInitFn __CTOR_END__[] __attribute__((weak));
extern MorphOSInitFn __DTOR_LIST__[] __attribute__((weak));
extern MorphOSInitFn __DTOR_END__[] __attribute__((weak));

/*
 * .ctdt init entries must return 0 for success: crt0i's pre-main loop jumps
 * straight to the process-exit path with code 20 on a nonzero return, which
 * skips every remaining initialiser and then runs the destructor phase on
 * uninitialised state.  A void function therefore leaves garbage in r3 and
 * aborts startup half-way.
 */
static int
MorphOSRunInits(void)
{
  MorphOSInitFn* fn;
  int ran = 0;
#ifndef MORPHOS_TRACE_TAG
#define MORPHOS_TRACE_TAG ""
#endif
  MorphOSTrace(MORPHOS_TRACE_TAG "ctors tracer=%p", (void*)&MorphOSTrace);
  /*
   * .ctors is [-1][ctors...][0]: crtbegin.o contributes the leading -1 word
   * (forced first by the linker script) and crtend.o the trailing 0.  The
   * linker's __CTOR_END__ is unusable here (the global one comes from
   * ecrtn.o and does not point past the array), but ecrti.o's __CTOR_LIST__
   * is a zero-size .ctors contribution placed before every real one, so it
   * points at the first constructor slot: walk forward to the terminator.
   */
  if (__CTOR_LIST__) {
    for (fn = __CTOR_LIST__; *fn && *fn != (MorphOSInitFn)(void*)-1; fn++) {
      (*fn)();
      ran++;
    }
  }
  MorphOSTrace("ctors-done(%d)", ran);
  return 0;
}

static void
MorphOSRunFini(void)
{
  MorphOSInitFn* fn;
  MorphOSTrace("dtors");
  if (__DTOR_LIST__ && __DTOR_END__ && &__DTOR_LIST__[0] < &__DTOR_END__[0]) {
    for (fn = __DTOR_END__ - 1; fn >= __DTOR_LIST__; fn--) {
      if (*fn) {
        (*fn)();
      }
    }
  }
}

/*
 * The blob is self-contained: the MorphOS linker refuses undefined symbols
 * in a -shared link and turns every intra-blob reference into a
 * section+addend relocation, so the SDK runtime folded into libxul uses
 * private copies of the crt0 variables.  Nothing initialises that private
 * SysBase, and libauto's TLS init (`__CSTP___tls_libauto`, .ctdt priority
 * 0) dereferences it (exec LVO -1084) before anything else runs.
 *
 * This is the first .ctdt entry (priority 0, and first in the table, which
 * the pre-main qsort keeps ahead of the other priority-0 entries).  It
 * initialises SysBase exactly like crt0i's __start: MorphOS keeps ExecBase
 * at 4.w.  It must not do anything else -- the real initialiser below runs
 * after libnix's stdio/TLS entries.
 */
void MorphOSStageInit(void);
static int MorphOSCheckTimerDeviceV52(void);
static struct Task* sSocketMainTask = NULL;

static int
MorphOSEarlyInit(void)
{
  MorphOSTrace(MORPHOS_TRACE_TAG "early tracer=%p", (void*)&MorphOSTrace);
  MorphOSStageInit();
  if (!SysBase) {
    SysBase = *(struct ExecBase**)4;
  }
  sSocketMainTask = FindTask(NULL);
  if (MorphOSCheckTimerDeviceV52() != 0) {
    return 1;
  }
  {
    /* Stack bounds diagnostics: the JS parser recurses deeply and MorphOS
     * has no guard page, so knowing the real stack range matters. */
    struct Task* me = FindTask(NULL);
    MorphOSTrace(MORPHOS_TRACE_TAG "stack sp=%p lower=%p upper=%p size=%lu",
                 (void*)&me,
                 me ? me->tc_SPLower : NULL,
                 me ? me->tc_SPUpper : NULL,
                 me ? (unsigned long)((char*)me->tc_SPUpper -
                                      (char*)me->tc_SPLower) : 0UL);
  }
  return 0;
}

/*
 * [function, priority]: crt0i sorts the table by the priority word (signed)
 * and calls the entries with priority >= 0 in ascending order before main.
 * The .ctors walk has to run after libnix's stdio/TLS initialisers (their
 * priorities are large positive constants, up to 0x7ff8....), so give it a
 * correspondingly large positive priority.
 */
struct MorphOSCdtSlot {
  void* fn;
  intptr_t prio;
};

__attribute__((section(".ctdt"), used)) static void* const
  MorphOSCdtEarly[2] = { (void*)MorphOSEarlyInit, (void*)0 };
__attribute__((section(".ctdt"), used)) static void* const
  MorphOSCdtEntry[2] = { (void*)MorphOSRunInits, (void*)0x7ffffff0 };
/* Negative entries run on exit. This follows final SystemTLS/pool cleanup at -79. */
__attribute__((section(".ctdt"), used)) static void* const
  MorphOSCdtMappingsExit[2] = { (void*)MorphOSReleaseRemainingMappings, (void*)(intptr_t)-78 };
void MorphOSRestoreDosRequesters(void);
__attribute__((section(".ctdt"), used)) static void* const
  MorphOSCdtRequestersExit[2] = { (void*)MorphOSRestoreDosRequesters, (void*)(intptr_t)-78 };
/* Run strictly before libpthread's _DSTP__Exit_Func (0x8007613f) so early
 * exit() stops the trap server/watchdog threads and restores TRAPMSGPORT
 * before libpthread blocks waiting on helper threads. */
void MorphOSStopWatchdog(void);
__attribute__((section(".ctdt"), used)) static void* const
  MorphOSCdtWatchdogExit[2] = { (void*)MorphOSStopWatchdog, (void*)(uintptr_t)0x8007613eUL };

/* A plain .ctors constructor as well, so the ordering (this one inside the
 * run above) is visible in the trace. */
__attribute__((constructor(101))) static void
MorphOSTraceCtor(void)
{
  MorphOSTrace("ctor");
}

/*
 * MorphOSTrace(): a poor-man's tracer for a target with no visible console
 * (MorphOS GUI apps).  Milestones append short messages to a global buffer
 * that starts with the marker MOSTRACE:; a guest RAM dump can be grepped for
 * that marker to see how far startup got.  The buffer is intentionally small
 * and the function is safe to call from any thread.
 */
volatile char gMorphOSTrace[262144]; /* 256 KiB: the 32 KiB buffer filled during wrapper generation */

/*
 * MorphOSMark(): a single fixed-size marker that is overwritten (not
 * appended), so high-frequency progress reporting cannot fill the trace
 * buffer.  Read "MARK:" from a RAM dump to see the last stage.
 */
volatile char gMorphOSMark[160];

void
MorphOSMark(const char* fmt, ...)
{
  char buf[128];
  va_list ap;
  size_t n;

  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  n = strlen(buf);
  if (n > 120) {
    n = 120;
  }
  memcpy((char*)gMorphOSMark, "MARK:", 5);
  memcpy((char*)gMorphOSMark + 5, buf, n);
  ((char*)gMorphOSMark)[5 + n] = '\0';
}

/*
 * MorphOSStage(): per-thread progress slots.  Each task owns one slot
 * (hashed by Task pointer), published with a seqlock so a RAM dump never
 * shows a torn record.  stage is a small ID, arg is stage-specific, count
 * increments on every call so progress (as opposed to a stall) is visible.
 */
#define MORPHOS_STAGE_SLOTS 32
#define MORPHOS_STAGE_RING 64
struct MorphOSStageSlot {
  volatile uint32_t seq;
  uint32_t task;
  uint32_t head;
  uint32_t count;
  struct { uint32_t stage; uint32_t arg; } ring[MORPHOS_STAGE_RING];
};
struct MorphOSStageTable {
  char magic[16];
  uint32_t mainTask;
  volatile struct MorphOSStageSlot slots[MORPHOS_STAGE_SLOTS];
};
volatile struct MorphOSStageTable gMorphOSStageTable = { "MSTAGES:", 0 };
static int sMorphOSStageEnabled;

void
MorphOSStage(unsigned int stage, unsigned int arg)
{
  if (!__atomic_load_n(&sMorphOSStageEnabled, __ATOMIC_RELAXED)) {
    return;
  }
  uint32_t task = (uint32_t)(uintptr_t)FindTask(NULL);
  volatile struct MorphOSStageSlot* s =
      &gMorphOSStageTable.slots[(task >> 4) & (MORPHOS_STAGE_SLOTS - 1)];
  uint32_t seq = s->seq;
  uint32_t count = s->count;
  uint32_t head = s->head;

  s->seq = seq + 1;
  __sync_synchronize();
  s->task = task;
  s->ring[head & (MORPHOS_STAGE_RING - 1)].stage = stage;
  s->ring[head & (MORPHOS_STAGE_RING - 1)].arg = arg;
  s->head = head + 1;
  s->count = count + 1;
  __sync_synchronize();
  s->seq = seq + 2;
}

volatile uint32_t gMorphOSMainTask;

void
MorphOSStageInit(void)
{
  gMorphOSMainTask = (uint32_t)(uintptr_t)FindTask(NULL);
  gMorphOSStageTable.mainTask = gMorphOSMainTask;
  MorphOSStage(100, 0);
}

/*
 * JIT bring-up watchdog.  The main thread can end up blocked with only
 * "TS_WAIT" visible from a RAM dump, which does not say *where*.  A helper
 * thread samples the main task's saved PPC state through
 * exec.library/NewGetTaskAttrs (V50+: SRR0/LR, V51.54+: stack history) and
 * appends it to MorphOSTrace, so the dump names the blocking call.
 *
 * exec requires Forbid() when the task is not the caller; all formatting is
 * done after Permit() so no libc code runs under Forbid.
 */

/*
 * Trap server: taking over the main task's PPCTrapMsgPort makes exec send us a
 * TaskTrapMessage (Type/DAR/DSISR) on the first native CPU exception instead
 * of leaving the task to the global server, and the task stays disabled until
 * the message is replied.  This names the fault (address, instruction) and
 * keeps the process alive if the fault is recoverable.
 */
static struct MsgPort* sMorphOSTrapPort;
static struct MsgPort* sMorphOSPreviousTrapPort;
static struct Message sMorphOSTrapStopMessage;
static pthread_t sMorphOSTrapThread;
static pthread_t sMorphOSWatchdogThread;
static int sMorphOSTrapStarted;
static int sMorphOSWatchdogStarted;
static int sMorphOSTrapReady;
static int sMorphOSTrapInstalled;
static int sMorphOSDiagnosticsStopping;
static pthread_mutex_t sMorphOSDiagnosticsLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sMorphOSDiagnosticsChanged = PTHREAD_COND_INITIALIZER;

struct MorphOSRestoreTrapContext {
  struct MsgPort* installed;
  struct MsgPort* previous;
  ULONG seen;
  ULONG restored;
  ULONG failed;
};

static ULONG
MorphOSRestoreTrapPortHook(void)
{
  struct Hook* hook = (struct Hook*)(uintptr_t)REG_A0;
  struct Task* task = (struct Task*)(uintptr_t)REG_A2;
  struct MorphOSRestoreTrapContext* context = hook->h_Data;
  struct MsgPort* port = NULL;
  context->seen++;
  if (!NewGetTaskAttrs(task, &port, sizeof(port), TASKINFOTYPE_TRAPMSGPORT,
                       TAG_DONE)) {
    context->failed++;
  } else if (port == context->installed) {
    if (NewSetTaskAttrs(task, &context->previous, sizeof(context->previous),
                        TASKINFOTYPE_TRAPMSGPORT, TAG_DONE)) {
      context->restored++;
    } else {
      context->failed++;
    }
  }
  return 0;
}

static struct EmulLibEntry sMorphOSRestoreTrapGate = {
  TRAP_LIB, 0, (void (*)(void))MorphOSRestoreTrapPortHook
};

static void*
MorphOSTrapServer(void* arg)
{
  struct MsgPort* port = CreateMsgPort();
  (void)arg;
  /* The signal bit and port must both belong to the receiving thread. */
  pthread_mutex_lock(&sMorphOSDiagnosticsLock);
  sMorphOSTrapPort = port;
  sMorphOSTrapReady = 1;
  pthread_cond_broadcast(&sMorphOSDiagnosticsChanged);
  pthread_mutex_unlock(&sMorphOSDiagnosticsLock);
  if (!port) {
    return NULL;
  }

  for (;;) {
    struct TaskTrapMessage* msg;
    struct Task* task;
    ULONG pc = 0, lr = 0, state = 0;
    ULONG type, dar, dsisr;

    WaitPort(port);
    msg = (struct TaskTrapMessage*)GetMsg(port);
    if ((struct Message*)msg == &sMorphOSTrapStopMessage) {
      break;
    }
    if (!msg) {
      continue;
    }
    task = msg->Task;
    type = msg->Type;
    dar = msg->DAR;
    dsisr = msg->DSISR;
    if (task) {
      NewGetTaskAttrs(task, &pc, sizeof(pc), TASKINFOTYPE_PPC_SRR0, TAG_DONE);
      NewGetTaskAttrs(task, &lr, sizeof(lr), TASKINFOTYPE_PPC_LR, TAG_DONE);
      NewGetTaskAttrs(task, &state, sizeof(state), TASKINFOTYPE_STATE, TAG_DONE);
    }
    {
      ULONG gpr[32];
      ULONG ctr = 0;
      int g;
      memset(gpr, 0, sizeof(gpr));
      if (task) {
        NewGetTaskAttrs(task, gpr, sizeof(gpr), TASKINFOTYPE_PPC_GPR,
                        TASKINFOTAG_REGSTART, 0, TASKINFOTAG_REGCOUNT, 32,
                        TAG_DONE);
        NewGetTaskAttrs(task, &ctr, sizeof(ctr), TASKINFOTYPE_PPC_CTR, TAG_DONE);
      }
      MorphOSTrace("TRAP type=%lu dar=%08lx dsisr=%08lx pc=%08lx lr=%08lx ctr=%08lx state=%lu",
                   (unsigned long)type, (unsigned long)dar, (unsigned long)dsisr,
                   (unsigned long)pc, (unsigned long)lr, (unsigned long)ctr,
                   (unsigned long)state);
      for (g = 0; g < 32; g += 8) {
        MorphOSTrace("TRAP g%02d=%08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx", g,
                     (unsigned long)gpr[g+0], (unsigned long)gpr[g+1],
                     (unsigned long)gpr[g+2], (unsigned long)gpr[g+3],
                     (unsigned long)gpr[g+4], (unsigned long)gpr[g+5],
                     (unsigned long)gpr[g+6], (unsigned long)gpr[g+7]);
      }
      {
        struct TaskStackHistoryEntry hist[24];
        ULONG frames = NewGetTaskAttrs(task, hist, sizeof(hist),
                                       TASKINFOTYPE_PPC_STACKHISTORY,
                                       TASKINFOTAG_STACKHISTORY_SKIPFRAMES, 0,
                                       TAG_DONE);
        ULONG cnt = frames / sizeof(hist[0]);
        ULONG k;
        if (cnt > 24)
          cnt = 24;
        for (k = 0; k < cnt; k += 6) {
          MorphOSTrace("TRAP s%02lu=%08lx %08lx %08lx %08lx %08lx %08lx", k,
                       (unsigned long)hist[k+0].tshe_Address,
                       k+1 < cnt ? (unsigned long)hist[k+1].tshe_Address : 0UL,
                       k+2 < cnt ? (unsigned long)hist[k+2].tshe_Address : 0UL,
                       k+3 < cnt ? (unsigned long)hist[k+3].tshe_Address : 0UL,
                       k+4 < cnt ? (unsigned long)hist[k+4].tshe_Address : 0UL,
                       k+5 < cnt ? (unsigned long)hist[k+5].tshe_Address : 0UL);
        }
      }
    }
    ReplyMsg((struct Message*)msg);
    if (task) {
      ULONG one = 1;
      ULONG rc;
      rc = NewSetTaskAttrs(task, &one, sizeof(one),
                           TASKINFOTYPE_RESURRECT_TASK, TAG_DONE);
      MorphOSTrace("TRAP resurrect rc=%lu", (unsigned long)rc);
    }
  }
  DeleteMsgPort(port);
  pthread_mutex_lock(&sMorphOSDiagnosticsLock);
  sMorphOSTrapPort = NULL;
  pthread_mutex_unlock(&sMorphOSDiagnosticsLock);
  return NULL;
}

static void*
MorphOSWatchdog(void* arg)
{
  struct Task* task = (struct Task*)(uintptr_t)gMorphOSMainTask;
  int i;

  (void)arg;
  for (i = 0; i < 10; i++) {
    struct timeval now;
    struct timespec until;
    struct TaskStackHistoryEntry hist[32];
    ULONG state = 0, sigwait = 0, sigrecvd = 0;
    ULONG pc = 0, lr = 0, ctr = 0, n = 0, frames = 0;
    ULONG gpr[10];
    ULONG mypc = 0, myr1 = 0, r1 = 0;
    ULONG excount = 0, hitcount = 0, alertcount = 0;
    ULONG len;
    int k;

    gettimeofday(&now, NULL);
    until.tv_sec = now.tv_sec + (i == 0 ? 1 : 5);
    until.tv_nsec = now.tv_usec * 1000;
    pthread_mutex_lock(&sMorphOSDiagnosticsLock);
    while (!sMorphOSDiagnosticsStopping) {
      int error = pthread_cond_timedwait(&sMorphOSDiagnosticsChanged,
                                        &sMorphOSDiagnosticsLock, &until);
      if (error == ETIMEDOUT) {
        break;
      }
      if (error) {
        pthread_mutex_unlock(&sMorphOSDiagnosticsLock);
        return NULL;
      }
    }
    if (sMorphOSDiagnosticsStopping) {
      pthread_mutex_unlock(&sMorphOSDiagnosticsLock);
      return NULL;
    }
    pthread_mutex_unlock(&sMorphOSDiagnosticsLock);
    if (!task) {
      continue;
    }
    Forbid();
    NewGetTaskAttrs(task, &state, sizeof(state), TASKINFOTYPE_STATE, TAG_DONE);
    NewGetTaskAttrs(task, &sigwait, sizeof(sigwait), TASKINFOTYPE_SIGWAIT, TAG_DONE);
    NewGetTaskAttrs(task, &sigrecvd, sizeof(sigrecvd), TASKINFOTYPE_SIGRECVD, TAG_DONE);
    NewGetTaskAttrs(task, &pc, sizeof(pc), TASKINFOTYPE_PPC_SRR0, TAG_DONE);
    NewGetTaskAttrs(task, &lr, sizeof(lr), TASKINFOTYPE_PPC_LR, TAG_DONE);
    NewGetTaskAttrs(task, &ctr, sizeof(ctr), TASKINFOTYPE_PPC_CTR, TAG_DONE);
    NewGetTaskAttrs(task, gpr, sizeof(gpr), TASKINFOTYPE_PPC_GPR,
                    TASKINFOTAG_REGSTART, 1, TASKINFOTAG_REGCOUNT, 10,
                    TAG_DONE);
    NewGetTaskAttrs(NULL, &mypc, sizeof(mypc), TASKINFOTYPE_PPC_SRR0, TAG_DONE);
    NewGetTaskAttrs(NULL, &myr1, sizeof(myr1), TASKINFOTYPE_PPC_GPR,
                    TASKINFOTAG_REGSTART, 1, TASKINFOTAG_REGCOUNT, 1,
                    TAG_DONE);
    NewGetTaskAttrs(task, &excount, sizeof(excount), TASKINFOTYPE_EXCEPTIONCOUNT, TAG_DONE);
    NewGetTaskAttrs(task, &hitcount, sizeof(hitcount), TASKINFOTYPE_HITCOUNT, TAG_DONE);
    NewGetTaskAttrs(task, &alertcount, sizeof(alertcount), TASKINFOTYPE_ALERTCOUNT, TAG_DONE);
    frames = NewGetTaskAttrs(task, hist, sizeof(hist),
                             TASKINFOTYPE_PPC_STACKHISTORY,
                             TASKINFOTAG_STACKHISTORY_SKIPFRAMES, 0,
                             TAG_DONE);
    r1 = gpr[0];
    Permit();

    len = frames / sizeof(hist[0]);
    MorphOSTrace("WD%d state=%lu wait=%08lx recv=%08lx pc=%08lx lr=%08lx ctr=%08lx r1=%08lx exc=%lu hit=%lu alert=%lu mypc=%08lx myr1=%08lx",
                 i, (unsigned long)state, (unsigned long)sigwait,
                 (unsigned long)sigrecvd, (unsigned long)pc,
                 (unsigned long)lr, (unsigned long)ctr, (unsigned long)r1,
                 (unsigned long)excount, (unsigned long)hitcount,
                 (unsigned long)alertcount,
                 (unsigned long)mypc, (unsigned long)myr1);
    if (len > 12) {
      len = 12;
    }
    for (k = 0; k < (int)len; k++) {
      MorphOSTrace("WD%d f%d=%08lx", i, k,
                   (unsigned long)hist[k].tshe_Address);
    }
    if (r1 > 0x1000 && r1 < 0x80000000UL) {
      /* MorphOS PPC frames: back chain at 0(r1), saved LR at 4(r1). */
      ULONG sp = r1;
      for (k = 0; k < 8 && sp > 0x1000 && sp < 0x80000000UL; k++) {
        ULONG next = *(volatile ULONG*)sp;
        ULONG savedlr = *(volatile ULONG*)(sp + 4);
        MorphOSTrace("WD%d s%d sp=%08lx lr=%08lx", i, k,
                     (unsigned long)sp, (unsigned long)savedlr);
        if (next <= sp) {
          break;
        }
        sp = next;
      }
    }
    if (i == 4) {
      ULONG one = 1;
      ULONG rc;
      Forbid();
      rc = NewSetTaskAttrs(task, &one, sizeof(one),
                           TASKINFOTYPE_RESURRECT_TASK, TAG_DONE);
      Permit();
      MorphOSTrace("WD%d resurrect rc=%lu", i, (unsigned long)rc);
    }
  }
  return NULL;
}

void
MorphOSStartWatchdog(void)
{
  /* Browser main gates diagnostics after CRT initialization, never in a ctor. */
  __atomic_store_n(&sMorphOSStageEnabled, 1, __ATOMIC_RELAXED);
  struct Task* me = FindTask(NULL);

  if (sMorphOSTrapStarted || sMorphOSWatchdogStarted) {
    return;
  }
  sMorphOSTrapReady = 0;
  sMorphOSDiagnosticsStopping = 0;

  /* Cap diagnostic helper stacks to 1 MiB instead of inheriting __stack (16 MiB). */
  pthread_attr_t attr;
  pthread_attr_t* attrPtr = NULL;
  if (pthread_attr_init(&attr) == 0) {
    if (pthread_attr_setstacksize(&attr, 1024 * 1024) == 0) {
      attrPtr = &attr;
    } else {
      pthread_attr_destroy(&attr);
    }
  }

  if (!pthread_create(&sMorphOSTrapThread, attrPtr, MorphOSTrapServer, NULL)) {
    sMorphOSTrapStarted = 1;
    pthread_mutex_lock(&sMorphOSDiagnosticsLock);
    while (!sMorphOSTrapReady) {
      pthread_cond_wait(&sMorphOSDiagnosticsChanged, &sMorphOSDiagnosticsLock);
    }
    pthread_mutex_unlock(&sMorphOSDiagnosticsLock);
    if (sMorphOSTrapPort) {
      sMorphOSPreviousTrapPort = NULL;
      NewGetTaskAttrs(me, &sMorphOSPreviousTrapPort,
                      sizeof(sMorphOSPreviousTrapPort),
                      TASKINFOTYPE_TRAPMSGPORT, TAG_DONE);
      sMorphOSTrapInstalled = NewSetTaskAttrs(me, &sMorphOSTrapPort,
                                sizeof(sMorphOSTrapPort),
                                TASKINFOTYPE_TRAPMSGPORT, TAG_DONE) != 0;
    } else {
      MorphOSTrace("TRAP port create failed");
    }
  } else {
    MorphOSTrace("TRAP server create failed");
  }

  if (!pthread_create(&sMorphOSWatchdogThread, attrPtr, MorphOSWatchdog, NULL)) {
    sMorphOSWatchdogStarted = 1;
  } else {
    MorphOSTrace("WD create failed");
  }

  if (attrPtr) {
    pthread_attr_destroy(&attr);
  }
}

/* Called on normal main return, after all Gecko shutdown gates.  libpthread
 * waits for helper tasks during its exit destructor; detached does not make
 * an infinite raw WaitPort loop disappear on this runtime. */
void
MorphOSStopWatchdog(void)
{
  if (!sMorphOSTrapInstalled && !sMorphOSWatchdogStarted &&
      !sMorphOSTrapStarted) {
    return;
  }
  if (sMorphOSTrapInstalled) {
    struct MorphOSRestoreTrapContext context = {
      sMorphOSTrapPort, sMorphOSPreviousTrapPort, 0, 0, 0
    };
    struct Hook hook;
    memset(&hook, 0, sizeof(hook));
    hook.h_Entry = (HOOKFUNC)&sMorphOSRestoreTrapGate;
    hook.h_Data = &context;
    /* Native pthread children inherit the creator's trap port. Restore
     * every exact reference before deleting it, including surviving
     * system threads. ALLTASK is the SDK's supported enumeration hook;
     * its callback may query task attrs but must not enumerate again. */
    Forbid();
    NewGetTaskAttrs(NULL, NULL, 0, TASKINFOTYPE_ALLTASK,
                    TASKINFOTAG_HOOK, &hook, TAG_DONE);
    Permit();
    if (!context.seen || context.failed) {
      MorphOSTrace("TRAP restore failed seen=%lu failed=%lu",
                   (unsigned long)context.seen, (unsigned long)context.failed);
      return; /* Keep the installed port alive on restore failure. */
    }
    MorphOSTrace("TRAP restored=%lu", (unsigned long)context.restored);
    sMorphOSTrapInstalled = 0;
  }
  pthread_mutex_lock(&sMorphOSDiagnosticsLock);
  sMorphOSDiagnosticsStopping = 1;
  pthread_cond_broadcast(&sMorphOSDiagnosticsChanged);
  pthread_mutex_unlock(&sMorphOSDiagnosticsLock);
  if (sMorphOSWatchdogStarted) {
    if (pthread_join(sMorphOSWatchdogThread, NULL)) {
      MorphOSTrace("WD join failed");
      return;
    }
    sMorphOSWatchdogStarted = 0;
  }
  if (sMorphOSTrapStarted) {
    if (sMorphOSTrapPort) {
      memset(&sMorphOSTrapStopMessage, 0, sizeof(sMorphOSTrapStopMessage));
      sMorphOSTrapStopMessage.mn_Length = sizeof(sMorphOSTrapStopMessage);
      PutMsg(sMorphOSTrapPort, &sMorphOSTrapStopMessage);
    }
    if (pthread_join(sMorphOSTrapThread, NULL)) {
      MorphOSTrace("TRAP join failed");
      return;
    }
    sMorphOSTrapStarted = 0;
  }
  MorphOSTrace("diagnostics-stopped");
}

/*
 * MorphOSTrace() is called from any thread (the app shell schedules native
 * events from the main thread while NSPR threads run in the background) and
 * from the mozalloc abort paths, where taking a lock could recurse.  Use an
 * atomic append offset and memcpy instead: every writer owns a disjoint range,
 * a writer that would pass the end simply drops its message, and a reader (a
 * RAM dump) sees at worst a torn tail.
 */
static volatile int32_t sMorphOSTraceOffset; /* 0 = not started yet */

/*
 * Startup stage timing: DateStamp() is exec-only and safe from the first
 * constructor, where timer.device and libnix time are not up yet.  3000 ticks
 * per minute = 50 ticks per second, so one tick is two centiseconds.  The
 * start is taken at the first call made after SysBase is known.
 */
static volatile int32_t sMorphOSTraceClockStarted;
static unsigned long long sMorphOSTraceStartTicks;

static unsigned long long
MorphOSDateTicks(void)
{
  struct DateStamp now;
  if (!SysBase) {
    return 0;
  }
  DateStamp(&now);
  return (((unsigned long long)now.ds_Days * 1440ULL + now.ds_Minute) * 3000ULL
          + now.ds_Tick);
}

void
MorphOSTrace(const char* fmt, ...)
{
  char msg[224];
  char buf[256];
  va_list ap;
  size_t add;
  int32_t start;
  unsigned long long now, cents;

  if ((uint32_t)__atomic_load_n(&sMorphOSTraceOffset, __ATOMIC_RELAXED) >=
      sizeof(gMorphOSTrace) - 1) {
    return;
  }

  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);

  now = MorphOSDateTicks();
  if (now && !sMorphOSTraceClockStarted) {
    sMorphOSTraceStartTicks = now;
    sMorphOSTraceClockStarted = 1;
  }
  if (now && sMorphOSTraceClockStarted) {
    /* 1 tick = 1/50 s = 2 centiseconds. */
    cents = (now - sMorphOSTraceStartTicks) * 2ULL;
    snprintf(buf, sizeof(buf), "[%lu.%02lu] %s", (unsigned long)(cents / 100ULL),
             (unsigned long)(cents % 100ULL), msg);
  } else {
    snprintf(buf, sizeof(buf), "[?] %s", msg);
  }
  add = strlen(buf);

  if (__atomic_load_n(&sMorphOSTraceOffset, __ATOMIC_ACQUIRE) == 0) {
    int32_t expected = 0;
    if (__atomic_compare_exchange_n(&sMorphOSTraceOffset, &expected, 9, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
      memcpy((char*)gMorphOSTrace, "MOSTRACE:", 9);
    }
  }

  start = __sync_fetch_and_add(&sMorphOSTraceOffset, (int32_t)(add + 1));
  if (start < 0 || (size_t)start + add + 1 >= sizeof(gMorphOSTrace)) {
    return;
  }
  memcpy((char*)gMorphOSTrace + start, buf, add);
  ((char*)gMorphOSTrace)[start + add] = '|';
}

void
MorphOSLogPath(const char* aName, char* aPath, size_t aSize)
{
  static const char* sDir;
  const char* dir = __atomic_load_n(&sDir, __ATOMIC_ACQUIRE);
  if (!dir) {
    const char* env = getenv("MOZ_MORPHOS_LOG_DIR");
    dir = (env && *env) ? env : "PROGDIR:";
    __atomic_store_n(&sDir, dir, __ATOMIC_RELEASE);
  }
  const size_t len = strlen(dir);
  if (len && dir[len - 1] == ':') {
    snprintf(aPath, aSize, "%s%s", dir, aName);
  } else {
    snprintf(aPath, aSize, "%s/%s", dir, aName);
  }
}

void
MorphOSTraceFile(const char* aFile, const char* fmt, ...)
{
  char msg[512]; /* the path guard's line is ~330 bytes; the ring keeps 224 */
  char path[512];
  va_list ap;
  int fd;
  int n;

  va_start(ap, fmt);
  n = vsnprintf(msg, sizeof(msg) - 1, fmt, ap);
  va_end(ap);
  if (n < 0) {
    n = 0;
  } else if ((size_t)n >= sizeof(msg) - 1) {
    n = (int)(sizeof(msg) - 2);
  }
  msg[n] = '\0';
  MorphOSTrace("%s", msg);
  /* A bare name goes to the diagnostic directory (never RAM:); a full DOS path
   * such as "PROGDIR:overlay.log" is used as written. */
  if (strchr(aFile, ':')) {
    snprintf(path, sizeof(path), "%s", aFile);
  } else {
    MorphOSLogPath(aFile, path, sizeof(path));
  }
  /* Opened per line via raw fd (safe from worker tasks without libnix FILE*):
   * the file is read after the process is gone, and a stale buffered tail is
   * worse than the cost of an open per decision. */
  msg[n++] = '\n';
  fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
  if (fd >= 0) {
    (void)write(fd, msg, (size_t)n);
    close(fd);
  }
}

/*
 * DOS error requesters ("Please insert volume X in any drive") block the
 * calling task until somebody answers; on the main task that is the whole
 * browser.  pr_WindowPtr = -1 makes dos.library fail the call instead.
 * Threads inherit it: libpthread's pthread_create() calls CreateNewProc()
 * without NP_WindowPtr, whose default is the caller's value, and every thread
 * of this program is made by pthread_create().  So one call at the top of
 * main() covers the process.
 *
 * OFF unless MOZ_MORPHOS_DOS_REQUESTERS=0 ("requesters: no").  The first
 * build that did this unconditionally, together with the first path guard,
 * froze a real X5000 during start-up; the evidence leaves two candidates,
 * the guard's DosList locking and this field.  Until a run has cleared it, a
 * start without the variable behaves like the builds before.  Unset or any
 * other value: requesters stay.
 */
static struct Process* sRequesterProcess;
static APTR sRequesterWindowPtr;
volatile int gMorphOSPathGuardOn;

/* A program started from a Shell without Run executes on the Shell's own
 * Process, and the Shell does not put pr_WindowPtr back after an external
 * command: without this the Shell would have no requesters for the rest of
 * its life.  Runs from the libnix exit table (MorphOSCdtRequestersExit, next
 * to the mapping cleanup), not from atexit(): that is late, and it is
 * walked on every way out through libnix.  A trapped task is suspended and
 * never gets here; neither does its Shell get the prompt back. */
void
MorphOSRestoreDosRequesters(void)
{
  struct Process* process = sRequesterProcess;
  if (process) {
    sRequesterProcess = NULL;
    process->pr_WindowPtr = sRequesterWindowPtr;
  }
}

void
MorphOSSuppressDosRequesters(void)
{
  struct Process* me = (struct Process*)FindTask(NULL);
  if (me->pr_Task.tc_Node.ln_Type == NT_PROCESS &&
      MorphOSEnvValueIsZero(getenv("MOZ_MORPHOS_DOS_REQUESTERS"))) {
    if (!sRequesterProcess) {
      sRequesterWindowPtr = me->pr_WindowPtr;
      sRequesterProcess = me;
    }
    me->pr_WindowPtr = (APTR)-1;
  }
  /* The path guard is a separate switch, off by default (see below). */
  gMorphOSPathGuardOn = MorphOSEnvValueIsOne(getenv("MOZ_MORPHOS_PATH_GUARD"));
}

/*
 * Path guard: diagnostic for the garbage "insert volume" requesters (a char*
 * that is not a path reaches a file call; the bytes before its first ':' are
 * taken as a volume name).  OFF unless MOZ_MORPHOS_PATH_GUARD=1 (read once in
 * MorphOSSuppressDosRequesters): the first build with it froze a real X5000
 * during start-up.  When off, every function here returns at its first line.
 *
 * Every path entry point asks MorphOSPathIsSafe() before the call and tells
 * MorphOSPathFailed() when the call failed: the libnix ones through
 * -Wl,--wrap (basilisk/app/MorphOSPathWrap.c), the ones in this file directly.
 *   - volume part that cannot be a DOS name (byte < 0x20, 0x7f, '/', > 107
 *     bytes): logged "refused", the call is not made, ENOENT;
 *   - the call was made and DOS answered ERROR_DEVICE_NOT_MOUNTED: logged
 *     "unknown", each volume name once (the last eight are remembered);
 *   - everything else passes untouched.
 * The guard itself asks DOS nothing: no DosList lock, no lookup, no cache
 * (the first version locked the DosList for every volume name it had not
 * just seen).  With requesters off DOS answers an unknown volume at once.
 * Names in the environment calls (getenv, setenv, unsetenv) are refused when
 * they contain a ':' at all: GetVar/SetVar open the name relative to ENV:.
 * One line per event in bluefox-paths.log, 10 per run of each kind.  A line
 * is dropped, never waited for, while another thread is writing one.
 */
static struct Task* volatile sPathGuardWriter;
static volatile int32_t sPathGuardLines[2]; /* [unknown, refused] */
static volatile uint32_t sPathGuardCalls;
static volatile uint32_t sPathGuardUnknown[8], sPathGuardUnknownFills;

int
MorphOSPathGuardEnabled(void)
{
  return gMorphOSPathGuardOn;
}

/* Returns 1 when the line was written, 0 when it was dropped. */
static __attribute__((noinline)) int
MorphOSPathGuardLog(const char* path, const char* what, int refused)
{
  struct Task* me = FindTask(NULL);
  volatile int32_t* lines = &sPathGuardLines[refused != 0];
  const int32_t limit = 10;
  char hex[3 * 24 + 1];
  char frames[8 * 11 + 1];
  const int savedErrno = errno; /* writing the log must not change it */
  size_t i;

  /* The log is written with open(), which comes back here. */
  if (__atomic_load_n(&sPathGuardWriter, __ATOMIC_ACQUIRE) == me ||
      *lines >= limit) {
    return 0;
  }
  for (i = 0; i < 24 && (i == 0 || path[i - 1]); i++) {
    snprintf(hex + 3 * i, 4, "%02x ", (unsigned char)path[i]);
  }
  frames[0] = '\0';
#if defined(__PPC__) || defined(__powerpc__)
  {
    /* PPC SysV back chain: word 0 of a frame is the caller's frame, word 1
     * of the caller's frame is the return address into the caller.  The first
     * one (into MorphOSPathIsSafe) is skipped.  tc_SPLower/Upper describe the
     * 68k stack; the PPC bounds are in the ETask, and when they do not hold
     * this frame (swapped stack) the walk stays within 64 KiB of it. */
    char* fp = (char*)__builtin_frame_address(0);
    char* top = fp + 65536;
    struct ETask* et = me->tc_ETask;
    size_t n = 0;
    if (et && (char*)et->PPCSPLower <= fp && fp < (char*)et->PPCSPUpper) {
      top = (char*)et->PPCSPUpper;
    }
    for (i = 0; i < 9; i++) {
      char* up = *(char**)fp;
      if (up <= fp || up + 8 > top || ((uintptr_t)up & 3)) {
        break;
      }
      if (i) {
        n += (size_t)snprintf(frames + n, 12, " 0x%08lx",
                              (unsigned long)((uintptr_t*)up)[1]);
      }
      fp = up;
    }
  }
#endif
  if (!__sync_bool_compare_and_swap(&sPathGuardWriter, NULL, me)) {
    return 0; /* another thread is writing its line: drop this one, never wait */
  }
  /* The budget is charged only for a line that is written: one dropped above
   * must not use up one of the ten. */
  if (__sync_fetch_and_add(lines, 1) >= limit) {
    __atomic_store_n(&sPathGuardWriter, NULL, __ATOMIC_RELEASE);
    return 0;
  }
  /* guard= is this function's run-time address: frame - guard + (address of
   * MorphOSPathIsSafe in the unstripped binary) is the frame's link address.
   * wp= is the caller's pr_WindowPtr (ffffffff: requesters off). */
  MorphOSTraceFile("bluefox-paths.log",
                   "dos-guard: %s %s task=%p \"%.32s\" wp=%p guard=%p "
                   "calls=%lu bytes=%sframes=%s",
                   what, refused ? "refused" : "unknown", (void*)me,
                   me->tc_Node.ln_Name ? me->tc_Node.ln_Name : "",
                   me->tc_Node.ln_Type == NT_PROCESS
                     ? (void*)((struct Process*)me)->pr_WindowPtr : NULL,
                   (void*)&MorphOSPathIsSafe,
                   (unsigned long)sPathGuardCalls, hex, frames);
  __atomic_store_n(&sPathGuardWriter, NULL, __ATOMIC_RELEASE);
  errno = savedErrno;
  return 1;
}

int
MorphOSPathIsSafe(const char* path, const char* what)
{
  size_t len = 0;
  int bad = 0;

  if (!gMorphOSPathGuardOn || !path) {
    return 1;
  }
  sPathGuardCalls++; /* unlocked: a count for the log, not an invariant */
  for (; path[len] && path[len] != ':'; len++) {
    unsigned char c = (unsigned char)path[len];
    /* 0x80-0xff pass: a UTF-8 or Latin-1 name is for DOS to judge. */
    bad |= c < 0x20 || c == 0x7f || c == '/';
  }
  if (path[len] != ':' || len == 0) {
    return 1; /* relative, or ":dir" on the current volume */
  }
  if (bad || len > 107) {
    MorphOSPathGuardLog(path, what, 1);
    errno = ENOENT;
    return 0;
  }
  return 1;
}

/* After a file call failed: was it DOS not knowing the volume?  Only then is
 * there anything to say, once per volume name.  errno and IoErr() are left as
 * the call set them. */
void
MorphOSPathFailed(const char* path, const char* what)
{
  uint32_t hash = 2166136261u;
  size_t len = 0;
  LONG error;
  int i;

  if (!gMorphOSPathGuardOn || !path || (error = IoErr()) != ERROR_DEVICE_NOT_MOUNTED) {
    return;
  }
  for (; path[len] && path[len] != ':'; len++) {
    hash = (hash ^ ((unsigned char)path[len] | 0x20)) * 16777619u; /* FNV-1a, case folded */
  }
  if (path[len] != ':' || len == 0) {
    return;
  }
  hash |= 1; /* 0 is the empty slot */
  for (i = 0; i < 8; i++) {
    if (sPathGuardUnknown[i] == hash) {
      return;
    }
  }
  /* Remembered only once its line is in the log: a name whose line was
   * dropped (busy writer) is reported at its next failure instead of never. */
  if (MorphOSPathGuardLog(path, what, 0)) {
    sPathGuardUnknown[sPathGuardUnknownFills++ & 7] = hash;
  }
  SetIoErr(error);
}

int
MorphOSEnvNameIsSafe(const char* name, const char* what)
{
  if (!gMorphOSPathGuardOn || !name || !strchr(name, ':')) {
    return 1;
  }
  sPathGuardCalls++;
  MorphOSPathGuardLog(name, what, 1);
  errno = ENOENT;
  return 0;
}

/*
 * The input trace has a buffer of its own: the main trace fills up with
 * per-frame paint messages during startup, and a click or key press sent
 * minutes later has to survive that.  It is large enough for a full
 * screenshot-driven input session (URL typing, hover moves, several text
 * fields): 64 KiB filled up before the text-field checks in the first runs.
 */
volatile char gMorphOSInputTrace[524288];

static volatile int32_t sMorphOSInputTraceOffset;

void
MorphOSInputTrace(const char* fmt, ...)
{
  char buf[256];
  va_list ap;
  size_t add;
  int32_t start;

  if ((uint32_t)__atomic_load_n(&sMorphOSInputTraceOffset, __ATOMIC_RELAXED) >=
      sizeof(gMorphOSInputTrace) - 1) {
    return;
  }

  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  add = strlen(buf);

  if (__atomic_load_n(&sMorphOSInputTraceOffset, __ATOMIC_ACQUIRE) == 0) {
    int32_t expected = 0;
    if (__atomic_compare_exchange_n(&sMorphOSInputTraceOffset, &expected, 11, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
      memcpy((char*)gMorphOSInputTrace, "INPUTTRACE:", 11);
    }
  }

  start = __sync_fetch_and_add(&sMorphOSInputTraceOffset, (int32_t)(add + 1));
  if (start < 0 ||
      (size_t)start + add + 1 >= sizeof(gMorphOSInputTrace)) {
    return;
  }
  memcpy((char*)gMorphOSInputTrace + start, buf, add);
  ((char*)gMorphOSInputTrace)[start + add] = '|';
}

/*
 * The mozalloc entry points: mozglue defines them (the programs link mozglue,
 * libxul does not), but libxul contains calls to them and the intermediate
 * libxul blob link cannot encode a branch against an undefined symbol.  These
 * weak definitions keep that link satisfiable; the final program link binds
 * every call to mozglue's strong definitions (strong beats weak regardless of
 * order), so none of these bodies is ever executed.  They still fall back to
 * the plain allocator rather than aborting, just in case.
 */
__attribute__((weak)) void*
moz_xmalloc(size_t size)
{
  return malloc(size);
}

__attribute__((weak)) void*
moz_xcalloc(size_t nmemb, size_t size)
{
  return calloc(nmemb, size);
}

__attribute__((weak)) void*
moz_xrealloc(void* ptr, size_t size)
{
  return realloc(ptr, size);
}

__attribute__((weak)) void
moz_xfree(void* ptr)
{
  free(ptr);
}

__attribute__((weak)) char*
moz_xstrdup(const char* str)
{
  return strdup(str);
}

__attribute__((weak)) void*
moz_xmemalign(size_t boundary, size_t size)
{
  return memalign(boundary, size);
}

__attribute__((weak)) void*
moz_xvalloc(size_t size)
{
  return malloc(size);
}

__attribute__((weak)) int
moz_xposix_memalign(void** memptr, size_t alignment, size_t size)
{
  (void)alignment;
  *memptr = malloc(size);
  return *memptr ? 0 : ENOMEM;
}

__attribute__((weak)) size_t
moz_malloc_size_of(const void* ptr)
{
  (void)ptr;
  return 0;
}

__attribute__((weak)) size_t
moz_xmalloc_usable_size(void* ptr)
{
  /* libnix has no malloc_usable_size(); this stub is never selected in the
   * program link (mozglue's definition wins), and 0 is the only honest
   * answer the shim can give. */
  (void)ptr;
  return 0;
}

/*
 * The libnix startup object (crt0.o) defines these four: SysBase and
 * ThisRequiresConstructorHandling as commons, _ProgramName and
 * libnix_mempool in .data.  The blob link deliberately leaves crt0 out
 * (-nostartfiles) but the SDK stub objects folded into it reference them,
 * so the blob needs definitions to link.
 *
 * The definitions MUST have default visibility: Mozilla builds with
 * -fvisibility=hidden, and a hidden definition is turned into a private
 * section+addend slot that the program link cannot merge with crt0's.  The
 * first engine binary died exactly that way -- libauto's __gettls in the
 * blob read its private SysBase == NULL and faulted on the exec jump table
 * (`lwz -1084(SysBase)`, DAR 0xfffffbc4, guest-verified) before the first
 * constructor ran.  With default visibility the weak definition merges with
 * crt0's common (weak beats common) and crt0 initialises the single slot.
 */
__attribute__((weak, visibility("default"))) struct ExecBase* SysBase = NULL;
__attribute__((weak, visibility("default"))) char* _ProgramName = NULL;
__attribute__((weak, visibility("default"))) unsigned int ThisRequiresConstructorHandling = 0;
__attribute__((weak, visibility("default"))) void* libnix_mempool = NULL;

/*
 * mozalloc's abort/OOM entry points are C++ functions defined in mozglue
 * (mozalloc_abort.cpp / mozalloc_oom.cpp); the blob link needs weak
 * definitions for the same reason as the moz_x* family.  They are spelled
 * through asm() aliases because this file is C and the names are mangled
 * (void mozalloc_abort(const char* const), void mozalloc_handle_oom(size_t)).
 * The bodies are not supposed to run -- mozglue's strong definitions win in
 * the program link -- so they trap instead of dragging more crt0-only
 * symbols (abort, _exit) into the blob.
 */
void mozalloc_abort(const char* msg) __asm__("_Z14mozalloc_abortPKc");
__attribute__((weak)) void
mozalloc_abort(const char* msg)
{
  MorphOSTrace("mozalloc_abort: %s", msg ? msg : "(null)");
  for (;;) {
  }
}

void mozalloc_handle_oom(size_t size) __asm__("_Z18mozalloc_handle_oomj");
__attribute__((weak)) void
mozalloc_handle_oom(size_t size)
{
  MorphOSTrace("mozalloc_handle_oom: size=%u", (unsigned)size);
  for (;;) {
  }
}

/*
 * exit() -- libnix defines it only in the startup objects (crt0.o), which the
 * DSO-style links of libxul.so deliberately leave out (-nostartfiles).  This
 * weak definition satisfies those intermediate links; the final program link
 * pulls crt0.o, whose strong definition overrides it (strong beats weak
 * regardless of link order), so programs keep the real exit().  The body is
 * never executed: the blob's code only ever runs inside a program.
 */
__attribute__((weak)) void
exit(int status)
{
  MorphOSTrace("exit=%d from %p", status, __builtin_return_address(0));
  MorphOSRunFini();
  for (;;) {
  }
}

/*
 * realpath() -- canonicalise through dos.library: Lock() the path (this is
 * what enforces the POSIX "all components exist" rule), read the canonical
 * name with NameFromLock(), unlock again.  Handles assigns, ":" volumes and
 * ".."/"." components; there are no symbolic links on MorphOS.
 */
char*
realpath(const char* path, char* resolved)
{
  BPTR lock;
  char buffer[1024];
  LONG named;
  LONG err;

  if (!path || !*path) {
    errno = EINVAL;
    return NULL;
  }
  if (!MorphOSPathIsSafe(path, "realpath")) {
    return NULL;
  }
  lock = Lock((STRPTR)path, ACCESS_READ);
  if (!lock) {
    MorphOSPathFailed(path, "realpath");
    errno = MorphOSErrnoFromIoErr(IoErr());
    return NULL;
  }
  named = NameFromLock(lock, buffer, sizeof(buffer));
  err = IoErr();
  UnLock(lock);

  if (!named) {
    errno = err == ERROR_LINE_TOO_LONG ? ENAMETOOLONG :
            MorphOSErrnoFromIoErr(err);
    return NULL;
  }
  size_t outLen = strlen(buffer);

  if (!resolved) {
    resolved = malloc(outLen + 1);
    if (!resolved) {
      errno = ENOMEM;
      return NULL;
    }
  }
  memcpy(resolved, buffer, outLen + 1);
  return resolved;
}

/*
 * valloc() -- see MorphOSCompat.h: malloc-backed on purpose, because the
 * tree's moz_xvalloc() pairs with free().
 */
void*
valloc(size_t size)
{
  return malloc(size);
}

/*
 * tcgetattr()/tcsetattr() -- no terminal layer in libnix.  Both succeed and
 * do nothing; only certutil's password prompt is affected (it echoes).
 */
int
tcgetattr(int fd, struct termios* termios_p)
{
  (void)fd;
  (void)termios_p;
  return 0;
}

int
tcsetattr(int fd, int optional_actions, const struct termios* termios_p)
{
  (void)fd;
  (void)optional_actions;
  (void)termios_p;
  return 0;
}

/*
 * strerror_r() -- the XSI form: write the message into buf, return 0 (or an
 * error number).  ffvpx's error.c stores the return value as the error and
 * sqlite3 uses the message, so the semantics matter and are the POSIX ones.
 */
int
strerror_r(int errnum, char* buf, size_t buflen)
{
  const char* msg = strerror(errnum);

  if (msg == NULL) {
    return EINVAL;
  }
  if (buflen == 0) {
    return ERANGE;
  }
  strncpy(buf, msg, buflen - 1);
  buf[buflen - 1] = '\0';
  return 0;
}

/*
 * IPv6 text conversions.  libnix's socket layer has no IPv6, but live
 * netwerk code formats addresses (DNS.cpp) and parses them (e.g. the SCTP
 * data channel), and its tests expect correct text, so these are real
 * implementations rather than stubs.  ParseIPv4Part() takes a "dotted quad"
 * restricted to its own length so that a trailing IPv4 part of an IPv6
 * address (::ffff:1.2.3.4) can reuse it.
 */
static int
HexVal(char c)
{
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

static int
ParseIPv4Part(const char* text, int length, unsigned char* out)
{
  int part = 0;
  int value = 0;
  int digits = 0;
  int i;

  for (i = 0; i <= length; i++) {
    char c = (i < length) ? text[i] : '.';

    if (c >= '0' && c <= '9') {
      value = value * 10 + (c - '0');
      digits++;
      if (digits > 3 || value > 255) {
        return 0;
      }
      continue;
    }
    if (c != '.' || digits == 0 || part >= 4) {
      return 0;
    }
    out[part++] = (unsigned char)value;
    value = 0;
    digits = 0;
  }
  return part == 4;
}

static int
ParseIPv6(const char* src, unsigned char* out)
{
  unsigned char addr[16];
  const char* p = src;
  int used = 0;
  int compressedAt = -1;

  memset(addr, 0, sizeof(addr));

  if (*p == ':') {
    if (p[1] != ':') {
      return 0;
    }
    compressedAt = 0;
    p += 2;
  }

  while (*p != '\0') {
    const char* start = p;
    const char* colon;
    int hexDigits;

    while (*p != '\0' && *p != ':') {
      p++;
    }
    colon = p;

    if (memchr(start, '.', (size_t)(colon - start)) != NULL) {
      /* Trailing dotted-quad form (e.g. ::ffff:1.2.3.4); must be the last
       * component and occupies 4 bytes (shifted into place below if "::" was
       * seen). */
      if (*colon != '\0' || used + 4 > 16 ||
          !ParseIPv4Part(start, (int)(colon - start), addr + used)) {
        return 0;
      }
      used += 4;
    } else {
      unsigned int value = 0;
      int i;

      hexDigits = (int)(colon - start);
      if (hexDigits < 1 || hexDigits > 4) {
        return 0;
      }
      for (i = 0; i < hexDigits; i++) {
        int digit = HexVal(start[i]);
        if (digit < 0) {
          return 0;
        }
        value = (value << 4) | (unsigned int)digit;
      }
      if (used + 2 > 16) {
        return 0;
      }
      addr[used++] = (unsigned char)(value >> 8);
      addr[used++] = (unsigned char)(value & 0xFF);
    }

    if (*p == '\0') {
      break;
    }
    p++;
    if (*p == ':') {
      /* The second colon of a "::" run. */
      if (compressedAt >= 0) {
        return 0;
      }
      compressedAt = used;
      p++;
    }
  }

  if (compressedAt >= 0) {
    int shift = 16 - used;

    if (shift > 0) {
      memmove(addr + compressedAt + shift, addr + compressedAt,
              (size_t)(used - compressedAt));
      memset(addr + compressedAt, 0, (size_t)shift);
    }
  } else if (used != 16) {
    return 0;
  }

  memcpy(out, addr, 16);
  return 1;
}

static void
FormatIPv6(const unsigned char* addr, char* out)
{
  unsigned short words[8];
  int bestStart = -1;
  int bestLen = 0;
  int runStart = -1;
  int runLen = 0;
  int wroteColon = 0;
  char* p = out;
  int i;

  for (i = 0; i < 8; i++) {
    words[i] = (unsigned short)((addr[2 * i] << 8) | addr[2 * i + 1]);
  }

  /* Longest run of zero groups (at least two) is elided as "::". */
  for (i = 0; i < 8; i++) {
    if (words[i] == 0) {
      if (runStart < 0) {
        runStart = i;
      }
      runLen++;
      if (runLen > bestLen) {
        bestLen = runLen;
        bestStart = runStart;
      }
    } else {
      runStart = -1;
      runLen = 0;
    }
  }
  if (bestLen < 2) {
    bestStart = -1;
  }

  for (i = 0; i < 8; i++) {
    if (i == bestStart) {
      *p++ = ':';
      *p++ = ':';
      wroteColon = 1;
      i += bestLen - 1;
      continue;
    }
    if (i > 0 && !wroteColon) {
      *p++ = ':';
    }
    wroteColon = 0;
    p += sprintf(p, "%x", words[i]);
  }
  *p = '\0';
}

const char*
inet_ntop(int af, const void* src, char* dst, socklen_t size)
{
  char text[INET6_ADDRSTRLEN];

  if (af == AF_INET) {
    const unsigned char* b = (const unsigned char*)src;
    sprintf(text, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
  } else if (af == AF_INET6) {
    FormatIPv6((const unsigned char*)src, text);
  } else {
    errno = EAFNOSUPPORT;
    return NULL;
  }

  if (size <= (socklen_t)strlen(text)) {
    errno = ENOSPC;
    return NULL;
  }
  strcpy(dst, text);
  return dst;
}

int
inet_pton(int af, const char* src, void* dst)
{
  if (af == AF_INET) {
    unsigned char addr[4];

    if (!ParseIPv4Part(src, (int)strlen(src), addr)) {
      return 0;
    }
    memcpy(dst, addr, 4);
    return 1;
  }
  if (af == AF_INET6) {
    return ParseIPv6(src, (unsigned char*)dst) ? 1 : 0;
  }
  errno = EAFNOSUPPORT;
  return -1;
}

/*
 * pthread_condattr_setclock() -- libnix condition variables have no
 * selectable clock.  Accept the request; callers that need a specific
 * clock base should use pthread_cond_timedwait_relative_np(), which
 * exists (see MORPHOS-COMPAT-INTEGRATION.md).
 */
int
pthread_condattr_setclock(struct pthread_condattr* attr, clockid_t clock_id)
{
  (void)attr;
  (void)clock_id;
  return 0;
}

/*
 * The rest of the POSIX file API that OS.File (through js-ctypes) declares.
 * libnix has no unlink()/rmdir()/lstat()/futimes()/fdatasync() and the
 * platform has no symbolic or hard links, so these are thin shims over
 * dos.library or documented failures.  osfile_unix_back.jsm binds them lazily,
 * which means a missing entry only breaks the operation that needs it.
 */
/*
 * AmigaDOS reports failures through IoErr(); libnix's __seterrno() only maps a
 * fixed table and stores -1 otherwise, which is not a valid errno, and
 * nsresultForErrno() (xpcom/io/nsLocalFile.h) turns anything it does not know
 * into NS_ERROR_FAILURE (0x80004005).  Map the codes a delete can produce onto
 * errnos that become the specific NS_ERROR_FILE_* results.
 */
static int
MorphOSErrnoFromIoErr(LONG err)
{
  switch (err) {
    case ERROR_OBJECT_NOT_FOUND:
    case ERROR_DIR_NOT_FOUND:
    case ERROR_DEVICE_NOT_MOUNTED:
      return ENOENT;
    case ERROR_OBJECT_WRONG_TYPE:
      return EISDIR;
    case ERROR_OBJECT_IN_USE:
    case ERROR_DELETE_PROTECTED:
    case ERROR_WRITE_PROTECTED:
    case ERROR_READ_PROTECTED:
      return EACCES;
    case ERROR_DISK_WRITE_PROTECTED:
      return EROFS;
    case ERROR_DIRECTORY_NOT_EMPTY:
      return ENOTEMPTY;
    case ERROR_OBJECT_EXISTS:
      return EEXIST;
    case ERROR_NO_FREE_STORE:
    case ERROR_DISK_FULL:
      return ENOSPC;
    default:
      return EIO; /* never -1, which no nsresult mapping understands */
  }
}

int
MorphOSGetDiskSpaceAvailable(const char* path, int64_t* bytesAvailable)
{
  /* ACTION_INFO passes this address as a BPTR, requiring four-byte alignment.
   * Info accepts a lock on any file on the volume, not just its root. */
  struct InfoData info __attribute__((aligned(4)));
  BPTR lock;
  uint32_t total, used;

  if (!path || !*path || !bytesAvailable) {
    errno = EINVAL;
    return -1;
  }
  if (!MorphOSPathIsSafe(path, "diskspace")) {
    return -1;
  }
  lock = Lock(path, ACCESS_READ);
  if (!lock) {
    MorphOSPathFailed(path, "diskspace");
    errno = MorphOSErrnoFromIoErr(IoErr());
    return -1;
  }
  memset(&info, 0, sizeof(info));
  if (!Info(lock, &info)) {
    LONG error = IoErr();
    UnLock(lock);
    errno = MorphOSErrnoFromIoErr(error);
    return -1;
  }
  UnLock(lock);

  /* DOS Info counters are logically unsigned 32-bit values despite LONG
   * declarations. Filesystems beyond that capacity require the separate
   * FQA_NumBlocks/FQA_NumBlocksUsed API; these Info-based counts cannot
   * represent more than UINT32_MAX blocks. Widen before multiplying. */
  total = (uint32_t)info.id_NumBlocks;
  used = (uint32_t)info.id_NumBlocksUsed;
  if (used > total || info.id_BytesPerBlock <= 0) {
    errno = EIO;
    return -1;
  }
  *bytesAvailable = (int64_t)(total - used) * (int64_t)info.id_BytesPerBlock;
  return 0;
}

/* After a libnix primitive (open(), mkdir()) failed, libnix's __seterrno()
 * only translates a fixed table and stores -1 for anything else, which
 * nsresultForErrno() cannot interpret -- it then reports a generic, sometimes
 * stale-looking NS_ERROR_FILE_* (the add-on manager's "read-only" create on a
 * writable profile).  Replace an unusable errno with dos.library's code. */
void
MorphOSFixErrnoAfterFailure(void)
{
  LONG err = IoErr();
  if (err != 0 && (errno <= 0 || errno == EIO)) {
    errno = (int)MorphOSErrnoFromIoErr(err);
  }
}

/* Writability as dos.library defines it: the volume's write-protect state and
 * the object's owner write bit.  libnix's access(W_OK) checks only the second
 * (see the header); a file on a CD reads back "writable" there while every
 * write fails with ERROR_WRITE_PROTECTED, which is how nsIFile.isWritable()
 * came to promise writes that could not happen.
 *
 * Info() accepts a lock on any object of the volume, so no separate lookup of
 * the root is needed.  InfoData.id_DiskState is one of the ID_* values, not a
 * flag set: compare it, do not mask it. */
int
MorphOSPathIsWritable(const char* path)
{
  struct FileInfoBlock* fib;
  struct InfoData info __attribute__((aligned(4)));
  BPTR lock;
  int writable = -1;

  if (!path || !*path || !MorphOSPathIsSafe(path, "iswritable")) {
    return -1;
  }
  lock = Lock(path, ACCESS_READ);
  if (!lock) {
    return -1;
  }
  memset(&info, 0, sizeof(info));
  if (Info(lock, &info) && info.id_DiskState == ID_WRITE_PROTECTED) {
    writable = 0;
  } else {
    fib = AllocDosObject(DOS_FIB, NULL);
    if (fib) {
      if (Examine(lock, fib)) {
        writable = (fib->fib_Protection & FIBF_WRITE) ? 0 : 1;
      }
      FreeDosObject(DOS_FIB, fib);
    }
  }
  UnLock(lock);
  return writable;
}

int
MorphOSPathExists(const char* path)
{
  BPTR lock;
  if (!path || !*path || !MorphOSPathIsSafe(path, "exists")) {
    return 0;
  }
  lock = Lock((CONST_STRPTR)path, ACCESS_READ);
  if (lock) {
    UnLock(lock);
    return 1;
  }
  MorphOSPathFailed(path, "exists");
  return 0;
}

static int
MorphOSVolumePrefixValid(const char* aPath)
{
  const char* colon = strchr(aPath, ':');
  if (colon) {
    size_t len = (size_t)(colon - aPath);
    if (len == 0 || len > 107) {
      return 0;
    }
    for (const char* p = aPath; p < colon; ++p) {
      unsigned char c = (unsigned char)*p;
      if (c < 0x20 || c == 0x7f || c == '/') {
        return 0;
      }
    }
  }
  return 1;
}

int
MorphOSLocalPathExists(const char* aPath)
{
  struct Process* me;
  APTR oldWin = NULL;
  BPTR lock;
  int isProcess;

  if (!aPath || !*aPath || !MorphOSVolumePrefixValid(aPath)) {
    return 0;
  }
  me = (struct Process*)FindTask(NULL);
  isProcess = (me && me->pr_Task.tc_Node.ln_Type == NT_PROCESS);
  if (isProcess) {
    oldWin = me->pr_WindowPtr;
    me->pr_WindowPtr = (APTR)-1;
  }
  lock = Lock((CONST_STRPTR)aPath, SHARED_LOCK);
  if (isProcess) {
    me->pr_WindowPtr = oldWin;
  }
  if (!lock) {
    return 0;
  }
  UnLock(lock);
  return 1;
}

int
MorphOSResolveExistingPath(const char* aPath, char* aOut, size_t aOutSize)
{
  struct Process* me;
  APTR oldWin = NULL;
  BPTR lock;
  int isProcess;
  int ok = 0;

  if (aOut && aOutSize > 0) {
    aOut[0] = '\0';
  }
  if (!aPath || !*aPath || !aOut || aOutSize == 0 || aOutSize > INT32_MAX ||
      !MorphOSVolumePrefixValid(aPath)) {
    return 0;
  }
  me = (struct Process*)FindTask(NULL);
  isProcess = (me && me->pr_Task.tc_Node.ln_Type == NT_PROCESS);
  if (isProcess) {
    oldWin = me->pr_WindowPtr;
    me->pr_WindowPtr = (APTR)-1;
  }
  lock = Lock((CONST_STRPTR)aPath, SHARED_LOCK);
  if (lock) {
    if (NameFromLock(lock, (STRPTR)aOut, (LONG)aOutSize) && aOut[0] != '\0') {
      ok = 1;
    } else {
      aOut[0] = '\0';
    }
    UnLock(lock);
  }
  if (isProcess) {
    me->pr_WindowPtr = oldWin;
  }
  return ok;
}

int
MorphOSPathIsDirectory(const char* path)
{
  struct FileInfoBlock* fib;
  BPTR lock;
  int isDirectory = 0;

  if (!path || !*path || !MorphOSPathIsSafe(path, "isdirectory")) {
    return 0;
  }
  lock = Lock(path, ACCESS_READ);
  if (!lock) {
    return 0;
  }
  fib = AllocDosObject(DOS_FIB, NULL);
  if (fib) {
    if (Examine(lock, fib) && fib->fib_EntryType > 0) {
      isDirectory = 1;
    }
    FreeDosObject(DOS_FIB, fib);
  }
  UnLock(lock);
  return isDirectory;
}

/* DeleteFile() refuses a file that is still open with ERROR_OBJECT_IN_USE.
 * A file closed by another thread of this process can stay "in use" for a
 * moment after the close, which used to surface as a bogus EACCES from
 * nsIFile::remove() (the download path hit it when it deleted the completed
 * ".part" file right after the file saver finished).  Retry briefly; a file
 * that is genuinely open still fails, with the real code preserved. */
static const int kDeleteRetries = 4;
static const unsigned kDeleteRetryDelayUs = 2000;

static BOOL
MorphOSDeleteWithWait(CONST_STRPTR path, LONG* aError)
{
  LONG err = 0;
  for (int attempt = 0; attempt < kDeleteRetries; ++attempt) {
    if (DeleteFile(path)) {
      return TRUE;
    }
    err = IoErr();
    if (err != ERROR_OBJECT_IN_USE) {
      break;
    }
    usleep(kDeleteRetryDelayUs);
  }
  *aError = err;
  return FALSE;
}

int
unlink(const char* path)
{
  struct stat st;

  if (!MorphOSPathIsSafe(path, "unlink")) {
    return -1;
  }
  /* dos.library DeleteFile() removes empty directories too; POSIX unlink()
   * must not, and OS.File relies on EISDIR/EPERM here. */
  if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
    errno = EISDIR;
    return -1;
  }
  LONG error = 0;
  if (MorphOSDeleteWithWait((CONST_STRPTR)path, &error)) {
    return 0;
  }
  errno = MorphOSErrnoFromIoErr(error);
  return -1;
}

int
rmdir(const char* path)
{
  struct stat st;

  if (!MorphOSPathIsSafe(path, "rmdir")) {
    return -1;
  }
  /* MorphOS dos.library/DeleteFile() deletes files *and empty* directories
   * (the autodoc says "delete a file or directory"; the contents have to be
   * removed first), and this SDK has no RemoveDir().  DeleteFile() is
   * therefore the right primitive -- but POSIX rmdir() must never delete a
   * regular file, which OS.File.removeDir() relies on. */
  if (stat(path, &st) != 0) {
    errno = ENOENT;
    return -1;
  }
  if (!S_ISDIR(st.st_mode)) {
    errno = ENOTDIR;
    return -1;
  }
  LONG error = 0;
  if (MorphOSDeleteWithWait((CONST_STRPTR)path, &error)) {
    return 0;
  }
  errno = MorphOSErrnoFromIoErr(error);
  return -1;
}

int
lstat(const char* path, struct stat* st)
{
  /* No symbolic links on MorphOS: lstat() is stat(). */
  return stat(path, st);
}

int
futimes(int fd, const struct timeval tv[2])
{
  (void)fd;
  (void)tv;
  return 0;
}

int
fdatasync(int fd)
{
  return fsync(fd);
}

int
posix_fadvise(int fd, off_t offset, off_t len, int advice)
{
  (void)fd;
  (void)offset;
  (void)len;
  (void)advice;
  return 0;
}

char*
getwd(char* buf)
{
  if (!buf) {
    errno = EINVAL;
    return NULL;
  }
  return getcwd(buf, 4096);
}

char*
get_current_dir_name(void)
{
  return getcwd(NULL, 0);
}

/* <dirent.h> defines dirfd(dirp) as a macro over dd_fd; this file needs a
 * real function so that OS.File can look the name up in the libc table. */
#ifdef dirfd
#undef dirfd
#endif
int
dirfd(void* dirp)
{
  (void)dirp;
  errno = ENOSYS;
  return -1;
}

int
fchdir(int fd)
{
  (void)fd;
  errno = ENOSYS;
  return -1;
}

int
link(const char* oldpath, const char* newpath)
{
  (void)oldpath;
  (void)newpath;
  errno = ENOSYS;
  return -1;
}

int
statfs(const char* path, void* buf)
{
  /* struct statfs is not available in a -noixemul build; OS.Constants has
   * the constants, but nothing here fills the structure. */
  (void)path;
  (void)buf;
  errno = ENOSYS;
  return -1;
}

int
statvfs(const char* path, void* buf)
{
  (void)path;
  (void)buf;
  errno = ENOSYS;
  return -1;
}

ssize_t
splice(int fd_in, int64_t* off_in, int fd_out, int64_t* off_out, size_t len,
       unsigned int flags)
{
  (void)fd_in; (void)off_in; (void)fd_out; (void)off_out; (void)len;
  (void)flags;
  errno = ENOSYS;
  return -1;
}

int
copyfile(const char* from, const char* to, void* state, int flags)
{
  (void)from; (void)to; (void)state; (void)flags;
  errno = ENOSYS;
  return -1;
}

/*
 * Dynamic loading.  libnix's dlsym/dlopen route through the 68k ABox and
 * crash when called from PPC code: NSPR's PR_SetCurrentThreadName() uses
 * dlsym(RTLD_DEFAULT, "pthread_setname_np") on the first secondary thread,
 * which faulted inside the 68k emulation (guest stack: dlsym <-
 * PR_SetCurrentThreadName <- nsNameThreadRunnable).  There is nothing to
 * resolve dynamically in the everything-static build.
 *
 * js-ctypes is the exception that needs a working answer: OS.File opens
 * "libc", "libc.so", "libSystem.B.dylib" or "a.out" and then looks up libc
 * entry points by name.  Its LZ4 worker also opens "libxul.so" for the three
 * workerlz4 entry points.  Each library gets a separate pseudo-handle and
 * bounded symbol table; other names still fail with ENOSYS.
 */
static int sMorphOSLibcHandle;
static int sMorphOSLibxulHandle;

/* These live in toolkit/components/lz4/lz4.cpp.  Compat also links into
 * standalone tools without that object, so absent functions must stay
 * unresolved weak references rather than adding a libxul dependency. */
extern size_t workerlz4_compress(const char*, size_t, char*)
  __attribute__((weak));
extern int workerlz4_decompress(const char*, size_t, char*, size_t, size_t*)
  __attribute__((weak));
extern size_t workerlz4_maxCompressedSize(size_t) __attribute__((weak));

/*
 * js-ctypes hands OS.File paths to libc as UTF-8, while nsLocalFile writes
 * the system charset (xpcom/io/nsNativeCharsetUtils.cpp).  Without this a
 * download's placeholder came out Latin-2 and OS.File's .part rename UTF-8:
 * two files.  Only the ctypes table below uses these wrappers; nsLocalFile
 * calls libc directly, so no path is converted twice.  Weak for the same
 * reason as lz4: without xpcom the path passes through unchanged.
 */
extern char* NS_MorphOSCtypesPathToNative(const char*) __attribute__((weak));
extern void NS_MorphOSCtypesNameToUTF8(char*, size_t) __attribute__((weak));

static const char*
MorphOSCtPath(const char* path, char** owned)
{
  *owned = (path && NS_MorphOSCtypesPathToNative)
             ? NS_MorphOSCtypesPathToNative(path) : NULL;
  return *owned ? *owned : path;
}

#define MORPHOS_CT_PATH1(ret, fn, params, args)                    \
  static ret MorphOSCt_##fn params                                 \
  {                                                                \
    char* owned;                                                   \
    ret r;                                                         \
    int e;                                                         \
    p = MorphOSCtPath(p, &owned);                                  \
    r = fn args;                                                   \
    e = errno;                                                     \
    free(owned);                                                   \
    errno = e;                                                     \
    return r;                                                      \
  }
#define MORPHOS_CT_PATH2(fn)                                       \
  static int MorphOSCt_##fn(const char* p, const char* q)          \
  {                                                                \
    char* owned;                                                   \
    char* owned2;                                                  \
    int r;                                                         \
    int e;                                                         \
    p = MorphOSCtPath(p, &owned);                                  \
    q = MorphOSCtPath(q, &owned2);                                 \
    r = fn(p, q);                                                  \
    e = errno;                                                     \
    free(owned);                                                   \
    free(owned2);                                                  \
    errno = e;                                                     \
    return r;                                                      \
  }

MORPHOS_CT_PATH1(int, access, (const char* p, int m), (p, m))
MORPHOS_CT_PATH1(int, chdir, (const char* p), (p))
MORPHOS_CT_PATH1(int, chmod, (const char* p, mode_t m), (p, m))
MORPHOS_CT_PATH1(int, chown, (const char* p, uid_t u, gid_t g), (p, u, g))
MORPHOS_CT_PATH1(int, lstat, (const char* p, struct stat* s), (p, s))
MORPHOS_CT_PATH1(int, mkdir, (const char* p, mode_t m), (p, m))
/* OS.File declares open with a fixed mode argument. */
MORPHOS_CT_PATH1(int, open, (const char* p, int f, int m), (p, f, m))
MORPHOS_CT_PATH1(DIR*, opendir, (const char* p), (p))
MORPHOS_CT_PATH1(int, readlink, (const char* p, char* b, int n), (p, b, n))
MORPHOS_CT_PATH1(int, rmdir, (const char* p), (p))
MORPHOS_CT_PATH1(int, stat, (const char* p, struct stat* s), (p, s))
MORPHOS_CT_PATH1(int, truncate, (const char* p, off_t n), (p, n))
MORPHOS_CT_PATH1(int, unlink, (const char* p), (p))
MORPHOS_CT_PATH1(int, utime, (const char* p, const struct utimbuf* t), (p, t))
MORPHOS_CT_PATH1(int, utimes, (const char* p, const struct timeval* t), (p, t))
MORPHOS_CT_PATH2(link)
MORPHOS_CT_PATH2(rename)
MORPHOS_CT_PATH2(symlink)

/* ponytail: d_namlen is not updated; OS.File reads the terminated d_name. */
static struct dirent*
MorphOSCt_readdir(DIR* dir)
{
  struct dirent* d = readdir(dir);
  if (d && NS_MorphOSCtypesNameToUTF8) {
    NS_MorphOSCtypesNameToUTF8(d->d_name, sizeof(d->d_name));
  }
  return d;
}

typedef struct {
  const char* name;
  void* address;
} MorphOSStaticSymbol;

static const MorphOSStaticSymbol sMorphOSLibcSymbols[] = {
  { "access", (void*)MorphOSCt_access },
  { "chdir", (void*)MorphOSCt_chdir },
  { "chmod", (void*)MorphOSCt_chmod },
  { "chown", (void*)MorphOSCt_chown },
  { "close", (void*)close },
  { "closedir", (void*)closedir },
  { "copyfile", (void*)copyfile },
  { "dirfd", (void*)dirfd },
  { "dup", (void*)dup },
  { "fchdir", (void*)fchdir },
  { "fchmod", (void*)fchmod },
  { "fchown", (void*)fchown },
  { "fdatasync", (void*)fdatasync },
  { "fstat", (void*)fstat },
  { "free", (void*)free },
  { "fsync", (void*)fsync },
  { "ftruncate", (void*)ftruncate },
  { "futimes", (void*)futimes },
  { "get_current_dir_name", (void*)get_current_dir_name },
  { "getcwd", (void*)getcwd },
  { "getwd", (void*)getwd },
  { "link", (void*)MorphOSCt_link },
  { "lseek", (void*)lseek },
  { "lstat", (void*)MorphOSCt_lstat },
  { "mkdir", (void*)MorphOSCt_mkdir },
  { "mkstemp", (void*)mkstemp },
  { "open", (void*)MorphOSCt_open },
  { "opendir", (void*)MorphOSCt_opendir },
  /* Leave posix_fadvise absent: MorphOS has no advice constants, and
   * OS.File probes this optional symbol before issuing its read hint. */
  { "pread", (void*)pread },
  { "pwrite", (void*)pwrite },
  { "read", (void*)read },
  { "readdir", (void*)MorphOSCt_readdir },
  { "readlink", (void*)MorphOSCt_readlink },
  { "rename", (void*)MorphOSCt_rename },
  { "rmdir", (void*)MorphOSCt_rmdir },
  { "stat", (void*)MorphOSCt_stat },
  { "strerror", (void*)strerror },
  { "statfs", (void*)statfs },
  { "statvfs", (void*)statvfs },
  { "symlink", (void*)MorphOSCt_symlink },
  { "truncate", (void*)MorphOSCt_truncate },
  { "unlink", (void*)MorphOSCt_unlink },
  { "utime", (void*)MorphOSCt_utime },
  { "utimes", (void*)MorphOSCt_utimes },
  { "write", (void*)write },
};

static const MorphOSStaticSymbol sMorphOSLibxulSymbols[] = {
  { "workerlz4_compress", (void*)workerlz4_compress },
  { "workerlz4_decompress", (void*)workerlz4_decompress },
  { "workerlz4_maxCompressedSize", (void*)workerlz4_maxCompressedSize },
};

static int
MorphOSIsLibcName(const char* file)
{
  if (!file || !*file) {
    return 1;
  }
  return !strcmp(file, "libc") || !strcmp(file, "libc.so") ||
         !strcmp(file, "libc.so.6") || !strcmp(file, "libnix") ||
         !strcmp(file, "a.out") || !strcmp(file, "libSystem.B.dylib");
}

void*
dlopen(const char* file, int mode)
{
  (void)mode;
  if (MorphOSIsLibcName(file)) {
    return &sMorphOSLibcHandle;
  }
  if (!strcmp(file, "libxul.so")) {
    return &sMorphOSLibxulHandle;
  }
  errno = ENOSYS;
  return NULL;
}

void*
dlsym(void* handle, const char* name)
{
  const MorphOSStaticSymbol* symbols;
  size_t count;
  size_t i;

  if (!name) {
    errno = EINVAL;
    return NULL;
  }
  if (handle == (void*)&sMorphOSLibcHandle) {
    symbols = sMorphOSLibcSymbols;
    count = sizeof(sMorphOSLibcSymbols) / sizeof(sMorphOSLibcSymbols[0]);
  } else if (handle == (void*)&sMorphOSLibxulHandle) {
    symbols = sMorphOSLibxulSymbols;
    count = sizeof(sMorphOSLibxulSymbols) / sizeof(sMorphOSLibxulSymbols[0]);
  } else {
    errno = EINVAL;
    return NULL;
  }
  for (i = 0; i < count; i++) {
    if (!strcmp(symbols[i].name, name)) {
      if (symbols[i].address) {
        return symbols[i].address;
      }
      break;
    }
  }
  errno = ENOSYS;
  return NULL;
}

int
dlclose(void* handle)
{
  (void)handle;
  return 0;
}

char*
dlerror(void)
{
  return (char*)"dynamic loading is not supported";
}

/* Stub dladdr() so StackWalk does not pull libauto's DynLoadBase dependency. */
struct dl_info;
int
dladdr(const void* addr, struct dl_info* info)
{
  (void)addr;
  (void)info;
  return 0;
}

/* Keep ppcinline headers below all libauto-stubbed calls in this file. */
#include <devices/timer.h>
#include <intuition/intuition.h>
#include <ppcinline/exec.h>
#define DOS_BASE_NAME localDosBase
#include <ppcinline/dos.h>
#define INTUITION_BASE_NAME localIntuitionBase
#include <ppcinline/intuition.h>

static void*
MorphOSNativeAllocVecAligned(ULONG len, ULONG flags, ULONG alignment)
{
  return AllocVecAligned(len, flags, alignment, 0);
}

static int
MorphOSDosRequestersSuppressedLocal(struct Library* localDosBase)
{
  char envBuf[32];
  LONG len;

  if (!localDosBase) {
    return 0;
  }
  memset(envBuf, 0, sizeof(envBuf));
  len = GetVar((CONST_STRPTR)"MOZ_MORPHOS_DOS_REQUESTERS",
               (STRPTR)envBuf, (LONG)(sizeof(envBuf) - 1), 0);
  if (len < 0) {
    return 0;
  }
  envBuf[(size_t)len < sizeof(envBuf) ? (size_t)len : sizeof(envBuf) - 1] = '\0';
  return MorphOSEnvValueIsZero(envBuf);
}

void
MorphOSShowErrorRequester(const char* aTitle, const char* aMessage)
{
  struct Library* localDosBase;
  struct Library* localIntuitionBase;
  int suppressed;

  if (!aMessage || !*aMessage) {
    return;
  }
  if (!SysBase) {
    SysBase = *(struct ExecBase**)4;
  }
  localDosBase = OpenLibrary((CONST_STRPTR)"dos.library", 39);
  suppressed = MorphOSDosRequestersSuppressedLocal(localDosBase);
  if (localDosBase) {
    CloseLibrary(localDosBase);
  }
  if (suppressed) {
    return;
  }
  localIntuitionBase = OpenLibrary((CONST_STRPTR)"intuition.library", 39);
  if (localIntuitionBase) {
    struct EasyStruct es;
    CONST_STRPTR args[1];
    es.es_StructSize = sizeof(es);
    es.es_Flags = 0;
    es.es_Title = (UBYTE*)(aTitle && *aTitle ? aTitle : "BlueFox");
    es.es_TextFormat = (UBYTE*)"%s";
    es.es_GadgetFormat = (UBYTE*)"OK";
    args[0] = (CONST_STRPTR)aMessage;
    EasyRequestArgs(NULL, &es, NULL, (APTR)args);
    CloseLibrary(localIntuitionBase);
  }
}

/* crt0i's callmain still runs negative .ctdt destructors when a priority-0
 * constructor returns non-zero. Disarm libpthread.a's _DSTP__Exit_Func
 * (priority 0x8007613f) so it does not touch an uninitialized semaphore or
 * zeroed timerequests after aborting before __CSTP__Init_Func ran. */
static void
MorphOSDisarmPthreadExit(void)
{
  const uintptr_t kPthreadExitPrio = 0x8007613fUL;
  const uintptr_t slotBytes = sizeof(struct MorphOSCdtSlot);
  const uintptr_t baseAddr = (uintptr_t)MorphOSCdtEarly;
  uintptr_t sentinelAddr = 0;
  int i;

  for (i = 0; i < 64; ++i) {
    volatile struct MorphOSCdtSlot* e =
      (volatile struct MorphOSCdtSlot*)(baseAddr - (uintptr_t)i * slotBytes);
    if (e->fn == (void*)(intptr_t)-1 && e->prio == (intptr_t)-1) {
      sentinelAddr = (uintptr_t)e;
      break;
    }
  }
  if (!sentinelAddr) {
    return;
  }
  for (i = 1; i <= 512; ++i) {
    volatile struct MorphOSCdtSlot* e =
      (volatile struct MorphOSCdtSlot*)(sentinelAddr + (uintptr_t)i * slotBytes);
    uintptr_t prio = (uintptr_t)e->prio;
    if (prio > kPthreadExitPrio) {
      break;
    }
    if (prio == kPthreadExitPrio) {
      e->fn = (void*)(intptr_t)-1;
      break;
    }
  }
}

/* Guard against MorphOS < 3.20 before libpthread.a runs its .ctdt init and
 * silently aborts when timer.device V52 (UNIT_WAITUTC) is unavailable. */
static int
MorphOSCheckTimerDeviceV52(void)
{
  static const char kMsg[] =
    "BlueFox requires MorphOS 3.20 or newer\n"
    "(timer.device V52 / UNIT_WAITUTC is unavailable).";
  static const char kCliMsg[] =
    "BlueFox requires MorphOS 3.20 or newer "
    "(timer.device V52 / UNIT_WAITUTC is unavailable).\n";
  struct timerequest tr;
  struct Library* localDosBase;
  struct Task* task;
  int suppressed;

  memset(&tr, 0, sizeof(tr));
  tr.tr_node.io_Message.mn_Node.ln_Type = NT_MESSAGE;
  tr.tr_node.io_Message.mn_Length = sizeof(tr);
  if (OpenDevice((CONST_STRPTR)TIMERNAME, UNIT_WAITUTC, &tr.tr_node, 0) == 0) {
    CloseDevice(&tr.tr_node);
    return 0;
  }

  MorphOSTrace("timer.device UNIT_WAITUTC unavailable; MorphOS < 3.20");
  localDosBase = OpenLibrary((CONST_STRPTR)"dos.library", 39);
  suppressed = MorphOSDosRequestersSuppressedLocal(localDosBase);
  task = FindTask(NULL);
  if (localDosBase && task && task->tc_Node.ln_Type == NT_PROCESS) {
    struct Process* proc = (struct Process*)task;
    if (proc->pr_CLI) {
      BPTR out = Output();
      if (out) {
        Write(out, (CONST APTR)kCliMsg, (LONG)(sizeof(kCliMsg) - 1));
      }
    }
  }
  if (localDosBase) {
    CloseLibrary(localDosBase);
  }
  if (!suppressed) {
    struct Library* localIntuitionBase =
      OpenLibrary((CONST_STRPTR)"intuition.library", 39);
    if (localIntuitionBase) {
      struct EasyStruct es;
      es.es_StructSize = sizeof(es);
      es.es_Flags = 0;
      es.es_Title = (UBYTE*)"BlueFox";
      es.es_TextFormat = (UBYTE*)kMsg;
      es.es_GadgetFormat = (UBYTE*)"OK";
      EasyRequestArgs(NULL, &es, NULL, NULL);
      CloseLibrary(localIntuitionBase);
    }
  }
  MorphOSDisarmPthreadExit();
  return 1;
}

/*
 * Lazy usergroup.library and per-thread bsdsocket.library dispatch.
 *
 * Keeping these wrappers below the libauto-stubbed code lets ppcinline macros
 * call through local library bases instead of libaboxstubs.a's global
 * UserGroupBase/SocketBase symbols, dropping _CSTP_init_UserGroupBase and
 * _CSTP_init_SocketBase so offline launches do not abort pre-main when
 * NetStack is stopped.
 */
#define __NOLIBBASE__
#include <netdb.h>
#include <net/socketbasetags.h>
#include <pwd.h>
#include <libraries/usergroup.h>
#define USERGROUP_BASE_NAME localUserGroupBase
#include <ppcinline/usergroup.h>
#define SOCKET_BASE_NAME localSocketBase
#include <ppcinline/socket.h>

static mode_t sMorphOSUmask = 0022;
static pthread_once_t sUserIdsOnce = PTHREAD_ONCE_INIT;
static uid_t sCachedUid = 0;
static uid_t sCachedEuid = 0;
static gid_t sCachedGid = 0;
static gid_t sCachedEgid = 0;

static void
MorphOSInitUserIds(void)
{
  struct Library* localUserGroupBase =
    OpenLibrary((CONST_STRPTR)"usergroup.library", 4);
  if (localUserGroupBase) {
    sCachedUid = getuid();
    sCachedEuid = geteuid();
    sCachedGid = getgid();
    sCachedEgid = getegid();
    CloseLibrary(localUserGroupBase);
  }
}

mode_t
(umask)(mode_t mask)
{
  return __atomic_exchange_n(&sMorphOSUmask, mask & 0777, __ATOMIC_ACQ_REL);
}

uid_t
(getuid)(void)
{
  pthread_once(&sUserIdsOnce, MorphOSInitUserIds);
  return sCachedUid;
}

uid_t
(geteuid)(void)
{
  pthread_once(&sUserIdsOnce, MorphOSInitUserIds);
  return sCachedEuid;
}

gid_t
(getgid)(void)
{
  pthread_once(&sUserIdsOnce, MorphOSInitUserIds);
  return sCachedGid;
}

gid_t
(getegid)(void)
{
  pthread_once(&sUserIdsOnce, MorphOSInitUserIds);
  return sCachedEgid;
}

int
(setuid)(uid_t id)
{
  pthread_once(&sUserIdsOnce, MorphOSInitUserIds);
  if (id == sCachedUid || id == sCachedEuid) {
    return 0;
  }
  errno = EPERM;
  return -1;
}

int
(setgid)(gid_t id)
{
  pthread_once(&sUserIdsOnce, MorphOSInitUserIds);
  if (id == sCachedGid || id == sCachedEgid) {
    return 0;
  }
  errno = EPERM;
  return -1;
}

static pthread_mutex_t sPasswdMutex = PTHREAD_MUTEX_INITIALIZER;
static struct passwd sPasswdEntry;
static char sPwName[64];
static char sPwPasswd[32];
static char sPwGecos[128];
static char sPwDir[512];
static char sPwShell[128];

static struct passwd*
MorphOSCopyPasswd(const struct passwd* src)
{
  if (!src) {
    return NULL;
  }
  snprintf(sPwName, sizeof(sPwName), "%s", src->pw_name ? src->pw_name : "");
  snprintf(sPwPasswd, sizeof(sPwPasswd), "%s",
           src->pw_passwd ? src->pw_passwd : "*");
  snprintf(sPwGecos, sizeof(sPwGecos), "%s", src->pw_gecos ? src->pw_gecos : "");
  snprintf(sPwDir, sizeof(sPwDir), "%s",
           (src->pw_dir && src->pw_dir[0]) ? src->pw_dir : "PROGDIR:");
  snprintf(sPwShell, sizeof(sPwShell), "%s",
           src->pw_shell ? src->pw_shell : "C:Shell");
  sPasswdEntry.pw_name = sPwName;
  sPasswdEntry.pw_passwd = sPwPasswd;
  sPasswdEntry.pw_uid = src->pw_uid;
  sPasswdEntry.pw_gid = src->pw_gid;
  sPasswdEntry.pw_gecos = sPwGecos;
  sPasswdEntry.pw_dir = sPwDir;
  sPasswdEntry.pw_shell = sPwShell;
  return &sPasswdEntry;
}

static struct passwd*
MorphOSFallbackPasswd(uid_t uid, const char* reqName)
{
  const char* envUser = getenv("USER");
  const char* envHome = getenv("HOME");
  if (!envUser || !*envUser) {
    envUser = getenv("LOGNAME");
  }
  if (!envUser || !*envUser) {
    envUser = "morphos";
  }
  if (reqName && strcmp(reqName, envUser) != 0 &&
      strcmp(reqName, "root") != 0 && strcmp(reqName, "morphos") != 0) {
    errno = ENOENT;
    return NULL;
  }
  if (!reqName && uid != 0) {
    errno = ENOENT;
    return NULL;
  }
  snprintf(sPwName, sizeof(sPwName), "%s", reqName ? reqName : envUser);
  snprintf(sPwPasswd, sizeof(sPwPasswd), "%s", "*");
  snprintf(sPwGecos, sizeof(sPwGecos), "%s", "MorphOS User");
  snprintf(sPwDir, sizeof(sPwDir), "%s",
           (envHome && *envHome) ? envHome : "PROGDIR:");
  snprintf(sPwShell, sizeof(sPwShell), "%s", "C:Shell");
  sPasswdEntry.pw_name = sPwName;
  sPasswdEntry.pw_passwd = sPwPasswd;
  sPasswdEntry.pw_uid = 0;
  sPasswdEntry.pw_gid = 0;
  sPasswdEntry.pw_gecos = sPwGecos;
  sPasswdEntry.pw_dir = sPwDir;
  sPasswdEntry.pw_shell = sPwShell;
  return &sPasswdEntry;
}

struct passwd*
(getpwuid)(uid_t uid)
{
  struct passwd* result = NULL;
  pthread_mutex_lock(&sPasswdMutex);
  {
    struct Library* localUserGroupBase =
      OpenLibrary((CONST_STRPTR)"usergroup.library", 4);
    if (localUserGroupBase) {
      result = MorphOSCopyPasswd(getpwuid(uid));
      CloseLibrary(localUserGroupBase);
    }
  }
  if (!result) {
    result = MorphOSFallbackPasswd(uid, NULL);
  }
  pthread_mutex_unlock(&sPasswdMutex);
  return result;
}

struct passwd*
(getpwnam)(const char* name)
{
  struct passwd* result = NULL;
  if (!name || !*name) {
    errno = ENOENT;
    return NULL;
  }
  pthread_mutex_lock(&sPasswdMutex);
  {
    struct Library* localUserGroupBase =
      OpenLibrary((CONST_STRPTR)"usergroup.library", 4);
    if (localUserGroupBase) {
      result = MorphOSCopyPasswd(getpwnam(name));
      CloseLibrary(localUserGroupBase);
    }
  }
  if (!result) {
    result = MorphOSFallbackPasswd(0, name);
  }
  pthread_mutex_unlock(&sPasswdMutex);
  return result;
}

/*
 * Per-thread bsdsocket.library handle + h_errno storage.
 *
 * Each task/thread that performs socket calls gets its own OpenLibrary()
 * handle and closes it on thread exit (via pthread_key_t destructor) or on
 * process exit (via atexit for the main thread).  Errno and h_errno pointers
 * are detached before CloseLibrary() so bsdsocket.library never touches freed
 * TLS storage.
 */
typedef struct MorphOSSocketTLS {
  struct Library* base;
  int h_errno_val;
  time_t last_fail_time;
  char ntoa_buf[16];
} MorphOSSocketTLS;

static pthread_once_t sSocketKeyOnce = PTHREAD_ONCE_INIT;
static pthread_key_t sSocketTLSKey;
static int sSocketKeyReady = 0;
static MorphOSSocketTLS* sMainSocketTLS = NULL;
static volatile int sMainSocketClosed = 0;
static int sFallbackHErrno = 0;
static char sFallbackNtoA[16];

static void
MorphOSSocketThreadCleanup(void* arg)
{
  MorphOSSocketTLS* tls = (MorphOSSocketTLS*)arg;
  if (!tls) {
    return;
  }
  if (__atomic_load_n(&sMainSocketTLS, __ATOMIC_ACQUIRE) == tls) {
    MorphOSSocketTLS* expected = tls;
    __atomic_compare_exchange_n(&sMainSocketTLS, &expected, NULL, 0,
                                __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
  }
  if (tls->base) {
    struct Library* localSocketBase = tls->base;
    struct TagItem clearTags[3];
    clearTags[0].ti_Tag = SBTM_SETVAL(SBTC_ERRNOLONGPTR);
    clearTags[0].ti_Data = 0;
    clearTags[1].ti_Tag = SBTM_SETVAL(SBTC_HERRNOLONGPTR);
    clearTags[1].ti_Data = 0;
    clearTags[2].ti_Tag = TAG_END;
    clearTags[2].ti_Data = 0;
    SocketBaseTagList(clearTags);
    CloseLibrary(localSocketBase);
    tls->base = NULL;
  }
  FreeVec(tls);
}

/* libpthread's _DSTP__Exit_Func (0x8007613f) runs before atexit (-129) and
 * destroys TLS keys without invoking main-thread destructors; release the
 * cached main-task slot directly instead of calling pthread_getspecific(). */
static void
MorphOSSocketMainCleanup(void)
{
  MorphOSSocketTLS* tls;
  __atomic_store_n(&sMainSocketClosed, 1, __ATOMIC_RELEASE);
  tls = __atomic_exchange_n(&sMainSocketTLS, NULL, __ATOMIC_ACQ_REL);
  if (tls) {
    MorphOSSocketThreadCleanup(tls);
  }
}

static void
MorphOSSocketKeyInit(void)
{
  if (!sSocketMainTask) {
    sSocketMainTask = FindTask(NULL);
  }
  if (pthread_key_create(&sSocketTLSKey, MorphOSSocketThreadCleanup) == 0) {
    sSocketKeyReady = 1;
    atexit(MorphOSSocketMainCleanup);
  }
}

static MorphOSSocketTLS*
MorphOSSocketGetTLS(int create)
{
  MorphOSSocketTLS* tls;
  struct Task* self = FindTask(NULL);
  pthread_once(&sSocketKeyOnce, MorphOSSocketKeyInit);
  if (!sSocketKeyReady) {
    return NULL;
  }
  if (__atomic_load_n(&sMainSocketClosed, __ATOMIC_ACQUIRE) &&
      self == sSocketMainTask) {
    return NULL;
  }
  tls = (MorphOSSocketTLS*)pthread_getspecific(sSocketTLSKey);
  if (!tls && create) {
    tls = (MorphOSSocketTLS*)AllocVec(sizeof(*tls), MEMF_PUBLIC | MEMF_CLEAR);
    if (tls) {
      if (pthread_setspecific(sSocketTLSKey, tls) != 0) {
        FreeVec(tls);
        return NULL;
      }
      if (self == sSocketMainTask) {
        __atomic_store_n(&sMainSocketTLS, tls, __ATOMIC_RELEASE);
      }
    }
  }
  return tls;
}

int*
__h_errno_location(void)
{
  MorphOSSocketTLS* tls = MorphOSSocketGetTLS(1);
  return tls ? &tls->h_errno_val : &sFallbackHErrno;
}

struct Library*
MorphOSGetSocketBase(void)
{
  MorphOSSocketTLS* tls = MorphOSSocketGetTLS(1);
  struct Library* localSocketBase;
  time_t now;
  struct TagItem tags[4];

  if (!tls) {
    return NULL;
  }
  if (tls->base) {
    return tls->base;
  }

  /* Avoid repeated DOS LIBS: probes in a tight loop while NetStack is down. */
  now = time(NULL);
  if (tls->last_fail_time != 0 && now >= tls->last_fail_time &&
      (now - tls->last_fail_time) < 2) {
    return NULL;
  }

  localSocketBase = OpenLibrary((CONST_STRPTR)"bsdsocket.library", 4);
  if (!localSocketBase) {
    tls->last_fail_time = now ? now : 1;
    return NULL;
  }

  tags[0].ti_Tag = SBTM_SETVAL(SBTC_ERRNOLONGPTR);
  tags[0].ti_Data = (ULONG)&errno;
  tags[1].ti_Tag = SBTM_SETVAL(SBTC_HERRNOLONGPTR);
  tags[1].ti_Data = (ULONG)&tls->h_errno_val;
  tags[2].ti_Tag = SBTM_SETVAL(SBTC_LOGTAGPTR);
  tags[2].ti_Data = (ULONG)"BlueFox";
  tags[3].ti_Tag = TAG_END;
  tags[3].ti_Data = 0;
  SocketBaseTagList(tags);

  tls->last_fail_time = 0;
  tls->base = localSocketBase;
  return localSocketBase;
}

LONG
(socket)(LONG domain, LONG type, LONG protocol)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return socket(domain, type, protocol);
}

LONG
(bind)(LONG s, const struct sockaddr* name, LONG namelen)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return bind(s, name, namelen);
}

LONG
(listen)(LONG s, LONG backlog)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return listen(s, backlog);
}

LONG
(accept)(LONG s, struct sockaddr* addr, LONG* addrlen)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return accept(s, addr, addrlen);
}

LONG
(connect)(LONG s, const struct sockaddr* name, LONG namelen)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return connect(s, name, namelen);
}

LONG
(send)(LONG s, const UBYTE* msg, LONG len, LONG flags)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return send(s, msg, len, flags);
}

LONG
(sendto)(LONG s, const UBYTE* msg, LONG len, LONG flags,
         const struct sockaddr* to, LONG tolen)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return sendto(s, msg, len, flags, to, tolen);
}

LONG
(sendmsg)(LONG s, struct msghdr* msg, LONG flags)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return sendmsg(s, msg, flags);
}

LONG
(recv)(LONG s, UBYTE* buf, LONG len, LONG flags)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return recv(s, buf, len, flags);
}

LONG
(recvfrom)(LONG s, UBYTE* buf, LONG len, LONG flags,
           struct sockaddr* from, LONG* fromlen)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return recvfrom(s, buf, len, flags, from, fromlen);
}

LONG
(recvmsg)(LONG s, struct msghdr* msg, LONG flags)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return recvmsg(s, msg, flags);
}

LONG
(shutdown)(LONG s, LONG how)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return shutdown(s, how);
}

LONG
(setsockopt)(LONG s, LONG level, LONG optname,
             const void* optval, LONG optlen)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return setsockopt(s, level, optname, optval, optlen);
}

LONG
(getsockopt)(LONG s, LONG level, LONG optname,
             void* optval, LONG* optlen)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return getsockopt(s, level, optname, optval, optlen);
}

LONG
(getsockname)(LONG s, struct sockaddr* name, LONG* namelen)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return getsockname(s, name, namelen);
}

LONG
(getpeername)(LONG s, struct sockaddr* name, LONG* namelen)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return getpeername(s, name, namelen);
}

LONG
(IoctlSocket)(LONG d, ULONG request, char* argp)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return IoctlSocket(d, request, argp);
}

LONG
(CloseSocket)(LONG d)
{
  MorphOSSocketTLS* tls = MorphOSSocketGetTLS(0);
  if (!tls || !tls->base) {
    errno = EBADF;
    return -1;
  }
  {
    struct Library* localSocketBase = tls->base;
    return CloseSocket(d);
  }
}

/* Handle WaitSelect(nfds <= 0, ...) via Exec signals and timer.device so
 * MessagePumpLibevent and poll(NULL, 0, ms) block cleanly at 0% CPU even when
 * NetStack / bsdsocket.library is offline. */
static LONG
MorphOSWaitSelectNoFds(struct timeval* timeout, ULONG* maskp)
{
  ULONG userMask = maskp ? *maskp : 0;

  if (!timeout) {
    if (userMask) {
      ULONG received = Wait(userMask);
      *maskp = received & userMask;
    }
    return 0;
  }

  if (timeout->tv_sec < 0 || timeout->tv_usec < 0) {
    errno = EINVAL;
    return -1;
  }

  if (timeout->tv_sec == 0 && timeout->tv_usec == 0) {
    if (maskp) {
      *maskp = userMask ? (SetSignal(0, userMask) & userMask) : 0;
    }
    return 0;
  }

  if (userMask) {
    ULONG pending = SetSignal(0, userMask) & userMask;
    if (pending) {
      *maskp = pending;
      return 0;
    }
  }

  struct MsgPort* port = CreateMsgPort();
  if (!port) {
    errno = ENOMEM;
    return -1;
  }

  struct timerequest* tr =
    (struct timerequest*)CreateIORequest(port, sizeof(*tr));
  if (!tr) {
    DeleteMsgPort(port);
    errno = ENOMEM;
    return -1;
  }

  if (OpenDevice((CONST_STRPTR)TIMERNAME, UNIT_MICROHZ,
                 &tr->tr_node, 0) != 0) {
    DeleteIORequest(&tr->tr_node);
    DeleteMsgPort(port);
    errno = ENETDOWN;
    return -1;
  }

  ULONG timerSig = 1UL << port->mp_SigBit;
  tr->tr_node.io_Command = TR_ADDREQUEST;
  tr->tr_time.tv_secs = (ULONG)(timeout->tv_sec > 0x7fffffffL
                                  ? 0x7fffffffUL
                                  : (ULONG)timeout->tv_sec);
  tr->tr_time.tv_micro = (ULONG)timeout->tv_usec;
  if (tr->tr_time.tv_micro >= 1000000UL) {
    tr->tr_time.tv_secs += tr->tr_time.tv_micro / 1000000UL;
    tr->tr_time.tv_micro %= 1000000UL;
  }

  SendIO(&tr->tr_node);
  ULONG received = Wait(timerSig | userMask);

  if (CheckIO(&tr->tr_node) == NULL) {
    AbortIO(&tr->tr_node);
  }
  WaitIO(&tr->tr_node);

  CloseDevice(&tr->tr_node);
  DeleteIORequest(&tr->tr_node);
  DeleteMsgPort(port);

  if (maskp) {
    *maskp = received & userMask;
  }
  return 0;
}

LONG
(WaitSelect)(LONG nfds, fd_set* readfds, fd_set* writefds, fd_set* exceptfds,
             struct timeval* timeout, ULONG* maskp)
{
  if (nfds <= 0) {
    return MorphOSWaitSelectNoFds(timeout, maskp);
  }
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return WaitSelect(nfds, readfds, writefds, exceptfds, timeout, maskp);
}

LONG
(Dup2Socket)(LONG fd1, LONG fd2)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return Dup2Socket(fd1, fd2);
}

LONG
(getdtablesize)(void)
{
  MorphOSSocketTLS* tls = MorphOSSocketGetTLS(0);
  if (tls && tls->base) {
    struct Library* localSocketBase = tls->base;
    return getdtablesize();
  }
  return MORPHOS_OPEN_MAX;
}

void
(SetSocketSignals)(ULONG sigIntr, ULONG sigIo, ULONG sigUrg)
{
  MorphOSSocketTLS* tls = MorphOSSocketGetTLS(0);
  if (tls && tls->base) {
    struct Library* localSocketBase = tls->base;
    SetSocketSignals(sigIntr, sigIo, sigUrg);
  }
}

LONG
(SetErrnoPtr)(void* errno_p, LONG size)
{
  MorphOSSocketTLS* tls = MorphOSSocketGetTLS(0);
  if (!tls || !tls->base) {
    return 0;
  }
  {
    struct Library* localSocketBase = tls->base;
    return SetErrnoPtr(errno_p, size);
  }
}

LONG
(SocketBaseTagList)(struct TagItem* tagList)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return SocketBaseTagList(tagList);
}

LONG
(GetSocketEvents)(ULONG* eventmaskp)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return GetSocketEvents(eventmaskp);
}

LONG
(Errno)(void)
{
  MorphOSSocketTLS* tls = MorphOSSocketGetTLS(0);
  if (tls && tls->base) {
    struct Library* localSocketBase = tls->base;
    return Errno();
  }
  return errno ? (LONG)errno : (LONG)ENETDOWN;
}

LONG
(gethostname)(STRPTR hostname, LONG size)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (localSocketBase) {
    return gethostname(hostname, size);
  }
  if (!hostname || size <= 0) {
    errno = EINVAL;
    return -1;
  }
  snprintf((char*)hostname, (size_t)size, "localhost");
  return 0;
}

ULONG
(gethostid)(void)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    return INADDR_LOOPBACK;
  }
  return gethostid();
}

LONG
(ObtainSocket)(LONG id, LONG domain, LONG type, LONG protocol)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return ObtainSocket(id, domain, type, protocol);
}

LONG
(ReleaseSocket)(LONG fd, LONG id)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return ReleaseSocket(fd, id);
}

LONG
(ReleaseCopyOfSocket)(LONG fd, LONG id)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return -1;
  }
  return ReleaseCopyOfSocket(fd, id);
}

/* Pure C IPv4 address conversion so profile locking works offline without
 * touching bsdsocket.library. */
ULONG
(inet_addr)(const UBYTE* cp)
{
  ULONG parts[4];
  int n = 0;
  const char* p = (const char*)cp;

  if (!p || !*p) {
    return (ULONG)INADDR_NONE;
  }
  for (;;) {
    char* end = NULL;
    unsigned long val;
    if (*p < '0' || *p > '9') {
      return (ULONG)INADDR_NONE;
    }
    val = strtoul(p, &end, 0);
    if (end == p) {
      return (ULONG)INADDR_NONE;
    }
    if (n >= 4) {
      return (ULONG)INADDR_NONE;
    }
    parts[n++] = (ULONG)val;
    if (*end == '.') {
      p = end + 1;
    } else if (*end == '\0') {
      break;
    } else {
      return (ULONG)INADDR_NONE;
    }
  }
  switch (n) {
    case 1:
      return parts[0];
    case 2:
      if (parts[0] > 0xff || parts[1] > 0xffffff) {
        return (ULONG)INADDR_NONE;
      }
      return (parts[0] << 24) | parts[1];
    case 3:
      if (parts[0] > 0xff || parts[1] > 0xff || parts[2] > 0xffff) {
        return (ULONG)INADDR_NONE;
      }
      return (parts[0] << 24) | (parts[1] << 16) | parts[2];
    case 4:
      if (parts[0] > 0xff || parts[1] > 0xff ||
          parts[2] > 0xff || parts[3] > 0xff) {
        return (ULONG)INADDR_NONE;
      }
      return (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
    default:
      return (ULONG)INADDR_NONE;
  }
}

char*
(Inet_NtoA)(ULONG s_addr)
{
  MorphOSSocketTLS* tls = MorphOSSocketGetTLS(1);
  char* buf = tls ? tls->ntoa_buf : sFallbackNtoA;
  snprintf(buf, 16, "%u.%u.%u.%u",
           (unsigned)((s_addr >> 24) & 0xff),
           (unsigned)((s_addr >> 16) & 0xff),
           (unsigned)((s_addr >> 8) & 0xff),
           (unsigned)(s_addr & 0xff));
  return buf;
}

struct hostent*
(gethostbyname)(const UBYTE* name)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    *__h_errno_location() = TRY_AGAIN;
    errno = ENETDOWN;
    return NULL;
  }
  return gethostbyname(name);
}

struct hostent*
(gethostbyaddr)(const UBYTE* addr, LONG len, LONG type)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    *__h_errno_location() = TRY_AGAIN;
    errno = ENETDOWN;
    return NULL;
  }
  return gethostbyaddr(addr, len, type);
}

struct netent*
(getnetbyname)(const UBYTE* name)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return NULL;
  }
  return getnetbyname(name);
}

struct netent*
(getnetbyaddr)(LONG net, LONG type)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return NULL;
  }
  return getnetbyaddr(net, type);
}

struct servent*
(getservbyname)(const UBYTE* name, const UBYTE* proto)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return NULL;
  }
  return getservbyname(name, proto);
}

struct servent*
(getservbyport)(LONG port, const UBYTE* proto)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return NULL;
  }
  return getservbyport(port, proto);
}

struct protoent*
(getprotobyname)(const UBYTE* name)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return NULL;
  }
  return getprotobyname(name);
}

struct protoent*
(getprotobynumber)(LONG proto)
{
  struct Library* localSocketBase = MorphOSGetSocketBase();
  if (!localSocketBase) {
    errno = ENETDOWN;
    return NULL;
  }
  return getprotobynumber(proto);
}

void
(vsyslog)(ULONG pri, const char* fmt, LONG* args)
{
  (void)pri;
  (void)fmt;
  (void)args;
}

void
(syslog)(ULONG pri, const char* fmt, ...)
{
  (void)pri;
  (void)fmt;
}

/*
 * libnix malloc is a single pool -- CreatePool(MEMF_SEM_PROTECTED, _MSTEP,
 * _MSTEP/2) on the first malloc, DeletePool at exit -- so every request of
 * _MSTEP/2 or more is its own Exec allocation, and the SDK ships _MSTEP as
 * 0x4000 (16 KiB puddles, 8 KiB threshold).  There is no API to reach the
 * pool, but _MSTEP is an ordinary initialised global in libc.a (_MSTEP.o,
 * referenced only by malloc.o and aligned_alloc.o), so this definition
 * replaces that object.  It is in the image's .data before the first malloc
 * can run, so the override has no ordering hazard.  See
 * dev/notes/runtime-layer-r44-2026-11-10 for the experiment and its
 * measurement; delete this definition to get the SDK's value back.
 */
unsigned int _MSTEP = 0x10000;

#endif /* XP_MORPHOS */
