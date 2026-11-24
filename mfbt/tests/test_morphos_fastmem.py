#!/usr/bin/env python3
"""Check the production scalar fill with sentinels and protected end pages.

Requires host Clang sanitizers; it does not execute VMX or certify the MorphOS ABI.
"""
import os
from pathlib import Path
import subprocess
import tempfile

SOURCE = Path(__file__).resolve().parents[1] / 'MorphOSFastMem.c'
HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
void* pf_memset(void*, int, size_t);
static unsigned char bytes[4225];
int main(void) {
  const size_t edges[] = {511,512,513,2047,2048,2049,4095,4096,4097};
  const int values[] = {0,-1,0x15a};
  unsigned checks = 0;
  for (size_t offset=0; offset<64; ++offset) {
    for (size_t k=0; k<273+sizeof(edges)/sizeof(edges[0]); ++k) {
      size_t n=k<273?k:edges[k-273];
      for (size_t v=0; v<sizeof(values)/sizeof(values[0]); ++v) {
        for (size_t i=0; i<sizeof(bytes); ++i) bytes[i]=0xa6;
        assert(pf_memset(bytes+offset,values[v],n)==bytes+offset);
        for (size_t i=0; i<sizeof(bytes); ++i)
          assert(bytes[i]==(i>=offset && i<offset+n ?
                           (unsigned char)values[v] : 0xa6));
        ++checks;
      }
    }
  }
  long page=sysconf(_SC_PAGESIZE);
  assert(page>0);
  unsigned char* area=mmap(NULL,(size_t)page*3,PROT_NONE,
                          MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
  assert(area!=MAP_FAILED);
  assert(mprotect(area+page,(size_t)page,PROT_READ|PROT_WRITE)==0);
  for (size_t n=0; n<=(size_t)page; ++n) {
    unsigned char* end=area+2*page;
    assert(pf_memset(end-n,0x15a,n)==end-n);
    for (size_t i=0; i<n; ++i) assert(end[-1-(long)i]==0x5a);
    ++checks;
  }
  assert(munmap(area,(size_t)page*3)==0);
  printf("PASS: scalar fill %u cases, return pointers, sentinels and end guard\n",checks);
}
'''


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='morphos-fastmem-') as directory:
        root = Path(directory)
        (root / 'check.c').write_text(HARNESS)
        common = ['clang', '-O3', '-Wall', '-Wextra', '-Werror',
                  '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                  '-fno-builtin', '-fno-vectorize', '-fno-slp-vectorize']
        subprocess.run(common + ['-DXP_MORPHOS', '-Dmemset=pf_memset',
                                 '-c', str(SOURCE), '-o', str(root / 'fill.o')], check=True)
        subprocess.run(common + [str(root / 'check.c'), str(root / 'fill.o'),
                                 '-o', str(root / 'check')], check=True)
        environment = dict(os.environ, ASAN_OPTIONS='detect_leaks=0')
        subprocess.run([str(root / 'check')], env=environment, check=True)
