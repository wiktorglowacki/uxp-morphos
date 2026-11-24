#!/usr/bin/env python3
"""Run actual MorphOS C against DOS mocks, including POSIX process/file ownership."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / 'MorphOSCompat.c').read_text()
def section(start, end):
    return source[source.index(start):source.index(end, source.index(start))]

mapping = section('#define MORPHOS_MMAP_SLOTS', '/*\n * mprotect()')
mapping = mapping.replace('\nmmap(', '\ntest_mmap(').replace('\nmunmap(', '\ntest_munmap(')
records = section('typedef struct MorphOSRecord {', 'int\nMorphOS_fcntl')
records = records.replace('fstat(', 'test_fstat(').replace('calloc(', 'record_calloc(')
closer = section('int\nMorphOS_close(', '/*\n * ioctl()')
assert closer.count('  result = close(fd);') == 1
closer = closer.replace('  result = close(fd);', '  result = test_close(fd);')
envone = section('int\nMorphOSEnvValueIsOne(', '/* Pref/env precedence for the GPU lane.')
guard = section('static struct Process* sRequesterProcess;', '/*\n * The input trace has a buffer')
realpath = section('char*\nrealpath(', '/*\n * valloc()').replace('\nrealpath(', '\ntest_realpath(')
mkdtemp_src = section('char*\nmkdtemp(', '/*\n * pthread_mutexattr_setpshared()').replace('\nmkdtemp(', '\ntest_mkdtemp(').replace('mkdir(', 'test_mkdir(')
vswprintf_src = section('int\nvswprintf(', '/*\n * tzname[]/tzset()').replace('\nvswprintf(', '\ntest_vswprintf(')
ipv6_src = section('static int\nHexVal(', 'static void\nFormatIPv6(')
prelude = r'''
#define _DEFAULT_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uintptr_t BPTR;
typedef char* STRPTR;
typedef const char* CONST_STRPTR;
typedef void* APTR;
#define MEMF_ANY 0
#define MEMF_CLEAR 0
#define MORPHOS_PAGE_SIZE 4096
#define ERROR_ACTION_NOT_KNOWN 209
#define ERROR_NOT_IMPLEMENTED 236
#define ERROR_BAD_NUMBER 115
#define ERROR_LOCK_COLLISION 241
#define ERROR_LOCK_TIMEOUT 242
#define ERROR_LINE_TOO_LONG 120
#define ACCESS_READ 0
#define REC_EXCLUSIVE_IMMED 1
#define REC_SHARED_IMMED 3
static int frees, supported, dos_error, lock_calls, fail_lock_at, fail_unlock_at;
static int unlock_calls, fstat_calls, name_result = -1;
static int record_allocations;
static __attribute__((unused)) void* record_calloc(size_t count, size_t size) {
  record_allocations++; return calloc(count, size);
}
static int files[32];
struct NativeLock { BPTR fh; ULONG start, length, mode; };
static struct NativeLock locks[1024];
static int nlocks;
static void* AllocVec(ULONG n, ULONG flags) { (void)flags; return calloc(1,n); }
static void* MorphOSNativeAllocVecAligned(ULONG n, ULONG flags, ULONG alignment) {
  void* p = NULL; (void)flags;
  if (posix_memalign(&p, alignment, n)) return NULL;
  memset(p, 0, n); return p;
}
static void FreeVec(void* p) { frees++; free(p); }
static void MorphOSTrace(const char* fmt, ...) { (void)fmt; }
void MorphOSAllocTraceNote(void* p, size_t n) { (void)p; (void)n; }
void MorphOSAllocTraceForget(void* p) { (void)p; }
static int MorphOSErrnoFromIoErr(LONG e) { return e == 205 ? ENOENT : EIO; }
static BPTR __get_handle(int fd) { return fd>=0 && fd<32 && files[fd] ? fd+100 : 0; }
static int test_mkdir(const char* path, mode_t mode) { (void)path; (void)mode; return 0; }
static int test_fstat(int fd, struct stat* st) {
  fstat_calls++;
  if(!__get_handle(fd)) { errno=EBADF; return -1; }
  memset(st,0,sizeof(*st)); st->st_dev=1; st->st_ino=files[fd]; st->st_size=10000; return 0;
}
/* libnix close(): DOS Close() releases the handle's records; a failing
 * Close() still frees the slot. */
static int fail_close;
static int test_close(int fd) {
  int i;
  if(fd<0 || fd>=32 || !files[fd]) { errno=EBADF; return -1; }
  for(i=0;i<nlocks;) {
    if(locks[i].fh==(BPTR)(fd+100)) memmove(&locks[i],&locks[i+1],(--nlocks-i)*sizeof(*locks));
    else i++;
  }
  files[fd]=0;
  if(fail_close) { errno=EIO; return -1; }
  return 0;
}
static LONG IoErr(void) { return dos_error; }
static LONG LockRecord(BPTR fh, ULONG start, ULONG length, ULONG mode, ULONG timeout) {
  int i; (void)timeout; lock_calls++;
  if(!supported) { dos_error=ERROR_ACTION_NOT_KNOWN; return 0; }
  if(lock_calls==fail_lock_at) { dos_error=ERROR_LOCK_COLLISION; return 0; }
  for(i=0;i<nlocks;i++) {
    struct NativeLock* r=&locks[i];
    if(r->fh!=fh && files[r->fh-100]==files[fh-100] &&
       r->start<(uint64_t)start+length && start<(uint64_t)r->start+r->length &&
       (mode==REC_EXCLUSIVE_IMMED || r->mode==REC_EXCLUSIVE_IMMED)) {
      dos_error=ERROR_LOCK_COLLISION; return 0;
    }
  }
  assert(nlocks<1024); locks[nlocks++]=(struct NativeLock){fh,start,length,mode}; return -1;
}
static LONG UnLockRecord(BPTR fh, ULONG start, ULONG length) {
  int i; unlock_calls++;
  if(unlock_calls==fail_unlock_at) { dos_error=243; return 0; }
  for(i=0;i<nlocks;i++) {
    if(locks[i].fh==fh && locks[i].start==start && locks[i].length==length) {
      memmove(&locks[i],&locks[i+1],(--nlocks-i)*sizeof(*locks)); return -1;
    }
  }
  dos_error=240; return 0;
}
static BPTR Lock(STRPTR p, LONG mode) { (void)mode; dos_error=205; return strcmp(p,"missing") ? 1 : 0; }
static LONG NameFromLock(BPTR lock, char* dest, LONG length) {
  (void)lock; assert(length>30); strcpy(dest,"System:canonical/file");
  dos_error=ERROR_LINE_TOO_LONG; return name_result;
}
static void UnLock(BPTR lock) { (void)lock; }
/* Path guard: one process, a DosList that knows Work and System, and a log
 * writer that behaves like the wrapped fopen() (it asks the guard again). */
#define NT_PROCESS 13
#define LDF_READ 1
#define LDF_DEVICES 4
#define LDF_VOLUMES 8
#define LDF_ASSIGNS 16
struct Node { unsigned char ln_Type; char* ln_Name; };
struct Task { struct Node tc_Node; };
struct Process { struct Task pr_Task; APTR pr_WindowPtr; };
struct DosList { int unused; };
static struct Process process = { { { NT_PROCESS, "host" } }, 0 };
static struct Task* FindTask(void* name) { (void)name; return &process.pr_Task; }
static int guard_lines, guard_nested;
static char guard_log[64][512];
#define ERROR_DEVICE_NOT_MOUNTED 218
static int delays; /* the guard must never wait: nothing here may call Delay() */
static void SetIoErr(LONG e) { dos_error = e; }
int MorphOSPathIsSafe(const char* path, const char* what);
static void MorphOSTraceFile(const char* file, const char* fmt, ...) {
  va_list ap;
  if (strcmp(file, "bluefox-paths.log")) return; /* the mmap section's log */
  assert(!guard_nested++);                 /* one writer at a time */
  assert(!MorphOSPathIsSafe("\x01\x02:bluefox-paths.log", "fopen") && errno == ENOENT);
  dos_error = 205; /* the log's own file calls change IoErr() */
  assert(guard_lines < 64);
  va_start(ap, fmt); vsnprintf(guard_log[guard_lines++], 512, fmt, ap); va_end(ap);
  guard_nested--;
}
'''
checks = r'''
static void reset(int native) {
  memset(sRecords,0,sizeof(sRecords)); memset(sFdInfo,0,sizeof(sFdInfo));
  memset(files,0,sizeof(files));
  files[3]=files[4]=files[6]=1; files[5]=2; supported=native; nlocks=0;
  lock_calls=unlock_calls=fstat_calls=fail_lock_at=fail_unlock_at=0;
}
static int request(int fd,int cmd,int type,off_t start,off_t length) {
  struct flock fl={0}; fl.l_type=type; fl.l_whence=SEEK_SET;
  fl.l_start=start; fl.l_len=length; return RecordFcntl(fd,cmd,&fl);
}
static int held(int fd,off_t start,off_t length,int type) {
  int i; for(i=0;i<MORPHOS_RECORD_SLOTS;i++)
    if(sRecords[i].used && sRecords[i].fd==fd && sRecords[i].start==start &&
       sRecords[i].length==length && sRecords[i].type==type) return 1;
  return 0;
}
static int count(void) {
  int i,n=0; for(i=0;i<MORPHOS_RECORD_SLOTS;i++) n+=sRecords[i].used; return n;
}
static void* waiting_lock(void* ignored) {
  (void)ignored; assert(!request(4,F_SETLKW,F_WRLCK,10,20)); return 0;
}
struct RecordStress { int fd; off_t start; };
static void* stress_guard(void* raw) {
  (void)raw;
  for (int i=0;i<200;i++) assert(!MorphOSPathIsSafe("\x7f\x80garbage:x","stat"));
  return 0;
}
static void check_guard(void) {
  char longname[112]; int i; pthread_t threads[4];
  /* off (the default): nothing is refused, logged or counted */
  assert(!MorphOSPathGuardEnabled());
  assert(MorphOSPathIsSafe("\x05:x","open")==1 && MorphOSEnvNameIsSafe("Work:x","getenv")==1);
  dos_error=ERROR_DEVICE_NOT_MOUNTED; MorphOSPathFailed("Nowhere:x","open");
  assert(guard_lines==0 && sPathGuardCalls==0);
  setenv("MOZ_MORPHOS_PATH_GUARD","1",1); MorphOSSuppressDosRequesters();
  unsetenv("MOZ_MORPHOS_PATH_GUARD");
  assert(MorphOSPathGuardEnabled() && process.pr_WindowPtr==0); /* the two switches are independent */
  /* nothing to look at: no line */
  assert(MorphOSPathIsSafe(NULL,"t") && MorphOSPathIsSafe("","t"));
  assert(MorphOSPathIsSafe("relative/dir/file","t") && MorphOSPathIsSafe(":root","t"));
  assert(MorphOSPathIsSafe("Work:x","open") && MorphOSPathIsSafe("PROGDIR:omni.ja","open"));
  /* well-formed: always passed, whatever DOS knows; nothing is asked or logged before the call */
  errno=0; assert(MorphOSPathIsSafe(".K8:","open")==1 && errno==0 && guard_lines==0);
  memset(longname,'v',107); strcpy(longname+107,":x");
  assert(MorphOSPathIsSafe(longname,"open")==1 && guard_lines==0);
  assert(MorphOSPathIsSafe("a\x9f:x","t")==1 && MorphOSPathIsSafe("\xd0\x94\xd0\xb8\xd1\x81\xd0\xba:x","t")==1);
  /* after the call failed: only "volume not known" is logged, with errno and IoErr untouched */
  dos_error=205; errno=2; MorphOSPathFailed(".K8:","open"); assert(guard_lines==0);
  dos_error=ERROR_DEVICE_NOT_MOUNTED; MorphOSPathFailed("relative/x","open"); MorphOSPathFailed(NULL,"open");
  assert(guard_lines==0);
  MorphOSPathFailed(".K8:","open");
  assert(guard_lines==1 && errno==2 && dos_error==ERROR_DEVICE_NOT_MOUNTED);
  assert(strstr(guard_log[0],"dos-guard: open unknown task=") && strstr(guard_log[0],"\"host\""));
  assert(strstr(guard_log[0],"bytes=2e 4b 38 3a 00 frames="));
  /* cannot be a DOS name: refused, logged with its bytes */
  errno=0; assert(MorphOSPathIsSafe("B!\x03\x08*\x11\x12" "0:\x9a","stat")==0 && errno==ENOENT);
  assert(guard_lines==2 && strstr(guard_log[1],"dos-guard: stat refused"));
  assert(strstr(guard_log[1],"bytes=42 21 03 08 2a 11 12 30 3a 9a 00 frames="));
  assert(!MorphOSPathIsSafe("dir/file:x","t") && !MorphOSPathIsSafe("a\x7f:x","t"));
  memset(longname,'v',108); strcpy(longname+108,":x");
  assert(!MorphOSPathIsSafe(longname,"t"));
  /* D3: one unknown name is logged once and leaves the budget to the next name */
  memset((void*)sPathGuardLines,0,sizeof(sPathGuardLines)); guard_lines=0;
  memset((void*)sPathGuardUnknown,0,sizeof(sPathGuardUnknown));
  dos_error=ERROR_DEVICE_NOT_MOUNTED;
  for(i=0;i<30;i++) MorphOSPathFailed("Nowhere:x","open");
  MorphOSPathFailed("NOWHERE:other","stat");
  assert(guard_lines==1);
  MorphOSPathFailed(".K8:","open"); assert(guard_lines==2);
  /* budgets are separate: 10 distinct unknown names, then 10 refused */
  for(i=0;i<30;i++) { char n[16]; snprintf(n,sizeof n,"Vol%d:x",i); MorphOSPathFailed(n,"open"); }
  assert(guard_lines==10);
  for(i=0;i<30;i++) assert(MorphOSPathIsSafe("\x05:x","open")==0);
  assert(guard_lines==20);
  /* and the other way round: refused first does not starve unknown */
  memset((void*)sPathGuardLines,0,sizeof(sPathGuardLines)); guard_lines=0;
  memset((void*)sPathGuardUnknown,0,sizeof(sPathGuardUnknown));
  for(i=0;i<30;i++) assert(MorphOSPathIsSafe("\x05:x","open")==0);
  assert(guard_lines==10);
  dos_error=ERROR_DEVICE_NOT_MOUNTED; MorphOSPathFailed("Elsewhere:x","open"); assert(guard_lines==11);
  assert(strstr(guard_log[10],"dos-guard: open unknown"));
  /* environment names: any ':' is refused and logged, a plain name is not */
  memset((void*)sPathGuardLines,0,sizeof(sPathGuardLines)); guard_lines=0;
  errno=0; assert(MorphOSEnvNameIsSafe("MOZ_MORPHOS_LOG_DIR","getenv")==1 && MorphOSEnvNameIsSafe(NULL,"getenv")==1);
  assert(errno==0 && guard_lines==0);
  assert(MorphOSEnvNameIsSafe("Work:x","getenv")==0 && errno==ENOENT && guard_lines==1);
  assert(MorphOSEnvNameIsSafe(":x","setenv")==0 && guard_lines==2);
  assert(strstr(guard_log[0],"dos-guard: getenv refused"));
  /* D4: a writer that never finishes costs the line and no wait at all */
  memset((void*)sPathGuardLines,0,sizeof(sPathGuardLines)); guard_lines=0; delays=0;
  sPathGuardWriter=(struct Task*)&delays;
  assert(MorphOSPathIsSafe("\x05:x","open")==0 && errno==ENOENT);
  assert(delays==0 && guard_lines==0 && sPathGuardWriter==(struct Task*)&delays);
  sPathGuardWriter=NULL;
  assert(MorphOSPathIsSafe("\x05:x","open")==0 && guard_lines==1);
  /* threads: never more than the budget, one writer at a time (asserted in the stub) */
  memset((void*)sPathGuardLines,0,sizeof(sPathGuardLines)); guard_lines=0;
  for(i=0;i<4;i++) assert(!pthread_create(&threads[i],0,stress_guard,0));
  for(i=0;i<4;i++) assert(!pthread_join(threads[i],0));
  assert(guard_lines>=1 && guard_lines<=10 && !sPathGuardWriter);
  /* requester switch */
  /* default and "1": requesters stay */
  MorphOSSuppressDosRequesters(); assert(process.pr_WindowPtr==0 && !MorphOSPathGuardEnabled());
  setenv("MOZ_MORPHOS_DOS_REQUESTERS","1",1); MorphOSSuppressDosRequesters();
  assert(process.pr_WindowPtr==0 && !MorphOSPathGuardEnabled());
  MorphOSRestoreDosRequesters(); assert(process.pr_WindowPtr==0); /* nothing was changed */
  /* D1: the Shell's own value comes back at exit, once */
  process.pr_WindowPtr=(APTR)0x1234;
  setenv("MOZ_MORPHOS_DOS_REQUESTERS","0",1); MorphOSSuppressDosRequesters();
  assert(process.pr_WindowPtr==(APTR)-1);
  MorphOSSuppressDosRequesters(); assert(process.pr_WindowPtr==(APTR)-1); /* a second call keeps the first value */
  MorphOSRestoreDosRequesters(); assert(process.pr_WindowPtr==(APTR)0x1234);
  process.pr_WindowPtr=(APTR)0x5678; MorphOSRestoreDosRequesters();
  assert(process.pr_WindowPtr==(APTR)0x5678);
  process.pr_WindowPtr=0; process.pr_Task.tc_Node.ln_Type=1; MorphOSSuppressDosRequesters();
  assert(process.pr_WindowPtr==0); /* a plain task has no pr_WindowPtr */
  MorphOSRestoreDosRequesters(); assert(process.pr_WindowPtr==0);
  unsetenv("MOZ_MORPHOS_DOS_REQUESTERS");
  process.pr_Task.tc_Node.ln_Type=NT_PROCESS;
  printf("path guard: calls=%u\n",(unsigned)sPathGuardCalls);
}
static void* stress_records(void* raw) {
  struct RecordStress* s=raw;
  for(int i=0;i<200;i++) {
    assert(!request(s->fd,F_SETLK,F_RDLCK,s->start,16));
    assert(!request(s->fd,F_SETLK,F_UNLCK,s->start,16));
  }
  return 0;
}
static int test_swprintf(wchar_t* s, size_t n, const wchar_t* fmt, ...) {
  va_list ap; int r; va_start(ap, fmt); r = test_vswprintf(s, n, fmt, ap); va_end(ap); return r;
}
static void check_vswprintf_ipv6_mkdtemp(void) {
  /* vswprintf: >64-char %ls without stack overflow, plus %jd 64-bit intmax_t */
  wchar_t long_s[91], out[160];
  for (int i = 0; i < 90; i++) long_s[i] = (wchar_t)(L'A' + (i % 26));
  long_s[90] = L'\0';
  int r = test_swprintf(out, 160, L"[%ls] %jd", long_s, (intmax_t)0x123456789LL);
  assert(r == 90 + 2 + 1 + 10);
  assert(out[0] == L'[' && out[90] == L'L' && out[91] == L']');
  assert(wcscmp(out + 92, L" 4886718345") == 0);
  /* precision on %ls */
  assert(test_swprintf(out, 160, L"%.5ls", long_s) == 5 && wcscmp(out, L"ABCDE") == 0);

  /* ParseIPv6: IPv4-mapped ::ffff:1.2.3.4 and rejection of malformed forms */
  unsigned char addr[16];
  const unsigned char expect_v4mapped[16] = {
    0,0,0,0,0,0,0,0,0,0,0xff,0xff,1,2,3,4
  };
  assert(ParseIPv6("::ffff:1.2.3.4", addr) == 1);
  assert(memcmp(addr, expect_v4mapped, 16) == 0);
  assert(ParseIPv6("1:1.2.3.4", addr) == 0);
  assert(ParseIPv6("::1.2.3.4:5", addr) == 0);
  assert(ParseIPv6("1:2:3:4:5:6:1.2.3.4", addr) == 1);
  assert(addr[12] == 1 && addr[13] == 2 && addr[14] == 3 && addr[15] == 4);

  /* mkdtemp: 6th character must vary across calls (64-bit LCG, not 32-bit stuck) */
  int seen[256] = {0}, distinct6 = 0;
  for (int i = 0; i < 32; i++) {
    char tmpl[] = "tmp-XXXXXX";
    assert(test_mkdtemp(tmpl) == tmpl);
    unsigned char c6 = (unsigned char)tmpl[9];
    if (!seen[c6]) { seen[c6] = 1; distinct6++; }
  }
  assert(distinct6 >= 6);
}
int main(void) {
  pthread_t waiter;
  int i, before; char* p; char* named; struct flock query={0};
  for(i=0;i<600;i++) {
    p=test_mmap(0,16384,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
    assert(p!=MAP_FAILED); before=frees;
    assert(!test_munmap(p+8192,8192)); assert(frees==before);
    assert(!test_munmap(p,8192)); assert(frees==before+1);
  }
  p=test_mmap(0,16384,0,MAP_PRIVATE|MAP_ANON,-1,0); before=frees;
  assert(test_munmap(p+4096,4096)==-1 && errno==EINVAL);
  assert(!test_munmap(p,4096)); assert(!test_munmap(p+12288,4096));
  assert(!test_munmap(p+4096,8192)); assert(frees==before+1);
  assert(test_munmap(p,0)==-1 && errno==EINVAL);
  reset(0);
  assert(!request(3,F_SETLK,F_RDLCK,1000,1));
  assert(!request(3,F_SETLK,F_RDLCK,1002,510));
  assert(!request(3,F_SETLK,F_UNLCK,1000,1));
  query.l_type=F_WRLCK; query.l_whence=SEEK_SET; query.l_start=1002;query.l_len=510;
  assert(!RecordFcntl(4,F_GETLK,&query) && query.l_type==F_UNLCK);
  /* SQLite's second reader never acquired its own OS lock. It must still
   * replace and finally release the first reader's process/file lock. */
  assert(!request(4,F_SETLK,F_WRLCK,1002,510));
  assert(held(4,1002,510,F_WRLCK) && count()==1);
  assert(!request(4,F_SETLK,F_RDLCK,1002,510));
  assert(!request(3,F_SETLK,F_UNLCK,0,0) && count()==0);
  assert(!request(3,F_SETLK,F_WRLCK,10,20));
  assert(!request(5,F_SETLK,F_WRLCK,10,20));
  assert(!request(4,F_SETLK,F_UNLCK,0,0));
  assert(count()==1 && held(5,10,20,F_WRLCK));
  reset(0); assert(!request(3,F_SETLK,F_WRLCK,10,20));
  assert(!request(4,F_SETLK,F_UNLCK,15,10));
  assert(held(3,10,5,F_WRLCK) && held(3,25,5,F_WRLCK));
  assert(!request(4,F_SETLK,F_RDLCK,10,5));
  assert(held(4,10,5,F_RDLCK));
  assert(!request(3,F_SETLK,F_UNLCK,0,0) && count()==0);
  assert(request(3,F_SETLK,F_WRLCK,(off_t)UINT32_MAX,1)==-1 && errno==EOVERFLOW);
  reset(0); assert(!request(3,F_SETLK,F_WRLCK,10,20));
  files[3]=0; assert(!request(4,F_SETLK,F_RDLCK,10,20));
  assert(count()==1 && held(4,10,20,F_RDLCK));
  reset(0);
  for(i=0;i<MORPHOS_RECORD_SLOTS;i++) assert(!request(3,F_SETLK,F_WRLCK,i*30,20));
  assert(request(4,F_SETLK,F_UNLCK,5,10)==-1 && errno==ENOLCK);
  assert(held(3,0,20,F_WRLCK));
  assert(!request(4,F_SETLK,F_UNLCK,0,0) && count()==0);
  reset(1); assert(!request(3,F_SETLK,F_RDLCK,10,20));
  assert(!request(4,F_SETLK,F_RDLCK,10,20));
  assert(count()==1 && nlocks==1 && held(3,10,20,F_RDLCK));
  assert(request(4,F_SETLK,F_WRLCK,10,20)==-1 && errno==ENOTSUP);
  assert(held(3,10,20,F_RDLCK) && nlocks==1 && locks[0].mode==REC_SHARED_IMMED);
  assert(!request(4,F_SETLK,F_UNLCK,0,0) && nlocks==0 && count()==0);
  assert(!request(3,F_SETLK,F_WRLCK,10,20));
  assert(request(4,F_SETLK,F_RDLCK,10,20)==-1 && errno==ENOTSUP);
  assert(held(3,10,20,F_WRLCK) && nlocks==1 && locks[0].mode==REC_EXCLUSIVE_IMMED);
  assert(!request(4,F_SETLK,F_UNLCK,15,10));
  assert(nlocks==2 && held(3,10,5,F_WRLCK) && held(3,25,5,F_WRLCK));
  assert(!request(4,F_SETLK,F_WRLCK,35,5));
  assert(held(3,35,5,F_WRLCK)); /* Native records stay on the original handle. */
  assert(!request(4,F_SETLK,F_UNLCK,0,0) && nlocks==0);
  reset(1); assert(!request(3,F_SETLK,F_WRLCK,10,20));
  fail_lock_at=lock_calls+2;
  assert(request(4,F_SETLK,F_UNLCK,15,10)==-1);
  assert(nlocks==1 && held(3,10,20,F_WRLCK));
  fail_lock_at=0; fail_unlock_at=unlock_calls+1;
  assert(request(4,F_SETLK,F_UNLCK,15,10)==-1 && errno==EIO);
  assert(nlocks==1 && held(3,10,20,F_WRLCK));
  reset(1); assert(!request(3,F_SETLK,F_WRLCK,10,5));
  assert(!request(4,F_SETLK,F_WRLCK,25,5));
  fail_unlock_at=unlock_calls+2;
  assert(request(4,F_SETLK,F_UNLCK,0,0)==-1 && errno==EIO);
  assert(nlocks==2 && held(3,10,5,F_WRLCK) && held(3,25,5,F_WRLCK));
  fail_unlock_at=0; assert(!request(4,F_SETLK,F_UNLCK,0,0) && nlocks==0);
  /* Native locks acquired outside this process's registry remain conflicts. */
  reset(1); assert(LockRecord(__get_handle(6),10,20,REC_EXCLUSIVE_IMMED,0));
  query.l_type=F_WRLCK;query.l_start=10;query.l_len=20;
  assert(!RecordFcntl(4,F_GETLK,&query) && query.l_type==F_WRLCK && query.l_pid==-1);
  assert(request(4,F_SETLK,F_RDLCK,10,20)==-1 && errno==EACCES);
  assert(!pthread_create(&waiter,0,waiting_lock,0)); usleep(30000);
  pthread_mutex_lock(&sRecordsLock);
  assert(UnLockRecord(__get_handle(6),10,20));
  pthread_mutex_unlock(&sRecordsLock);
  assert(!pthread_join(waiter,0) && held(4,10,20,F_WRLCK));
  for(int native=0;native<=1;native++) {
    reset(native);
    /* Reuse the same plan across SQLite's shared-lock/unlock sequence. */
    for(i=0;i<100;i++) {
      assert(!request(3,F_SETLK,F_RDLCK,1073741824,1));
      assert(!request(3,F_SETLK,F_RDLCK,1073741826,510));
      assert(!request(3,F_SETLK,F_UNLCK,1073741824,1));
      assert(!request(3,F_SETLK,F_UNLCK,0,0));
      assert(count()==0 && nlocks==0);
    }
    assert(fstat_calls == 1);
    if (!native) assert(lock_calls == 1);
    struct RecordStress args[4]={{3,100},{4,200},{5,300},{6,400}};
    pthread_t threads[4];
    for(i=0;i<4;i++) assert(!pthread_create(&threads[i],0,stress_records,&args[i]));
    for(i=0;i<4;i++) assert(!pthread_join(threads[i],0));
    assert(count()==0 && nlocks==0);
  }
  /* MorphOS_close drops the fd's records and those adopted onto its handle,
   * keeps another handle's record, and preserves a failing close's errno. */
  reset(1); assert(!request(3,F_SETLK,F_RDLCK,10,1));
  assert(!request(4,F_SETLK,F_RDLCK,20,1));
  assert(held(3,20,1,F_RDLCK)); /* adopted onto fd 3's handle */
  assert(!request(5,F_SETLK,F_WRLCK,10,1));
  assert(count()==3 && nlocks==3);
  assert(!MorphOS_close(3));
  assert(count()==1 && held(5,10,1,F_WRLCK) && nlocks==1);
  fail_close=1; errno=0;
  assert(MorphOS_close(5)==-1 && errno==EIO && count()==0);
  fail_close=0;
  assert(MorphOS_close(-1)==-1 && errno==EBADF);
  assert(record_allocations==0);
  (void)MorphOSReleaseRemainingMappings;
  check_guard();
  for(name_result=-1;name_result<=1;name_result+=2) {
    named=test_realpath("System:file",0); assert(named && !strcmp(named,"System:canonical/file")); free(named);
  }
  name_result=0; assert(!test_realpath("System:file",0) && errno==ENAMETOOLONG);
  assert(!test_realpath("missing",0) && errno==ENOENT);
  check_vswprintf_ipv6_mkdtemp();
  puts("MORPHOS-COMPAT-HOST:PASS"); return 0;
}

'''
with tempfile.TemporaryDirectory(prefix='morphos-compat-') as directory:
    path=Path(directory)
    # Poison every use as well: no consumed plan entry may rely on zero/stale data.
    assert records.count('  old = plan;') == 1
    for body in (records, records.replace('  old = plan;',
                                         '  memset(plan,0xa5,sizeof(plan));\n  old = plan;')):
        (path/'check.c').write_text(prelude+mapping+body+closer+envone+guard+realpath+mkdtemp_src+vswprintf_src+ipv6_src+checks)
        subprocess.run(['cc','-std=c11','-O1','-g','-Wall','-Wextra','-Werror','-pthread',
                        str(path/'check.c'),'-o',str(path/'check')],check=True)
        subprocess.run([str(path/'check')],check=True,timeout=10)
