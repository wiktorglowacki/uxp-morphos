/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef nsWindow_h__
#define nsWindow_h__

#include "mozilla/EventForwards.h"
#include "mozilla/RefPtr.h"
#include "nsBaseWidget.h"
#include "nsITimer.h"
#include "ImageContainer.h"
#include "WindowSurfaceMorphOS.h"

class nsAppShell;
class nsNativeMenuBarMorphOS;

/* Overlay decision trace (nsWindow.cpp).  Every line goes to
 * PROGDIR:overlay.log when MOZ_MORPHOS_OVERLAY is set to anything but "0",
 * "off" or "no", to the ring otherwise.  Declared here because the layer side
 * (gfx/layers/basic/BasicImageLayer.cpp) reports the hook's early exits to the
 * same file. */
void OverlayTrace(const char* aFmt, ...);

/* Whether <video> may use the cgxvideo plane (nsWindow.cpp): on unless
 * MOZ_MORPHOS_OVERLAY is "0", "off" or "no" or morphos.video.overlay is false.
 * Read once, on the main thread; the layer and widget sides both ask here so
 * they cannot disagree. */
bool MorphOSOverlayEnabled();

// The MorphOS SDK structures stay opaque in this header so that it can be
// included from unified translation units without pulling struct Window,
// struct List/Node or struct MsgPort into them.
struct AppIcon;
struct AppWindow;
struct DiskObject;
struct IntuiMessage;
struct RastPort;
struct Screen;
struct VLayerHandle;
struct Window;

class nsIAtom;

namespace mozilla {
namespace layers {
class ImageLayer;
}
}

/**
 * One native Intuition window (or, for eWindowType_child, a virtual child
 * area without a native window -- see open question 9).  The software paint
 * path draws into WindowSurfaceMorphOS and blits it to win->RPort on refresh.
 */
class nsWindow final : public nsBaseWidget
{
public:
  typedef mozilla::gfx::DrawTarget DrawTarget;
  typedef mozilla::layers::BufferMode BufferMode;

  nsWindow();

  NS_DECL_ISUPPORTS_INHERITED

  using nsBaseWidget::Create;
  [[nodiscard]] nsresult Create(nsIWidget* aParent,
                                nsNativeWidget aNativeParent,
                                const LayoutDeviceIntRect& aRect,
                                nsWidgetInitData* aInitData = nullptr) override;
  void Destroy() override;
  nsIWidget* GetParent() override;

  NS_IMETHOD Show(bool aState) override;
  void SetModal(bool aModal) override;
  void SetTransparencyMode(nsTransparencyMode aMode) override;
  nsTransparencyMode GetTransparencyMode() override;
  bool IsVisible() const override;
  NS_IMETHOD Move(double aX, double aY) override;
  NS_IMETHOD Resize(double aWidth, double aHeight, bool aRepaint) override;
  NS_IMETHOD Resize(double aX, double aY, double aWidth, double aHeight,
                    bool aRepaint) override;
  void ConstrainPosition(bool aAllowSlop, int32_t* aX, int32_t* aY) override;
  void SetSizeMode(nsSizeMode aMode) override;
  [[nodiscard]] nsresult GetRestoredBounds(LayoutDeviceIntRect& aRect) override;
  nsresult MakeFullScreen(bool aFullScreen, nsIScreen* aScreen = nullptr) override;
  // False when the new geometry has no back buffer; nothing was torn down, so
  // the window still shows its previous geometry.
  bool ApplyFullscreenGeometry(bool aFullScreen);
  void SetSizeConstraints(const mozilla::widget::SizeConstraints& aConstraints) override;
  using nsBaseWidget::SetCursor;
  NS_IMETHOD SetCursor(nsCursor aCursor) override;
  NS_IMETHOD Enable(bool aState) override;
  bool IsEnabled() const override;
  NS_IMETHOD SetFocus(bool aRaise = false) override;

  LayoutDeviceIntRect GetBounds() override;
  LayoutDeviceIntRect GetClientBounds() override;
  LayoutDeviceIntRect GetScreenBounds() override;
  LayoutDeviceIntPoint WidgetToScreenOffset() override;

  nsresult ConfigureChildren(const nsTArray<Configuration>& aConfigurations) override;
  NS_IMETHOD Invalidate(const LayoutDeviceIntRect& aRect) override;
  NS_IMETHOD SetTitle(const nsAString& aTitle) override;

  void* GetNativeData(uint32_t aDataType) override;
  NS_IMETHOD DispatchEvent(mozilla::WidgetGUIEvent* aEvent,
                           nsEventStatus& aStatus) override;
  NS_IMETHOD_(TextEventDispatcherListener*)
    GetNativeTextEventDispatcherListener() override;
  NS_IMETHOD_(bool) ExecuteNativeKeyBinding(
    NativeKeyBindingsType aType,
    const mozilla::WidgetKeyboardEvent& aEvent,
    DoCommandCallback aCallback,
    void* aCallbackData) override;
  NS_IMETHOD_(void) SetInputContext(const InputContext& aContext,
                                    const InputContextAction& aAction) override;
  NS_IMETHOD_(InputContext) GetInputContext() override;

  already_AddRefed<DrawTarget>
    StartRemoteDrawingInRegion(LayoutDeviceIntRegion& aInvalidRegion,
                               BufferMode* aBufferMode) override;
  void EndRemoteDrawingInRegion(DrawTarget* aDrawTarget,
                                LayoutDeviceIntRegion& aInvalidRegion) override;

  // MorphOS-specific, main thread only.
  void OnIDCMPMessage(struct IntuiMessage* aMessage);
  void OnAppIconActivated(const nsTArray<nsCString>& aPaths);
  void HandleAmbientDrop(int32_t aWindowX, int32_t aWindowY,
                         const nsTArray<nsCString>& aPaths);
  void PaintDirtyRegion();

  // MUI wrapper callbacks and accessors (main thread only).
  void* GetMUIWindow() const { return mMuiWindow; }
  bool IsMUIWindow() const { return mMuiWindow != nullptr; }
  void* GetMUIArea() const { return mMuiArea; }
  bool IsMouseInside() const { return mMouseInside; }
  nsNativeMenuBarMorphOS* GetNativeMenuBar() const { return mNativeMenuBar; }
  void SetNativeMenuBar(nsNativeMenuBarMorphOS* aMenuBar);
  void OnMUIShow(struct Window* aWindow, struct Screen* aScreen,
                 int32_t aLeft, int32_t aTop,
                 int32_t aWidth, int32_t aHeight);
  void OnMUIShowNotify();
  void OnMUIHide();
  void OnMUICleanup();
  void OnMUIResized(int32_t aLeft, int32_t aTop,
                    int32_t aWidth, int32_t aHeight);
  void OnMUIChangeWindow(int32_t aLeft, int32_t aTop,
                         int32_t aWidth, int32_t aHeight);
  void OnMUIDraw(struct RastPort* aRastPort,
                 int32_t aLeft, int32_t aTop,
                 int32_t aWidth, int32_t aHeight,
                 bool aFullObject);
  void OnMUICloseRequest();
  void OnMUIActivate(bool aActive);
  static void OnMUIIconifiedChanged(bool aIconified);

  /* cgxvideo VLayer for one <video> (GPU-REVIEW §1-§3).  True: the frame is on
   * the hardware plane, aDest holds the device rectangle it occupies and aKey
   * the driver's own colour key, which the caller must paint into that
   * rectangle so the plane shows through.  False: the frame is not eligible and
   * the CPU path must run unchanged.  aTarget must be this window's own surface
   * DrawTarget: inside a group the plane would be positioned in group
   * coordinates and its key composited at the group's opacity.  aVisible is the
   * device rect the layer paints; a destination that is not entirely inside it
   * is refused, because the plane has no clip list of its own.  aExcludeKey
   * says whether the blit of this paint may leave the key rect out of the
   * upload (phase 2a); the phase-1 fallback passes false so the frame that
   * something paints over still uploads the key rect.  aSerial is the
   * image's serial (Image::GetSerial): a frame already on the attached plane
   * with the same crop is not copied or swapped again. */
  bool OverlayPresent(const mozilla::layers::PlanarYCbCrData& aData,
                      const mozilla::gfx::Matrix& aLayerToDevice,
                      const DrawTarget* aTarget,
                      mozilla::layers::ImageLayer* aOwner,
                      const mozilla::gfx::IntRect& aVisible,
                      mozilla::gfx::IntRect* aDest, uint32_t* aKey,
                      bool aExcludeKey, int32_t aSerial);
  // The owning layer is going away: drop the plane.  The handle is freed at the
  // end of the first paint in which no layer owns or asks for it (Paint), so a
  // layer rebuilt in the same paint keeps it.
  void OverlayForget(mozilla::layers::ImageLayer* aOwner);
  /* The CPU path painted aOwner's frame: the plane no longer shows its video,
   * so new frames must not be pushed to it (OverlayPushFrame). */
  void OverlayStale(mozilla::layers::ImageLayer* aOwner)
  {
    if (mOverlayOwner == aOwner) {
      mOverlayLive = false;
    }
  }
  /* A new picture in aContainer, pushed to the plane without a window paint
   * (VideoFrameContainer::InvalidateWithFlags, main thread).  Only while the
   * plane is live: the last paint over its rect presented this container's
   * layer, and the picture has the layout that present accepted, so its
   * vetoes, crop and destination still hold.  True: the picture is on the
   * plane and the frame invalidate can be skipped.  False: nothing was done,
   * the paint path decides. */
  bool OverlayPushFrame(mozilla::layers::ImageContainer* aContainer);

  static nsWindow* FindWindow(struct Window* aNativeWindow);
  static nsWindow* FindWindowByPtr(void* aPtr);
  static nsWindow* FindWindowByWidget(nsIWidget* aWidget);
  static void PaintDirtyWindows();
  static void CloseAllAtExit();
  static void SuspendAllForScreenClose();
  static void ResumeAllAfterScreenOpen();

protected:
  virtual ~nsWindow();

  void OnDestroy() override;

private:
  nsIWidgetListener* GetListener();
  LayoutDeviceIntPoint ClientOffset() const;
  LayoutDeviceIntPoint ClientPointForMessage(struct IntuiMessage* aMessage);
  void InitMouseEvent(mozilla::WidgetMouseEvent& aEvent,
                      struct IntuiMessage* aMessage);
  void InitKeyEvent(mozilla::WidgetKeyboardEvent& aEvent,
                    struct IntuiMessage* aMessage);
  void DispatchMouseButton(struct IntuiMessage* aMessage);
  bool CheckForRollup(const LayoutDeviceIntPoint& aScreenPoint, bool aAlways);
  void DispatchMouseMove(struct IntuiMessage* aMessage);
  void UpdateMouseInside(bool aInside, const mozilla::LayoutDeviceIntPoint& aPoint);
  void CheckPointerInside();
  void DispatchWheel(struct IntuiMessage* aMessage);
  void DispatchKey(struct IntuiMessage* aMessage);
  void UpdateDeadKeyState(uint16_t aCode, uint16_t aQualifier);
  bool DispatchCommandEvent(nsIAtom* aCommand);
  bool DispatchContentCommandEvent(mozilla::EventMessage aMessage);
  bool IsFramedNonFullscreen() const;
  void ClampFramedPosition(bool aAllowSlop, int32_t aWidth, int32_t aHeight,
                           int32_t* aX, int32_t* aY) const;
  void ApplyNativeCursor(bool aForce = false);
  void UpdateSizeModeFromNative();
  void IconifyWindow();
  void UniconifyWindow();
  void RemoveAppIconResources();
  void RegisterAppWindow();
  void UnregisterAppWindow();
  void NotifyWindowResized(int32_t aWidth, int32_t aHeight);
  void OnNativeResize();
  bool PrepareNativeResize();
  void ScheduleDeferredResize(bool aRetry = false);
  void CancelDeferredResize();
  void FlushDeferredResize();
  static void LiveResizeTimerCallback(nsITimer* aTimer, void* aClosure);
  void UpdateNativeSizeConstraints();
  // Returns false when a buffer of the new size could not be allocated; the
  // live surface and everything else then stays as it was.  aPrepared is a
  // surface the caller already allocated for mBounds and hands over here.
  bool ReallocateSurface(mozilla::widget::WindowSurfaceMorphOS* aPrepared = nullptr);
  // Only browser windows ask for the opt-in GPU surface; popups may become
  // transparent, and the straight-alpha copy needs CPU pixels.
  const void* GpuOwner() const
  {
    return mWindowType == eWindowType_toplevel ? this : nullptr;
  }
  bool AllowVramSurface() const
  {
    return mWindowType != eWindowType_invisible &&
           mWindowType != eWindowType_popup;
  }
  void InvalidateNativeSnapshot() { mNativeSnapshotCurrent = false; ++mNativeSnapshotGeneration; }
  void BlitRegionLocked(const LayoutDeviceIntRegion& aRegion,
                        bool aNeedsUpload = true);
  void BlitRegionToMUI(struct RastPort* aRastPort,
                       int32_t aOffsetX, int32_t aOffsetY,
                       int32_t aAreaWidth, int32_t aAreaHeight,
                       const LayoutDeviceIntRegion& aRegion,
                       bool aNeedsUpload);
  void BlitRegion(const LayoutDeviceIntRegion& aRegion);
  void Paint(const LayoutDeviceIntRegion& aRegion);
  void RegisterWindow();
  void UnregisterWindow();
  void CloseNativeWindow(struct Window* aWin);
  struct Screen* ResolveParentScreen() const;
  void* ResolveParentMUIWindow() const;
  uint32_t AllocateMUIWindowID() const;
  bool ApplyMUIFullscreenGeometry(bool aFullScreen,
                                  int32_t* aRequestedWidth,
                                  int32_t* aRequestedHeight);
  bool SwapFullscreenWindow(struct Window* aNewWin, bool aFullScreen,
                            int32_t* aRequestedWidth,
                            int32_t* aRequestedHeight);
  // Leave the plane; the next eligible frame reattaches. aDelete also frees the
  // handle, which is only safe after the layers that used it are gone.
  void OverlayDetach(bool aDelete = false);
  bool OverlayAttach(const mozilla::gfx::IntRect& aDest);
  // Screen capability, asked once: the answers only change with the screen or
  // the library, never per frame.  False also for a source wider than the
  // plane, in which case the CPU path runs and no handle is created.
  bool OverlayUsable(uint32_t aSrcWidth);
  bool OverlayCreate(uint32_t aSrcWidth, uint32_t aSrcHeight);
  // Lock, copy aSrc of the frame into the back buffer, unlock, swap.  False:
  // nothing new is on the plane and it has been detached.
  bool OverlayUpload(const mozilla::layers::PlanarYCbCrData& aData,
                     const mozilla::gfx::IntRect& aSrc);

  struct Window* mWindow;
  struct Window* mNativeParent;
  struct Screen* mScreen;
  nsAppShell* mAppShell;
  void* mMuiWindow;
  void* mMuiArea;
  nsNativeMenuBarMorphOS* mNativeMenuBar;
  uint32_t mMuiWindowID;
  int32_t mAreaLeft;
  int32_t mAreaTop;
  int32_t mAreaWidth;
  int32_t mAreaHeight;
  LayoutDeviceIntRegion mPendingBlitRegion;
  bool mHasPendingBlit;
  bool mMuiIconified;
  bool mPendingShowNotify;
  bool mPendingShowResized;
  nsCOMPtr<nsITimer> mLiveResizeTimer;
  uint32_t mResizeRetryDelayMs = 0;
  nsCOMPtr<nsIWidget> mParent;
  mozilla::widget::WindowSurfaceMorphOS mSurface;
  mozilla::widget::WindowSurfaceMorphOS mAlphaSurface;
  LayoutDeviceIntRegion mDirtyRegion;
  InputContext mInputContext;
  nsCString mTitle;
  LayoutDeviceIntPoint mLastMousePoint;
  LayoutDeviceIntPoint mLastClickPoint;
  uint32_t mLastClickSeconds;
  uint32_t mLastClickMicros;
  uint32_t mClickCount;
  int16_t mLastClickButton;
  // Previous raw key downs, for keymap.library's dead-key composition
  // (ie_Prev1DownCode/Qualifier and ie_Prev2DownCode/Qualifier).
  uint8_t mPrev1DownCode;
  uint8_t mPrev1DownQual;
  uint8_t mPrev2DownCode;
  uint8_t mPrev2DownQual;
  // Singly linked list of windows with a native window, in creation order.
  nsWindow* mNextWindow;
  // The video overlay outlives a single layer: a reframe rebuilds the
  // BasicImageLayer, and the new layer asks for the plane in the same paint.
  // Deleted at the end of a paint in which no layer owns or asks for it (the
  // video tab closed or switched away, so other programs get the plane back),
  // on a source size change, and before CloseWindow.
  struct VLayerHandle* mOverlay;
  mozilla::gfx::IntRect mOverlayDest;
  // The layer that owns the plane: there can be only one at a time.
  mozilla::layers::ImageLayer* mOverlayOwner;
  uint32_t mOverlaySrcWidth;
  uint32_t mOverlaySrcHeight;
  // The driver's colour key, read under the lock on the first present after
  // the handle is created.  -1 is unread, and is also what GetVLayerAttr
  // returns for an attribute it cannot answer.
  uint32_t mOverlayKey;
  uint32_t mOverlayMaxWidth;
  bool mOverlayProbed;
  bool mOverlayAttached;
  // The native bitmap holds the key over exactly mOverlayDest, so a frame that
  // does not change that rect can leave it out of the upload (phase 2a).
  // Cleared whenever the destination moves, the plane detaches or a surface is
  // reallocated.
  bool mOverlayKeyOnNative;
  // What the last OverlayPresent call said about this paint's upload: true
  // keeps the key rect out (phase 2a), false sends it (the phase-1 fallback).
  // Reset per paint, so a paint with no present call uploads the full damage.
  bool mOverlayExcludeKey;
  // Some layer called OverlayPresent during this paint.  Reset per paint.
  bool mOverlayAsked;
  // The plane is what shows the owner's video: set by a successful
  // OverlayPresent, cleared by a detach, by a paint over mOverlayDest that
  // presents nothing, and by the owner taking the CPU path (OverlayStale).
  // Only a live plane takes pushed frames (OverlayPushFrame).
  bool mOverlayLive;
  // The frame layout the last present accepted (sizes, strides, crop origin,
  // skips, colour space; the plane pointers are not used).  A pushed frame
  // must match it.
  mozilla::layers::PlanarYCbCrData mOverlayLayout;
  // The image serial and crop on the plane's front buffer; 0 is none.  Cleared
  // on every detach and create, so a match means the plane still shows it.
  int32_t mOverlaySerial;
  mozilla::gfx::IntRect mOverlayCrop;
  // Set once when the card, screen or library cannot do overlays at all, or
  // cannot report the colour key that makes one visible.
  bool mOverlayUnavailable;
  // No create before this time: the last one was refused for lack of memory,
  // which another program or the GPU may give back.  Null: no hold.
  mozilla::TimeStamp mOverlayCreateAfter;
  nsSizeMode mSizeModeBeforeFullscreen;
  bool mHasFullscreenGeometry;
  int32_t mOriginalOuterX;
  int32_t mOriginalOuterY;
  int32_t mOriginalClientW;
  int32_t mOriginalClientH;
  bool mFullscreenBorderless;

  uint32_t mNativePointerType;
  LayoutDeviceIntRect mNormalBounds;
  bool mHasNormalBounds;
  bool mPendingMaximize;
  nsSizeMode mSizeModeBeforeMinimize;
  struct AppIcon* mAppIcon;
  struct DiskObject* mAppIconDiskObj;
  nsCString mAppIconLabel;
  struct AppWindow* mAppWindow;

  bool mIsDestroyed;
  bool mCreated;
  bool mIsShown;
  bool mIsModal;
  bool mIsTransparent;
  // True only after a complete successful sync for the current paint/mode/size.
  bool mNativeSnapshotCurrent;
  uint64_t mNativeSnapshotGeneration;
  bool mEnabled;
  // Intuition never reports the pointer leaving the window, so the app shell's
  // IntuiTicks poll the screen pointer and synthesize enter/exit transitions.
  bool mMouseInside;
  bool mSuspendedForScreenClose;
  bool mSuspendedHadWindow;
  bool mSuspendedFullscreenBorderless;
  bool mSuspendedTransparent;
  int32_t mSuspendedOuterX;
  int32_t mSuspendedOuterY;
  int32_t mSuspendedOuterW;
  int32_t mSuspendedOuterH;
  int32_t mSuspendedBorderW;
  int32_t mSuspendedBorderH;
  int32_t mSuspendedClientW;
  int32_t mSuspendedClientH;
};

#endif /* nsWindow_h__ */
