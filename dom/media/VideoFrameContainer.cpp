/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this file,
 * You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "VideoFrameContainer.h"

#include "mozilla/dom/HTMLMediaElement.h"
#include "mozilla/Preferences.h"
#include "nsIFrame.h"
#include "nsDisplayList.h"
#include "nsSVGEffects.h"
#ifdef XP_MORPHOS
// The video overlay plane belongs to the MorphOS widget (OverlayPushFrame).
#include "../../widget/morphos/nsWindow.h"
#endif

using namespace mozilla::layers;

namespace mozilla {
static LazyLogModule gVideoFrameContainerLog("VideoFrameContainer");
#define CONTAINER_LOG(type, msg) MOZ_LOG(gVideoFrameContainerLog, type, msg)

VideoFrameContainer::VideoFrameContainer(dom::HTMLMediaElement* aElement,
                                         already_AddRefed<ImageContainer> aContainer)
  : mElement(aElement),
    mImageContainer(aContainer), mMutex("nsVideoFrameContainer"),
    mBlackImage(nullptr),
    mFrameID(0),
    mIntrinsicSizeChanged(false), mImageSizeChanged(false),
    mFrameChanged(false), mInvalidatePending(false),
    mPendingPrincipalHandle(PRINCIPAL_HANDLE_NONE), mFrameIDForPendingPrincipalHandle(0)
{
  NS_ASSERTION(aElement, "aElement must not be null");
  NS_ASSERTION(mImageContainer, "aContainer must not be null");
}

VideoFrameContainer::~VideoFrameContainer()
{}

PrincipalHandle VideoFrameContainer::GetLastPrincipalHandle()
{
  MutexAutoLock lock(mMutex);
  return GetLastPrincipalHandleLocked();
}

PrincipalHandle VideoFrameContainer::GetLastPrincipalHandleLocked()
{
  return mLastPrincipalHandle;
}

void VideoFrameContainer::UpdatePrincipalHandleForFrameID(const PrincipalHandle& aPrincipalHandle,
                                                          const ImageContainer::FrameID& aFrameID)
{
  MutexAutoLock lock(mMutex);
  UpdatePrincipalHandleForFrameIDLocked(aPrincipalHandle, aFrameID);
}

void VideoFrameContainer::UpdatePrincipalHandleForFrameIDLocked(const PrincipalHandle& aPrincipalHandle,
                                                                const ImageContainer::FrameID& aFrameID)
{
  if (mPendingPrincipalHandle == aPrincipalHandle) {
    return;
  }
  mPendingPrincipalHandle = aPrincipalHandle;
  mFrameIDForPendingPrincipalHandle = aFrameID;
}

static bool
SetImageToBlackPixel(PlanarYCbCrImage* aImage)
{
  uint8_t blackPixel[] = { 0x10, 0x80, 0x80 };

  PlanarYCbCrData data;
  data.mYChannel = blackPixel;
  data.mCbChannel = blackPixel + 1;
  data.mCrChannel = blackPixel + 2;
  data.mYStride = data.mCbCrStride = 1;
  data.mPicSize = data.mYSize = data.mCbCrSize = gfx::IntSize(1, 1);
  return aImage->CopyData(data);
}

void VideoFrameContainer::FrameChangedLocked(uint32_t aDelayMs)
{
  mMutex.AssertCurrentThreadOwns();

  mFrameChanged = true;
  if (mInvalidatePending) {
    return;
  }
  mInvalidatePending = true;
  RefPtr<VideoFrameContainer> self = this;
  nsCOMPtr<nsIRunnable> event = NS_NewRunnableFunction([self]() {
    {
      MutexAutoLock lock(self->mMutex);
      self->mInvalidatePending = false;
    }
    self->Invalidate();
  });
  nsresult rv = aDelayMs
    ? NS_DelayedDispatchToCurrentThread(event.forget(), aDelayMs)
    : NS_DispatchToMainThread(event.forget());
  if (NS_FAILED(rv)) {
    // No runnable will clear the flag (the timer for the delayed one could not
    // be set up): let the next frame try again instead of never repainting.
    mInvalidatePending = false;
  }
}

void VideoFrameContainer::SetCurrentFrames(const VideoSegment& aSegment)
{
  if (aSegment.IsEmpty()) {
    return;
  }

  MutexAutoLock lock(mMutex);

  // Collect any new frames produced in this iteration.
  AutoTArray<ImageContainer::NonOwningImage,4> newImages;
  PrincipalHandle lastPrincipalHandle = PRINCIPAL_HANDLE_NONE;

  VideoSegment::ConstChunkIterator iter(aSegment);
  while (!iter.IsEnded()) {
    VideoChunk chunk = *iter;

    const VideoFrame* frame = &chunk.mFrame;
    if (*frame == mLastPlayedVideoFrame) {
      iter.Next();
      continue;
    }

    Image* image = frame->GetImage();
    CONTAINER_LOG(LogLevel::Verbose,
                  ("VideoFrameContainer %p writing video frame %p (%d x %d)",
                  this, image, frame->GetIntrinsicSize().width,
                  frame->GetIntrinsicSize().height));

    if (frame->GetForceBlack()) {
      if (!mBlackImage) {
        RefPtr<Image> blackImage = GetImageContainer()->CreatePlanarYCbCrImage();
        if (blackImage) {
          // Sets the image to a single black pixel, which will be scaled to
          // fill the rendered size.
          if (SetImageToBlackPixel(blackImage->AsPlanarYCbCrImage())) { 
            mBlackImage = blackImage;
          }
        }
      }
      if (mBlackImage) {
        image = mBlackImage;
      }
    }
    // Don't append null image to the newImages.
    if (!image) {
      iter.Next();
      continue;
    }
    newImages.AppendElement(ImageContainer::NonOwningImage(image, chunk.mTimeStamp));

    lastPrincipalHandle = chunk.GetPrincipalHandle();

    mLastPlayedVideoFrame = *frame;
    iter.Next();
  }

  // Don't update if there are no changes.
  if (newImages.IsEmpty()) {
    return;
  }

  AutoTArray<ImageContainer::NonOwningImage,4> images;

  bool principalHandleChanged =
     lastPrincipalHandle != PRINCIPAL_HANDLE_NONE &&
     lastPrincipalHandle != GetLastPrincipalHandleLocked();

  // Add the frames from this iteration.
  for (auto& image : newImages) {
    image.mFrameID = NewFrameID();
    images.AppendElement(image);
  }

  if (principalHandleChanged) {
    UpdatePrincipalHandleForFrameIDLocked(lastPrincipalHandle,
                                          newImages.LastElement().mFrameID);
  }

  SetCurrentFramesLocked(mLastPlayedVideoFrame.GetIntrinsicSize(), images);
  // A stream has no position update to repaint it: every batch of new frames
  // invalidates, whatever the front image is.
  FrameChangedLocked();

  images.ClearAndRetainStorage();
}

void VideoFrameContainer::ClearFrames()
{
  ClearFutureFrames();
}

void VideoFrameContainer::SetCurrentFrame(const gfx::IntSize& aIntrinsicSize,
                                          Image* aImage,
                                          const TimeStamp& aTargetTime)
{
  if (aImage) {
    MutexAutoLock lock(mMutex);
    AutoTArray<ImageContainer::NonOwningImage,1> imageList;
    imageList.AppendElement(
        ImageContainer::NonOwningImage(aImage, aTargetTime, ++mFrameID));
    SetCurrentFramesLocked(aIntrinsicSize, imageList);
  } else {
    ClearCurrentFrame(aIntrinsicSize);
  }
}

void VideoFrameContainer::SetCurrentFrames(const gfx::IntSize& aIntrinsicSize,
                                           const nsTArray<ImageContainer::NonOwningImage>& aImages)
{
  MutexAutoLock lock(mMutex);
  SetCurrentFramesLocked(aIntrinsicSize, aImages);
}

void VideoFrameContainer::SetCurrentFramesLocked(const gfx::IntSize& aIntrinsicSize,
                                                 const nsTArray<ImageContainer::NonOwningImage>& aImages)
{
  mMutex.AssertCurrentThreadOwns();

  if (aIntrinsicSize != mIntrinsicSize) {
    mIntrinsicSize = aIntrinsicSize;
    mIntrinsicSizeChanged = true;
  }

  gfx::IntSize oldFrameSize = mImageContainer->GetCurrentSize();

  // When using the OMX decoder, destruction of the current image can indirectly
  //  block on main thread I/O. If we let this happen while holding onto
  //  |mImageContainer|'s lock, then when the main thread then tries to
  //  composite it can then block on |mImageContainer|'s lock, causing a
  //  deadlock. We use this hack to defer the destruction of the current image
  //  until it is safe.
  nsTArray<ImageContainer::OwningImage> oldImages;
  mImageContainer->GetCurrentImages(&oldImages);

  if (mPendingPrincipalHandle != PRINCIPAL_HANDLE_NONE &&
      (aImages.IsEmpty() ||
       aImages[0].mFrameID >= mFrameIDForPendingPrincipalHandle)) {
    // There are no FrameIDs prior to `mFrameIDForPendingPrincipalHandle`
    // in the new set of images.
    // This means that the old principal handle has been flushed out and we
    // can notify our video element about this change.
    RefPtr<VideoFrameContainer> self = this;
    PrincipalHandle principalHandle = mPendingPrincipalHandle;
    mLastPrincipalHandle = mPendingPrincipalHandle;
    mPendingPrincipalHandle = PRINCIPAL_HANDLE_NONE;
    mFrameIDForPendingPrincipalHandle = 0;
    NS_DispatchToMainThread(NS_NewRunnableFunction([self, principalHandle]() {
      if (self->mElement) {
        self->mElement->PrincipalHandleChangedForVideoFrameContainer(self, principalHandle);
      }
    }));
  }

  // Without a compositor a paint shows the front image, and nothing but the
  // main thread can start a paint.  The decoder's only regular Invalidate() is
  // the playback position update, 40 ms after the previous one at best, which
  // is fewer paints than a 30 fps video has frames.  So ask for a repaint
  // whenever the front image is replaced.  An asynchronous container hands
  // its frames to the compositor by itself.
  bool frontChanged = aImages.IsEmpty()
    ? !oldImages.IsEmpty()
    : (oldImages.IsEmpty() || oldImages[0].mImage != aImages[0].mImage);
  if (frontChanged && !mImageContainer->IsAsync()) {
    FrameChangedLocked();
  }

  if (aImages.IsEmpty()) {
    mImageContainer->ClearAllImages();
  } else {
    mImageContainer->SetCurrentImages(aImages);
  }
  gfx::IntSize newFrameSize = mImageContainer->GetCurrentSize();
  if (oldFrameSize != newFrameSize) {
    mImageSizeChanged = true;
  }
}

void VideoFrameContainer::ClearCurrentFrame()
{
  MutexAutoLock lock(mMutex);

  // See comment in SetCurrentFrame for the reasoning behind
  // using a kungFuDeathGrip here.
  nsTArray<ImageContainer::OwningImage> kungFuDeathGrip;
  mImageContainer->GetCurrentImages(&kungFuDeathGrip);

  mImageContainer->ClearAllImages();
  mImageContainer->ClearCachedResources();
  if (!kungFuDeathGrip.IsEmpty() && !mImageContainer->IsAsync()) {
    FrameChangedLocked();
  }
}

void VideoFrameContainer::ClearFutureFrames()
{
  MutexAutoLock lock(mMutex);

  // See comment in SetCurrentFrame for the reasoning behind
  // using a kungFuDeathGrip here.
  nsTArray<ImageContainer::OwningImage> kungFuDeathGrip;
  mImageContainer->GetCurrentImages(&kungFuDeathGrip);

  if (!kungFuDeathGrip.IsEmpty()) {
    nsTArray<ImageContainer::NonOwningImage> currentFrame;
    const ImageContainer::OwningImage& img = kungFuDeathGrip[0];
    currentFrame.AppendElement(ImageContainer::NonOwningImage(img.mImage,
        img.mTimeStamp, img.mFrameID, img.mProducerID));
    mImageContainer->SetCurrentImages(currentFrame);
  }
}

void
VideoFrameContainer::ClearCachedResources()
{
  mImageContainer->ClearCachedResources();
}

ImageContainer* VideoFrameContainer::GetImageContainer() {
  return mImageContainer;
}


double VideoFrameContainer::GetFrameDelay()
{
  return mImageContainer->GetPaintDelay().ToSeconds();
}

void VideoFrameContainer::InvalidateWithFlags(uint32_t aFlags)
{
  NS_ASSERTION(NS_IsMainThread(), "Must call on main thread");

  if (!mElement) {
    // Element has been destroyed
    return;
  }

  // Safety valve for a slow machine: at most one repaint for a changed frame
  // per this many milliseconds.  0 (the default) is off.
  static bool sPrefCached = false;
  static uint32_t sMinRepaintMs = 0;
  if (!sPrefCached) {
    sPrefCached = true;
    Preferences::AddUintVarCache(&sMinRepaintMs,
                                 "media.morphos.min-repaint-interval-ms", 0);
  }

  nsIFrame* frame = mElement->GetPrimaryFrame();
  bool invalidateFrame = false;
  bool frameChanged = false;
  bool intrinsicSizeChanged = false;

  {
    MutexAutoLock lock(mMutex);

    // Get mImageContainerSizeChanged while holding the lock.
    invalidateFrame = mImageSizeChanged;
    mImageSizeChanged = false;
    frameChanged = mFrameChanged;
    mFrameChanged = false;
    // The paint picks the image by time stamp (bug 1374548), so the picture
    // to show can change by time alone, with the list and its front as they
    // were: a later entry has become due.  That is a changed frame too, and
    // it goes through the interval below like any other.  (Lock order mMutex
    // -> ImageContainer monitor, as everywhere in this file.)
    if (!frameChanged && mImageContainer && !mImageContainer->IsAsync() &&
        !mImageContainer->IsDueImagePainted()) {
      frameChanged = true;
    }
    if (frameChanged && sMinRepaintMs && !invalidateFrame &&
        !(aFlags & INVALIDATE_FORCE)) {
      TimeStamp now = TimeStamp::Now();
      double since = mLastFrameInvalidate.IsNull()
        ? double(sMinRepaintMs)
        : (now - mLastFrameInvalidate).ToMilliseconds();
      if (since < double(sMinRepaintMs)) {
        // Too soon.  Keep the change and come back when the interval is over;
        // frames set in the meantime ride on the same pending runnable.
        frameChanged = false;
        FrameChangedLocked(uint32_t(double(sMinRepaintMs) - since) + 1);
      } else {
        mLastFrameInvalidate = now;
      }
    }

    if (mIntrinsicSizeChanged) {
      intrinsicSizeChanged = true;
      mElement->UpdateMediaSize(mIntrinsicSize);
      mIntrinsicSizeChanged = false;

      if (frame) {
        nsPresContext* presContext = frame->PresContext();
        nsIPresShell *presShell = presContext->PresShell();
        presShell->FrameNeedsReflow(frame,
                                    nsIPresShell::eStyleChange,
                                    NS_FRAME_IS_DIRTY);
      }
    }
  }

  bool asyncInvalidate = mImageContainer &&
                         mImageContainer->IsAsync() &&
                         !(aFlags & INVALIDATE_FORCE);
  // Callers invalidate on a schedule of their own (the playback position
  // update), not because there is a new picture.  When this container is the
  // one that announces new pictures (FrameChangedLocked), a call that finds
  // the front image unchanged would only paint the same frame again.
  // (frameChanged includes "the frame that is due now is not the one painted
  // last", see above.)
  bool samePicture = !frameChanged && !(aFlags & INVALIDATE_FORCE) &&
                     mImageContainer && !mImageContainer->IsAsync();

  if (frame) {
    if (invalidateFrame) {
      frame->InvalidateFrame();
    } else if (!samePicture) {
#ifdef XP_MORPHOS
      /* Only the picture changed and the overlay plane already shows this
       * video: the new picture goes straight to the plane, and the window is
       * not painted for it.  A forced invalidate, a size change, a seek or a
       * hidden document take the paint path, and so does every frame the
       * widget declines (OverlayPushFrame). */
      nsIWidget* widget =
        !(aFlags & INVALIDATE_FORCE) && !intrinsicSizeChanged &&
        mImageContainer && !mImageContainer->IsAsync() &&
        !mElement->Seeking() && !mElement->OwnerDoc()->Hidden() ?
          frame->GetNearestWidget() : nullptr;
      if (!widget ||
          !static_cast<nsWindow*>(widget)->OverlayPushFrame(mImageContainer))
#endif
      frame->InvalidateLayer(nsDisplayItem::TYPE_VIDEO, nullptr, nullptr,
                             asyncInvalidate ? nsIFrame::UPDATE_IS_ASYNC : 0);
    }
  }

  nsSVGEffects::InvalidateDirectRenderingObservers(mElement);
}

} // namespace mozilla
