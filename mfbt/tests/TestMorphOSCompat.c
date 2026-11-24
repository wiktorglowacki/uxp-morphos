#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <exec/types.h>
#include <dos/record.h>
#include <clib/dos_protos.h>
#include "MorphOSCompat.h"
extern BPTR __get_handle(int);
unsigned long __stack = 1024 * 1024;
static int record(int fd,int cmd,int type,off_t start,off_t length) {
  struct flock fl; memset(&fl,0,sizeof(fl)); fl.l_type=type;
  fl.l_whence=SEEK_SET;fl.l_start=start;fl.l_len=length;
  return MorphOS_fcntl(fd,cmd,&fl);
}
int main(int argc,char** argv) {
  /* Disk, not RAM: the probe creates and locks files, and on a stock
   * install RAM: is the RAM disk; PROGDIR: is the persistent drawer. */
  const char* root=argc>1?argv[1]:"PROGDIR:";
  const char* output=argc>2?argv[2]:"PROGDIR:compat-review.txt";
  FILE* out=fopen(output,"w");
  char a[512],b[512],resolved[1024];
  int first,other,unrelated,i; void* p; struct stat sa,sb;
  struct flock query;
#define CHECK(expr) do { if(!(expr)) { fprintf(out,"FAIL line=%d expr=%s errno=%d\n",__LINE__,#expr,errno); fflush(out); return 3; } } while(0)
  if(!out) return 2;
  fprintf(out,"COMPAT-REVIEW root=%s\n",root);fflush(out);
  snprintf(a,sizeof(a),"%spf-compat-review-A",root);
  snprintf(b,sizeof(b),"%spf-compat-review-B",root);
  first=open(a,O_CREAT|O_RDWR|O_TRUNC,0600);
  other=open(a,O_RDWR); unrelated=open(b,O_CREAT|O_RDWR|O_TRUNC,0600);
  CHECK(first>=0 && other>=0 && unrelated>=0);
  CHECK(!fstat(first,&sa) && !fstat(unrelated,&sb));
  fprintf(out,"IDENTITY A=%lu/%lu B=%lu/%lu\n",(unsigned long)sa.st_dev,(unsigned long)sa.st_ino,(unsigned long)sb.st_dev,(unsigned long)sb.st_ino);
  CHECK(!record(first,F_SETLK,F_RDLCK,1000,1));
  CHECK(!record(first,F_SETLK,F_RDLCK,1002,510));
  CHECK(!record(first,F_SETLK,F_UNLCK,1000,1));
  /* All descriptors of this process own the same file locks. */
  CHECK(!record(other,F_SETLK,F_WRLCK,1002,510));
  CHECK(!record(other,F_SETLK,F_WRLCK,1001,1));
  memset(&query,0,sizeof(query));query.l_type=F_WRLCK;query.l_whence=SEEK_SET;query.l_start=1001;query.l_len=1;
  CHECK(!MorphOS_fcntl(unrelated,F_GETLK,&query) && query.l_type==F_UNLCK);
  query.l_type=F_WRLCK;
  CHECK(!MorphOS_fcntl(first,F_GETLK,&query) && query.l_type==F_UNLCK);
  CHECK(!record(other,F_SETLK,F_UNLCK,0,0));
  /* These succeed on handlers using the process-local fallback. */
  if(record(first,F_SETLK,F_WRLCK,1002,510)<0) {
    CHECK(errno==ENOTSUP);
    fprintf(out,"NATIVE conversion rejected safely\n");
  } else {
    CHECK(!record(first,F_SETLK,F_RDLCK,1002,510));
    fprintf(out,"FALLBACK conversion passed\n");
  }
  CHECK(!record(first,F_SETLK,F_UNLCK,0,0));
  for(i=0;i<100;i++) {
    CHECK(!record(first,F_SETLK,F_WRLCK,10,20));
    CHECK(!record(first,F_SETLK,F_UNLCK,15,10));
    CHECK(!record(other,F_SETLK,F_WRLCK,15,10));
    CHECK(!record(other,F_SETLK,F_WRLCK,10,1));
    CHECK(!record(other,F_SETLK,F_UNLCK,0,0));
    CHECK(!record(first,F_SETLK,F_UNLCK,0,0));
  }
  for(i=0;i<600;i++) {
    p=mmap(0,16384,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
    CHECK(p!=MAP_FAILED);
    CHECK(!munmap((char*)p+8192,8192));
    memset(p,0x5a,8192);
    CHECK(!munmap(p,8192));
  }
  p=mmap(0,16384,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
  CHECK(p!=MAP_FAILED);CHECK(!munmap(p,4096));
  CHECK(!munmap((char*)p+12288,4096));
  CHECK(!munmap((char*)p+4096,8192));
  CHECK(realpath(root,resolved));fprintf(out,"REALPATH directory=%s\n",resolved);
  CHECK(realpath(a,resolved));fprintf(out,"REALPATH file=%s\n",resolved);
  CHECK(strlen(resolved)>strlen("pf-compat-review-A"));
  CHECK(realpath("SYS:",resolved));fprintf(out,"REALPATH alias-SYS=%s\n",resolved);
  if(argc>3) { CHECK(realpath(argv[3],resolved));fprintf(out,"REALPATH extra-file=%s\n",resolved); }
  close(first);close(other);close(unrelated);unlink(a);unlink(b);
  fprintf(out,"COMPAT-REVIEW:PASS\n");fclose(out);return 0;
}
