#!/usr/bin/env python3
"""Exercise the actual MorphOS RNG adapter with an unavailable/mocked OS service."""
import os
from pathlib import Path
import subprocess
import tempfile

source = Path(__file__).resolve().parents[2] / 'lib/freebl/morphos_urandom.c'
headers = {
    'exec/libraries.h': '''#include <stddef.h>
typedef long LONG;
struct Library { int unused; };
''',
    'proto/exec.h': '''struct Library *OpenLibrary(const char *, unsigned long);
void CloseLibrary(struct Library *);
void test_random_bytes(struct Library *, void *, LONG);
''',
    'ppcinline/random.h': '#define RandomBytes(p, n) test_random_bytes(RANDOM_BASE_NAME, p, n)\n',
    'secerr.h': '#define SEC_ERROR_NEED_RANDOM 73\n',
    'secrng.h': '''#include <stdint.h>
typedef uint8_t PRUint8;
#define SYSTEM_RNG_SEED_COUNT 32
size_t RNG_SystemRNG(void *, size_t);
void RNG_RandomUpdate(const void *, size_t);
void PORT_SetError(int);
#define PORT_Memset memset
''',
}
driver = r'''
#include <assert.h>
#include <string.h>
#include <stdint.h>
#include "ADAPTER"
static struct Library service;
static int available, opens, closes, fills, updates, error;
struct Library *OpenLibrary(const char *name, unsigned long version) {
    assert(!strcmp(name, "random.library") && version == 2);
    opens++;
    return available ? &service : NULL;
}
void CloseLibrary(struct Library *base) { assert(base == &service); closes++; }
void test_random_bytes(struct Library *base, void *dest, LONG length) {
    assert(base == &service && length > 0); fills++;
    memset(dest, 0x5a, (size_t)length);
}
void RNG_RandomUpdate(const void *data, size_t length) {
    const unsigned char *p = data;
    assert(length == SYSTEM_RNG_SEED_COUNT && p[0] == 0x5a); updates++;
}
void PORT_SetError(int value) { error = value; }
int main(void) {
    unsigned char out[64]; memset(out, 0xa5, sizeof(out));
    assert(RNG_SystemRNG(out, 0) == 0 && opens == 0);
    assert(RNG_SystemRNG(out, (size_t)LONG_MAX + 1u) == 0 && opens == 0);
    assert(error == SEC_ERROR_NEED_RANDOM);
    assert(RNG_SystemRNG(out, sizeof(out)) == 0);
    assert(error == SEC_ERROR_NEED_RANDOM && fills == 0 && closes == 0);
    for (size_t i = 0; i < sizeof(out); i++) assert(out[i] == 0xa5);
    RNG_SystemInfoForRNG(); assert(updates == 0);
    available = 1;
    assert(RNG_SystemRNG(out, sizeof(out)) == sizeof(out));
    assert(fills == 1 && closes == 1);
    for (size_t i = 0; i < sizeof(out); i++) assert(out[i] == 0x5a);
    RNG_SystemInfoForRNG(); assert(updates == 1 && fills == 2 && closes == 2);
    return 0;
}
'''.replace('ADAPTER', 'adapter.c')
with tempfile.TemporaryDirectory(prefix='morphos-rng-') as tmp:
    root = Path(tmp)
    for name, text in headers.items():
        p = root / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text)
    (root / 'adapter.c').write_text(source.read_text())
    (root / 'test.c').write_text(driver)
    subprocess.run([os.environ.get('CC', 'cc'), '-std=c99', '-Wall', '-Wextra',
                    '-Werror', '-I', tmp, str(root / 'test.c'), '-o', str(root / 'test')], check=True)
    subprocess.run([str(root / 'test')], check=True)
print('PASS: OS RNG success, unavailable-service failure, bounds, seed update and handle cleanup')
