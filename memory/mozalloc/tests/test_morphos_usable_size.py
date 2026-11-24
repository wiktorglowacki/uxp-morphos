#!/usr/bin/env python3
"""Test the actual usable-size method; optionally build its native libnix test."""
import argparse
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--source', type=Path,
                    default=Path(__file__).resolve().parents[1] / 'mozalloc.cpp')
parser.add_argument('--native-output', type=Path)
args = parser.parse_args()
source = args.source.read_text()
start = source.index('size_t\nmoz_malloc_usable_size(')
end = source.index('\n#endif', source.index('size_t moz_malloc_size_of(', start))
methods = source[start:end]
prelude = '''
#define XP_MORPHOS 1
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
'''
host = r'''
int main() {
    assert(moz_malloc_usable_size(NULL) == 0);
    assert(moz_malloc_size_of(NULL) == 0);
    const uint32_t sizes[] = {0, 1, 7, 8, 9, 16, 255, 4096, 1048576, 0x7ffff000};
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        for (unsigned prefix = 4; prefix <= 8; prefix += 4) {
            uint32_t block[] = {0, 0, 0xaabbccdd, 0x11223344};
            block[2 - prefix / 4] = sizes[i] + prefix;
            uint32_t saved[4];
            memcpy(saved, block, sizeof(block));
            assert(moz_malloc_usable_size(block + 2) == sizes[i]);
            assert(moz_malloc_size_of(block + 2) == sizes[i]);
            assert(memcmp(saved, block, sizeof(block)) == 0);
        }
    }
    puts("PASS: actual MorphOS usable-size methods, NULL and both libnix prefixes");
}
'''
native = r'''
#include <malloc.h>
unsigned long __stack = 65536;
static unsigned checks, failures;
static void check(const char* family, void* p, size_t n, size_t alignment) {
    ++checks;
    if (!p || uintptr_t(p) % alignment) {
        printf("MALLOC-SIZE FAIL family=%s requested=%lu pointer=%p\n",
               family, (unsigned long)n, p);
        ++failures;
        return;
    }
    size_t usable = moz_malloc_usable_size(p);
    if (usable < n || usable > n + 4 || moz_malloc_size_of(p) != usable) {
        printf("MALLOC-SIZE FAIL family=%s requested=%lu usable=%lu\n",
               family, (unsigned long)n, (unsigned long)usable);
        ++failures;
    }
    // Only live malloc-family base pointers; never foreign or freed pointers.
    memset(p, 0x5a, n);
}
int main() {
    static_assert(sizeof(size_t) == 4 && sizeof(void*) == 4, "libnix 32-bit ABI");
    if (moz_malloc_usable_size(NULL) || moz_malloc_size_of(NULL)) ++failures;
    const size_t sizes[] = {1, 7, 8, 9, 16, 17, 255, 4096, 8191, 8192,
                            16384, 32768, 1048576};
    const size_t alignments[] = {8, 16, 32, 64, 4096};
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        size_t n = sizes[i];
        void* p = malloc(n);
        check("malloc", p, n, 8);
        free(p);
        p = calloc(1, n);
        if (p && (((unsigned char*)p)[0] || ((unsigned char*)p)[n - 1])) ++failures;
        check("calloc", p, n, 8);
        free(p);
        p = realloc(NULL, n);
        check("realloc-null", p, n, 8);
        void* q = realloc(p, n + 37);
        if (q) {
            if (((unsigned char*)q)[0] != 0x5a) ++failures;
            check("realloc-grow", q, n + 37, 8);
            p = q;
            q = realloc(p, n);
            if (q) {
                if (((unsigned char*)q)[n - 1] != 0x5a) ++failures;
                check("realloc-shrink", q, n, 8);
                p = q;
            } else ++failures;
        } else ++failures;
        free(p);
        for (unsigned j = 0; j < sizeof(alignments) / sizeof(alignments[0]); ++j) {
            size_t a = alignments[j];
            p = memalign(a, n);
            check("memalign", p, n, a);
            free(p);
            p = NULL;
            if (posix_memalign(&p, a, n)) ++failures;
            check("posix_memalign", p, n, a);
            free(p);
            size_t rounded = (n + a - 1) & ~(a - 1);
            p = aligned_alloc(a, rounded);
            check("aligned_alloc", p, rounded, a);
            free(p);
        }
    }
    printf("MALLOC-SIZE SUMMARY checks=%u failures=%u\n", checks, failures);
    return failures ? 1 : 0;
}
'''
with tempfile.TemporaryDirectory(prefix='morphos-usable-size-') as temp:
    cpp = Path(temp) / 'test.cpp'
    cpp.write_text(prelude + methods + host)
    binary = Path(temp) / 'test'
    subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror',
                    str(cpp), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
    if args.native_output:
        cpp.write_text(prelude + methods + native)
        subprocess.run(['ppc-morphos-g++', '-noixemul', '-std=c++11', '-O2',
                        '-Wall', '-Wextra', '-Werror', str(cpp), '-lauto',
                        '-o', str(args.native_output)], check=True)
        print('Native test built; execution pending:', args.native_output)
