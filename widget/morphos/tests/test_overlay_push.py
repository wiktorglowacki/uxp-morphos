#!/usr/bin/env python3
"""Compile the actual overlay push guard (OverlayPushFrame, OverlaySameLayout,
the paint-side live reset, OverlayStale) against narrow doubles."""
from pathlib import Path
import subprocess, tempfile
p = Path(__file__).resolve().parents[3]
window = (p / 'widget/morphos/nsWindow.cpp').read_text()
header = (p / 'widget/morphos/nsWindow.h').read_text()
layer = (p / 'gfx/layers/basic/BasicImageLayer.cpp').read_text()
vfc = (p / 'dom/media/VideoFrameContainer.cpp').read_text()
def body(s, signature):
    a = s.index(signature); b = s.index('\n}', a) + 2; return s[a:b]
same = body(window, 'static bool\nOverlaySameLayout(')
push = body(window, 'bool\nnsWindow::OverlayPushFrame(')
paint = body(window, 'void\nnsWindow::Paint(')
a = paint.index('  if (mOverlayLive &&'); reset = paint[a:paint.index('\n  }', a) + 4]
a = paint.index('  const bool wasLive = mOverlayLive;'); capture = paint[a:paint.index(';', paint.index('destBefore', a)) + 1]
a = paint.index('        if (mOverlayLive &&\n            !region.Contains('); covered = paint[a:paint.index('\n        }', a) + 10]
assert paint.index(capture) < paint.index(reset) < paint.index('listener->PaintWindow(this, region);') < paint.index(covered)
blit = body(window, 'void\nnsWindow::BlitRegionLocked(')
a = blit.index('  if (failed) {'); failedTail = blit[a:blit.rindex('\n}')]
# Both early returns that skip part of the blit end liveness first.
assert blit.count('mOverlayLive = false;\n      return;') + blit.count('mOverlayLive = false;\n        return;') == 2
a = header.index('  void OverlayStale('); stale = header[a:header.index('\n  }', a) + 4]
# Every detach ends liveness; only a successful present starts it.
assert 'mOverlayOwner = nullptr;\n  mOverlayLive = false;' in body(window, 'void\nnsWindow::OverlayDetach(')
present = body(window, 'bool\nnsWindow::OverlayPresent(')
assert present.count('mOverlayLive = true;') == 1
assert present.index('OverlayUpload(aData, src)') < present.index('mOverlayLive = true;')
# The CPU path of the layer is preceded by the stale call.
assert layer.index('OverlayStale(this)') < layer.index('RefPtr<gfx::SourceSurface> surface = image->GetAsSourceSurface();')
# The push is only tried for a plain new picture, and the paint path stays the fallback.
v = vfc[vfc.index('} else if (!samePicture) {'):]
for g in ('!(aFlags & INVALIDATE_FORCE)', '!intrinsicSizeChanged', '!mImageContainer->IsAsync()',
          '!mElement->Seeking()', '!mElement->OwnerDoc()->Hidden()', 'OverlayPushFrame(mImageContainer))'):
    assert g in v[:v.index('frame->InvalidateLayer(')], g

source = r'''
#include <cassert>
#include <cstdio>
#include <cstdint>
struct IntSize { int width, height; bool operator==(const IntSize& o) const { return width == o.width && height == o.height; } };
struct IntRect { int x, y, width, height;
  bool IsEqualEdges(const IntRect& o) const { return x == o.x && y == o.y && width == o.width && height == o.height; } };
enum class ImageFormat { PLANAR_YCBCR, CAIRO_SURFACE };
enum class YUVColorSpace { BT601, BT709 };
struct TimeStamp { static TimeStamp Now() { return TimeStamp(); } };
struct PaintWallBucket { uint64_t calls, ns; };
static PaintWallBucket sPushWall = {0, 0};
struct AutoPaintWall { explicit AutoPaintWall(PaintWallBucket& b) { ++b.calls; } };
static int traces = 0;
static void OverlayTrace(const char*, ...) { ++traces; }
namespace mozilla { namespace layers {
struct PlanarYCbCrData { int32_t mYStride = 896; IntSize mYSize{854, 480}; int32_t mYSkip = 0;
  int32_t mCbCrStride = 448; IntSize mCbCrSize{427, 240}; int32_t mCbSkip = 0, mCrSkip = 0;
  uint32_t mPicX = 0, mPicY = 0; IntSize mPicSize{854, 480}; YUVColorSpace mYUVColorSpace = YUVColorSpace::BT601; };
struct PlanarYCbCrImage;
struct Image { ImageFormat format = ImageFormat::PLANAR_YCBCR; int32_t serial = 1; PlanarYCbCrImage* planar = nullptr;
  ImageFormat GetFormat() { return format; } int32_t GetSerial() { return serial; } PlanarYCbCrImage* AsPlanarYCbCrImage() { return planar; } };
struct PlanarYCbCrImage : Image { PlanarYCbCrData data; PlanarYCbCrImage() { planar = this; } const PlanarYCbCrData* GetData() { return &data; } };
struct ImageContainer { Image* current = nullptr; int painted = 0; Image* last = nullptr;
  void NotifyPainted(Image* i) { ++painted; last = i; } };
struct AutoLockImage { ImageContainer* c; explicit AutoLockImage(ImageContainer* x) : c(x) {} Image* GetImage(TimeStamp) const { return c->current; } };
struct ImageLayer { ImageContainer* container = nullptr; ImageContainer* GetContainer() { return container; } };
} }
namespace layers = mozilla::layers;
struct Region { IntRect r;
  bool Contains(const IntRect& o) const { return r.x <= o.x && r.y <= o.y && o.x + o.width <= r.x + r.width && o.y + o.height <= r.y + r.height; }
  bool Intersects(const IntRect& o) const {
  return o.width > 0 && o.height > 0 && r.x < o.x + o.width && o.x < r.x + r.width && r.y < o.y + o.height && o.y < r.y + r.height; } };
struct LayoutDeviceIntRect { static IntRect FromUnknownRect(const IntRect& r) { return r; } };
''' + same + r'''
struct nsWindow {
  bool mOverlayLive = false, mOverlayAttached = false, mIsShown = true, mIsDestroyed = false;
  layers::ImageLayer* mOverlayOwner = nullptr;
  layers::PlanarYCbCrData mOverlayLayout;
  IntRect mOverlayCrop{0, 0, 854, 480}, mOverlayDest{10, 20, 950, 534};
  int32_t mOverlaySerial = 0;
  int uploads = 0; bool uploadOK = true;
  bool OverlayUpload(const layers::PlanarYCbCrData&, const IntRect& aSrc) {
    assert(aSrc.width == mOverlayCrop.width); ++uploads;
    if (!uploadOK) { mOverlayLive = false; mOverlayOwner = nullptr; mOverlayAttached = false; }
    return uploadOK; }
''' + stale + r'''
  bool OverlayPushFrame(layers::ImageContainer* aContainer);
  void PaintReset(const Region& aRegion) {
''' + reset + r'''
  }
  // One window paint: the real capture, reset and coverage check around a
  // layer paint that may present at aDest (OverlayPresent's effect on state).
  void PaintWith(const Region& aRegion, bool aPresent, IntRect aDest) {
    const Region& region = aRegion;
''' + capture + reset + r'''
    if (aPresent) { mOverlayDest = aDest; mOverlayLive = true; }
''' + covered + r'''
  }
  // The end of BlitRegionLocked.
  bool mOverlayKeyOnNative = false, mIsTransparent = false;
  void BlitEnd(bool failed, const Region& aRegion) {
    const bool needsUpload = true; const IntRect keyRect = mOverlayDest;
''' + failedTail + r'''
  }
};
''' + push + r'''
int main() {
  layers::ImageContainer video, other; layers::ImageLayer owner, second;
  owner.container = &video; second.container = &other;
  layers::PlanarYCbCrImage frame; frame.serial = 7; video.current = &frame; other.current = &frame;
  nsWindow w;
  // Not attached, not live, no owner: the paint path.
  assert(!w.OverlayPushFrame(&video) && w.uploads == 0);
  // As a successful present leaves it.
  w.mOverlayAttached = true; w.mOverlayOwner = &owner; w.mOverlayLive = true; w.mOverlaySerial = 6;
  // A second video never pushes; a hidden window does not either.
  assert(!w.OverlayPushFrame(&other) && w.uploads == 0 && w.mOverlayLive);
  w.mIsShown = false; assert(!w.OverlayPushFrame(&video) && w.uploads == 0); w.mIsShown = true;
  // New picture, same layout: copied, serial recorded, counted as painted.
  assert(w.OverlayPushFrame(&video) && w.uploads == 1 && w.mOverlaySerial == 7);
  assert(video.painted == 1 && video.last == &frame && sPushWall.calls == 1 && traces == 1);
  // Same picture again: on the plane already, no copy.
  assert(w.OverlayPushFrame(&video) && w.uploads == 1 && video.painted == 2);
  // A new size, crop origin, stride or colour space ends liveness.
  layers::PlanarYCbCrImage bigger; bigger.serial = 8; bigger.data.mPicSize = IntSize{1280, 720}; video.current = &bigger;
  assert(!w.OverlayPushFrame(&video) && !w.mOverlayLive && w.uploads == 1);
  w.mOverlayLive = true; bigger.data = layers::PlanarYCbCrData(); bigger.data.mYUVColorSpace = YUVColorSpace::BT709;
  assert(!w.OverlayPushFrame(&video) && !w.mOverlayLive);
  w.mOverlayLive = true; bigger.data = layers::PlanarYCbCrData(); bigger.data.mPicX = 2;
  assert(!w.OverlayPushFrame(&video) && !w.mOverlayLive);
  w.mOverlayLive = true; bigger.data = layers::PlanarYCbCrData(); bigger.data.mYStride = 864;
  assert(!w.OverlayPushFrame(&video) && !w.mOverlayLive);
  // An RGB frame or no frame at all: the paint path.
  w.mOverlayLive = true; bigger.data = layers::PlanarYCbCrData(); bigger.format = ImageFormat::CAIRO_SURFACE;
  assert(!w.OverlayPushFrame(&video) && !w.mOverlayLive);
  w.mOverlayLive = true; video.current = nullptr; assert(!w.OverlayPushFrame(&video) && !w.mOverlayLive);
  // A failed upload detaches inside OverlayUpload and falls back.
  layers::PlanarYCbCrImage next; next.serial = 9; video.current = &next; w.mOverlayLive = true; w.uploadOK = false;
  assert(!w.OverlayPushFrame(&video) && w.mOverlaySerial == 7 && !w.mOverlayLive);
  assert(!w.OverlayPushFrame(&video));
  // A paint over the plane rect ends liveness; one beside it does not.
  w.uploadOK = true; w.mOverlayAttached = true; w.mOverlayOwner = &owner; w.mOverlayLive = true;
  w.PaintReset(Region{IntRect{0, 0, 5, 5}}); assert(w.mOverlayLive);
  w.PaintReset(Region{IntRect{900, 500, 100, 100}}); assert(!w.mOverlayLive);
  // Only the owner's CPU path ends it.
  w.mOverlayLive = true; w.OverlayStale(&second); assert(w.mOverlayLive);
  w.OverlayStale(&owner); assert(!w.mOverlayLive && !w.OverlayPushFrame(&video));
  // M1: a present keys only region & dest; live needs all of dest keyed.
  const IntRect dest{10, 20, 950, 534}, strip{10, 500, 950, 54}, all{0, 0, 1000, 600};
  w.mOverlayLive = false; w.mOverlayDest = IntRect{0, 0, 0, 0};
  w.PaintWith(Region{strip}, true, dest); assert(!w.mOverlayLive && !w.OverlayPushFrame(&video));
  w.PaintWith(Region{all}, true, dest); assert(w.mOverlayLive);
  w.PaintWith(Region{strip}, true, dest); assert(w.mOverlayLive);           // already live, same dest
  w.PaintWith(Region{strip}, true, IntRect{12, 20, 950, 534}); assert(!w.mOverlayLive);  // moved
  w.PaintWith(Region{all}, true, dest); w.PaintWith(Region{strip}, false, dest); assert(!w.mOverlayLive);
  // L1: a failed upload or blit leaves the plane not live; a good one keeps it.
  w.mOverlayAttached = true; w.mOverlayLive = true; w.BlitEnd(false, Region{all}); assert(w.mOverlayLive && w.mOverlayKeyOnNative);
  w.BlitEnd(true, Region{all}); assert(!w.mOverlayLive && !w.mOverlayKeyOnNative);
  puts("PASS overlay push: partial/full/same-dest present, failed blit;");
  puts("PASS overlay push: live guard, owner/container, layout, repeat serial, upload failure, paint reset, stale");
}
'''
with tempfile.TemporaryDirectory(prefix='morphos-overlay-push-') as folder:
    cpp = Path(folder) / 'push.cpp'; exe = cpp.with_suffix(''); cpp.write_text(source)
    subprocess.run(['c++', '-std=c++14', '-Wall', '-Wextra', '-Werror', str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
