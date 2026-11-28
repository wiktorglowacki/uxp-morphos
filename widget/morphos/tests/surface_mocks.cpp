// Host-only SDK/Cairo declarations; actual production methods follow this.
// Actual WindowSurface header/cpp and eight actual Cairo methods follow this.
#include <cairo.h>
#include <cassert>
#include <cstdint>
#include <cstddef>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <algorithm>
#define MOZ_ASSERT assert
#undef CAIRO_HAS_WIN32_SURFACE
static bool nativeLocked = false;
static unsigned nativeLocks = 0, nativeUnlocks = 0, nativeAttempts = 0;
static unsigned bitsLocks = 0, bitsUnlocks = 0, allocations = 0, releases = 0;
static bool failBitmap = false, failTarget = false, invalidTarget = false;
static unsigned allocationAt=0, waitCalls=0, factoryCalls=0, badQueries=0;
// 0: allocation failure, -1: planar, otherwise native pixel format.
static std::vector<int> allocationPlan;
static std::vector<uint32_t> allocationFlags;
static int ramPadding=0;
static void OutsideNative() { assert(!nativeLocked); }
static void MorphOSTrace(const char*, ...) { OutsideNative(); }
// The WebGL call trace lives in gfx/gl; the present path's lines are off here.
extern "C" void MorphOSGPUCallLine(const char*, ...) { OutsideNative(); }
extern "C" void MorphOSGPUCallLinesHeld(int) {}
// MorphOSCompat.c is not linked into this host check; the gated WaitBlit arm
// stays off so the production Lock() keeps its R52 behaviour here.
static int MorphOSEnvValueIsOne(const char* aValue) { (void)aValue; return 0; }
static int MorphOSEnvValueIsZero(const char* aValue) { (void)aValue; return 0; }
using APTR = void*;
struct BitMap; struct RastPort { struct BitMap* BitMap=nullptr; }; struct Screen { struct RastPort RastPort; };
enum { PIXFMT_ARGB32=1, PIXFMT_BGRA32=2, PIXFMT_RGBA32=3, PIXFMT_LUT8=4, BMF_MINPLANES=1, BMF_CLEAR=2,
       BMF_SPECIALFMT=4, BMF_DISPLAYABLE=8, RECTFMT_ARGB=0, CYBRMATTR_ISCYBERGFX=1, CYBRMATTR_PIXFMT=2,
       LBMI_BASEADDRESS=1, LBMI_BYTESPERROW=2, LBMI_PIXFMT=3, TAG_DONE=0 };
#define SHIFT_PIXFMT(x) ((x)<<16)
struct BitMap {
  std::vector<uint8_t> bytes;
  uint8_t* base;
  uint32_t stride, format = PIXFMT_ARGB32;
  bool lockFails = false, cyber = true;
  BitMap(int w, int h): bytes(64 + (w*4+16)*h, 0xa5),
    base(bytes.data()+32), stride(w*4+16) {
    for (int y=0;y<h;y++) memset(base+y*stride,0,w*4);
  }
};
static BitMap* AllocBitMap(int w,int h,int,uint32_t flags,void*) {
  OutsideNative(); allocationFlags.push_back(flags);
  const int plan=allocationAt<allocationPlan.size() ? allocationPlan[allocationAt++] : ((flags & BMF_DISPLAYABLE) ? PIXFMT_BGRA32 : PIXFMT_ARGB32);
  if (failBitmap || !plan) return nullptr;
  ++allocations; auto* b=new BitMap(w,h);
  b->cyber=plan!=-1; if (plan>0) b->format=uint32_t(plan);
  return b;
}
static void FreeBitMap(BitMap* b) { OutsideNative(); ++releases; delete b; }
static uint32_t GetCyberMapAttr(BitMap* b,int tag) {
  OutsideNative(); if (tag==CYBRMATTR_ISCYBERGFX) return b->cyber;
  if (!b->cyber) ++badQueries;
  return b->format;
}
static bool uploadPending=false; static void WaitBlit() { OutsideNative(); ++waitCalls; uploadPending=false; }
static APTR nativeHandle=nullptr;
static APTR LockBitMapTags(BitMap* b,int,void** base,int,uint32_t* stride,int,uint32_t* format,int) {
  OutsideNative(); ++nativeAttempts;
  if (b->lockFails) return nullptr;
  *base=b->base; *stride=b->stride; *format=b->format;
  nativeLocked=true; nativeHandle=b; ++nativeLocks; return b;
}
static void UnLockBitMap(APTR h) {
  assert(nativeLocked && h && h==nativeHandle); nativeLocked=false; nativeHandle=nullptr; ++nativeUnlocks;
}
namespace mozilla {
template<class T> class RefPtr {
 public:
  RefPtr(T* p=nullptr): ptr(p) { if (ptr) ptr->AddRef(); }
  RefPtr(const RefPtr& p): RefPtr(p.ptr) {}
  ~RefPtr() { if (ptr) ptr->Release(); }
  RefPtr& operator=(T* p) { if (p) p->AddRef(); if (ptr) ptr->Release(); ptr=p; return *this; }
  RefPtr& operator=(const RefPtr& p) { return *this=p.ptr; }
  void swap(RefPtr& p) { std::swap(ptr,p.ptr); }
  operator T*() const { return ptr; }
  T* operator->() const { return ptr; }
 private: T* ptr;
};
namespace gfx {
struct IntSize {
  int32_t width,height;
  IntSize(int32_t w=0,int32_t h=0):width(w),height(h) {}
  bool operator!=(IntSize b) const { return width!=b.width || height!=b.height; }
};
struct IntPoint {
  int32_t x,y;
  IntPoint(int32_t a=0,int32_t b=0):x(a),y(b) {}
  bool operator!=(IntPoint p) const { return x!=p.x || y!=p.y; }
};
struct PointDouble {
  double x,y;
  PointDouble(double a=0,double b=0):x(a),y(b) {}
  PointDouble(IntPoint p):x(p.x),y(p.y) {}
  PointDouble operator-() const { return {-x,-y}; }
  bool operator!=(PointDouble p) const { return x!=p.x || y!=p.y; }
};
struct IntRect {
  int32_t x,y,width,height;
  IntRect(int32_t a,int32_t b,int32_t w,int32_t h):x(a),y(b),width(w),height(h) {}
  bool IsEmpty() const { return width<=0 || height<=0; }
  int32_t YMost() const { return y+height; }
};
enum class SurfaceFormat { B8G8R8A8, A8R8G8B8, A8R8G8B8_UINT32=B8G8R8A8 };
enum class BackendType { CAIRO };
enum class DrawTargetType { SOFTWARE_RASTER, HARDWARE_RASTER };
static cairo_content_t GfxFormatToCairoContent(SurfaceFormat) { return CAIRO_CONTENT_COLOR_ALPHA; }
// Deliberately reproduce Types.h's actual native-word alias, including BE.
static SurfaceFormat CairoFormatToGfxFormat(cairo_format_t) { return SurfaceFormat::A8R8G8B8_UINT32; }
struct Path {};
class DrawTargetCairo;
class SourceSurfaceCairo {
 public:
  SourceSurfaceCairo(cairo_surface_t*,const IntSize&,const SurfaceFormat&,DrawTargetCairo*);
  ~SourceSurfaceCairo(); void DrawTargetWillChange();
  void AddRef() { OutsideNative(); ++refs; }
  void Release() { OutsideNative(); if (!--refs) delete this; }
  unsigned refCount() const { return refs; }
  cairo_surface_t* Surface() const { return mSurface; }
 private:
  unsigned refs=0; IntSize mSize; SurfaceFormat mFormat;
  cairo_surface_t* mSurface; DrawTargetCairo* mDrawTarget;
};
class DrawTargetCairo {
 public:
  explicit DrawTargetCairo(IntSize size): mSize(size) {
    OutsideNative();
    if (ramPadding) {
      // Synthetic owned, padded RAM image to exercise the stride contract.
      // Its vector outlives the Cairo surface and retained target references.
      mPixels.assign((size.width*4+ramPadding)*size.height,0);
      mSurface=cairo_image_surface_create_for_data(mPixels.data(),CAIRO_FORMAT_ARGB32,
        size.width,size.height,size.width*4+ramPadding);
    } else {
      mSurface=cairo_image_surface_create(CAIRO_FORMAT_ARGB32,size.width,size.height);
    }
    mContext=cairo_create(mSurface);
  }
  ~DrawTargetCairo();
  void AddRef() { OutsideNative(); ++refs; }
  void Release() { OutsideNative(); if (!--refs) delete this; }
  DrawTargetType GetType() const { return DrawTargetType::SOFTWARE_RASTER; }
  bool IsValid() { OutsideNative(); return !invalidTarget && cairo_surface_status(mSurface)==CAIRO_STATUS_SUCCESS; }
  void MarkSnapshotIndependent(); void WillChange(const Path* =nullptr);
  void DetachAllSnapshots() { OutsideNative(); MarkSnapshotIndependent(); }
  void Flush() { OutsideNative(); cairo_surface_flush(cairo_get_group_target(mContext)); }
  bool LockBits(uint8_t** p,IntSize* z,int32_t* s,SurfaceFormat* f,IntPoint* o=nullptr) {
    OutsideNative(); if (failBits) return false;
    bool ok=RealLockBits(p,z,s,f,o);
    if (ok) { ++bitsLocks; if (overrideStride) *s=overrideStride; if (overrideFormat) *f=SurfaceFormat::A8R8G8B8;
      if (overrideSize) *z=IntSize(1,1); if (offsetData) ++*p; if (nullData) *p=nullptr; }
    return ok;
  }
  void ReleaseBits(uint8_t* p) {
    OutsideNative(); assert(!uploadPending); ++bitsUnlocks;
    // Invalid-property tests still release the exact pointer supplied by LockBits.
    if (offsetData) --p;
    if (nullData) p=static_cast<uint8_t*>(mLockedBits);
    RealReleaseBits(p);
  }
  bool RealLockBits(uint8_t**,IntSize*,int32_t*,SurfaceFormat*,IntPoint*);
  void RealReleaseBits(uint8_t*);
  RefPtr<SourceSurfaceCairo> Snapshot() {
    OutsideNative(); if (!mSnapshot) mSnapshot=new SourceSurfaceCairo(mSurface,mSize,SurfaceFormat::A8R8G8B8_UINT32,this);
    return mSnapshot;
  }
  uint8_t* Pixels() { OutsideNative(); return cairo_image_surface_get_data(mSurface); }
  int Stride() { OutsideNative(); return cairo_image_surface_get_stride(mSurface); }
  bool HasBits() const { return mLockedBits; }
  bool failBits=false, overrideFormat=false, overrideSize=false, offsetData=false, nullData=false;
  int32_t overrideStride=0;
 private:
  std::vector<uint8_t> mPixels;
  unsigned refs=0; IntSize mSize; cairo_t* mContext; cairo_surface_t* mSurface;
  cairo_font_options_t* mFontOptions=nullptr; uint8_t* mLockedBits=nullptr;
  RefPtr<SourceSurfaceCairo> mSnapshot;
};
using DrawTarget=DrawTargetCairo;
struct Factory {
  static RefPtr<DrawTarget> CreateDrawTarget(BackendType,IntSize size,SurfaceFormat) {
    OutsideNative(); ++factoryCalls; if (failTarget) return nullptr; return new DrawTarget(size);
  }
};
}
namespace widget {
// The opt-in GPU target is never requested here: no surface case passes an owner.
static unsigned gpuRequests = 0;
class WindowGPU {
 public:
  static WindowGPU* Create(Screen*,int32_t,int32_t,const void* owner,RefPtr<gfx::DrawTarget>*) {
    OutsideNative(); ++gpuRequests; assert(!owner); return nullptr;
  }
  void MakeCurrent() { assert(false); }
  void Finish() { assert(false); }
  void FreeGpuResources() { assert(false); }
  struct BitMap* BitMap() const { assert(false); return nullptr; }
};
}}
struct gfxUtils {
  static const uint8_t sPremultiplyTable[65536],sUnpremultiplyTable[65536];
};
// Exact mock boundary: byte conversion, counts and source lifetime; not driver proof.
static int uploadCount = -1;
static unsigned uploadCalls = 0;

static void InitRastPort(RastPort* rp) { OutsideNative(); rp->BitMap=nullptr; }
static uint32_t WritePixelArray(void* source,uint16_t sx,uint16_t sy,uint16_t stride,
  RastPort* rp,uint16_t dx,uint16_t dy,uint16_t w,uint16_t h,uint8_t format) {
  OutsideNative(); assert(bitsLocks>bitsUnlocks); assert(format==RECTFMT_ARGB);
  assert(rp && rp->BitMap && rp->BitMap->format==PIXFMT_BGRA32);
  ++uploadCalls; uploadPending=true;
  auto* src=static_cast<uint8_t*>(source); auto* b=rp->BitMap;
  for(unsigned y=0;y<h;++y) for(unsigned x=0;x<w;++x) {
    auto* s=src+(sy+y)*stride+(sx+x)*4;auto* d=b->base+(dy+y)*b->stride+(dx+x)*4;
    for(unsigned c=0;c<4;++c)d[c]=s[3-c];
  }
  return uploadCount<0 ? uint32_t(w)*h : uint32_t(uploadCount);
}
