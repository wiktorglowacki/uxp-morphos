#!/usr/bin/env python3
"""Compile real surface wrappers with map failures and literal/native pixel data.

Pass a configured host dist/include directory. --emit writes the standalone
fixture for a native SDK build; it does not qualify the integrated browser.
"""
from pathlib import Path
import argparse
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--include', type=Path, help='configured host dist/include')
parser.add_argument('--emit', type=Path, help='write C++ for a native SDK build')
parser.add_argument('--copy-source', type=Path, help='old helper source for regression comparison')
args = parser.parse_args()

def method(path, token):
    text = path.read_text()
    start = text.index(token)
    return text[start:text.index('\n}', start) + 2]

helpers = root / 'gfx/2d/DataSurfaceHelpers.cpp'
utils = root / 'gfx/thebes/gfxUtils.cpp'
copy_rect = method(args.copy_source or helpers, 'CopyRect(DataSourceSurface*')
copy_surface = method(root / 'gfx/2d/Factory.cpp', 'Factory::CopyDataSourceSurface(')
map_both = method(utils, 'MapSrcDest(DataSourceSurface*')
unmap_both = method(utils, 'UnmapSrcDest(DataSourceSurface*')
premultiply = method(utils, 'gfxUtils::PremultiplyDataSurface(')
unpremultiply = method(utils, 'gfxUtils::UnpremultiplyDataSurface(')
opaque = method(helpers, 'ConvertBGRXToBGRA(')
create_mapped = method(utils, 'MapSrcAndCreateMappedDest(DataSourceSurface*')
bitmap=(root/'dom/canvas/ImageBitmap.cpp').read_text()
a=bitmap.index('  RefPtr<DataSourceSurface> rgbaDataSurface =',bitmap.index('CreateImageFromRawData('))
z=bitmap.index('  // Create an Image from the BGRA SourceSurface.',a)
raw_bitmap=bitmap[a:z]
a=bitmap.index('    if (dstSurface->Map(DataSourceSurface::MapType::READ_WRITE, &dstMap))')
z=bitmap.index('    mSurface = dstSurface;',a)
prepare_bitmap=bitmap[a:z]
check = r'''
#ifdef NDEBUG
#error Compile this standalone regression with assertions enabled (-UNDEBUG).
#endif
#include "Swizzle.h"
#include "Rect.h"
#include "Tools.h"
#include "mozilla/PodOperations.h"
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
// Always-on checks exit normally on failure, avoiding native abort requesters.
static unsigned checks = 0;
#undef assert
#define assert(value) do { ++checks; if (!(value)) { std::fprintf(stderr, "FAIL line%d:%s\n", __LINE__, #value); std::exit(20); } } while (0)
#define NS_WARNING(msg) ((void)0)
#define NS_WARN_IF(value) (value)
struct FixtureLog {template<class T>FixtureLog& operator<<(const T&){return *this;}};
#define gfxCriticalError() FixtureLog()
#define MOZ2D_WARN_IF(value) (value)
#ifdef XP_MORPHOS
void nsTraceRefcnt::WalkTheStack(FILE*) {}
#endif
using mozilla::PodCopy;
using namespace mozilla::gfx;
// The maps are deliberately controllable; the production wrapper bodies below
// are unchanged. Actual Swizzle.cpp and the real native-format adapter are linked.
struct DataSourceSurface {
  enum MapType { READ, WRITE, READ_WRITE };
  struct MappedSurface {uint8_t* mData; int32_t mStride;};
  IntSize size; SurfaceFormat format; int32_t stride;
  alignas(uint32_t) uint8_t bytes[256];
  bool fail = false, failReadWrite = false, mapped = false;
  int attempts = 0, maps = 0, unmaps = 0;
  DataSourceSurface(IntSize s, SurfaceFormat f, int st)
    : size(s), format(f), stride(st) {std::memset(bytes, 0xCD, sizeof(bytes));}
  IntSize GetSize() {return size;}
  SurfaceFormat GetFormat() {return format;}
  int32_t Stride() {return stride;}
  bool Map(MapType type, MappedSurface* out) {
    ++attempts;
    if (fail || (type == READ_WRITE && failReadWrite)) return false;
    assert(!mapped);mapped = true;++maps;
    out->mData = bytes;out->mStride = stride;return true;
  }
  void Unmap() {assert(mapped);mapped = false;++unmaps;}
  struct ScopedMap {
    DataSourceSurface* surface;MappedSurface map;bool mapped;
    ScopedMap(DataSourceSurface* s, MapType type):surface(s),mapped(s->Map(type,&map)){}
    ~ScopedMap(){if(mapped)surface->Unmap();}
    bool IsMapped(){return mapped;}
    int32_t GetStride(){return map.mStride;}
    const MappedSurface* GetMappedSurface(){return &map;}
  };
};
uint8_t* DataAtOffset(DataSourceSurface* s,const DataSourceSurface::MappedSurface* map,const IntPoint& p) {
  return map->mData + p.y * map->mStride + p.x * BytesPerPixel(s->GetFormat());
}
template<class T>struct RefPtr {
  T* p=nullptr;RefPtr()=default;RefPtr(T* v):p(v){}
  T* operator->()const{return p;}operator T*()const{return p;}
};
DataSourceSurface* nextSurface=nullptr;
struct Factory {
  static bool CopyDataSourceSurface(DataSourceSurface*,DataSourceSurface*);
  static DataSourceSurface* CreateDataSourceSurfaceWithStride(IntSize,SurfaceFormat,int32_t){return nextSurface;}
  static DataSourceSurface* CreateDataSourceSurface(IntSize,SurfaceFormat){return nextSurface;}
};
struct BitmapSource {DataSourceSurface* data;DataSourceSurface* GetDataSurface(){return data;}};
struct gfxUtils {
  static bool PremultiplyDataSurface(DataSourceSurface*,DataSourceSurface*);
  static bool UnpremultiplyDataSurface(DataSourceSurface*,DataSourceSurface*);
};
bool
''' + copy_surface + '\nstatic bool\n' + map_both + '\nstatic void\n' + unmap_both + '\nbool\n' + premultiply + '\nbool\n' + unpremultiply + '\nvoid\n' + opaque + '\nbool\n' + copy_rect + '\nstatic bool\n' + create_mapped + r'''
DataSourceSurface* ConvertRawBitmap(BitmapSource* rgbaSurface) {
''' + raw_bitmap + r'''
  return bgraDataSurface;
}
DataSourceSurface* PrepareBitmap(DataSourceSurface* mSurface) {
  RefPtr<DataSourceSurface> dstSurface=mSurface,srcSurface;
  DataSourceSurface::MappedSurface srcMap,dstMap;
''' + prepare_bitmap + r'''
  return dstSurface;
}
int main(int argc, char**) {
  if (argc > 1) { assert(false); }
  // Explicit byte tags retain GL's contract on either endian architecture.
  DataSourceSurface src(IntSize(2,2),SurfaceFormat::R8G8B8A8,12);
  DataSourceSurface dst(IntSize(2,2),SurfaceFormat::B8G8R8A8,16);
  const uint8_t rgba[] = {9,31,127,255, 255,2,43,128};
  std::memcpy(src.bytes,rgba,8);std::memcpy(src.bytes+12,rgba,8);
  assert(Factory::CopyDataSourceSurface(&src,&dst));
  for(int y=0;y<2;++y)for(int x=0;x<2;++x){
    const uint8_t* s=rgba+x*4;uint8_t* d=dst.bytes+y*16+x*4;
    assert(d[0]==s[2]&&d[1]==s[1]&&d[2]==s[0]&&d[3]==s[3]);
  }
  assert(dst.bytes[8]==0xCD&&dst.bytes[24]==0xCD);
  assert(src.maps==1&&src.unmaps==1&&dst.maps==1&&dst.unmaps==1);
  // A destination-map failure releases the successful source map.
  dst.fail=true;assert(!Factory::CopyDataSourceSurface(&src,&dst));
  assert(!src.mapped&&src.maps==src.unmaps&&!dst.mapped);
  src.fail=true;int attempts=dst.attempts;
  assert(!Factory::CopyDataSourceSurface(&src,&dst)&&dst.attempts==attempts);
  src.fail=dst.fail=false;
  // Opaque byte conversion forces the last byte, never the native-word alpha.
  src.format=SurfaceFormat::B8G8R8X8;dst.format=SurfaceFormat::B8G8R8A8;
  assert(Factory::CopyDataSourceSurface(&src,&dst));
  assert(dst.bytes[0]==src.bytes[0]&&dst.bytes[3]==255);

  // Canvas/Cairo/Skia buffers are native ARGB words despite legacy B8 tags.
  alignas(uint32_t) uint32_t words[]={0x00112233,0x00445566};
  ConvertBGRXToBGRA(reinterpret_cast<uint8_t*>(words),IntSize(2,1),8);
  assert(words[0]==0xFF112233&&words[1]==0xFF445566);
  DataSourceSurface native(IntSize(1,1),SurfaceFormat::B8G8R8A8,8);
  *reinterpret_cast<uint32_t*>(native.bytes)=0x80402010;
  assert(gfxUtils::PremultiplyDataSurface(&native,&native));
  assert(*reinterpret_cast<uint32_t*>(native.bytes)==0x80211109);
  assert(native.maps==1&&native.unmaps==1);
  assert(gfxUtils::UnpremultiplyDataSurface(&native,&native));
  assert(*reinterpret_cast<uint32_t*>(native.bytes)==0x80412111);
  assert(native.maps==2&&native.unmaps==2);
  DataSourceSurface separate(IntSize(1,1),SurfaceFormat::B8G8R8A8,8);
  separate.fail=true;assert(!gfxUtils::PremultiplyDataSurface(&native,&separate));
  assert(native.maps==native.unmaps&&!native.mapped);
  separate.fail=false;assert(gfxUtils::PremultiplyDataSurface(&native,&separate));
  assert(native.maps==native.unmaps&&separate.maps==separate.unmaps);

  // Allocation/map failures in the actual helper release every acquired map.
  RefPtr<DataSourceSurface> mappedDest;
  DataSourceSurface::MappedSurface sm,dm;
  nextSurface=nullptr;
  assert(!MapSrcAndCreateMappedDest(&native,&mappedDest,&sm,&dm));
  assert(native.maps==native.unmaps&&!native.mapped);
  nextSurface=&separate;separate.fail=true;
  assert(!MapSrcAndCreateMappedDest(&native,&mappedDest,&sm,&dm));
  assert(native.maps==native.unmaps&&!native.mapped);
  separate.fail=false;
  assert(MapSrcAndCreateMappedDest(&native,&mappedDest,&sm,&dm));
  UnmapSrcDest(&native,mappedDest);
  assert(native.maps==native.unmaps&&separate.maps==separate.unmaps);

  DataSourceSurface bitmapRGBA(IntSize(2,2),SurfaceFormat::R8G8B8A8,12);
  DataSourceSurface bitmapBGRA(IntSize(2,2),SurfaceFormat::B8G8R8A8,12);
  std::memcpy(bitmapRGBA.bytes,rgba,8);std::memcpy(bitmapRGBA.bytes+12,rgba,8);
  BitmapSource bitmap{nullptr};nextSurface=&bitmapBGRA;
  assert(!ConvertRawBitmap(&bitmap));
  bitmap.data=&bitmapRGBA;nextSurface=nullptr;
  assert(!ConvertRawBitmap(&bitmap));
  nextSurface=&bitmapBGRA;bitmapRGBA.fail=true;
  assert(!ConvertRawBitmap(&bitmap));bitmapRGBA.fail=false;
  bitmapBGRA.fail=true;
  assert(!ConvertRawBitmap(&bitmap));
  assert(bitmapRGBA.maps==bitmapRGBA.unmaps);
  bitmapBGRA.fail=false;
  assert(ConvertRawBitmap(&bitmap)==&bitmapBGRA);
  assert(*reinterpret_cast<uint32_t*>(bitmapBGRA.bytes)==0xFF091F7F);
  assert(*reinterpret_cast<uint32_t*>(bitmapBGRA.bytes+4)==0x80FF022B);
  assert(bitmapBGRA.bytes[8]==0xCD&&bitmapBGRA.bytes[20]==0xCD);
  assert(PrepareBitmap(&bitmapBGRA)==&bitmapBGRA);
  assert(*reinterpret_cast<uint32_t*>(bitmapBGRA.bytes)==0xFF091F7F);
  assert(*reinterpret_cast<uint32_t*>(bitmapBGRA.bytes+4)==0x80800216);
  assert(bitmapRGBA.maps==bitmapRGBA.unmaps&&bitmapBGRA.maps==bitmapBGRA.unmaps);
  assert(PrepareBitmap(&bitmapRGBA)==&bitmapRGBA);
  assert(bitmapRGBA.maps==bitmapRGBA.unmaps);
  bitmapRGBA.failReadWrite=true;nextSurface=nullptr;
  assert(!PrepareBitmap(&bitmapRGBA));
  assert(bitmapRGBA.maps==bitmapRGBA.unmaps);
  DataSourceSurface bitmapCopy(IntSize(2,2),SurfaceFormat::R8G8B8A8,12);
  nextSurface=&bitmapCopy;bitmapCopy.fail=true;
  assert(!PrepareBitmap(&bitmapRGBA));
  assert(bitmapRGBA.maps==bitmapRGBA.unmaps);
  bitmapCopy.fail=false;
  assert(PrepareBitmap(&bitmapRGBA)==&bitmapCopy);
  assert(bitmapRGBA.maps==bitmapRGBA.unmaps&&bitmapCopy.maps==bitmapCopy.unmaps);

  // CopyRect must copy 16-bit pixels with source/destination row padding.
  DataSourceSurface rgb565(IntSize(3,2),SurfaceFormat::R5G6B5_UINT16,8);
  DataSourceSurface copied(IntSize(4,3),SurfaceFormat::R5G6B5_UINT16,12);
  uint16_t* row0=reinterpret_cast<uint16_t*>(rgb565.bytes);
  uint16_t* row1=reinterpret_cast<uint16_t*>(rgb565.bytes+8);
  row0[0]=0xF800;row0[1]=0x07E0;row0[2]=0x001F;
  row1[0]=0xFFFF;row1[1]=0x0000;row1[2]=0x1234;
  assert(CopyRect(&rgb565,&copied,IntRect(1,0,2,2),IntPoint(1,1)));
  assert(*reinterpret_cast<uint16_t*>(copied.bytes+14)==0x07E0);
  assert(*reinterpret_cast<uint16_t*>(copied.bytes+16)==0x001F);
  assert(*reinterpret_cast<uint16_t*>(copied.bytes+26)==0x0000);
  assert(*reinterpret_cast<uint16_t*>(copied.bytes+28)==0x1234);
  assert(copied.bytes[12]==0xCD&&copied.bytes[18]==0xCD);
  assert(!rgb565.mapped&&!copied.mapped);
  copied.fail=true;
  assert(!CopyRect(&rgb565,&copied,IntRect(1,0,2,2),IntPoint(1,1)));
  assert(rgb565.maps==rgb565.unmaps);
  assert(!CopyRect(&rgb565,&copied,IntRect(0,0,0,0),IntPoint(0,0)));
  std::printf("PASS real surface wrappers:literal bytes/native ARGB,padded16bit copy,in-place and map-failure cleanup checks=%u\n", checks);
}
'''
if args.emit:
    args.emit.write_text(check)
else:
    if not args.include:
        parser.error('--include is required to compile, or use --emit')
    with tempfile.TemporaryDirectory(prefix='swizzle-surfaces-') as temp:
        cpp=Path(temp)/'check.cpp';exe=Path(temp)/'check';cpp.write_text(check)
        exported=Path(temp)/'include/mozilla';exported.mkdir(parents=True)
        (exported/'gfx').symlink_to(root/'gfx/2d',target_is_directory=True)
        subprocess.run([os.environ.get('CXX','c++'),'-std=c++17','-O2',
                        '-I'+str(Path(temp)/'include'),'-I'+str(args.include),'-I'+str(root/'gfx/2d'),
                        str(root/'gfx/2d/Swizzle.cpp'),str(cpp),'-o',str(exe)],check=True)
        subprocess.run([str(exe)],check=True)
