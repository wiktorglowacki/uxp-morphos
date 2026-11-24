#!/usr/bin/env python3
"""Compile the actual MorphOS detection/dispatch bodies against a fake OS query."""
from pathlib import Path
import subprocess
import tempfile

source = Path(__file__).resolve().parents[1] / "src/pixman-ppc.c"
text = source.read_text()
body = text.split("#elif defined (__MORPHOS__)", 1)[1].split("#else /* !__APPLE__", 1)[0]
body = "\n".join(line for line in body.splitlines() if not line.startswith("#include"))
dispatch = text[text.index("pixman_implementation_t *\n_pixman_ppc_get_implementations"):]
prefix = r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef uint32_t ULONG;
typedef int pixman_bool_t;
typedef struct { int unused; } pixman_implementation_t;
#define SYSTEMINFOTYPE_PPC_ALTIVEC 0x51
#define USE_VMX 1
static ULONG bytes, feature;
static int disabled, queried, created;
static pixman_implementation_t accelerated, fallback;
static ULONG NewGetSystemAttrsA(void *data, ULONG size, ULONG type, void *tags) {
    assert(size == sizeof(ULONG) && type == SYSTEMINFOTYPE_PPC_ALTIVEC && tags == NULL);
    assert(*(ULONG *)data == 0);
    ++queried;
    if (bytes) *(ULONG *)data = feature;
    return bytes;
}
static int _pixman_disabled(const char *name) { assert(!strcmp(name, "vmx")); return disabled; }
static pixman_implementation_t *_pixman_implementation_create_vmx(pixman_implementation_t *imp) {
    assert(imp == &fallback); ++created; return &accelerated;
}
'''
main = r'''
int main(void) {
    const ULONG returns[] = {0, 1, 3, 4, 8};
    const ULONG values[] = {0, 1, 2, 0xffffffff};
    for (unsigned i = 0; i < sizeof(returns)/sizeof(*returns); ++i)
        for (unsigned j = 0; j < sizeof(values)/sizeof(*values); ++j)
            for (disabled = 0; disabled <= 1; ++disabled) {
                bytes = returns[i]; feature = values[j]; queried = created = 0;
                int expected = !disabled && bytes == sizeof(ULONG) && feature != 0;
                assert(_pixman_ppc_get_implementations(&fallback) == (expected ? &accelerated : &fallback));
                assert(queried == !disabled && created == expected);
            }
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="pixman-dispatch-") as tmp:
    unit = Path(tmp) / "dispatch.c"
    binary = Path(tmp) / "dispatch"
    unit.write_text(prefix + body + dispatch + main)
    subprocess.run(["cc", "-std=c99", "-Wall", "-Wextra", "-Werror", str(unit), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("PASS: 40 actual-source detection/dispatch cases, including failed/short query and disabled override")
