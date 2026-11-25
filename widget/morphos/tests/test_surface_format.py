#!/usr/bin/env python3
"""Compile actual RAM surface/Cairo methods with native bitmap API doubles.

ASan/UBSan host checks, not linked Moz2D, PPC byte-order, driver or speed proof.
One compilation models target SIZE_MAX=UINT32_MAX; --host-size uses host bounds.
"""
from pathlib import Path
import argparse
import hashlib
import importlib.util
import io
import json
import os
import re
import shlex
import subprocess
import tempfile

TESTS = Path(__file__).resolve().parent
ENGINE = TESTS.parents[2]


def method(text, signature):
    start = text.index(signature)
    end = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, help='Optional JSON receipt')
    parser.add_argument('--host-size', action='store_true', help='Use host SIZE_MAX instead of the 32-bit bound model')
    args = parser.parse_args()
    paths = [ENGINE / 'widget/morphos/WindowSurfaceMorphOS.h',
             ENGINE / 'widget/morphos/WindowSurfaceMorphOS.cpp',
             ENGINE / 'gfx/2d/SourceSurfaceCairo.cpp',
             ENGINE / 'gfx/2d/DrawTargetCairo.cpp',
             ENGINE / 'gfx/2d/HelpersCairo.h', ENGINE / 'gfx/2d/Types.h',
             ENGINE / 'gfx/thebes/genTables.py', Path(__file__).resolve(),
             TESTS / 'surface_mocks.cpp', TESTS / 'surface_cases.cpp']
    source_pins = {str(p.relative_to(ENGINE)): hashlib.sha256(p.read_bytes()).hexdigest() for p in paths}
    header, window, src, dt = [p.read_text() for p in paths[:4]]
    # The host double must track Cairo's real native-word alias, not manufacture
    # the A8R8G8B8 byte label that the production LockBits never returns.
    mapping = method(paths[4].read_text(), 'CairoFormatToGfxFormat(')
    assert re.search(r'case CAIRO_FORMAT_ARGB32:\s*return SurfaceFormat::A8R8G8B8_UINT32;', mapping)
    assert re.search(r'A8R8G8B8_UINT32\s*=\s*B8G8R8A8', paths[5].read_text())
    assert 'return UploadRects(&aRect, 1);' in method(window, 'WindowSurfaceMorphOS::UploadRect(')
    upload = method(window, 'WindowSurfaceMorphOS::UploadRects(')
    native = upload[upload.index('const bool valid'):upload.index('UnLockBitMap(handle);')]
    calls = set(re.findall(r'\b([A-Za-z_]\w*)\s*\(', re.sub(r'//[^\n]*', '', native)))
    assert calls <= {'if', 'for', 'size_t', 'uint32_t'}, calls
    assert 'volatile uint32_t* dst' in native
    assert upload.index('WaitBlit();') < upload.index('LockBitMapTags(')
    assert upload.index('UnLockBitMap(handle);') < upload.index('mDrawTarget->ReleaseBits(source);', upload.index('UnLockBitMap(handle);'))
    for name in ['Lock()', 'Unlock()']:
        assert 'LockBitMap' not in method(window, 'WindowSurfaceMorphOS::' + name)
    free = method(window, 'WindowSurfaceMorphOS::Free()')
    assert free.index('DetachAllSnapshots()') < free.index('mDrawTarget = nullptr') < free.index('WaitBlit()') < free.index('FreeBitMap(')
    assert 'CreateDrawTargetForData(' not in window

    methods = [method(src, 'SourceSurfaceCairo::SourceSurfaceCairo('),
               method(src, 'SourceSurfaceCairo::~SourceSurfaceCairo()'),
               'void\n' + method(src, 'SourceSurfaceCairo::DrawTargetWillChange()'),
               method(dt, 'DrawTargetCairo::~DrawTargetCairo()'),
               'void\n' + method(dt, 'DrawTargetCairo::MarkSnapshotIndependent()'),
               'void\n' + method(dt, 'DrawTargetCairo::WillChange('),
               'bool\n' + method(dt, 'DrawTargetCairo::LockBits(').replace('DrawTargetCairo::LockBits(', 'DrawTargetCairo::RealLockBits(', 1),
               'void\n' + method(dt, 'DrawTargetCairo::ReleaseBits(').replace('DrawTargetCairo::ReleaseBits(', 'DrawTargetCairo::RealReleaseBits(', 1)]
    spec = importlib.util.spec_from_file_location('surface_tables', paths[6])
    tables = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(tables)
    table = io.StringIO()
    tables.generate(table)
    no_includes = lambda s: re.sub(r'^#include[^\n]*\n', '', s, flags=re.M)
    cpp = (TESTS / 'surface_mocks.cpp').read_text()
    cpp += '\nnamespace mozilla { namespace gfx {\n' + '\n'.join(methods) + '\n}}\n'
    cpp += '\n#define private public\n' + no_includes(header) + '\n#undef private\n'
    if not args.host_size:
        cpp += '\n#undef SIZE_MAX\n#define SIZE_MAX UINT32_MAX\n'
    cpp += table.getvalue() + '\n' + no_includes(window)
    cpp += (TESTS / 'surface_cases.cpp').read_text()
    flags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', '--libs', 'cairo'], text=True))
    with tempfile.TemporaryDirectory(prefix='morphos-ram-surface-') as directory:
        out = Path(directory)
        (out / 'check.cpp').write_text(cpp)
        command = [os.environ.get('CXX', 'clang++'), '-std=c++11', '-O1', '-g',
                   '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                   str(out / 'check.cpp'), '-o', str(out / 'check')] + flags
        build = subprocess.run(command, capture_output=True, text=True)
        assert build.returncode == 0, build.stderr
        run = subprocess.run([str(out / 'check')], capture_output=True, text=True,
                             env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0:halt_on_error=1'})
    assert source_pins == {str(p.relative_to(ENGINE)): hashlib.sha256(p.read_bytes()).hexdigest() for p in paths}
    result = {'scope': __doc__.strip(), 'pass': run.returncode == 0 and 'PASS all' in run.stdout,
              'returncode': run.returncode, 'buildReturncode': build.returncode, 'command': command,
              'SIZE_MAX_model': 'native host' if args.host_size else '32-bit bound',
              'leakCheck': 'Disabled under ptrace; explicit native allocation/release counts must balance',
              'cairo': subprocess.check_output(['pkg-config', '--modversion', 'cairo'], text=True).strip(),
              'sourceSHA256': source_pins, 'generatedCheckSHA256': hashlib.sha256(cpp.encode()).hexdigest(),
              'realCairoMethodsSHA256': [hashlib.sha256(s.encode()).hexdigest() for s in methods],
              'nativeIntervalCallWhitelist': sorted(calls), 'stdout': run.stdout, 'stderr': run.stderr}
    if args.output:
        args.output.write_text(json.dumps(result, indent=2) + '\n')
    print(run.stdout, end='')
    assert result['pass'], run.stderr


if __name__ == '__main__':
    main()
