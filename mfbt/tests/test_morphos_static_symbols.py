#!/usr/bin/env python3
"""Exercise the production resolver with absent, partial and linked LZ4 exports."""
from pathlib import Path
import re
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / 'MorphOSCompat.c').read_text()
resolver = source[source.index('static int sMorphOSLibcHandle;'):
                  source.index('#endif /* XP_MORPHOS */')]
libc_table = resolver[resolver.index('sMorphOSLibcSymbols[]'):
                      resolver.index('sMorphOSLibxulSymbols[]')]
libc_names = re.findall(r'\{ "([^"]+)",', libc_table)

# The host's libc differs from libnix. Give every existing libc table entry
# an inert address; exercise the unmodified tables and resolver separately
# from the real LZ4 exports linked in another translation unit below.
prelude = '''
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#define dlopen test_dlopen
#define dlsym test_dlsym
#define dlclose test_dlclose
#define dlerror test_dlerror
static void libc_stub(void) {}
'''
aliases = ''.join('#define {} libc_stub\n'.format(name) for name in libc_names)
unaliases = ''.join('#undef {}\n'.format(name) for name in libc_names)
checks = r'''
static void missing(void* handle, const char* name, int error) {
  errno = 0;
  assert(!test_dlsym(handle, name) && errno == error);
}
int main(void) {
  void* libc = test_dlopen("libc.so", 0);
  void* xul = test_dlopen("libxul.so", 0);
  assert(libc && xul && libc != xul);
  assert(test_dlopen(0, 0) == libc && test_dlopen("", 0) == libc);
  assert(test_dlopen("a.out", 0) == libc);
  assert(test_dlopen("libSystem.B.dylib", 0) == libc);
  errno = 0;
  assert(!test_dlopen("other.so", 0) && errno == ENOSYS);
  assert(!test_dlopen("XFER:libxul.so", 0));
  assert(test_dlsym(libc, "open") == (void*)libc_stub);
  missing(libc, "posix_fadvise", ENOSYS);
  missing(libc, "workerlz4_compress", ENOSYS);
  missing(libc, "workerlz4_decompress", ENOSYS);
  missing(libc, "workerlz4_maxCompressedSize", ENOSYS);
  missing(xul, "open", ENOSYS);
  missing(xul, "LZ4_compress_default", ENOSYS);
  missing(xul, "unknown", ENOSYS);
  missing(0, "open", EINVAL);
  missing((void*)1, "open", EINVAL);
  missing(libc, 0, EINVAL);
#if LINKED_LZ4 > 0
  {
    char buffer[8] = {0};
    size_t (*compress)(const char*, size_t, char*) =
      test_dlsym(xul, "workerlz4_compress");
    assert(compress == workerlz4_compress);
    assert(compress("abc", 3, buffer) == 3 && !memcmp(buffer, "abc", 3));
  }
#else
  missing(xul, "workerlz4_compress", ENOSYS);
#endif
#if LINKED_LZ4 == 2
  {
    char buffer[8] = {0};
    size_t bytes = 0;
    int (*decompress)(const char*, size_t, char*, size_t, size_t*) =
      test_dlsym(xul, "workerlz4_decompress");
    size_t (*bound)(size_t) = test_dlsym(xul, "workerlz4_maxCompressedSize");
    assert(decompress == workerlz4_decompress && bound == workerlz4_maxCompressedSize);
    assert(decompress("abc", 3, buffer, sizeof(buffer), &bytes));
    assert(bytes == 3 && !memcmp(buffer, "abc", 3) && bound(3) == 19);
  }
#else
  missing(xul, "workerlz4_decompress", ENOSYS);
  missing(xul, "workerlz4_maxCompressedSize", ENOSYS);
#endif
  assert(!test_dlclose(xul) && !test_dlclose(libc));
  return 0;
}
'''
exports = r'''
#include <stddef.h>
#include <string.h>
size_t workerlz4_compress(const char* source, size_t size, char* dest) {
  memcpy(dest, source, size); return size;
}
#if LINKED_LZ4 == 2
int workerlz4_decompress(const char* source, size_t size, char* dest,
                         size_t capacity, size_t* output) {
  if (size > capacity) return 0;
  memcpy(dest, source, size); *output = size; return 1;
}
size_t workerlz4_maxCompressedSize(size_t size) { return size + 16; }
#endif
'''
with tempfile.TemporaryDirectory(prefix='morphos-symbols-') as directory:
    path = Path(directory)
    (path / 'check.c').write_text(prelude + aliases + resolver + unaliases + checks)
    (path / 'exports.c').write_text(exports)
    for linked in range(3):
        command = ['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                   '-DLINKED_LZ4={}'.format(linked), str(path / 'check.c')]
        if linked:
            command.append(str(path / 'exports.c'))
        subprocess.run(command + ['-o', str(path / 'check')], check=True)
        subprocess.run([str(path / 'check')], check=True, timeout=10)
print('MORPHOS-STATIC-SYMBOLS-HOST:PASS (absent, partial, linked)')
