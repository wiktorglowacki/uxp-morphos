/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef WindowSurfaceMorphOS_h__
#define WindowSurfaceMorphOS_h__

#include <stddef.h>

#include "mozilla/RefPtr.h"
#include "mozilla/gfx/2D.h"
#include "mozilla/gfx/Types.h"

struct BitMap;
struct Screen;

// One line in the WebGL call trace (defined in
// gfx/gl/GLContextProviderMorphOS.cpp): written at morphos.webgl.trace >= 2
// once a WebGL context exists, nothing otherwise. The present path names its
// steps with it, so a freeze between a WebGL readback and the window blit
// shows where it stopped. Between MorphOSGPUCallLinesHeld(1) and (0) nothing
// is written: the window refresh holds Intuition's layer lock there.
extern "C" void MorphOSGPUCallLine(const char* aFormat, ...);
extern "C" void MorphOSGPUCallLinesHeld(int aHeld);

namespace mozilla {
namespace widget {

class WindowGPU;

/**
 * Retained Cairo pixels live in an owned RAM image. Lock/Unlock delimit a
 * logical paint only; UploadRect uploads completed dirty pixels. A validated
 * screen-friend mode uses WritePixelArray; the ARGB fallback maps only to copy.
 */
class WindowSurfaceMorphOS final
{
public:
  WindowSurfaceMorphOS();
  ~WindowSurfaceMorphOS();

  WindowSurfaceMorphOS(const WindowSurfaceMorphOS&) = delete;
  WindowSurfaceMorphOS& operator=(const WindowSurfaceMorphOS&) = delete;

  // A non-null owner asks for the opt-in GPU target (WindowGPUMorphOS.h);
  // the software surface is used whenever that is unavailable. Passing
  // aAllowVram=false skips both the GPU target and BMF_DISPLAYABLE friend
  // bitmaps so popups, alpha copies and invisible windows stay in CPU RAM.
  bool Allocate(struct Screen* aScreen, int32_t aWidth, int32_t aHeight,
                const void* aGpuOwner = nullptr, bool aAllowVram = true);
  void Free();
  void TrimGpuCache();

  // Exchange the contents with another surface, so a buffer can be built next
  // to the live one and adopted only once it exists.  The previous contents of
  // *this move out and are released by the other object's destructor/Free().
  void Swap(WindowSurfaceMorphOS& aOther);

  bool Lock();
  void Unlock();

  // Upload one or more completed, in-bounds dirty rectangles before the native blit.
  bool UploadRect(const mozilla::gfx::IntRect& aRect);
  bool UploadRects(const mozilla::gfx::IntRect* aRects, size_t aCount);

  // Native alpha windows consume straight ARGB; keep Cairo's retained buffer
  // premultiplied and convert only damaged pixels into a separate bitmap.
  bool CopyStraightAlphaRect(WindowSurfaceMorphOS& aDestination,
                             const mozilla::gfx::IntRect& aRect);

  /**
   * Bring-up aid: write the locked pixels as a binary PPM (P6).  The RAM
   * disk file survives in a guest RAM dump, which is the only way to look at
   * the rendering while the window manager keeps other windows on top.
   * Only valid between Lock() and Unlock().
   */
  bool DumpPPM(const char* aPath);
  bool IsLocked() const { return mLocked; }
  bool IsValid() const { return mBitMap != nullptr; }

  struct BitMap* BitMap() const { return mBitMap; }
  mozilla::gfx::DrawTarget* DrawTarget() const { return mDrawTarget; }
  // The GPU target with its context made current, else null; refresh paints
  // create retained buffers from it outside Lock().
  mozilla::gfx::DrawTarget* GpuDrawTarget();
  int32_t Width() const { return mWidth; }
  int32_t Height() const { return mHeight; }

private:
  bool LockPixels(uint8_t** aData, int32_t* aStride);

  struct BitMap* mBitMap;
  WindowGPU* mGPU;  // owns mBitMap when set
  RefPtr<mozilla::gfx::DrawTarget> mDrawTarget;
  int32_t mWidth;
  int32_t mHeight;
  bool mLocked;
  bool mFriendUpload;
  // GPU work drawn since the native bitmap was last completed. Lock() sets it,
  // the first UploadRect after that pays one Flush/Finish for the whole paint.
  bool mSyncDue;
};

} // namespace widget
} // namespace mozilla

#endif /* WindowSurfaceMorphOS_h__ */
