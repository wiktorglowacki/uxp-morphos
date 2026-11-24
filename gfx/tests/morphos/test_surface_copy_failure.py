#!/usr/bin/env python3
"""Exercise the actual surface-copy body with failed mappings and padded rows."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
source = (root / 'gfx/2d/Factory.cpp').read_text()
body = source[source.index('static uint16_t\nPackRGB565('):
              source.index('\nalready_AddRefed<DrawEventRecorder>\nFactory::CreateEventRecorderForFile(')]
harness = r'''
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#define MOZ_ASSERT(...) assert((__VA_ARGS__))
struct IntSize { int width=2, height=2; bool operator==(const IntSize&) const { return true; } };
enum class SurfaceFormat { R8G8B8A8, R8G8B8X8, B8G8R8A8, B8G8R8X8, R5G6B5_UINT16 };
static size_t BytesPerPixel(SurfaceFormat f) { return f==SurfaceFormat::R5G6B5_UINT16 ? 2 : 4; }
struct DataSourceSurface {
  enum class MapType { READ, WRITE };
  struct MappedSurface { uint8_t* mData; int mStride; };
  SurfaceFormat format;
  bool fail=false, mapped=false;
  unsigned maps=0, unmaps=0;
  std::array<uint8_t,32> bytes;
  explicit DataSourceSurface(SurfaceFormat f):format(f) { bytes.fill(0xa5); }
  IntSize GetSize() const { return {}; }
  SurfaceFormat GetFormat() const { return format; }
  bool Map(MapType, MappedSurface* m) {
    ++maps; assert(!mapped);
    if(fail) return false;
    mapped=true; m->mData=bytes.data(); m->mStride=12; return true;
  }
  void Unmap() { assert(mapped); mapped=false; ++unmaps; }
};
struct Factory { static bool CopyDataSourceSurface(DataSourceSurface*, DataSourceSurface*); };
''' + body + r'''
int main() {
  unsigned checks=0;
  for(auto sf:{SurfaceFormat::R8G8B8A8,SurfaceFormat::R8G8B8X8,
               SurfaceFormat::B8G8R8A8,SurfaceFormat::B8G8R8X8}) {
    for(auto df:{SurfaceFormat::R8G8B8A8,SurfaceFormat::R8G8B8X8,
                 SurfaceFormat::B8G8R8A8,SurfaceFormat::B8G8R8X8,SurfaceFormat::R5G6B5_UINT16}) {
      for(unsigned failure:{0u,1u,2u}) {
        DataSourceSurface src(sf), dst(df);
        src.fail=failure==1; dst.fail=failure==2;
        for(unsigned y=0;y<2;y++) for(unsigned x=0;x<8;x++) src.bytes[y*12+x]=10+y*50+x*7;
        auto original=src.bytes, wanted=dst.bytes;
        const bool swap=(sf==SurfaceFormat::B8G8R8A8||sf==SurfaceFormat::B8G8R8X8)!=
                        (df==SurfaceFormat::B8G8R8A8||df==SurfaceFormat::B8G8R8X8);
        const bool mask=(sf==SurfaceFormat::R8G8B8X8||sf==SurfaceFormat::B8G8R8X8)&&
                        (df==SurfaceFormat::R8G8B8A8||df==SurfaceFormat::B8G8R8A8);
        if(!failure) for(unsigned y=0;y<2;y++) for(unsigned x=0;x<2;x++) {
          const auto* p=src.bytes.data()+y*12+x*4;
          auto* q=wanted.data()+y*12+x*BytesPerPixel(df);
          uint8_t r=p[swap?2:0],g=p[1],b=p[swap?0:2];
          if(df==SurfaceFormat::R5G6B5_UINT16) {
            uint16_t rgb=(uint16_t(r>>3)<<11)|(uint16_t(g>>2)<<5)|(b>>3);
            memcpy(q,&rgb,sizeof(rgb));
          } else { q[0]=r;q[1]=g;q[2]=b;q[3]=mask?255:p[3]; }
        }
        assert(Factory::CopyDataSourceSurface(&src,&dst)==!failure);
        if(dst.bytes!=wanted) fprintf(stderr,"copy mismatch src=%u dest=%u failure=%u\n",unsigned(sf),unsigned(df),failure);
        assert(src.bytes==original && dst.bytes==wanted && !src.mapped && !dst.mapped);
        assert(src.maps==1 && src.unmaps==(failure==1?0u:1u));
        assert(dst.maps==(failure==1?0u:1u) && dst.unmaps==(!failure?1u:0u));
        src.fail=dst.fail=false;
        assert(Factory::CopyDataSourceSurface(&src,&dst));
        assert(!src.mapped && !dst.mapped);
        ++checks;
      }
    }
  }
  printf("actual surface copy: %u format/map-failure/retry cases PASS\n",checks);
}
'''
with tempfile.TemporaryDirectory(prefix='.surface-copy-', dir=Path(__file__).parent) as directory:
    p = Path(directory)
    (p / 'check.cpp').write_text(harness)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++14', '-Wall', '-Wextra',
                    '-Werror', str(p / 'check.cpp'), '-o', str(p / 'check')], check=True)
    subprocess.run([str(p / 'check')], check=True)
