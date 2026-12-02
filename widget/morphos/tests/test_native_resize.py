#!/usr/bin/env python3
"""Exercise production native resize geometry and retained-surface lifetime."""
from pathlib import Path
import re
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / 'nsWindow.cpp').read_text()
parts = []
for signature in [r'static int32_t\nNativeSizeLimit\(.*?',
                  r'void\nnsWindow::UpdateNativeSizeConstraints\(\)',
                  r'void\nnsWindow::NotifyWindowResized\(int32_t aWidth, int32_t aHeight\)',
                  r'bool\nnsWindow::PrepareNativeResize\(\)',
                  r'void\nnsWindow::OnNativeResize\(\)',
                  r'bool\nnsWindow::ReallocateSurface\(WindowSurfaceMorphOS\* aPrepared\)']:
    match = re.search(signature + r'\n\{.*?\n\}', source, re.S)
    assert match, signature
    parts.append(match.group())
for tag in ['WA_MinWidth, 1', 'WA_MinHeight, 1',
            'WA_MaxWidth, 0xffff', 'WA_MaxHeight, 0xffff']:
    assert tag in source, tag

stub = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#define NS_WARNING(message) ((void)0)
#define MEMF_LARGEST 0
static void MorphOSTrace(const char*,...) {}
static unsigned long AvailMem(int) { return 0; }
constexpr int eTransparencyOpaque=0, eWindowType_toplevel=0, nsSizeMode_Normal=0;
struct Point { int32_t width,height; Point(int a=0,int b=0):width(a),height(b) {} };
struct SizeConstraints { Point mMinSize, mMaxSize; };
struct LayoutDeviceIntRect {
  int32_t x=0,y=0,width=0,height=0;
  LayoutDeviceIntRect() {}
  LayoutDeviceIntRect(int a,int b,int c,int d):x(a),y(b),width(c),height(d) {}
  void SetRect(int a,int b,int c,int d) { x=a;y=b;width=c;height=d; }
};
struct Window {
  int Width=904,Height=728,BorderLeft=2,BorderRight=2,BorderTop=24,BorderBottom=4;
  int LeftEdge=10,TopEdge=20;
};
int limits[4], limitCalls=0, destroys=0, overlayDetaches=0;
void WindowLimits(Window* w,int a,int b,int c,int d) {
  assert(a>0 && b>0 && a<=w->Width && b<=w->Height);
  assert(c>=w->Width && d>=w->Height);
  limits[0]=a;limits[1]=b;limits[2]=c;limits[3]=d;++limitCalls;
}
struct LayerManager { void Destroy() { ++destroys; } };
// Buffers move between objects (Swap), so the counts are global.
int allocations=0, frees=0;bool failAllocate=false;
struct Surface {
  bool valid=false;int width=0,height=0;
  bool IsValid() { return valid; }
  int Width() { return width; } int Height() { return height; }
  bool Allocate(void*,int w,int h,const void* =nullptr,bool =true) {
    Free();if(failAllocate)return false;++allocations;valid=true;width=w;height=h;return true;
  }
  void TrimGpuCache() {}
  void Free() { if(valid)++frees;valid=false;width=height=0; }
  void Swap(Surface& o) { std::swap(valid,o.valid);std::swap(width,o.width);std::swap(height,o.height); }
  ~Surface() { Free(); }
};
using WindowSurfaceMorphOS=Surface;
struct Region { int clears=0;void SetEmpty() { ++clears; } };
template<class T> struct RefPtr { explicit RefPtr(T*) {} };
struct nsWindow;
struct Listener {
  int calls=0,width=0,height=0;
  bool destroyOnResize=false;
  void WindowResized(nsWindow* w,int wd,int ht);
};
struct nsWindow {
  Window* mWindow=nullptr;LayerManager* mLayerManager=nullptr;void* mScreen=nullptr;
  Listener* mWidgetListener=nullptr;Listener* mAttachedWidgetListener=nullptr;
  Surface mSurface,mAlphaSurface;Region mDirtyRegion;
  bool mIsDestroyed=false;
  bool mIsTransparent=false,mNativeSnapshotCurrent=false;uint64_t mNativeSnapshotGeneration=0;void InvalidateNativeSnapshot(){mNativeSnapshotCurrent=false;++mNativeSnapshotGeneration;}void SetTransparencyMode(int){mIsTransparent=false;}
  LayoutDeviceIntRect mBounds{12,44,900,700}, mNormalBounds{};SizeConstraints constraints;
  int mWindowType=eWindowType_toplevel, mSizeMode=nsSizeMode_Normal;
  bool mHasFullscreenGeometry=false, mHasNormalBounds=false, mPendingMaximize=false, mFullscreenBorderless=false;
  void* mAppIcon=nullptr;
  void* mMuiWindow=nullptr;
  void UpdateSizeModeFromNative() {}
  void OverlayDetach(bool=false) { ++overlayDetaches; }
  const void* GpuOwner() const { return nullptr; }
  bool AllowVramSurface() const { return true; }
  int invalidations=0;
  SizeConstraints GetSizeConstraints() { return constraints; }
  void Invalidate(LayoutDeviceIntRect r) {
    ++invalidations; assert(r.width==mBounds.width && r.height==mBounds.height);
  }
  void UpdateNativeSizeConstraints();
  void NotifyWindowResized(int32_t aWidth, int32_t aHeight);
  uint32_t mResizeRetryDelayMs=0;
  void ScheduleDeferredResize(bool) {}
  void CancelDeferredResize() {}
  bool PrepareNativeResize();
  void OnNativeResize();
  bool ReallocateSurface(WindowSurfaceMorphOS* aPrepared=nullptr);
};
void Listener::WindowResized(nsWindow* w,int wd,int ht) {
  ++calls;width=wd;height=ht;
  if (destroyOnResize) w->mIsDestroyed=true;
}
'''
checks = r'''
int main() {
  assert(NativeSizeLimit(0)==1 && NativeSizeLimit(28)==28);
  assert(NativeSizeLimit(INT32_MAX)==32767);
  assert(NativeSizeLimit(-10)==1);
  nsWindow widget;Window native;LayerManager manager;Listener listener, attached;int screen;
  widget.mWindow=&native;widget.mWidgetListener=&listener;widget.mAttachedWidgetListener=&attached;widget.mScreen=&screen;
  assert(widget.mSurface.Allocate(&screen,900,700) && allocations==1);
  widget.constraints.mMinSize={320,200};widget.constraints.mMaxSize={1024,768};
  widget.UpdateNativeSizeConstraints();
  assert(limits[0]==320 && limits[1]==200 && limits[2]==1024 && limits[3]==768);
  widget.constraints.mMinSize={2000,2000};widget.constraints.mMaxSize={100,100};
  widget.UpdateNativeSizeConstraints();
  assert(limits[0]==904 && limits[1]==728 && limits[2]==904 && limits[3]==728);
  widget.constraints.mMinSize={320,200};widget.constraints.mMaxSize={INT32_MAX,INT32_MAX};
  widget.mLayerManager=&manager;
  native.Width=804;native.Height=628;
  widget.OnNativeResize();
  assert(widget.mBounds.width==800 && widget.mBounds.height==600);
  assert(widget.mBounds.x==12 && widget.mBounds.y==44);
  // The new buffer exists before the old one is released.
  assert(destroys==1 && !widget.mLayerManager && allocations==2 && frees==1);
  assert(widget.mSurface.Width()==800 && widget.mSurface.Height()==600);
  assert(listener.calls==1 && listener.width==800 && listener.height==600);
  assert(attached.calls==1 && attached.width==800 && attached.height==600);
  assert(widget.mDirtyRegion.clears==1 && widget.invalidations==1);
  widget.mLayerManager=&manager;widget.OnNativeResize();
  assert(destroys==1 && widget.mLayerManager==&manager);
  assert(allocations==2 && listener.calls==1 && attached.calls==1);
  native.Width=1004;native.Height=778;widget.OnNativeResize();
  assert(destroys==2 && widget.mSurface.Width()==1000 && widget.mSurface.Height()==750);
  assert(allocations==3 && frees==2 && overlayDetaches==2);
  assert(listener.calls==2 && attached.calls==2 && attached.width==1000 && attached.height==750);
  assert(widget.invalidations==2);
  // Out of memory: the live buffer, layers and plane stay as they were.
  widget.mLayerManager=&manager;failAllocate=true;widget.mBounds.width=1200;
  assert(!widget.ReallocateSurface());failAllocate=false;
  assert(widget.mSurface.IsValid() && widget.mSurface.Width()==1000 && widget.mLayerManager==&manager);
  assert(destroys==2 && frees==2 && overlayDetaches==2);
  widget.mBounds.width=0;assert(!widget.ReallocateSurface());
  assert(destroys==3 && !widget.mLayerManager && frees==3 && !widget.mSurface.IsValid());
  // Destroy during mWidgetListener->WindowResized must skip mAttachedWidgetListener and Invalidate.
  listener.destroyOnResize=true;
  native.Width=1104;native.Height=828;widget.OnNativeResize();
  assert(listener.calls==3 && attached.calls==2 && widget.invalidations==2);
  widget.mIsDestroyed=false;listener.destroyOnResize=false;
  widget.mWindow=nullptr;int calls=limitCalls;widget.OnNativeResize();
  assert(limitCalls==calls);
}
'''
with tempfile.TemporaryDirectory(prefix='morphos-resize-') as folder:
    file = Path(folder) / 'check.cpp'
    binary = Path(folder) / 'check'
    file.write_text(stub + '\n'.join(parts) + checks)
    subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror',
                    str(file), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print('PASS native resize: limits, grow/shrink geometry, viewport and surface lifetime')
