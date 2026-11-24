#!/usr/bin/env python3
"""Exercise the actual recorder and diagnostics-entry opt-in, without OS calls."""
from pathlib import Path
import os
import subprocess
import tempfile

source = Path(__file__).resolve().parents[1] / 'MorphOSCompat.c'
body = source.read_text()

def function(name):
    start = body.index('\n' + name + '(') + 1
    return body[start:body.index('\n}\n', start) + 3]

tables = body[body.index('#define MORPHOS_STAGE_SLOTS'):body.index('\nvoid\nMorphOSStage(')]
prefix = r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
static unsigned lookups, barriers;
static void* FindTask(void* unused) { ++lookups; return (void*)(uintptr_t)0x100; }
static void barrier(void) { ++barriers; }
#define __sync_synchronize barrier
'''
main = r'''
int main(void) {
  unsigned i;
  for (i = 0; i < 10000; ++i) MorphOSStage(9, i);
  assert(!lookups && !barriers && !sMorphOSStageEnabled);
  enable_stages();
  for (i = 0; i < 71; ++i) MorphOSStage(20, i);
  assert(lookups == 71 && barriers == 142);
  {
    volatile struct MorphOSStageSlot* s = &gMorphOSStageTable.slots[16];
    assert(s->task == 0x100 && s->count == 71 && s->head == 71 && s->seq == 142);
    assert(s->ring[70 & 63].stage == 20 && s->ring[70 & 63].arg == 70);
  }
  return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='morphos-stage-') as temporary:
    path = Path(temporary)
    code = path / 'stage.c'
    entry = function('MorphOSStartWatchdog')
    enable = entry[entry.index('{') + 1:entry.index('  struct Task* me')]
    assert '__atomic_store_n(&sMorphOSStageEnabled, 1, __ATOMIC_RELAXED)' in enable
    assert 'getenv(' not in function('MorphOSRunInits')
    code.write_text(prefix + tables + '\nvoid\n' + function('MorphOSStage') +
                    '\nstatic void enable_stages(void) {\n' + enable + '}\n' + main)
    subprocess.run(['clang', '-std=c11', '-O2', '-fsanitize=address,undefined',
                    str(code), '-o', str(path / 'stage')], check=True)
    subprocess.run([str(path / 'stage')], check=True,
                   env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))
print('PASS actual stage: default no OS calls/barriers, diagnostics-entry opt-in, ring wrap')
