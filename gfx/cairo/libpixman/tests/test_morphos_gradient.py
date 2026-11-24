#!/usr/bin/env python3
"""Check the actual narrow-walker conversion and its full-range fallback.

This tests values and branch selection, not browser performance.  Instrumenting
only the two conversion operands lets the old always-wide implementation serve
as a negative control for the intended software-conversion avoidance.
"""
import argparse
from pathlib import Path
import subprocess
import tempfile


def position_clause(source):
    start = source.index('static uint32_t\npixman_gradient_walker_pixel_32')
    end = source.index('\n    /* Instead of [0...1]', start)
    body = source[start:end]
    anchor = 'gradient_walker_reset (walker, x);'
    assert body.count(anchor) == 1
    clause = body[body.index(anchor) + len(anchor):].strip()
    wide = 'y = x * (1.0f / 65536.0f);'
    narrow = 'y = (int32_t)x * (1.0f / 65536.0f);'
    assert clause.count(wide) == 1
    assert clause.count(narrow) <= 1
    return clause.replace(wide, 'y = (wide_calls++, x) * (1.0f / 65536.0f);').replace(
        narrow, 'y = (narrow_calls++, (int32_t)x) * (1.0f / 65536.0f);')


HARNESS = r'''
#include <stdint.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <fenv.h>
static unsigned narrow_calls, wide_calls;
static float actual(int64_t x) {
    float y;
    @CLAUSE@
    return y;
}
static float reference(int64_t x) { return x * (1.0f / 65536.0f); }
static uint32_t rng = 0x2874aa13;
static uint32_t next(void) { rng = rng * 1664525 + 1013904223; return rng; }
static unsigned failures, cases;
static void check(int64_t x) {
    float expected = reference(x);
    narrow_calls = wide_calls = 0;
    float got = actual(x);
    unsigned narrow = EXPECT_MORPHOS && x >= INT32_MIN && x <= INT32_MAX;
    if (memcmp(&got, &expected, sizeof(got)) ||
        narrow_calls != narrow || wide_calls != 1 - narrow) {
        if (failures < 4) fprintf(stderr, "case %u: value/branch mismatch\n", cases);
        ++failures;
    }
    ++cases;
}
int main(void) {
    static const int modes[] = {FE_TONEAREST, FE_TOWARDZERO, FE_DOWNWARD, FE_UPWARD};
    static const int64_t edge[] = {
        INT64_MIN, INT64_MIN + 1, -((int64_t)1 << 40),
        INT32_MIN - 1LL, INT32_MIN, INT32_MIN + 1LL,
        -65537, -65536, -1, 0, 1, 65535, 65536, 65537,
        INT32_MAX - 1LL, INT32_MAX, INT32_MAX + 1LL,
        (int64_t)1 << 40, INT64_MAX - 1, INT64_MAX
    };
    int saved = fegetround();
    for (unsigned m = 0; m < 4; ++m) {
        if (fesetround(modes[m])) return 20;
        for (unsigned i = 0; i < sizeof(edge) / sizeof(edge[0]); ++i) check(edge[i]);
        for (unsigned i = 0; i < 100000; ++i) {
            int64_t x = (i & 1) ? (int64_t)(int32_t)next() :
                ((int64_t)(int32_t)next() * 4294967296LL + next());
            check(x);
        }
    }
    if (fesetround(saved)) return 20;
    printf("%u actual-source value/branch controls, %u failures\n", cases, failures);
    return failures ? 1 : 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=Path(__file__).resolve().parents[1] /
                        'src/pixman-gradient-walker.c')
    args = parser.parse_args()
    snippet = position_clause(args.source.read_text())
    with tempfile.TemporaryDirectory(prefix='morphos-gradient-') as temp:
        folder = Path(temp)
        cfile = folder / 'check.c'
        cfile.write_text(HARNESS.replace('@CLAUSE@', snippet))
        for morphos in (0, 1):
            executable = folder / ('check-' + str(morphos))
            command = ['cc', '-std=c99', '-O1', '-frounding-math',
                       '-DEXPECT_MORPHOS=' + str(morphos)]
            if morphos:
                command += ['-D__MORPHOS__=1']
            subprocess.run(command + [str(cfile), '-lm', '-o', str(executable)], check=True)
            result = subprocess.run([str(executable)], check=True, capture_output=True, text=True)
            print(('MorphOS' if morphos else 'other platforms') + ': ' + result.stdout.strip())


if __name__ == '__main__':
    main()
