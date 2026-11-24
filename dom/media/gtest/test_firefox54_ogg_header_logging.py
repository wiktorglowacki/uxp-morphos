#!/usr/bin/env python3
"""Compile and execute actual Ogg header-failure log calls with real field types."""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path)
    parser.add_argument('--cxx', default='c++')
    parser.add_argument('--compile-only', action='store_true')
    args = parser.parse_args()
    source = (args.source or ROOT / 'dom/media/ogg/OggDemuxer.cpp').read_text()
    field = re.search(r'^  uint32_t mSerial;', (ROOT / 'dom/media/ogg/OggCodecState.h').read_text(), re.M).group()
    calls = re.findall(r'OGG_DEBUG\("(?:Ran out of header packets early|Failed to decode ogg header packet|Deactivating skeleton stream).*?(?:aState|mSkeletonState)->mSerial\);', source, re.S)
    assert len(calls) == 3
    code = r'''
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
struct State { FIELD };
static char output[256];
#define OGG_DEBUG(...) std::snprintf(output,sizeof(output),__VA_ARGS__)
static void check(bool ok){if(!ok)std::exit(41);}
int main(){
  State state;State* aState=&state;State* mSkeletonState=&state;
  const uint32_t values[]={0,0x7fffffffU,0x80000000U,0xffffffffU};
  const char* decimal[]={"0","2147483647","2147483648","4294967295"};
  for(unsigned i=0;i<4;i++){
    state.mSerial=values[i];char expected[256];
    CALL0
    std::snprintf(expected,sizeof(expected),"Ran out of header packets early; deactivating stream %s",decimal[i]);
    check(!std::strcmp(output,expected));
    CALL1
    std::snprintf(expected,sizeof(expected),"Failed to decode ogg header packet; deactivating stream %s",decimal[i]);
    check(!std::strcmp(output,expected));
    CALL2
    std::snprintf(expected,sizeof(expected),"Deactivating skeleton stream %s",decimal[i]);
    check(!std::strcmp(output,expected));
  }
  std::puts("PASS actual Ogg header log calls: 12 unsigned-ID states");
}
'''.replace('FIELD', field).replace('CALL0', calls[0]).replace('CALL1', calls[1]).replace('CALL2', calls[2])
    with tempfile.TemporaryDirectory(prefix='ff54-ogg-header-log-') as directory:
        path = Path(directory); (path / 'probe.cpp').write_text(code)
        command = [args.cxx, '-std=c++11', '-Wformat=2', '-Werror=format', '-Wformat-signedness']
        command += ['-fsyntax-only', str(path/'probe.cpp')] if args.compile_only else [str(path/'probe.cpp'), '-o', str(path/'probe')]
        subprocess.run(command, check=True)
        if not args.compile_only:
            subprocess.run([str(path/'probe')], check=True)


if __name__ == '__main__':
    main()
