#!/usr/bin/env python3
"""Exercise the actual extracted helper with the real FFVPX header on the host."""
from pathlib import Path
import re
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / 'libavcodec/h264_slice.c').read_text()
match = re.search(r'static av_noinline void swap_slice_contexts\(H264SliceContext \*first,\s*H264SliceContext \*second\)\s*\{.*?\n\}', source, re.S)
assert match, 'actual helper was not found'
block = source[source.index('int ff_h264_queue_decode_slice'):]
sequence = ['if (h->nb_slice_ctx_queued)', 'ret = ff_h264_execute_decode_slices(h);',
            'if (ret < 0 && (h->avctx->err_recognition & AV_EF_EXPLODE))',
            'return ret;', 'swap_slice_contexts(h->slice_ctx, sl);', 'sl = h->slice_ctx;']
pos = -1
for term in sequence:
    pos = block.index(term, pos + 1)
program = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config.h"
#include "libavcodec/h264dec.h"
#undef NDEBUG
#include <assert.h>
HELPER
struct test_image { unsigned char head[64]; H264SliceContext slots[3]; unsigned char tail[64]; };
int main(void) {
    struct test_image *v = malloc(sizeof(*v)), *before = malloc(sizeof(*before));
    assert(v && before);
    for (unsigned round = 0; round < 128; ++round) {
        unsigned char *p = (unsigned char *)v;
        uint32_t seed = 0x91c7cff5u ^ round;
        for (size_t i = 0; i < sizeof(*v); ++i) { seed = 1664525u * seed + 1013904223u; p[i] = (unsigned char)(seed >> 24); }
        memcpy(before, v, sizeof(*v));
        swap_slice_contexts(&v->slots[0], &v->slots[2]);
        assert(!memcmp(v->head, before->head, sizeof(v->head)));
        assert(!memcmp(v->tail, before->tail, sizeof(v->tail)));
        assert(!memcmp(&v->slots[0], &before->slots[2], sizeof(H264SliceContext)));
        assert(!memcmp(&v->slots[1], &before->slots[1], sizeof(H264SliceContext)));
        assert(!memcmp(&v->slots[2], &before->slots[0], sizeof(H264SliceContext)));
        swap_slice_contexts(&v->slots[0], &v->slots[2]);
        assert(!memcmp(v, before, sizeof(*v)));
    }
    printf("PASS 128 rounds; host real H264SliceContext size=%zu align=%zu; guards, middle context, all bytes and reverse swap\n", sizeof(H264SliceContext), __alignof__(H264SliceContext));
    free(before); free(v); return 0;
}
'''.replace('HELPER', match.group())
with tempfile.TemporaryDirectory(prefix='pf-h264-real-struct-') as td:
    tmp = Path(td)
    (tmp / 'test.c').write_text(program)
    subprocess.run(['clang', '-std=gnu99', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                    '-DXP_UNIX', '-DHAVE_64BIT_BUILD', '-DHAVE_AV_CONFIG_H',
                    '-isystem', str(ROOT), str(tmp / 'test.c'), '-o', str(tmp / 'test')], check=True)
    env = {**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0:halt_on_error=1'}
    subprocess.run([str(tmp / 'test')], check=True, env=env)
    broken = program.replace('memcpy(second, &tmp_ctx, sizeof(tmp_ctx));', '(void)second;', 1)
    assert broken != program
    (tmp / 'broken.c').write_text(broken)
    subprocess.run(['clang', '-std=gnu99', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                    '-DXP_UNIX', '-DHAVE_64BIT_BUILD', '-DHAVE_AV_CONFIG_H',
                    '-isystem', str(ROOT), str(tmp / 'broken.c'), '-o', str(tmp / 'broken')], check=True)
    assert subprocess.run([str(tmp / 'broken')], env=env, capture_output=True).returncode != 0
    print('PASS omitted-copy negative control')
