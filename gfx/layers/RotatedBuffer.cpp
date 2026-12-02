/* -*- Mode: C++; tab-width: 20; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "RotatedBuffer.h"
#include <sys/types.h>                  // for int32_t
#include <algorithm>                    // for max
#include "BasicImplData.h"              // for BasicImplData
#include "BasicLayersImpl.h"            // for ToData
#include "BufferUnrotate.h"             // for BufferUnrotate
#include "GeckoProfiler.h"              // for PROFILER_LABEL
#include "Layers.h"                     // for PaintedLayer, Layer, etc
#include "gfxPlatform.h"                // for gfxPlatform
#include "gfxPrefs.h"                   // for gfxPrefs
#include "gfxUtils.h"                   // for gfxUtils
#include "mozilla/ArrayUtils.h"         // for ArrayLength
#include "mozilla/gfx/BasePoint.h"      // for BasePoint
#include "mozilla/gfx/BaseRect.h"       // for BaseRect
#include "mozilla/gfx/BaseSize.h"       // for BaseSize
#include "mozilla/gfx/Matrix.h"         // for Matrix
#include "mozilla/gfx/Point.h"          // for Point, IntPoint
#include "mozilla/gfx/Rect.h"           // for Rect, IntRect
#include "mozilla/gfx/Types.h"          // for ExtendMode::ExtendMode::CLAMP, etc
#include "mozilla/layers/ShadowLayers.h"  // for ShadowableLayer
#include "mozilla/layers/TextureClient.h"  // for TextureClient
#include "mozilla/gfx/Point.h"          // for IntSize
#include "gfx2DGlue.h"
#include "nsLayoutUtils.h"              // for invalidation debugging

#ifdef XP_MORPHOS
#include <cstdlib>                      // for getenv
#include <cstring>                      // for strcmp
#include "mozilla/MorphOSCompat.h"      // for MorphOSTraceFile
#if defined(USE_SKIA_GPU)
#include "../2d/SourceSurfaceSkia.h"    // SourceSurfaceSkia::GetImage, for the readPixels readback
#include "../2d/DrawTargetSkia.h"       // CopyRectOnGPU, the scroll keep-area copy
#endif
#endif

namespace mozilla {

using namespace gfx;

namespace layers {

#ifdef XP_MORPHOS
namespace {

// Decides whether the YouTube player control bar's missing buttons (play,
// volume, time, fullscreen) are a composite offset -- the retained GPU buffer
// already holds the pixels and they are drawn at the wrong place -- or a paint
// failure -- the pixels were never rasterized into the buffer. Off unless
// MOZ_MORPHOS_YTP_PROBE lists window-space probe points ("x,y" or
// "x,y;x,y;...", up to 4). Bounded to 32 lines: one per composite quadrant
// whose transformed fill rect covers a probe point.
//
// srcpix is read back from the snapshot with a 1x1 SkImage::readPixels into a
// scratch buffer (the WidgetGPU PixelIs/LogColumn pattern). For the GPU path
// the snapshot is a texture-backed Skia image, so this is a one-shot
// glReadPixels that leaves the snapshot untouched. GetData()/GetDataSurface()
// must NOT be used here: on a texture-backed image they readPixels and then
// permanently replace mImage with the raster copy, downgrading the GPU surface
// for its remaining life.
struct YtpProbe
{
  bool active;
  int32_t count;
  int32_t logged;
  int32_t x[4];
  int32_t y[4];
};

static YtpProbe&
YtpProbeState()
{
  static YtpProbe s = { false, 0, 0, {0, 0, 0, 0}, {0, 0, 0, 0} };
  static bool sInit = false;
  if (!sInit) {
    sInit = true;
    const char* env = getenv("MOZ_MORPHOS_YTP_PROBE");
    while (env && s.count < 4) {
      char* end = nullptr;
      long x = strtol(env, &end, 10);
      if (end == env || *end != ',') {
        break;
      }
      char* end2 = nullptr;
      long y = strtol(end + 1, &end2, 10);
      if (end2 == end + 1) {
        break;
      }
      s.x[s.count] = int32_t(x);
      s.y[s.count] = int32_t(y);
      ++s.count;
      env = (*end2 == ';') ? end2 + 1 : nullptr;
    }
    s.active = s.count > 0;
  }
  return s;
}

static void
YtpProbeComposite(const DrawTarget* aTarget,
                  const IntRect& aFillRect,
                  const IntPoint& aRotation,
                  const Point& aQuadrantTranslation,
                  const Rect& aSourceRect,
                  SourceSurface* aSnapshot,
                  CompositionOp aOperator,
                  PaintedLayer* aLayer,
                  int aClipRects)
{
  YtpProbe& probe = YtpProbeState();
  if (!probe.active || probe.logged >= 32) {
    return;
  }

  Matrix transform = aTarget->GetTransform();
  Matrix inverse = transform;
  if (!inverse.Invert()) {
    return;
  }
  Rect windowRect = transform.TransformBounds(
      Rect(float(aFillRect.x), float(aFillRect.y),
           float(aFillRect.width), float(aFillRect.height)));

  // Parent/layer geometry, only when threaded down (DrawTo; not the BeginPaint
  // self-copy path). Lets the same line distinguish a shifted composite from a
  // never-painted buffer.
  int lx = 0, ly = 0, lw = 0, lh = 0;
  float l11 = 0, l22 = 0, l41 = 0, l42 = 0;
  if (aLayer) {
    IntRect lb = aLayer->GetLocalVisibleRegion().ToUnknownRegion().GetBounds();
    lx = lb.x; ly = lb.y; lw = lb.width; lh = lb.height;
    const Matrix4x4& lt = aLayer->GetEffectiveTransform();
    l11 = lt._11; l22 = lt._22; l41 = lt._41; l42 = lt._42;
  }

  int fmt = aSnapshot ? int(aSnapshot->GetFormat()) : int(SurfaceFormat::UNKNOWN);

  for (int32_t i = 0; i < probe.count; ++i) {
    Point pt(float(probe.x[i]) + 0.5f, float(probe.y[i]) + 0.5f);
    if (!windowRect.Contains(pt)) {
      continue;
    }

    Point local = inverse.TransformPoint(pt);
    int32_t sx = int32_t(local.x) - aFillRect.x + int32_t(aSourceRect.x);
    int32_t sy = int32_t(local.y) - aFillRect.y + int32_t(aSourceRect.y);

    int a = -1, r = -1, g = -1, b = -1;
#if defined(USE_SKIA_GPU)
    // 1x1 readPixels into our own buffer; never GetData()/GetDataSurface().
    // Use the lock form (empty Maybe) so GetImage does not call
    // DrawTargetWillChange(): GetImage(nullptr) clears mDrawTarget, and the
    // owning DrawTargetSkia only drops its raw mSnapshot pointer in the
    // snapshot's destructor, so clearing the back-pointer would leave a
    // dangling mSnapshot once the quadrant's RefPtr (the sole owner) is freed.
    if (aSnapshot && aSnapshot->GetType() == SurfaceType::SKIA) {
      auto* skia = static_cast<SourceSurfaceSkia*>(aSnapshot);
      Maybe<MutexAutoLock> lock;
      sk_sp<SkImage> image = skia->GetImage(&lock);
      if (image) {
        const SkImageInfo info =
          SkImageInfo::Make(1, 1, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
        uint8_t rgba[4] = {};
        if (image->readPixels(info, rgba, 4, sx, sy)) {
          r = rgba[0];
          g = rgba[1];
          b = rgba[2];
          a = rgba[3];
        }
      }
    }
#endif

    MorphOSTraceFile("bluefox-gpu.log",
                     "ytp-probe: pt=%d,%d fill=%d,%d,%d,%d src=%g,%g,%g,%g "
                     "rot=%d,%d tx=%g,%g fmt=%d op=%d clip=%d "
                     "lay=%d,%d,%d,%d lt=%g,%g,%g,%g srcpix=%d,%d,%d,%d",
                     probe.x[i], probe.y[i],
                     aFillRect.x, aFillRect.y, aFillRect.width, aFillRect.height,
                     aSourceRect.x, aSourceRect.y, aSourceRect.width, aSourceRect.height,
                     aRotation.x, aRotation.y,
                     aQuadrantTranslation.x, aQuadrantTranslation.y,
                     fmt, int(aOperator), aClipRects,
                     lx, ly, lw, lh, l11, l22, l41, l42,
                     a, r, g, b);
    if (++probe.logged >= 32) {
      return;
    }
  }
}

} // namespace
#endif

IntRect
RotatedBuffer::GetQuadrantRectangle(XSide aXSide, YSide aYSide) const
{
  // quadrantTranslation is the amount we translate the top-left
  // of the quadrant by to get coordinates relative to the layer
  IntPoint quadrantTranslation = -mBufferRotation;
  quadrantTranslation.x += aXSide == LEFT ? mBufferRect.width : 0;
  quadrantTranslation.y += aYSide == TOP ? mBufferRect.height : 0;
  return mBufferRect + quadrantTranslation;
}

Rect
RotatedBuffer::GetSourceRectangle(XSide aXSide, YSide aYSide) const
{
  Rect result;
  if (aXSide == LEFT) {
    result.x = 0;
    result.width = mBufferRotation.x;
  } else {
    result.x = mBufferRotation.x;
    result.width = mBufferRect.width - mBufferRotation.x;
  }
  if (aYSide == TOP) {
    result.y = 0;
    result.height = mBufferRotation.y;
  } else {
    result.y = mBufferRotation.y;
    result.height = mBufferRect.height - mBufferRotation.y;
  }
  return result;
}

/**
 * @param aXSide LEFT means we draw from the left side of the buffer (which
 * is drawn on the right side of mBufferRect). RIGHT means we draw from
 * the right side of the buffer (which is drawn on the left side of
 * mBufferRect).
 * @param aYSide TOP means we draw from the top side of the buffer (which
 * is drawn on the bottom side of mBufferRect). BOTTOM means we draw from
 * the bottom side of the buffer (which is drawn on the top side of
 * mBufferRect).
 */
void
RotatedBuffer::DrawBufferQuadrant(gfx::DrawTarget* aTarget,
                                  XSide aXSide, YSide aYSide,
                                  ContextSource aSource,
                                  float aOpacity,
                                  gfx::CompositionOp aOperator,
                                  gfx::SourceSurface* aMask,
                                  const gfx::Matrix* aMaskTransform,
                                  PaintedLayer* aLayer,
                                  int aClipRects) const
{
  // The rectangle that we're going to fill. Basically we're going to
  // render the buffer at mBufferRect + quadrantTranslation to get the
  // pixels in the right place, but we're only going to paint within
  // mBufferRect
  IntRect quadrantRect = GetQuadrantRectangle(aXSide, aYSide);
  IntRect fillRect;
  if (!fillRect.IntersectRect(mBufferRect, quadrantRect))
    return;

  gfx::Point quadrantTranslation(quadrantRect.x, quadrantRect.y);

  MOZ_ASSERT(aSource != BUFFER_BOTH);
  RefPtr<SourceSurface> snapshot = GetSourceSurface(aSource);

  if (!snapshot) {
    gfxCriticalError() << "Invalid snapshot in RotatedBuffer::DrawBufferQuadrant";
    return;
  }

  // direct2d is much slower when using OP_SOURCE so use OP_OVER and
  // (maybe) a clear instead. Normally we need to draw in a single operation
  // (to avoid flickering) but direct2d is ok since it defers rendering.
  // We should try abstract this logic in a helper when we have other use
  // cases.
  if ((aTarget->GetBackendType() == BackendType::DIRECT2D ||
       aTarget->GetBackendType() == BackendType::DIRECT2D1_1) &&
      aOperator == CompositionOp::OP_SOURCE) {
    aOperator = CompositionOp::OP_OVER;
    if (snapshot->GetFormat() == SurfaceFormat::B8G8R8A8) {
      aTarget->ClearRect(IntRectToRect(fillRect));
    }
  }

  // OP_SOURCE is unbounded in Azure, and we really don't want that behaviour here.
  // We also can't do a ClearRect+FillRect since we need the drawing to happen
  // as an atomic operation (to prevent flickering).
  // We also need this clip in the case where we have a mask, since the mask surface
  // might cover more than fillRect, but we only want to touch the pixels inside
  // fillRect.
  aTarget->PushClipRect(IntRectToRect(fillRect));

  if (aMask) {
    Matrix oldTransform = aTarget->GetTransform();

    // Transform from user -> buffer space.
    Matrix transform =
      Matrix::Translation(quadrantTranslation.x, quadrantTranslation.y);

    Matrix inverseMask = *aMaskTransform;
    inverseMask.Invert();

    transform *= oldTransform;
    transform *= inverseMask;

    SurfacePattern source(snapshot, ExtendMode::CLAMP, transform);

    aTarget->SetTransform(*aMaskTransform);
    aTarget->MaskSurface(source, aMask, Point(0, 0), DrawOptions(aOpacity, aOperator));
    aTarget->SetTransform(oldTransform);
  } else {
    DrawSurfaceOptions options;
#ifdef XP_MORPHOS
    YtpProbeComposite(aTarget, fillRect, mBufferRotation, quadrantTranslation,
                      GetSourceRectangle(aXSide, aYSide), snapshot, aOperator,
                      aLayer, aClipRects);
#endif
    aTarget->DrawSurface(snapshot, IntRectToRect(fillRect),
                         GetSourceRectangle(aXSide, aYSide),
                         options,
                         DrawOptions(aOpacity, aOperator));
  }

  aTarget->PopClip();
}

void
RotatedBuffer::DrawBufferWithRotation(gfx::DrawTarget *aTarget, ContextSource aSource,
                                      float aOpacity,
                                      gfx::CompositionOp aOperator,
                                      gfx::SourceSurface* aMask,
                                      const gfx::Matrix* aMaskTransform,
                                      PaintedLayer* aLayer,
                                      int aClipRects) const
{
  PROFILER_LABEL("RotatedBuffer", "DrawBufferWithRotation",
    js::ProfileEntry::Category::GRAPHICS);

  // See above, in Azure Repeat should always be a safe, even faster choice
  // though! Particularly on D2D Repeat should be a lot faster, need to look
  // into that. TODO[Bas]
  DrawBufferQuadrant(aTarget, LEFT, TOP, aSource, aOpacity, aOperator, aMask, aMaskTransform, aLayer, aClipRects);
  DrawBufferQuadrant(aTarget, RIGHT, TOP, aSource, aOpacity, aOperator, aMask, aMaskTransform, aLayer, aClipRects);
  DrawBufferQuadrant(aTarget, LEFT, BOTTOM, aSource, aOpacity, aOperator, aMask, aMaskTransform, aLayer, aClipRects);
  DrawBufferQuadrant(aTarget, RIGHT, BOTTOM, aSource, aOpacity, aOperator,aMask, aMaskTransform, aLayer, aClipRects);
}

already_AddRefed<SourceSurface>
SourceRotatedBuffer::GetSourceSurface(ContextSource aSource) const
{
  RefPtr<SourceSurface> surf;
  if (aSource == BUFFER_BLACK) {
    surf = mSource;
  } else {
    MOZ_ASSERT(aSource == BUFFER_WHITE);
    surf = mSourceOnWhite;
  }

  MOZ_ASSERT(surf);
  return surf.forget();
}

/* static */ bool
RotatedContentBuffer::IsClippingCheap(DrawTarget* aTarget, const nsIntRegion& aRegion)
{
  // Assume clipping is cheap if the draw target just has an integer
  // translation, and the visible region is simple.
  return !aTarget->GetTransform().HasNonIntegerTranslation() &&
         aRegion.GetNumRects() <= 1;
}

void
RotatedContentBuffer::DrawTo(PaintedLayer* aLayer,
                             DrawTarget* aTarget,
                             float aOpacity,
                             CompositionOp aOp,
                             SourceSurface* aMask,
                             const Matrix* aMaskTransform)
{
  if (!EnsureBuffer()) {
    return;
  }

  bool clipped = false;

#ifdef XP_MORPHOS
  // Ganesh has no region clip: gfxUtils::ClipToRegion ends in
  // SkCanvas::clipRegion, which hands the GPU clip stack rgn.getBounds(). A
  // layer whose visible region shrank to a few separate rects (the YouTube
  // chrome going visibility:hidden leaves three icon boxes) was therefore
  // composited over their whole bounding box, and BeginPaint only clears
  // inside the visible region, so the old pixels between the rects stayed on
  // screen. Composite such a layer once per visible rect instead, as the
  // software lane's region clip does. Same operator, no extra pixels drawn.
  // FrameLayerBuilder keeps the region to a handful of rects
  // (SimplifyOutward(4), plus occlusion cuts), each one scissored quad.
  // MOZ_MORPHOS_VISCLIP=0 restores the bounding-box clip for an A/B.
  {
    static const bool sPerRect = [] {
      return !MorphOSEnvValueIsZero(getenv("MOZ_MORPHOS_VISCLIP"));
    }();
    const nsIntRegion visible = aLayer->GetLocalVisibleRegion().ToUnknownRegion();
    if (!aTarget->SupportsRegionClipping() && visible.GetNumRects() > 1 &&
        aTarget->GetTransform().IsIntegerTranslation()) {
      // TEMP for the hardware A/B: the first 8 multi-rect composites.
      static int sLogged;
      if (sLogged < 8) {
        ++sLogged;
        const IntRect b = visible.GetBounds();
        MorphOSTraceFile("bluefox-gpu.log",
                         "visclip: %s rects=%d area=%d bounds=%d,%d %dx%d buffer=%dx%d",
                         sPerRect ? "per-rect" : "bounding box",
                         int(visible.GetNumRects()), int(visible.Area()),
                         b.x, b.y, b.width, b.height,
                         BufferRect().width, BufferRect().height);
      }
      if (sPerRect) {
        for (auto iter = visible.RectIter(); !iter.Done(); iter.Next()) {
          aTarget->PushClipRect(IntRectToRect(iter.Get()));
          DrawBufferWithRotation(aTarget, BUFFER_BLACK, aOpacity, aOp, aMask,
                                 aMaskTransform, aLayer,
                                 int(visible.GetNumRects()));
          aTarget->PopClip();
        }
        return;
      }
    }
  }
#endif

  // If the entire buffer is valid, we can just draw the whole thing,
  // no need to clip. But we'll still clip if clipping is cheap ---
  // that might let us copy a smaller region of the buffer.
  // Also clip to the visible region if we're told to.
  if (!aLayer->GetValidRegion().Contains(BufferRect()) ||
      (ToData(aLayer)->GetClipToVisibleRegion() &&
       !aLayer->GetVisibleRegion().ToUnknownRegion().Contains(BufferRect())) ||
      IsClippingCheap(aTarget, aLayer->GetLocalVisibleRegion().ToUnknownRegion())) {
    // We don't want to draw invalid stuff, so we need to clip. Might as
    // well clip to the smallest area possible --- the visible region.
    // Bug 599189 if there is a non-integer-translation transform in aTarget,
    // we might sample pixels outside GetLocalVisibleRegion(), which is wrong
    // and may cause gray lines.
    gfxUtils::ClipToRegion(aTarget, aLayer->GetLocalVisibleRegion().ToUnknownRegion());
    clipped = true;
  }

  DrawBufferWithRotation(aTarget, BUFFER_BLACK, aOpacity, aOp, aMask, aMaskTransform,
                         aLayer,
                         clipped ? int(aLayer->GetLocalVisibleRegion().ToUnknownRegion().GetNumRects()) : -1);
  if (clipped) {
    aTarget->PopClip();
  }
}

DrawTarget*
RotatedContentBuffer::BorrowDrawTargetForQuadrantUpdate(const IntRect& aBounds,
                                                        ContextSource aSource,
                                                        DrawIterator* aIter)
{
  IntRect bounds = aBounds;
  if (aIter) {
    // If an iterator was provided, then BeginPaint must have been run with
    // PAINT_CAN_DRAW_ROTATED, and the draw region might cover multiple quadrants.
    // Iterate over each of them, and return an appropriate buffer each time we find
    // one that intersects the draw region. The iterator mCount value tracks which
    // quadrants we have considered across multiple calls to this function.
    aIter->mDrawRegion.SetEmpty();
    while (aIter->mCount < 4) {
      IntRect quadrant = GetQuadrantRectangle((aIter->mCount & 1) ? LEFT : RIGHT,
        (aIter->mCount & 2) ? TOP : BOTTOM);
      aIter->mDrawRegion.And(aBounds, quadrant);
      aIter->mCount++;
      if (!aIter->mDrawRegion.IsEmpty()) {
        break;
      }
    }
    if (aIter->mDrawRegion.IsEmpty()) {
      return nullptr;
    }
    bounds = aIter->mDrawRegion.GetBounds();
  }

  if (!EnsureBuffer()) {
    return nullptr;
  }

  MOZ_ASSERT(!mLoanedDrawTarget, "draw target has been borrowed and not returned");
  if (aSource == BUFFER_BOTH && HaveBufferOnWhite()) {
    if (!EnsureBufferOnWhite()) {
      return nullptr;
    }
    MOZ_ASSERT(mDTBuffer && mDTBuffer->IsValid() && mDTBufferOnWhite && mDTBufferOnWhite->IsValid());
    mLoanedDrawTarget = Factory::CreateDualDrawTarget(mDTBuffer, mDTBufferOnWhite);
  } else if (aSource == BUFFER_WHITE) {
    if (!EnsureBufferOnWhite()) {
      return nullptr;
    }
    mLoanedDrawTarget = mDTBufferOnWhite;
  } else {
    // BUFFER_BLACK, or BUFFER_BOTH with a single buffer.
    mLoanedDrawTarget = mDTBuffer;
  }

  // Figure out which quadrant to draw in
  int32_t xBoundary = mBufferRect.XMost() - mBufferRotation.x;
  int32_t yBoundary = mBufferRect.YMost() - mBufferRotation.y;
  XSide sideX = bounds.XMost() <= xBoundary ? RIGHT : LEFT;
  YSide sideY = bounds.YMost() <= yBoundary ? BOTTOM : TOP;
  IntRect quadrantRect = GetQuadrantRectangle(sideX, sideY);
  NS_ASSERTION(quadrantRect.Contains(bounds), "Messed up quadrants");

  mLoanedTransform = mLoanedDrawTarget->GetTransform();
  mLoanedDrawTarget->SetTransform(Matrix(mLoanedTransform).
                                    PreTranslate(-quadrantRect.x,
                                                 -quadrantRect.y));

  return mLoanedDrawTarget;
}

void
BorrowDrawTarget::ReturnDrawTarget(gfx::DrawTarget*& aReturned)
{
  MOZ_ASSERT(mLoanedDrawTarget);
  MOZ_ASSERT(aReturned == mLoanedDrawTarget);
  if (mLoanedDrawTarget) {
    mLoanedDrawTarget->SetTransform(mLoanedTransform);
    mLoanedDrawTarget = nullptr;
  }
  aReturned = nullptr;
}

gfxContentType
RotatedContentBuffer::BufferContentType()
{
  if (mBufferProvider || (mDTBuffer && mDTBuffer->IsValid())) {
    SurfaceFormat format = SurfaceFormat::B8G8R8A8;

    if (mBufferProvider) {
      format = mBufferProvider->GetFormat();
    } else if (mDTBuffer && mDTBuffer->IsValid()) {
      format = mDTBuffer->GetFormat();
    }

    return ContentForFormat(format);
  }
  return gfxContentType::SENTINEL;
}

bool
RotatedContentBuffer::BufferSizeOkFor(const IntSize& aSize)
{
  return (aSize == mBufferRect.Size() ||
          (SizedToVisibleBounds != mBufferSizePolicy &&
           aSize < mBufferRect.Size()));
}

bool
RotatedContentBuffer::EnsureBuffer()
{
  NS_ASSERTION(!mLoanedDrawTarget, "Loaned draw target must be returned");
  if (!mDTBuffer || !mDTBuffer->IsValid()) {
    if (mBufferProvider) {
      mDTBuffer = mBufferProvider->BorrowDrawTarget();
    }
  }

  NS_WARNING_ASSERTION(mDTBuffer && mDTBuffer->IsValid(), "no buffer");
  return !!mDTBuffer;
}

bool
RotatedContentBuffer::EnsureBufferOnWhite()
{
  NS_ASSERTION(!mLoanedDrawTarget, "Loaned draw target must be returned");
  if (!mDTBufferOnWhite) {
    if (mBufferProviderOnWhite) {
      mDTBufferOnWhite =
        mBufferProviderOnWhite->BorrowDrawTarget();
    }
  }

  NS_WARNING_ASSERTION(mDTBufferOnWhite, "no buffer");
  return !!mDTBufferOnWhite;
}

bool
RotatedContentBuffer::HaveBuffer() const
{
  return mBufferProvider || (mDTBuffer && mDTBuffer->IsValid());
}

bool
RotatedContentBuffer::HaveBufferOnWhite() const
{
  return mBufferProviderOnWhite || (mDTBufferOnWhite && mDTBufferOnWhite->IsValid());
}

static void
WrapRotationAxis(int32_t* aRotationPoint, int32_t aSize)
{
  if (*aRotationPoint < 0) {
    *aRotationPoint += aSize;
  } else if (*aRotationPoint >= aSize) {
    *aRotationPoint -= aSize;
  }
}

static IntRect
ComputeBufferRect(const IntRect& aRequestedRect)
{
  IntRect rect(aRequestedRect);
  // Set a minimum width to guarantee a minimum size of buffers we
  // allocate (and work around problems on some platforms with smaller
  // dimensions).  64 is the magic number needed to work around the
  // rendering glitch, and guarantees image rows can be SIMD'd for
  // even r5g6b5 surfaces pretty much everywhere.
  rect.width = std::max(aRequestedRect.width, 64);
  return rect;
}

void
RotatedContentBuffer::FlushBuffers()
{
  if (mDTBuffer) {
    mDTBuffer->Flush();
  }
  if (mDTBufferOnWhite) {
    mDTBufferOnWhite->Flush();
  }
}

#ifdef XP_MORPHOS
// Scroll on the GPU lane. The default repaints the whole visible region
// instead of self-copying the kept pixels (MOZ_MORPHOS_NOSELFCOPY, default
// on), because the generic copy goes through Skia's copy-on-write and left
// the kept area blank. A buffer that can take DrawTargetSkia's two-step GPU
// copy (MOZ_MORPHOS_GPUCOPYRECT=1 and a passed self-test) keeps its pixels.
static bool
MorphOSRepaintInsteadOfSelfCopy(bool aGPULane, bool aNoSelfCopy, bool aGPUCopy)
{
  return aGPULane && aNoSelfCopy && !aGPUCopy;
}

#ifdef USE_SKIA_GPU
// nullptr: this buffer takes the GPU copy now. Otherwise the reason.
static const char*
MorphOSGPUCopyRefusal(DrawTarget* aTarget)
{
  if (!aTarget || aTarget->GetBackendType() != BackendType::SKIA) {
    return "not a Skia target";
  }
  return static_cast<DrawTargetSkia*>(aTarget)->GPUCopyRectRefusal();
}

static bool
MorphOSGPUCopy(DrawTarget* aTarget, const IntRect& aSource, const IntPoint& aDest)
{
  return static_cast<DrawTargetSkia*>(aTarget)->CopyRectOnGPU(aSource, aDest);
}
#endif
#endif

RotatedContentBuffer::PaintState
RotatedContentBuffer::BeginPaint(PaintedLayer* aLayer,
                                 uint32_t aFlags)
{
  PaintState result;
  // We need to disable rotation if we're going to be resampled when
  // drawing, because we might sample across the rotation boundary.
  bool canHaveRotation = gfxPlatform::BufferRotationEnabled() &&
                         !(aFlags & (PAINT_WILL_RESAMPLE | PAINT_NO_ROTATION));
#ifdef XP_MORPHOS
  // Diagnostic: on the GPU lane, never move retained pixels by self-copy.
  // A failed copy leaves the "kept" area blank while the layer still believes
  // it is valid, which is the fast-scroll prefs stall. With this on, the whole
  // visible region is repainted instead. Default on; MOZ_MORPHOS_NOSELFCOPY=0 disables.
  static const bool sNoSelfCopy = [] {
    return !MorphOSEnvValueIsZero(getenv("MOZ_MORPHOS_NOSELFCOPY"));
  }();
  // The pref only requests GPU acceleration; refused windows use Cairo buffers,
  // which must keep normal self-copy/rotation instead of full scroll repaints.
  const bool gpuLane = gfxPlatform::MorphOSGPUAccelerationEnabled() &&
                       mDTBuffer && mDTBuffer->IsValid() &&
                       mDTBuffer->GetType() == DrawTargetType::HARDWARE_RASTER;
  bool gpuCopy = false;
  const char* gpuCopyRefusal = nullptr;  // set only when the copy was asked for
#ifdef USE_SKIA_GPU
  if (gpuLane && DrawTargetSkia::GPUCopyRectRequested()) {
    gpuCopyRefusal = MorphOSGPUCopyRefusal(mDTBuffer);
    if (!gpuCopyRefusal && mDTBufferOnWhite) {
      gpuCopyRefusal = MorphOSGPUCopyRefusal(mDTBufferOnWhite);
    }
    gpuCopy = !gpuCopyRefusal;
  }
#endif
  const bool noSelfCopy =
    MorphOSRepaintInsteadOfSelfCopy(gpuLane, sNoSelfCopy, gpuCopy);
#else
  const bool noSelfCopy = false;
#endif

  nsIntRegion validRegion = aLayer->GetValidRegion();

  bool canUseOpaqueSurface = aLayer->CanUseOpaqueSurface();
  ContentType layerContentType =
    canUseOpaqueSurface ? gfxContentType::COLOR :
                          gfxContentType::COLOR_ALPHA;

  SurfaceMode mode;
  nsIntRegion neededRegion;
  IntRect destBufferRect;

  bool canReuseBuffer = HaveBuffer();

  while (true) {
    mode = aLayer->GetSurfaceMode();
    neededRegion = aLayer->GetVisibleRegion().ToUnknownRegion();
    canReuseBuffer &= BufferSizeOkFor(neededRegion.GetBounds().Size());
    result.mContentType = layerContentType;

    if (canReuseBuffer) {
      if (mBufferRect.Contains(neededRegion.GetBounds())) {
        // We don't need to adjust mBufferRect.
        destBufferRect = mBufferRect;
      } else if (neededRegion.GetBounds().Size() <= mBufferRect.Size()) {
        // The buffer's big enough but doesn't contain everything that's
        // going to be visible. We'll move it.
        destBufferRect = IntRect(neededRegion.GetBounds().TopLeft(), mBufferRect.Size());
      } else {
        destBufferRect = neededRegion.GetBounds();
      }
    } else {
      // We won't be reusing the buffer.  Compute a new rect.
      destBufferRect = ComputeBufferRect(neededRegion.GetBounds());
#if defined(XP_MORPHOS)
      // Quantize small dynamic retained buffers so 1px overlay growth does not
      // reallocate GPU FBO textures each frame.
      if (mBufferSizePolicy != SizedToVisibleBounds &&
          !(aFlags & PAINT_WILL_RESAMPLE) &&
          destBufferRect.width <= 768 &&
          destBufferRect.height > 0 && destBufferRect.height < 256) {
        destBufferRect.width = std::min(((destBufferRect.width + 127) & ~127), 768);
        destBufferRect.height = std::min(((destBufferRect.height + 31) & ~31), 256);
      }
#endif
    }

    if (mode == SurfaceMode::SURFACE_COMPONENT_ALPHA) {
      if (!aLayer->GetParent() ||
          !aLayer->GetParent()->SupportsComponentAlphaChildren() ||
          !aLayer->AsShadowableLayer() ||
          !aLayer->AsShadowableLayer()->HasShadow()) {
        mode = SurfaceMode::SURFACE_SINGLE_CHANNEL_ALPHA;
      } else {
        result.mContentType = gfxContentType::COLOR;
      }
    }

    if ((aFlags & PAINT_WILL_RESAMPLE) &&
        (!neededRegion.GetBounds().IsEqualInterior(destBufferRect) ||
         neededRegion.GetNumRects() > 1))
    {
      // The area we add to neededRegion might not be painted opaquely.
      if (mode == SurfaceMode::SURFACE_OPAQUE) {
        result.mContentType = gfxContentType::COLOR_ALPHA;
        mode = SurfaceMode::SURFACE_SINGLE_CHANNEL_ALPHA;
      }

      // We need to validate the entire buffer, to make sure that only valid
      // pixels are sampled.
      neededRegion = destBufferRect;
    }

    // If we have an existing buffer, but the content type has changed or we
    // have transitioned into/out of component alpha, then we need to recreate it.
    if (canReuseBuffer &&
        (result.mContentType != BufferContentType() ||
        (mode == SurfaceMode::SURFACE_COMPONENT_ALPHA) != HaveBufferOnWhite()))
    {
      // Restart the decision process; we won't re-enter since we guard on
      // being able to re-use the buffer.
      canReuseBuffer = false;
      continue;
    }

    break;
  }

  if (HaveBuffer() &&
      (result.mContentType != BufferContentType() ||
      (mode == SurfaceMode::SURFACE_COMPONENT_ALPHA) != HaveBufferOnWhite()))
  {
    // We're effectively clearing the valid region, so we need to draw
    // the entire needed region now.
    canReuseBuffer = false;
    result.mRegionToInvalidate = aLayer->GetValidRegion();
    validRegion.SetEmpty();
    Clear();

#if defined(MOZ_DUMP_PAINTING)
    if (nsLayoutUtils::InvalidationDebuggingIsEnabled()) {
      if (result.mContentType != BufferContentType()) {
        printf_stderr("Invalidating entire rotated buffer (layer %p): content type changed\n", aLayer);
      } else if ((mode == SurfaceMode::SURFACE_COMPONENT_ALPHA) != HaveBufferOnWhite()) {
        printf_stderr("Invalidating entire rotated buffer (layer %p): component alpha changed\n", aLayer);
      }
    }
#endif
  }

  NS_ASSERTION(destBufferRect.Contains(neededRegion.GetBounds()),
               "Destination rect doesn't contain what we need to paint");

  if (noSelfCopy && HaveBuffer() &&
      mBufferRect.TopLeft() != destBufferRect.TopLeft()) {
    // The buffer would move: invalidate the old valid region and repaint the
    // whole visible region instead of trusting a self-copy that can leave the
    // kept area blank.
    result.mRegionToInvalidate = aLayer->GetValidRegion();
    validRegion.SetEmpty();
#ifdef XP_MORPHOS
    static int sRefusals;
    if (gpuCopyRefusal && sRefusals < 8) {
      ++sRefusals;
      MorphOSTraceFile("bluefox-gpu.log", "gpu-copyrect: full repaint, %s",
                       gpuCopyRefusal);
    }
#endif
  }
#ifdef XP_MORPHOS
  // Replacing a GPU retained buffer (when visible bounds grow past it) would
  // otherwise draw the old buffer into the new one via DrawBufferWithRotation.
  // On TinyGL/R300 that cross-buffer snapshot draw leaves the kept area blank
  // while the valid region still covers it. Invalidate and repaint whole
  // unless MOZ_MORPHOS_GPUCOPYRECT_REALLOC=1 opts into keeping and flushing.
  static const bool sReallocKeep = [] {
    return MorphOSEnvValueIsOne(getenv("MOZ_MORPHOS_GPUCOPYRECT_REALLOC")) != 0;
  }();
  const bool gpuRealloc = gpuLane && !canReuseBuffer && HaveBuffer();
  if (gpuRealloc) {
    if (!sReallocKeep) {
      result.mRegionToInvalidate = aLayer->GetValidRegion();
      validRegion.SetEmpty();
    }
    static int sReallocs;
    if (sReallocs < 32) {
      ++sReallocs;
      MorphOSTraceFile("bluefox-gpu.log",
                       "gpu-copyrect: realloc %dx%d at %d,%d -> %dx%d at %d,%d, %s",
                       mBufferRect.width, mBufferRect.height,
                       mBufferRect.x, mBufferRect.y,
                       destBufferRect.width, destBufferRect.height,
                       destBufferRect.x, destBufferRect.y,
                       sReallocKeep ? "kept, flushed" : "full repaint");
    }
  }
#endif
  result.mRegionToDraw.Sub(neededRegion, validRegion);

  if (result.mRegionToDraw.IsEmpty())
    return result;

  if (HaveBuffer()) {
    // Do not modify result.mRegionToDraw or result.mContentType after this call.
    // Do not modify mBufferRect, mBufferRotation, or mDidSelfCopy,
    // or call CreateBuffer before this call.
    FinalizeFrame(result.mRegionToDraw);
  }

  IntRect drawBounds = result.mRegionToDraw.GetBounds();
  RefPtr<DrawTarget> destDTBuffer;
  RefPtr<DrawTarget> destDTBufferOnWhite;
  uint32_t bufferFlags = 0;
  if (mode == SurfaceMode::SURFACE_COMPONENT_ALPHA) {
    bufferFlags |= BUFFER_COMPONENT_ALPHA;
  }
  if (canReuseBuffer) {
    if (!EnsureBuffer()) {
      return result;
    }
    IntRect keepArea;
    if (!noSelfCopy && keepArea.IntersectRect(destBufferRect, mBufferRect)) {
      // Set mBufferRotation so that the pixels currently in mDTBuffer
      // will still be rendered in the right place when mBufferRect
      // changes to destBufferRect.
      IntPoint newRotation = mBufferRotation +
        (destBufferRect.TopLeft() - mBufferRect.TopLeft());
      WrapRotationAxis(&newRotation.x, mBufferRect.width);
      WrapRotationAxis(&newRotation.y, mBufferRect.height);
      NS_ASSERTION(gfx::IntRect(gfx::IntPoint(0,0), mBufferRect.Size()).Contains(newRotation),
                   "newRotation out of bounds");
      int32_t xBoundary = destBufferRect.XMost() - newRotation.x;
      int32_t yBoundary = destBufferRect.YMost() - newRotation.y;
      bool drawWrapsBuffer = (drawBounds.x < xBoundary && xBoundary < drawBounds.XMost()) ||
                             (drawBounds.y < yBoundary && yBoundary < drawBounds.YMost());
      if ((drawWrapsBuffer && !(aFlags & PAINT_CAN_DRAW_ROTATED)) ||
          (newRotation != IntPoint(0,0) && !canHaveRotation)) {
        // The stuff we need to redraw will wrap around an edge of the
        // buffer (and the caller doesn't know how to support that), so
        // move the pixels we can keep into a position that lets us
        // redraw in just one quadrant.
        if (mBufferRotation == IntPoint(0,0)) {
          IntRect srcRect(IntPoint(0, 0), mBufferRect.Size());
          IntPoint dest = mBufferRect.TopLeft() - destBufferRect.TopLeft();
          MOZ_ASSERT(mDTBuffer && mDTBuffer->IsValid());
#if defined(XP_MORPHOS) && defined(USE_SKIA_GPU)
          if (gpuCopy) {
            // TEMP for the hardware A/B: the first 16 copies.
            static int sCopies;
            const bool kept =
              MorphOSGPUCopy(mDTBuffer, srcRect, dest) &&
              (mode != SurfaceMode::SURFACE_COMPONENT_ALPHA ||
               (EnsureBufferOnWhite() &&
                MorphOSGPUCopy(mDTBufferOnWhite, srcRect, dest)));
            if (kept) {
              result.mDidSelfCopy = true;
              mDidSelfCopy = true;
            } else {
              // Nothing usable was kept (no scratch surface): the full repaint
              // after all. FinalizeFrame is a no-op for the basic client, so
              // the regions may still change here.
              result.mRegionToInvalidate = aLayer->GetValidRegion();
              result.mRegionToDraw = neededRegion;
            }
            if (sCopies < 16) {
              ++sCopies;
              MorphOSTraceFile("bluefox-gpu.log", "gpu-copyrect: %s %dx%d by %d,%d",
                               kept ? "kept" : "FAILED, full repaint",
                               srcRect.width, srcRect.height, dest.x, dest.y);
            }
            mBufferRect = destBufferRect;
          } else {
#endif
          mDTBuffer->CopyRect(srcRect, dest);
          if (mode == SurfaceMode::SURFACE_COMPONENT_ALPHA) {
            if (!EnsureBufferOnWhite()) {
              return result;
            }
            MOZ_ASSERT(mDTBufferOnWhite && mDTBufferOnWhite->IsValid());
            mDTBufferOnWhite->CopyRect(srcRect, dest);
          }
          result.mDidSelfCopy = true;
          mDidSelfCopy = true;
          // Don't set destBuffer; we special-case self-copies, and
          // just did the necessary work above.
          mBufferRect = destBufferRect;
#if defined(XP_MORPHOS) && defined(USE_SKIA_GPU)
          }
#endif
        } else {
          // With azure and a data surface perform an buffer unrotate
          // (SelfCopy).
          unsigned char* data;
          IntSize size;
          int32_t stride;
          SurfaceFormat format;

          if (mDTBuffer->LockBits(&data, &size, &stride, &format)) {
            uint8_t bytesPerPixel = BytesPerPixel(format);
            BufferUnrotate(data,
                           size.width * bytesPerPixel,
                           size.height, stride,
                           newRotation.x * bytesPerPixel, newRotation.y);
            mDTBuffer->ReleaseBits(data);

            if (mode == SurfaceMode::SURFACE_COMPONENT_ALPHA) {
              if (!EnsureBufferOnWhite()) {
                return result;
              }
              MOZ_ASSERT(mDTBufferOnWhite && mDTBufferOnWhite->IsValid());
              mDTBufferOnWhite->LockBits(&data, &size, &stride, &format);
              uint8_t bytesPerPixel = BytesPerPixel(format);
              BufferUnrotate(data,
                             size.width * bytesPerPixel,
                             size.height, stride,
                             newRotation.x * bytesPerPixel, newRotation.y);
              mDTBufferOnWhite->ReleaseBits(data);
            }

            // Buffer unrotate moves all the pixels, note that
            // we self copied for SyncBackToFrontBuffer
            result.mDidSelfCopy = true;
            mDidSelfCopy = true;
            mBufferRect = destBufferRect;
            mBufferRotation = IntPoint(0, 0);
          }

          if (!result.mDidSelfCopy) {
            destBufferRect = ComputeBufferRect(neededRegion.GetBounds());
            CreateBuffer(result.mContentType, destBufferRect, bufferFlags,
                         &destDTBuffer, &destDTBufferOnWhite);
            if (!destDTBuffer ||
                (!destDTBufferOnWhite && (bufferFlags & BUFFER_COMPONENT_ALPHA))) {
              if (Factory::ReasonableSurfaceSize(IntSize(destBufferRect.width, destBufferRect.height))) {
                gfxCriticalNote << "Failed 1 buffer db=" << hexa(destDTBuffer.get()) << " dw=" << hexa(destDTBufferOnWhite.get()) << " for " << destBufferRect.x << ", " << destBufferRect.y << ", " << destBufferRect.width << ", " << destBufferRect.height;
              }
              return result;
            }
          }
        }
      } else {
        mBufferRect = destBufferRect;
        mBufferRotation = newRotation;
      }
    } else {
      // No pixels are going to be kept. The whole visible region
      // will be redrawn, so we don't need to copy anything, so we don't
      // set destBuffer.
      mBufferRect = destBufferRect;
      mBufferRotation = IntPoint(0,0);
    }
  } else {
    // The buffer's not big enough, so allocate a new one
    CreateBuffer(result.mContentType, destBufferRect, bufferFlags,
                 &destDTBuffer, &destDTBufferOnWhite);
    if (!destDTBuffer ||
        (!destDTBufferOnWhite && (bufferFlags & BUFFER_COMPONENT_ALPHA))) {
      if (Factory::ReasonableSurfaceSize(IntSize(destBufferRect.width, destBufferRect.height))) {
        gfxCriticalNote << "Failed 2 buffer db=" << hexa(destDTBuffer.get()) << " dw=" << hexa(destDTBufferOnWhite.get()) << " for " << destBufferRect.x << ", " << destBufferRect.y << ", " << destBufferRect.width << ", " << destBufferRect.height;
      }
      return result;
    }
  }

  NS_ASSERTION(!(aFlags & PAINT_WILL_RESAMPLE) || destBufferRect == neededRegion.GetBounds(),
               "If we're resampling, we need to validate the entire buffer");

  // If we have no buffered data already, then destBuffer will be a fresh buffer
  // and we do not need to clear it below.
  bool isClear = !HaveBuffer();

  if (destDTBuffer) {
    if (!isClear &&
#ifdef XP_MORPHOS
        !(gpuRealloc && !sReallocKeep) &&
#endif
        (mode != SurfaceMode::SURFACE_COMPONENT_ALPHA || HaveBufferOnWhite())) {
      // Copy the bits
      IntPoint offset = -destBufferRect.TopLeft();
      Matrix mat = Matrix::Translation(offset.x, offset.y);
      destDTBuffer->SetTransform(mat);
      if (!EnsureBuffer()) {
        return result;
      }
      MOZ_ASSERT(mDTBuffer && mDTBuffer->IsValid(), "Have we got a Thebes buffer for some reason?");
      DrawBufferWithRotation(destDTBuffer, BUFFER_BLACK, 1.0, CompositionOp::OP_SOURCE);
      destDTBuffer->SetTransform(Matrix());
#ifdef XP_MORPHOS
      if (gpuRealloc && sReallocKeep) {
        // A/B arm only: the read of the old buffer is issued while it is
        // still alive, as CopySurfaceRectOnGPU does for its scratch draw.
        destDTBuffer->Flush();
      }
#endif

      if (mode == SurfaceMode::SURFACE_COMPONENT_ALPHA) {
        if (!destDTBufferOnWhite || !EnsureBufferOnWhite()) {
          return result;
        }
        MOZ_ASSERT(mDTBufferOnWhite && mDTBufferOnWhite->IsValid(), "Have we got a Thebes buffer for some reason?");
        destDTBufferOnWhite->SetTransform(mat);
        DrawBufferWithRotation(destDTBufferOnWhite, BUFFER_WHITE, 1.0, CompositionOp::OP_SOURCE);
        destDTBufferOnWhite->SetTransform(Matrix());
      }
    }

    mDTBuffer = destDTBuffer.forget();
    mDTBufferOnWhite = destDTBufferOnWhite.forget();
    mBufferRect = destBufferRect;
    mBufferRotation = IntPoint(0,0);
  }
  NS_ASSERTION(canHaveRotation || mBufferRotation == IntPoint(0,0),
               "Rotation disabled, but we have nonzero rotation?");

  nsIntRegion invalidate;
  invalidate.Sub(aLayer->GetValidRegion(), destBufferRect);
  result.mRegionToInvalidate.Or(result.mRegionToInvalidate, invalidate);
  result.mClip = DrawRegionClip::DRAW;
  result.mMode = mode;

  return result;
}

DrawTarget*
RotatedContentBuffer::BorrowDrawTargetForPainting(PaintState& aPaintState,
                                                  DrawIterator* aIter /* = nullptr */)
{
  if (aPaintState.mMode == SurfaceMode::SURFACE_NONE) {
    return nullptr;
  }

  DrawTarget* result = BorrowDrawTargetForQuadrantUpdate(aPaintState.mRegionToDraw.GetBounds(),
                                                         BUFFER_BOTH, aIter);
  if (!result) {
    return nullptr;
  }

  nsIntRegion* drawPtr = &aPaintState.mRegionToDraw;
  if (aIter) {
    // The iterators draw region currently only contains the bounds of the region,
    // this makes it the precise region.
    aIter->mDrawRegion.And(aIter->mDrawRegion, aPaintState.mRegionToDraw);
    drawPtr = &aIter->mDrawRegion;
  }
  if (result->GetBackendType() == BackendType::DIRECT2D ||
      result->GetBackendType() == BackendType::DIRECT2D1_1) {
    // Simplify the draw region to avoid hitting expensive drawing paths
    // for complex regions.
    drawPtr->SimplifyOutwardByArea(100 * 100);
  }

  if (aPaintState.mMode == SurfaceMode::SURFACE_COMPONENT_ALPHA) {
    if (!mDTBuffer || !mDTBuffer->IsValid() ||
        !mDTBufferOnWhite || !mDTBufferOnWhite->IsValid()) {
      // This can happen in release builds if allocating one of the two buffers
      // failed. This in turn can happen if unreasonably large textures are
      // requested.
      return nullptr;
    }
    for (auto iter = drawPtr->RectIter(); !iter.Done(); iter.Next()) {
      const IntRect& rect = iter.Get();
      mDTBuffer->FillRect(Rect(rect.x, rect.y, rect.width, rect.height),
                          ColorPattern(Color(0.0, 0.0, 0.0, 1.0)));
      mDTBufferOnWhite->FillRect(Rect(rect.x, rect.y, rect.width, rect.height),
                                 ColorPattern(Color(1.0, 1.0, 1.0, 1.0)));
    }
  } else if (aPaintState.mContentType == gfxContentType::COLOR_ALPHA && HaveBuffer()) {
    // HaveBuffer() => we have an existing buffer that we must clear
    for (auto iter = drawPtr->RectIter(); !iter.Done(); iter.Next()) {
      const IntRect& rect = iter.Get();
      result->ClearRect(Rect(rect.x, rect.y, rect.width, rect.height));
    }
  }

  return result;
}

already_AddRefed<SourceSurface>
RotatedContentBuffer::GetSourceSurface(ContextSource aSource) const
{
  if (!mDTBuffer || !mDTBuffer->IsValid()) {
    gfxCriticalNote << "Invalid buffer in RotatedContentBuffer::GetSourceSurface " << gfx::hexa(mDTBuffer);
    return nullptr;
  }

  if (aSource == BUFFER_BLACK) {
    return mDTBuffer->Snapshot();
  } else {
    if (!mDTBufferOnWhite || !mDTBufferOnWhite->IsValid()) {
    gfxCriticalNote << "Invalid buffer on white in RotatedContentBuffer::GetSourceSurface " << gfx::hexa(mDTBufferOnWhite);
      return nullptr;
    }
    MOZ_ASSERT(aSource == BUFFER_WHITE);
    return mDTBufferOnWhite->Snapshot();
  }
}

} // namespace layers
} // namespace mozilla

