/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "BasicLayersImpl.h"            // for FillRectWithMask, etc
#include "ImageContainer.h"             // for AutoLockImage, etc
#include "ImageLayers.h"                // for ImageLayer
#include "Layers.h"                     // for Layer (ptr only), etc
#include "basic/BasicImplData.h"        // for BasicImplData
#include "basic/BasicLayers.h"          // for BasicLayerManager
#include "mozilla/mozalloc.h"           // for operator new
#include "nsCOMPtr.h"                   // for already_AddRefed
#include "nsDebug.h"                    // for NS_ASSERTION
#include "nsISupportsImpl.h"            // for gfxPattern::Release, etc
#include "nsRect.h"                     // for mozilla::gfx::IntRect
#include "nsRegion.h"                   // for nsIntRegion
#include "mozilla/gfx/Point.h"          // for IntSize
#ifdef XP_MORPHOS
// The video overlay is owned by the MorphOS widget, which the layer manager of
// this window already points at (BasicLayerManager::GetRetainerWidget()).
#include "../../../widget/morphos/nsWindow.h"
#endif

using namespace mozilla::gfx;

namespace mozilla {
namespace layers {

class BasicImageLayer : public ImageLayer, public BasicImplData {
public:
  explicit BasicImageLayer(BasicLayerManager* aLayerManager) :
    ImageLayer(aLayerManager, static_cast<BasicImplData*>(this)),
    mSize(-1, -1)
#ifdef XP_MORPHOS
    , mOverlayWindow(nullptr)
#endif
  {
    MOZ_COUNT_CTOR(BasicImageLayer);
  }
protected:
  virtual ~BasicImageLayer()
  {
#ifdef XP_MORPHOS
    // The plane outlives this layer, so it must not keep pointing at it: a
    // later video in the same window would find the owner dead and stay on the
    // CPU path forever.
    if (mOverlayWindow) {
      mOverlayWindow->OverlayForget(this);
    }
#endif
    MOZ_COUNT_DTOR(BasicImageLayer);
  }

public:
  virtual void SetVisibleRegion(const LayerIntRegion& aRegion) override
  {
    NS_ASSERTION(BasicManager()->InConstruction(),
                 "Can only set properties in construction phase");
    ImageLayer::SetVisibleRegion(aRegion);
  }

  virtual void Paint(DrawTarget* aDT,
                     const gfx::Point& aDeviceOffset,
                     Layer* aMaskLayer) override;

  virtual already_AddRefed<SourceSurface> GetAsSourceSurface() override;

protected:
  BasicLayerManager* BasicManager()
  {
    return static_cast<BasicLayerManager*>(mManager);
  }

  // Feeds mozPaintedFrames.  Only a paint by the window's own layer manager
  // into its own target reaches the screen: offscreen and inactive managers
  // have no widget, and drawWindow()/thumbnails through the widget's manager
  // paint into a target that is not the default one.
  void NotifyPainted(Image* aImage)
  {
    BasicLayerManager* manager = BasicManager();
    if (manager->GetRetainerWidget() &&
        manager->GetTarget() == manager->GetDefaultTarget()) {
      mContainer->NotifyPainted(aImage);
    }
  }

  gfx::IntSize mSize;
#ifdef XP_MORPHOS
  // Set once this layer owns the window's video plane; the destructor hands it
  // back (see ~BasicImageLayer).
  nsWindow* mOverlayWindow;
#endif
};

#ifdef XP_MORPHOS
/* Device-space bounds of what aLayer will paint: its visible region through the
 * transform it is painted with.  OverlayPresent turns the picture the same way
 * (Matrix4x4::TransformBounds of the layer's transform), so the destination it
 * returns is in this rect's space by construction. */
static IntRect
OverlayDeviceBounds(Layer* aLayer, const Matrix4x4& aLayerToDevice)
{
  return RoundedOut(aLayerToDevice.TransformBounds(
    IntRectToRect(
      aLayer->GetLocalVisibleRegion().ToUnknownRegion().GetBounds())));
}

/* True when something inside aLayer's subtree may paint over aRect.  A 3D
 * subtree vetoes outright: its layers' effective transforms are not device
 * space, so their bounds cannot be trusted to miss the rect. */
static bool
OverlaySubtreePaintsOver(Layer* aLayer, const IntRect& aRect)
{
  if (aLayer->Extend3DContext()) {
    return true;
  }
  if (aLayer->IsVisible() &&
      OverlayDeviceBounds(aLayer, aLayer->GetEffectiveTransform())
        .Intersects(aRect)) {
    return true;
  }
  for (Layer* child = aLayer->GetFirstChild(); child;
       child = child->GetNextSibling()) {
    if (OverlaySubtreePaintsOver(child, aRect)) {
      return true;
    }
  }
  return false;
}

/* True when nothing painted after aLayer can land on aRect.  BasicLayerManager
 * paints a layer, then its children in sibling order
 * (BasicLayerManager.cpp, PaintSelfOrChildren), so the layers painted after
 * aLayer are the subtrees of the next siblings, then of each ancestor's next
 * siblings.  Phase 2a leaves aRect out of the upload, so anything painted there
 * later would never reach the screen: an intersecting layer vetoes whether it
 * is opaque or not, because a wrong "uncovered" is a hole in the window. */
static bool
OverlayNothingPaintsOver(Layer* aLayer, const IntRect& aRect)
{
  /* A preserve-3d sibling is painted in z-sorted order
   * (ContainerLayer::SortChildrenBy3DZOrder), so a position in the child list
   * says nothing about when it paints: with one present the order after aLayer
   * is unknown. */
  ContainerLayer* parent = aLayer->GetParent();
  if (parent) {
    for (Layer* child = parent->GetFirstChild(); child;
         child = child->GetNextSibling()) {
      ContainerLayer* container = child->AsContainerLayer();
      if (container && container->Extend3DContext()) {
        return false;
      }
    }
  }
  for (Layer* level = aLayer; level; level = level->GetParent()) {
    for (Layer* sibling = level->GetNextSibling(); sibling;
         sibling = sibling->GetNextSibling()) {
      if (OverlaySubtreePaintsOver(sibling, aRect)) {
        return false;
      }
    }
  }
  return true;
}

/* A skip repeats on every paint of the layer, so each reason reports its first
 * occurrence and then every 256th: a reason that first fires after another has
 * already been counted still gets its line, and one that keeps firing grows the
 * log slowly instead of per frame.  The "seen" line throttles the same way. */
static bool
OverlayReportDue(uint32_t& aCount)
{
  ++aCount;
  return aCount == 1 || (aCount & 255) == 0;
}
#endif

void
BasicImageLayer::Paint(DrawTarget* aDT,
                       const gfx::Point& aDeviceOffset,
                       Layer* aMaskLayer)
{
  if (IsHidden() || !mContainer) {
    return;
  }

  RefPtr<ImageFactory> originalIF = mContainer->GetImageFactory();
  mContainer->SetImageFactory(mManager->IsCompositingCheap() ? nullptr : BasicManager()->GetImageFactory());

  AutoLockImage autoLock(mContainer);
  Image *image = autoLock.GetImage(BasicManager()->GetCompositionTime());
  if (!image) {
    mContainer->SetImageFactory(originalIF);
    return;
  }

#ifdef XP_MORPHOS
  /* <video> on the cgxvideo plane (GPU-REVIEW §1-§3), on by default
   * (MorphOSOverlayEnabled: MOZ_MORPHOS_OVERLAY=0 or morphos.video.overlay
   * false turn it off).  The decoder planes go straight to the overlay engine,
   * which does the YCbCr->RGB, the scale and the composite; this side only
   * punches the driver's colour key through the RAM target so the plane
   * shows.  Every frame the plane cannot represent falls through to the CPU
   * path, which repaints the old key region as a side effect. */
  static const bool overlayEnabled = MorphOSOverlayEnabled();
  /* Phase 2a keeps the key rect out of the upload, so nothing painted over it
   * would reach the screen any more; the predicate below has to decide the
   * attach, not just the pixel fill.  Sub-gate, presence means on ("SetEnv X 0"
   * is not an unset on MorphOS 3.21), so a phase-1 arm runs from the same
   * binary. */
  static const bool overlay2a = getenv("MOZ_MORPHOS_OVERLAY_2A") != nullptr;
  /* What the layer is handed, over time.  A histogram per image format says
   * whether the media path still delivers planes (PLANAR_YCBCR, 0) or has
   * already converted to an RGB surface (CAIRO_SURFACE, 5), and the manager
   * line says whether the painting manager is the window's (widget=1) or an
   * offscreen/inactive one that has no plane to present to.  The format line
   * also carries the mask, the manager of that same paint and the layer it
   * came from, so a masked frame and an un-masked one cannot be mixed up.
   * Every paint is counted; a line is written every 64th so a single frame
   * still shows up once the counters move. */
  if (overlayEnabled) {
    static const int kFormatSlots = 16;
    static uint32_t formatCounts[kFormatSlots];
    static uint32_t paints;
    const int format = int(image->GetFormat());
    const bool counted = format >= 0 && format < kFormatSlots;
    if (counted) {
      ++formatCounts[format];
    }
    ++paints;
    if (counted && formatCounts[format] % 64 == 0)
      OverlayTrace("overlay: fmt=%d n=%lu total=%lu mask=%d widget=%d"
                   " offscreen=%d layer=%lx", format,
                   (unsigned long)formatCounts[format], (unsigned long)paints,
                   aMaskLayer != nullptr,
                   BasicManager()->GetRetainerWidget() != nullptr,
                   BasicManager()->IsOffscreenLayerManager() ||
                     BasicManager()->IsInactiveLayerManager(),
                   (unsigned long)(uintptr_t)this);
    if (paints % 64 == 0) {
      BasicLayerManager* manager = BasicManager();
      OverlayTrace("overlay: mgr widget=%d offscreen=%d",
                   manager->GetRetainerWidget() != nullptr,
                   manager->IsOffscreenLayerManager() ||
                     manager->IsInactiveLayerManager());
    }
    if (image->GetFormat() == ImageFormat::PLANAR_YCBCR &&
        formatCounts[int(ImageFormat::PLANAR_YCBCR)] % 64 == 0) {
      const PlanarYCbCrData* data = image->AsPlanarYCbCrImage()->GetData();
      if (data)
        OverlayTrace("overlay: w=%d h=%d pic=%d,%d %dx%d",
                     data->mYSize.width, data->mYSize.height,
                     int(data->mPicX), int(data->mPicY),
                     data->mPicSize.width, data->mPicSize.height);
    }
  }
  /* YouTube's player rounds the video with border-radius, so the image layer
   * arrives with a mask.  The plane has no alpha, so those corners will show
   * square: cosmetic, and the alternative is the CPU path for every frame.
   * Accept a mask that still covers what the layer paints -- it only rounds a
   * corner or trims an edge -- and keep the CPU path for one that cuts into the
   * frame.  MOZ_MORPHOS_OVERLAY_NO_MASK (presence) refuses every mask, so a
   * fidelity comparison against the CPU path is one variable away. */
  static const bool overlayNoMask =
    getenv("MOZ_MORPHOS_OVERLAY_NO_MASK") != nullptr;
  const IntRect visible =
    OverlayDeviceBounds(this, GetEffectiveTransform());
  bool maskAccepted = !aMaskLayer;
  if (overlayEnabled && aMaskLayer && !overlayNoMask &&
      aMaskLayer->GetType() == Layer::TYPE_IMAGE) {
    /* The mask is not painted itself, so it has no visible region to ask: its
     * device rect is the mask surface through the same transform GetMaskData()
     * applies it with. */
    ImageContainer* container =
      static_cast<ImageLayer*>(aMaskLayer)->GetContainer();
    Matrix maskMatrix;
    if (container &&
        aMaskLayer->GetEffectiveTransform().CanDraw2D(&maskMatrix)) {
      const IntSize maskSize = container->GetCurrentSize();
      IntRect maskBounds = RoundedOut(maskMatrix.TransformBounds(
        Rect(0, 0, maskSize.width, maskSize.height)));
      // One device pixel of slack: the mask and the layer round out from
      // separate transforms, and 1 px at the edge is still a corner.
      maskBounds.Inflate(1);
      maskAccepted = maskBounds.Contains(visible);
      static bool reported;
      if (maskAccepted && !reported) {
        reported = true;
        OverlayTrace("overlay: mask-accept bounds=(%d,%d %dx%d)"
                     " visible=(%d,%d %dx%d)",
                     maskBounds.x, maskBounds.y, maskBounds.width,
                     maskBounds.height, visible.x, visible.y, visible.width,
                     visible.height);
      }
    }
  }
  if (overlayEnabled) {
    /* Where the hook stops before it can reach the plane.  These returns were
     * silent, and a video whose layer never passed them explained nothing about
     * why the plane stayed empty. */
    if (image->GetFormat() != ImageFormat::PLANAR_YCBCR) {
      static uint32_t skips;
      if (OverlayReportDue(skips))
        OverlayTrace("overlay: skip format=%d n=%lu", int(image->GetFormat()),
                     (unsigned long)skips);
    } else if (aMaskLayer && !maskAccepted) {
      static uint32_t skips;
      if (OverlayReportDue(skips))
        OverlayTrace("overlay: skip mask n=%lu", (unsigned long)skips);
    } else if (GetEffectiveOpacity() != 1.0f ||
               GetEffectiveOperator(this) != CompositionOp::OP_OVER) {
      static uint32_t skips;
      if (OverlayReportDue(skips))
        OverlayTrace("overlay: skip opacity=%.2f op=%d n=%lu",
                     GetEffectiveOpacity(), int(GetEffectiveOperator(this)),
                     (unsigned long)skips);
    }
  }
  if (overlayEnabled && image->GetFormat() == ImageFormat::PLANAR_YCBCR &&
      maskAccepted && GetEffectiveOpacity() == 1.0f &&
      GetEffectiveOperator(this) == CompositionOp::OP_OVER) {
    {
      // The hook ran: one line per 256 paints proves it from the log alone.
      static uint32_t paints;
      if (OverlayReportDue(paints))
        OverlayTrace("overlay: seen n=%lu", (unsigned long)paints);
    }
    const PlanarYCbCrData* data = image->AsPlanarYCbCrImage()->GetData();
    // MorphOS has a single nsIWidget implementation (widget/morphos/nsWindow).
    nsWindow* window =
      static_cast<nsWindow*>(BasicManager()->GetRetainerWidget());
    IntRect dest;
    uint32_t key = 0;
    bool presented = false;
    if (!window) {
      // No retainer widget on the layer manager: no plane can be presented.
      static uint32_t skips;
      if (OverlayReportDue(skips))
        OverlayTrace("overlay: skip nowindow");
    } else if (BasicManager()->GetTarget() !=
               BasicManager()->GetDefaultTarget()) {
      /* drawWindow() through the window's own manager
       * (DRAWWINDOW_USE_WIDGET_LAYERS) paints into a target of its own: the
       * copy wants the CPU frame, and the plane on the glass has to stay.
       * OverlayPresent would see a foreign target and detach, which leaves
       * the key on the window until its next paint -- for a paused video,
       * until something else repaints that rect. */
      static uint32_t skips;
      if (OverlayReportDue(skips))
        OverlayTrace("overlay: skip foreign-target n=%lu",
                     (unsigned long)skips);
    } else if (!data) {
      // A planar frame whose planes are not mapped yet.
      static uint32_t skips;
      if (OverlayReportDue(skips))
        OverlayTrace("overlay: skip nodata");
    } else if (overlay2a && !OverlayNothingPaintsOver(this, visible)) {
      /* 2a cannot skip the key rect on this frame: something paints over it,
       * and that paint has to reach the native bitmap.  Detaching and running
       * the CPU path here would put the YCbCr->RGB conversion back on the CPU
       * for every control-overlay frame, so run phase 1 instead: present with
       * the key exclusion off for this paint, which keeps the plane attached
       * and uploads the key rect.  When the controls stop covering the rect
       * the predicate passes again and 2a resumes skipping the upload. */
      static uint32_t fallbacks;
      if (OverlayReportDue(fallbacks))
        OverlayTrace("overlay: phase1-fallback n=%lu",
                     (unsigned long)fallbacks);
      presented = window->OverlayPresent(*data, aDT->GetTransform(), aDT, this,
                                         visible, &dest, &key,
                                         /*aExcludeKey=*/false,
                                         image->GetSerial());
    } else {
      // Called at most once: it proves the log that the call reached the
      // widget, even when every guard inside OverlayPresent rejects.
      static bool called;
      if (!called) {
        called = true;
        OverlayTrace("overlay: present-call");
      }
      // `visible` is also the clip: a plane has no clip list of its own, so a
      // destination that is not entirely inside what this layer paints (a
      // video scrolled under a fixed header) must stay on the CPU path.
      presented = window->OverlayPresent(*data, aDT->GetTransform(), aDT, this,
                                        visible, &dest, &key, overlay2a,
                                        image->GetSerial());
    }
    if (presented) {
      // The key comes back in the driver's own order, XRGB as FillPixelArray
      // takes it; Cairo wants 0xAABBGGRR.
      const uint32_t abgr = 0xff000000u | ((key & 0x000000ffu) << 16) |
                            (key & 0x0000ff00u) | ((key >> 16) & 0xffu);
      // Exact device pixels, which is the whole point: under the layer's own
      // transform a fractional scale antialiases the edge into a blend that is
      // no longer the key, and the plane shows a fringe there.
      const Matrix transform = aDT->GetTransform();
      aDT->SetTransform(Matrix());
      aDT->FillRect(Rect(dest), ColorPattern(Color::FromABGR(abgr)),
                    DrawOptions(1.0f, CompositionOp::OP_SOURCE,
                                AntialiasMode::NONE));
      aDT->SetTransform(transform);
      mOverlayWindow = window;
      mSize = data->mPicSize;
      // A frame on the plane is a painted frame.
      NotifyPainted(image);
      mContainer->SetImageFactory(originalIF);
      return;
    }
  }
#endif

#ifdef XP_MORPHOS
  // The CPU path paints this frame: a plane this layer owns no longer shows
  // its video, so new frames must come through a paint, not a push.
  if (mOverlayWindow) {
    mOverlayWindow->OverlayStale(this);
  }
  /* Prescale a downscaled planar video frame once during YUV->RGB, so the
   * full-resolution intermediate and its ~8 MB/frame texture upload do not
   * stall the composite.  Only on the Skia GPU target (HARDWARE_RASTER) and
   * only when the layer's ScaleToSize is strictly smaller than the frame: the
   * prescaled surface is then drawn through the *unscaled* effective transform,
   * which lands it exactly where the buffer transform placed the full-res
   * frame (same colour, same rotation). */
  if (aDT->GetType() == DrawTargetType::HARDWARE_RASTER &&
      GetScaleMode() == ScaleMode::STRETCH) {
    const gfx::IntSize scaleTo = GetScaleToSize();
    PlanarYCbCrImage* planar = image->AsPlanarYCbCrImage();
    if (planar && scaleTo.width > 0 && scaleTo.height > 0) {
      const gfx::IntSize pic = image->GetSize();
      Matrix unscaled;
      if (scaleTo.width < pic.width && scaleTo.height < pic.height &&
          GetEffectiveTransform().CanDraw2D(&unscaled)) {
        RefPtr<gfx::SourceSurface> scaled =
          planar->GetAsSourceSurfaceAtSize(scaleTo);
        // GetAsSourceSurfaceAtSize only honours the target when a prescale is
        // possible (no picture offset, no 4:4:4, no RGB565 fast path); if it
        // fell back to full resolution, keep the normal buffer-transform draw.
        if (scaled && scaled->IsValid() && scaled->GetSize() == scaleTo) {
          Matrix restore = aDT->GetTransform();
          // unscaled is the layer's effective transform; aDT carries
          // gfxContext::GetDTTransform(), i.e. the same matrix with the device
          // offset already removed. Without the offset the prescaled frame is
          // composited a device-origin away from where the scaled draw lands.
          unscaled.PostTranslate(-aDeviceOffset.x, -aDeviceOffset.y);
          aDT->SetTransform(unscaled);
          gfx::IntSize size = mSize = scaled->GetSize();
          FillRectWithMask(aDT, aDeviceOffset, Rect(0, 0, size.width, size.height),
                           scaled, mSamplingFilter,
                           DrawOptions(GetEffectiveOpacity(), GetEffectiveOperator(this)),
                           aMaskLayer);
          aDT->SetTransform(restore);
          NotifyPainted(image);
          mContainer->SetImageFactory(originalIF);
          return;
        }
      }
    }
  }
#endif

  RefPtr<gfx::SourceSurface> surface = image->GetAsSourceSurface();
  if (!surface || !surface->IsValid()) {
    mContainer->SetImageFactory(originalIF);
    return;
  }

  gfx::IntSize size = mSize = surface->GetSize();
  FillRectWithMask(aDT, aDeviceOffset, Rect(0, 0, size.width, size.height),
                   surface, mSamplingFilter,
                   DrawOptions(GetEffectiveOpacity(), GetEffectiveOperator(this)),
                   aMaskLayer);
  NotifyPainted(image);

  mContainer->SetImageFactory(originalIF);
}

already_AddRefed<SourceSurface>
BasicImageLayer::GetAsSourceSurface()
{
  if (!mContainer) {
    return nullptr;
  }

  AutoLockImage lockImage(mContainer);
  Image* image = lockImage.GetImage();
  if (!image) {
    return nullptr;
  }
  return image->GetAsSourceSurface();
}

already_AddRefed<ImageLayer>
BasicLayerManager::CreateImageLayer()
{
  NS_ASSERTION(InConstruction(), "Only allowed in construction phase");
  RefPtr<ImageLayer> layer = new BasicImageLayer(this);
  return layer.forget();
}

} // namespace layers
} // namespace mozilla
