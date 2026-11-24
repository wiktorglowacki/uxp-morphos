#!/usr/bin/env python3
"""Check real SVG size conversion calls the configured Factory limit helper."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]

def function(path, name):
    text = (root / path).read_text()
    start = text.index(name + '(')
    end = text.index('\n}', start) + 2
    return text[start:end]

convert = function('layout/svg/nsSVGUtils.cpp', 'nsSVGUtils::ConvertToSurfaceSize')
allowed = function('gfx/2d/Factory.cpp', 'Factory::AllowedSurfaceSize')
header = (root / 'layout/svg/nsSVGUtils.h').read_text()
limit = re.search(r'^#define NS_SVG_OFFSCREEN_MAX_DIMENSION .*$', header, re.M).group()
check = r'''
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
struct IntSize {int32_t width,height;IntSize(int32_t w,int32_t h):width(w),height(h){}};
struct gfxSize {double width,height;};
int32_t ClampToInt(double v) {
 return std::max<double>(std::numeric_limits<int32_t>::min(),
        std::min<double>(std::numeric_limits<int32_t>::max(),v));
}
struct Config {int32_t mMaxTextureSize,mMaxAllocSize;};
Config* sConfig=nullptr;
struct Factory {
 static bool CheckSurfaceSize(IntSize v,int32_t extent=0,int32_t alloc=0) {
  int64_t bytes=int64_t(v.width)*v.height*4;
  return v.width>0 && v.height>0 && bytes<=INT32_MAX &&
    (!extent || (v.width<=extent && v.height<=extent)) && (!alloc || bytes<=alloc);
 }
 static bool AllowedSurfaceSize(const IntSize&);
};
struct nsSVGUtils {static IntSize ConvertToSurfaceSize(const gfxSize&,bool*);};
''' + limit + '\nbool\n' + allowed + '\nIntSize\n' + convert + r'''
int main() {
 bool overflow;
 Config config{32767,500000000};sConfig=&config;
 auto size=nsSVGUtils::ConvertToSurfaceSize(gfxSize{20000,10000},&overflow);
 assert(overflow && size.width==4096 && size.height==4096);
 config={8192,500000000};
 size=nsSVGUtils::ConvertToSurfaceSize(gfxSize{10000,10},&overflow);
 assert(overflow && size.width==4096 && size.height==10);
 config={32767,500000000};
 size=nsSVGUtils::ConvertToSurfaceSize(gfxSize{100,10},&overflow);
 assert(!overflow && size.width==100 && size.height==10);
 sConfig=nullptr;
 size=nsSVGUtils::ConvertToSurfaceSize(gfxSize{20000,10000},&overflow);
 assert(!overflow && size.width==20000 && size.height==10000);
}
'''
with tempfile.TemporaryDirectory(prefix='svg-surface-limits-') as temp:
    cpp = Path(temp) / 'check.cpp'
    exe = Path(temp) / 'check'
    cpp.write_text(check)
    subprocess.run([os.environ.get('CXX','c++'), '-std=c++14','-Wall','-Wextra',
                    '-Werror',str(cpp),'-o',str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS: actual SVG conversion + Factory helper respect configured allocation/extent limits and no-config fallback')
