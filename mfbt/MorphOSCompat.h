/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * MorphOS / libnix POSIX compat layer -- declarations.
 *
 * libnix (the C library selected by -noixemul) implements only a subset of
 * the POSIX API.  MorphOSCompat.c fills the holes so that the tree links;
 * that file documents the behaviour of each function and which ones are
 * deliberate stubs.  MORPHOS-COMPAT-INTEGRATION.md describes the wiring.
 *
 * This header is pulled in by mozilla-config.h and is therefore seen by
 * every translation unit, in C and in C++.  It must stay self-contained and
 * must never fight the libnix headers: where libnix already declares a
 * function (the mmap family in <sys/mman.h>, ioctl in <sys/ioctl.h>, ...)
 * the prototype below repeats the libnix signature unchanged.
 */

#ifndef mozilla_MorphOSCompat_h
#define mozilla_MorphOSCompat_h

#if defined(XP_MORPHOS)

#include <sys/types.h>    /* caddr_t, off_t, size_t, ssize_t, pid_t */
#include <sys/time.h>     /* struct timeval (needed by <sys/resource.h>) */
#include <sys/uio.h>      /* struct iovec */
#include <sys/signal.h>   /* struct sigaction, sigset_t */
#include <sys/resource.h> /* struct rlimit */
#include <sys/utsname.h>  /* struct utsname */
#include <stdarg.h>       /* va_list for the asprintf declarations */

/* alloca() lives in <alloca.h> here, not <stdlib.h> as on glibc. */
#include <alloca.h>

/* Note: libnix's <unistd.h> has a function-like `tell(x)` macro that collides
 * with js's TokenStream::tell().  It is neutralized in the SDK header itself
 * (dev/toolchain/patches/libnix-unistd-no-tell-macro.sh, under
 * MORPHOS_PORT_NO_LEGACY_MACROS) rather than here, because including
 * <unistd.h> from this header would drag exec/types.h and clib/<lib>_protos.h
 * (BYTE, close(), FindName, ...) into every translation unit. */

/* libnix implements these, but <stdio.h> only declares them with
 * _GNU_SOURCE/_BSD_SOURCE defined. */
#ifdef __cplusplus
extern "C" {
#endif
int asprintf(char** strp, const char* fmt, ...);
int vasprintf(char** strp, const char* fmt, va_list ap);

/* strerror_r(): libnix has only the non-reentrant strerror().  This is the
 * XSI form -- writes the message into buf, returns 0 or an error number --
 * which is the variant the tree's consumers (media/ffvpx, db/sqlite3)
 * compile against; nothing here uses the GNU char*-returning form. */
int strerror_r(int errnum, char* buf, size_t buflen);
#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
extern "C" {
#endif

/*
 * sysconf() names.  libnix declares sysconf() but ships no _SC_* constants;
 * the numbers are the glibc ones so that code that stores or prints them
 * keeps a familiar meaning.  sysconf() implements only these (plus
 * _SC_PAGE_SIZE, an alias of _SC_PAGESIZE); every other name fails with
 * EINVAL.
 */
#ifndef _SC_CLK_TCK
#define _SC_CLK_TCK 2 /* clock ticks per second */
#endif
#ifndef _SC_OPEN_MAX
#define _SC_OPEN_MAX 4 /* max open files per process */
#endif
#ifndef _SC_PAGESIZE
#define _SC_PAGESIZE 30 /* page size in bytes */
#endif
#ifndef _SC_PAGE_SIZE
#define _SC_PAGE_SIZE _SC_PAGESIZE
#endif
#ifndef _SC_NPROCESSORS_CONF
#define _SC_NPROCESSORS_CONF 83 /* configured processors */
#endif
#ifndef _SC_NPROCESSORS_ONLN
#define _SC_NPROCESSORS_ONLN 84 /* online processors */
#endif

/*
 * The two size/limit queries themselves.  libnix declares these in
 * <unistd.h>; the prototypes are repeated with the same signatures.
 */
long sysconf(int name);
int getpagesize(void);

/*
 * Memory mapping.  The prototypes match libnix's <sys/mman.h>: mmap() takes
 * and returns caddr_t, msync() has no flags argument.  The shim implements
 * anonymous allocations and private file-backed copies, and
 * mprotect()/madvise()/msync() succeed without doing anything -- MorphOS has
 * no user-visible page protection.
 *
 * PROT_*, MAP_* and MADV_* come from <sys/mman.h>, which callers of these
 * functions include anyway.
 */
#ifndef MAP_FAILED
#define MAP_FAILED ((void*)-1)
#endif

caddr_t mmap(caddr_t addr, size_t len, int prot, int flags, int fd,
             off_t offset);
/* Native aligned anonymous allocation; mmap failure convention, munmap release. */
caddr_t MorphOSMapAlignedMemory(size_t len, size_t alignment);
int munmap(caddr_t addr, size_t len);
int mprotect(caddr_t addr, size_t len, int prot);
int madvise(caddr_t addr, size_t len, int advice);
int msync(caddr_t addr, size_t len);

/*
 * Positioned and vector I/O.  pread()/pwrite() are emulated with
 * lseek()+read()/write() under one global lock; readv()/writev() simply
 * loop (libnix's <sys/uio.h> declares them with "int" counts, repeated
 * here).  fsync() is a documented no-op: libnix exposes no fd -> BPTR path.
 */
int fsync(int fd);
ssize_t pread(int fd, void* buf, size_t count, off_t offset);
ssize_t pwrite(int fd, const void* buf, size_t count, off_t offset);
int readv(int fd, const struct iovec* iov, int iovcnt);
int writev(int fd, const struct iovec* iov, int iovcnt);

/*
 * utimes() and readlink(): libnix declares both (<sys/time.h>, <unistd.h>)
 * but implements neither.  utimes() succeeds without setting anything;
 * readlink() always fails with ENOSYS because MorphOS has no symbolic links.
 * The .c documents the consequences for the callers.
 */
int utimes(const char* path, const struct timeval* tv);
int readlink(const char* path, char* buf, int bufsiz);

/*
 * realpath(): libnix defines none (verified with nm over every SDK archive).
 * The shim locks the name with dos.library and asks NameFromLock() for the
 * canonical DOS path, which resolves assigns and ".."/"." components.  The
 * file must exist, as POSIX requires; there are no symbolic links.  If
 * `resolved` is NULL the result is malloc()ed.
 */
char* realpath(const char* path, char* resolved);

/*
 * valloc(): no libnix implementation.  POSIX wants page alignment, but the
 * only consumer in the tree is moz_xvalloc(), whose result is released with
 * plain free(); libnix's malloc does not page-align.  Returning malloc()
 * memory keeps that free() valid, and no caller in the tree depends on the
 * alignment (checked 2026-10-16).
 */
void* valloc(size_t size);

/*
 * Terminal attributes.  libnix has neither, and the only consumer is NSS's
 * certutil password prompt (echo suppression).  Both succeed without doing
 * anything, so the prompt echoes -- acceptable for a command-line tool.
 */
struct termios;
int tcgetattr(int fd, struct termios* termios_p);
int tcsetattr(int fd, int optional_actions, const struct termios* termios_p);

/*
 * flock(): LOCK_SH/LOCK_EX/LOCK_NB/LOCK_UN.  The numeric values come from
 * libnix's <sys/fcntl.h> and are repeated here for self-containedness.  The
 * shim arbitrates between fds of this process only; it cannot exclude
 * another process (see the .c).
 */
#ifndef LOCK_SH
#define LOCK_SH 0x01
#endif
#ifndef LOCK_EX
#define LOCK_EX 0x02
#endif
#ifndef LOCK_NB
#define LOCK_NB 0x04
#endif
#ifndef LOCK_UN
#define LOCK_UN 0x08
#endif

int flock(int fd, int op);

/*
 * ioctl(): only FIONBIO and FIONREAD, only on socket fds.  They are
 * forwarded to bsdsocket.library's IoctlSocket(); everything else fails
 * with ENOTTY.
 */
int ioctl(int fd, unsigned long request, ...);

/*
 * Signals.  MorphOS has no POSIX signal layer; sigaction()/sigprocmask()
 * succeed but do nothing, and the "previous action" they report is
 * SIG_DFL/empty.  sigemptyset()/sigaddset() (the rest of the family is
 * still missing) at least build correct sigsets: libnix's sigset_t is a
 * plain "unsigned int" bitset where bit N-1 means signal N.
 */
int sigaction(int sig, const struct sigaction* act, struct sigaction* oact);
int sigprocmask(int how, const sigset_t* set, sigset_t* oldset);
int sigemptyset(sigset_t* set);
int sigaddset(sigset_t* set, int signo);

/* Resource limits: fixed pretend values (NOFILE 256, STACK 16 MiB, else 0). */
int getrlimit(int resource, struct rlimit* rlp);
int setrlimit(int resource, const struct rlimit* rlp);

/*
 * The process environment is the DOS environment, and there is no vector
 * of it to expose: environ is a static single-NULL-element array, so code
 * that walks it sees an empty environment.  putenv()/setenv()/unsetenv()
 * (none of which libnix implements) write process-local DOS variables and
 * therefore agree with libnix's getenv(); see the .c for the exact
 * semantics and how they differ from POSIX (values are copied, only local
 * variables are touched, and the local/global DOS levels can shadow each
 * other).
 */
extern char** environ;
int putenv(const char* string);
int setenv(const char* name, const char* value, int overwrite);
void unsetenv(const char* name);

/*
 * uname() -- fixed identity, nodename from the DOS HOSTNAME variable (see
 * the .c for the values and caveats).  The prototype is not repeated here:
 * it lives in <sys/utsname.h> (included above), which libnix does not wrap
 * in __BEGIN_DECLS -- in C++ it therefore declares uname() with C++
 * linkage, so the .c also emits the mangled name as an alias of the C
 * symbol.
 */

/*
 * No process spawning: fork()/execve()/execv()/waitpid() fail with ENOSYS,
 * as does kill() except for the existence probes kill(0, 0) and
 * kill(getpid(), 0), which succeed.  execv() is execve() with environ (the
 * empty static array above), so it links but cannot run.
 */
pid_t fork(void);
int execve(const char* path, char* const argv[], char* const envp[]);
int execv(const char* path, char* const argv[]);
pid_t waitpid(pid_t pid, int* status, int options);
int kill(pid_t pid, int sig);

/*
 * pipe() and socketpair() are emulated with a connected pair of TCP
 * sockets on the loopback address: bsdsocket.library has no AF_UNIX and no
 * other way to produce connected descriptors.  The descriptors are
 * bsdsocket descriptors, not libnix file descriptors -- drive them with
 * recv()/send()/CloseSocket()/ioctl()/select(), not with libnix
 * read()/write()/close().  The .c spells out the caveats, including the
 * in-tree pipe consumers that would need those calls routed through the
 * socket API before pipes work at runtime.
 */
int pipe(int* fds);
int socketpair(int domain, int type, int protocol, int sv[2]);

/*
 * poll() over select()/WaitSelect(); the .c explains the semantics and the
 * weak-symbol arrangement that lets NSPR's own poll() win at link time.
 *
 * NSPR is built with -D_PR_PTHREADS and its private headers already define
 * struct pollfd, the POLL* values and poll() for those translation units;
 * defining them a second time would be a redefinition, so this block steps
 * aside there.
 */
#if !defined(_PR_PTHREADS)
typedef unsigned long nfds_t;
struct pollfd {
  int fd;
  short events;
  short revents;
};
#ifndef POLLIN
#define POLLIN 0x0001
#endif
#ifndef POLLPRI
#define POLLPRI 0x0002
#endif
#ifndef POLLOUT
#define POLLOUT 0x0004
#endif
#ifndef POLLERR
#define POLLERR 0x0008
#endif
#ifndef POLLHUP
#define POLLHUP 0x0010
#endif
#ifndef POLLNVAL
#define POLLNVAL 0x0020
#endif
#ifndef POLLRDNORM
#define POLLRDNORM 0x0040
#endif
#ifndef POLLWRNORM
#define POLLWRNORM POLLOUT
#endif
#ifndef POLLRDBAND
#define POLLRDBAND 0x0080
#endif
#ifndef POLLWRBAND
#define POLLWRBAND 0x0100
#endif
#ifndef POLLNORM
#define POLLNORM POLLRDNORM
#endif

int poll(struct pollfd* fds, nfds_t nfds, int timeout);
#endif /* !_PR_PTHREADS */

/* libnix defines no socklen_t at all; its socket prototypes take
 * LONG * address lengths, so the type is long. */
#ifndef _SOCKLEN_T_DECLARED
typedef long socklen_t;
#  define _SOCKLEN_T_DECLARED
#endif

/* IPv6 fallbacks: libnix's netinet/in.h and sys/socket.h have no IPv6
 * declarations at all.  IPv6 is not functional in the port yet; these
 * exist so IPv4 code and serializers that mention the family compile.
 * The value follows BSD convention (AF_INET6 == 10). */
#ifndef AF_INET6
#  define AF_INET6 10
#endif
#ifndef PF_INET6
#  define PF_INET6 AF_INET6
#endif

/* IPv6 addresses.  struct in6_addr keeps the BSD layout (16 bytes, s6_addr)
 * so that the netwerk serialisers round-trip; there is no IPv6 on the libnix
 * socket layer, but the text conversions are reached by live code, so both
 * are real implementations (see MorphOSCompat.c). */
#ifndef INET6_ADDRSTRLEN
#  define INET6_ADDRSTRLEN 46
#endif
struct in6_addr {
  unsigned char s6_addr[16];
};

const char* inet_ntop(int af, const void* src, char* dst, socklen_t size);
int inet_pton(int af, const char* src, void* dst);

/* Ancillary-data macros: libnix's <sys/socket.h> lacks CMSG_SPACE() and
 * CMSG_LEN(), and its CMSG_NXTHDR() expands ALIGN(), which only exists
 * after <sys/param.h>.  Define ALIGN exactly as <machine/_param.h> does
 * (benign redefinition) and the missing macros on top of it. */
#ifndef CMSG_SPACE
#  define CMSG_ALIGN(l) (((l) + (sizeof(int) - 1)) & ~(sizeof(int) - 1))
#  define CMSG_SPACE(l) (CMSG_ALIGN(sizeof(struct cmsghdr)) + CMSG_ALIGN(l))
#  define CMSG_LEN(l)   (CMSG_ALIGN(sizeof(struct cmsghdr)) + (l))
#endif
#ifndef ALIGN
#  define ALIGN(p) (((u_int)(p) + (sizeof(int) - 1)) &~ (sizeof(int) - 1))
#endif

/* Feature macro: libnix implements clock_gettime(CLOCK_MONOTONIC) but
 * does not advertise it in <unistd.h>. */
#ifndef _POSIX_MONOTONIC_CLOCK
#  define _POSIX_MONOTONIC_CLOCK 200809L
#endif

/* sysconf() names answered from exec.library AvailMem(): total and
 * available physical memory, in pages. */
#ifndef _SC_PHYS_PAGES
#  define _SC_PHYS_PAGES 85
#endif
#ifndef _SC_AVPHYS_PAGES
#  define _SC_AVPHYS_PAGES 86
#endif

/* Record locking: libnix's fcntl() implements the descriptor-flag commands
 * but not F_GETLK/F_SETLK/F_SETLKW (its header even guards the constants
 * behind RECORD_LOCKING_NOT_IMPLEMENTED, re-enabled for this port).  The
 * whole tree is compiled with -Dfcntl=MorphOS_fcntl (old-configure.in), so
 * every fcntl() call lands in the compat layer: the locking commands are
 * implemented over exact dos.library acquisitions (process-local byte ranges
 * when the handler has no record packets), everything else
 * is forwarded to libnix's real fcntl().  lockf() below stays implemented
 * over the compat flock() (whole-file, process-cooperative) because none of
 * its callers need byte ranges.
 *
 * The wrapper, not the libc symbol, is renamed on purpose: libnix keeps
 * open(), close(), dup() and fcntl() in one archive member (open.o), so
 * defining fcntl() here would be a duplicate definition in the final link. */
int MorphOS_fcntl(int fd, int cmd, ...);
/* close() that drops the descriptor's fcntl() records under the record lock,
 * so a concurrent fcntl() never uses a DOS handle being closed. SQLite's
 * "close" syscall; other fcntl-locking callers close on their locking thread. */
int MorphOS_close(int fd);
#ifndef F_ULOCK
#  define F_ULOCK 0
#  define F_LOCK  1
#  define F_TLOCK 2
#  define F_TEST  3
#endif
int lockf(int fd, int cmd, off_t len);

/* libnix has no mkdtemp(). */
char* mkdtemp(char* template_name);

/*
 * MorphOSTrace(): the port's trace-to-RAM helper (gMorphOSTrace starts with
 * "MOSTRACE:"; read it from a guest RAM dump).  See MorphOSCompat.c.
 */
void MorphOSTrace(const char* fmt, ...);
void MorphOSInputTrace(const char* fmt, ...);
/*
 * MorphOSTraceFile(): MorphOSTrace plus one line appended to aFile ("a" mode,
 * flushed).  aFile is either a full DOS path (any ':' keeps it verbatim) or a
 * bare file name, which MorphOSLogPath() places in the diagnostic directory.
 * The ring stops accepting writes once it fills, and a GUI process may not
 * survive to be interrogated, so a decision that has to be read back afterwards
 * goes to a file as well.  See the overlay trace sink in
 * widget/morphos/nsWindow.cpp.
 */
void MorphOSTraceFile(const char* aFile, const char* fmt, ...);

/*
 * MorphOSLogPath(): fills aPath with the location of a diagnostic file.  aName
 * is a bare file name; the directory is $MOZ_MORPHOS_LOG_DIR when set (a
 * drawer on a writable disk, for a launcher that runs from a read-only CD),
 * otherwise PROGDIR:.  RAM: is not a candidate: these files are read after the
 * process is gone, and on a 2 GB machine they compete with the browser heap.
 */
void MorphOSLogPath(const char* aName, char* aPath, size_t aSize);

/*
 * Cross-task wakeup for the pollable events.  bsdsocket descriptors are
 * per-task, so the transport thread is woken with an exec signal instead of
 * a pipe write; select() waits on the bit when called from that task.
 * MorphOSWakeInstall() runs on the transport thread (once per thread
 * lifetime; a fresh bit is allocated if the owner task changed) and reports
 * -1 if no signal bit is available (the caller must then leave the event
 * invalid so the transport falls back to its timed poll);
 * MorphOSWakeUninstall() runs on that thread before it exits.
 */
void MorphOSMark(const char* fmt, ...);
void MorphOSStage(unsigned int stage, unsigned int arg);
/* JIT bring-up watchdog: samples the main task's saved PC/LR and stack
 * history into the MorphOSTrace buffer.  Temporary diagnostic. */
void MorphOSStartWatchdog(void);

#define MORPHOS_STAGE_WRAPPER   1
#define MORPHOS_STAGE_LK_ENTER  2
#define MORPHOS_STAGE_LK_ALLOC  3
#define MORPHOS_STAGE_LK_COPY   4
#define MORPHOS_STAGE_LK_LINK   5
#define MORPHOS_STAGE_AFC_FLUSH 6
#define MORPHOS_STAGE_WRAPPERS_DONE 7
#define MORPHOS_STAGE_LAZY_DONE 8
#define MORPHOS_STAGE_INIT_DONE 9
#define MORPHOS_STAGE_WRAPPER_RET 10

int MorphOSWakeInstall(void);
void MorphOSWakeUninstall(void);
void MorphOSWakeSignal(void);

/* Declared by POSIX and implemented by libnix's libpthread.a, but not
 * declared in its <pthread.h>; declared here so LockImpl compiles. */
struct pthread_mutexattr;
int pthread_mutexattr_setprotocol(struct pthread_mutexattr* attr, int protocol);

/* libnix condition variables have no selectable clock attribute; accept
 * and ignore the request (see MORPHOS-COMPAT-INTEGRATION.md for the
 * timed-wait clock caveat). */
struct pthread_condattr;
int pthread_condattr_setclock(struct pthread_condattr* attr, clockid_t clock_id);

/* Call after a libnix primitive (open(), mkdir()) failed: replaces an
 * unusable errno (-1, or a generic EIO) with the translation of dos.library's
 * current error, so nsLocalFile reports the real NS_ERROR_FILE_*.  A usable
 * errno set by libnix is left alone. */
void MorphOSFixErrnoAfterFailure(void);

/* Sets pr_WindowPtr = -1 for the calling process, so dos.library fails a call
 * instead of raising an error requester ("Please insert volume ...") that
 * blocks the task; threads created afterwards inherit it.  Call first thing
 * in main().  Only with MOZ_MORPHOS_DOS_REQUESTERS=0; without it
 * the requesters stay, as before this existed. */
void MorphOSSuppressDosRequesters(void);

/* Path guard for the file entry points; does nothing (returns 1) unless
 * MOZ_MORPHOS_PATH_GUARD=1.  Returns 0 with errno = ENOENT when the volume
 * part of aPath (the bytes before the first ':') cannot be a DOS name: a byte
 * below 0x20, 0x7f, '/', or more than 107 bytes; one "refused" line in
 * bluefox-paths.log (bytes, task, return addresses; 10 per run).  NULL and
 * relative paths pass.  It asks DOS nothing.  aWhat names the entry point. */
int MorphOSPathIsSafe(const char* aPath, const char* aWhat);
/* Call right after a file call on aPath failed: logs one "unknown" line per
 * volume name when IoErr() is ERROR_DEVICE_NOT_MOUNTED (10 per run). */
void MorphOSPathFailed(const char* aPath, const char* aWhat);
/* 1 when MOZ_MORPHOS_PATH_GUARD=1 was set at start. */
extern volatile int gMorphOSPathGuardOn;
int MorphOSPathGuardEnabled(void);
/* 0 (errno ENOENT, one "refused" line) for an environment variable name that
 * contains a ':' and would therefore be opened as a path. */
int MorphOSEnvNameIsSafe(const char* aName, const char* aWhat);
/* Puts back the pr_WindowPtr that MorphOSSuppressDosRequesters() replaced;
 * runs by itself at exit. */
void MorphOSRestoreDosRequesters(void);

/* Shows a native Intuition error requester unless MOZ_MORPHOS_DOS_REQUESTERS=0.
 * Opens dos.library and intuition.library locally so it is safe before libauto
 * runs and does not pull IntuitionBase into executables that only link mfbt. */
void MorphOSShowErrorRequester(const char* aTitle, const char* aMessage);

/* Can this process create, replace or delete this path?  libnix's access(W_OK)
 * is not that test: it locks with ACCESS_READ and looks only at the object's
 * owner protection bits, so everything on a write-protected volume (a CD, an
 * ISO-mounted package) is reported writable even though writes fail with
 * ERROR_WRITE_PROTECTED.  dos.library reports both facts that decide it, the
 * volume state in InfoData.id_DiskState and the drawer's FIBF_WRITE.
 * Returns 1 writable, 0 not writable, -1 if the path cannot be examined. */
int MorphOSPathIsWritable(const char* path);

/* True when dos.library can Lock(ACCESS_READ) this path (avoids libnix
 * access(F_OK)'s AllocDosObject + Examine + FreeDosObject overhead). */
int MorphOSPathExists(const char* path);

/* Existence probe with pr_WindowPtr suppressed so speculative AmigaDOS paths
 * (e.g. URL bar fixup) never raise a "Please insert volume" requester. */
int MorphOSLocalPathExists(const char* aPath);

/* Existence probe and canonical path resolution with pr_WindowPtr suppressed
 * so speculative AmigaDOS paths (e.g. CLI/ARexx URLs) never raise a "Please
 * insert volume" requester.  Returns 1 on success (aOut filled), 0 otherwise. */
int MorphOSResolveExistingPath(const char* aPath, char* aOut, size_t aOutSize);

/* True when dos.library sees this path as an existing directory.  mkdir()
 * cannot distinguish "already there" from "refused" on a write-protected
 * volume: the failure is ERROR_WRITE_PROTECTED, not ERROR_OBJECT_EXISTS. */
int MorphOSPathIsDirectory(const char* path);

/* Does this getenv() value mean the flag is on?  An ENV: text variable is a
 * file whose lines end with '\n', and libnix's getenv() (GVF_BINARY_VAR)
 * returns that terminator as part of the value, so "1\n" would fail a plain
 * strcmp(value, "1").  Trailing whitespace is ignored, nothing else is:
 * "1", "1\n", "1\r\n" and "1 " are on; "10", " 1", "0" and NULL are off.
 * Pass the cached getenv() pointer, not the name: libnix's getenv() allocates
 * a fresh buffer on every call and never caches one. */
int MorphOSEnvValueIsOne(const char* value);

/* The complement, for gates whose default is ON: "0" (trimmed the same way)
 * turns the feature off, unset or anything else leaves it on. */
int MorphOSEnvValueIsZero(const char* value);

/* Should the Skia GPU window lane be attempted?  The user switch is the bool
 * pref morphos.gpu.acceleration (on by default); MOZ_MORPHOS_SKIA_GPU is the
 * tester override and wins in both directions: "1" on, "0" off, anything else
 * (or unset) leaves the pref in charge.  This only answers what was asked for:
 * the admission self-tests in WindowGPUMorphOS still fall back to software on
 * any driver that is not the R300-R500 TinyGL renderer. */
int MorphOSGPULaneRequested(int aPrefEnabled, const char* aEnvValue);

/* Thread names: libpthread.a implements both, but libnix's <pthread.h>
 * declares neither (same situation as pthread_mutexattr_setprotocol above),
 * so the prototypes live here.  libnix's pthread_t is `unsigned int`, which
 * is why the type is spelled out instead of including that header.  Do not
 * define them in MorphOSCompat.c: that collides with libpthread.a. */
int pthread_setname_np(unsigned int thread, const char* name);
int pthread_getname_np(unsigned int thread, char* name, size_t len);

/* libnix declares this only under _GNU_SOURCE, but libpthread.a exports
 * it; it is the relative-time wait every MorphOS condition-variable
 * consumer uses. */
struct pthread_cond;
struct pthread_mutex;
struct timespec;
int pthread_cond_timedwait_relative_np(struct pthread_cond* cond,
                                       struct pthread_mutex* mutex,
                                       const struct timespec* reltime);

#ifdef __cplusplus
}
#endif

#endif /* XP_MORPHOS */

#endif /* mozilla_MorphOSCompat_h */
