/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "WindowSurfaceMorphOS.h"
#include "WindowGPUMorphOS.h"
#include "gfxUtils.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <utility>

// The SDK headers are included last: exec/types.h defines NULL/TRUE/FALSE and
// the ppc-morphos headers only declare the library calls that we want here
// (-D_NO_PPCINLINE keeps the ppcinline wrappers out).
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/cybergraphics.h>
#include <cybergraphx/cybergraphics.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <intuition/screens.h>
#include <utility/tagitem.h>

using namespace mozilla::gfx;

namespace mozilla {
namespace widget {

/*
 * Which gfx::SurfaceFormat describes a MorphOS 32-bit bitmap on big-endian
 * PPC?  Measured in-guest (known pen colours filled with graphics.library,
 * then the locked bytes read back):
 *
 *   PIXFMT_ARGB32   memory A,R,G,B   word 0xAARRGGBB
 *   PIXFMT_BGRA32   memory B,G,R,A   word 0xBBGGRRAA
 *   PIXFMT_RGBA32   memory R,G,B,A   word 0xRRGGBBAA
 *
 * Types.h names formats after their in-memory byte order, so those map to
 * A8R8G8B8, B8G8R8A8 and R8G8B8A8 respectively.  Cairo's CAIRO_FORMAT_ARGB32
 * on this build is the native 0xAARRGGBB word, i.e. A,R,G,B in memory, which
 * is exactly PIXFMT_ARGB32; that is the format the back buffer has to have
 * because every DrawTargetCairo write uses it (see Allocate()).
 */
WindowSurfaceMorphOS::WindowSurfaceMorphOS()
  : mBitMap(nullptr)
  , mGPU(nullptr)
  , mWidth(0)
  , mHeight(0)
  , mLocked(false)
  , mFriendUpload(false)
  , mSyncDue(true)
{
}

WindowSurfaceMorphOS::~WindowSurfaceMorphOS()
{
  Free();
}

bool
WindowSurfaceMorphOS::Allocate(struct Screen* aScreen, int32_t aWidth,
                              int32_t aHeight, const void* aGpuOwner,
                              bool aAllowVram)
{
  Free();

  if (!aScreen || aWidth <= 0 || aWidth > INT32_MAX / 4 || aHeight <= 0) {
    return false;
  }

  if (aAllowVram) {
    mGPU = WindowGPU::Create(aScreen, aWidth, aHeight, aGpuOwner, &mDrawTarget);
    if (mGPU) {
      mBitMap = mGPU->BitMap();
      mWidth = aWidth;
      mHeight = aHeight;
      return true;
    }
  }

  // Keep Cairo's retained pixels CPU-owned, independent of native format.
  mDrawTarget = Factory::CreateDrawTarget(BackendType::CAIRO,
    IntSize(aWidth, aHeight), SurfaceFormat::A8R8G8B8);
  if (!mDrawTarget || !mDrawTarget->IsValid()) {
    Free();
    return false;
  }
  mWidth = aWidth;
  mHeight = aHeight;

  // WritePixelArray's coordinates, dimensions and source stride are UWORD.
  // Pre-check the screen's pixel format so 16-bit and 24-bit screens do not
  // allocate and immediately discard a BMF_DISPLAYABLE bitmap on every resize.
  if (aAllowVram && aScreen->RastPort.BitMap &&
      aWidth <= UINT16_MAX && aHeight <= UINT16_MAX &&
      GetCyberMapAttr(aScreen->RastPort.BitMap, CYBRMATTR_ISCYBERGFX) &&
      GetCyberMapAttr(aScreen->RastPort.BitMap, CYBRMATTR_PIXFMT) ==
        PIXFMT_BGRA32) {
    uint8_t* pixels = nullptr;
    int32_t stride = 0;
    if (LockPixels(&pixels, &stride)) {
      const bool eligible = stride <= UINT16_MAX;
      mDrawTarget->ReleaseBits(pixels);
      if (eligible) {
        mBitMap = AllocBitMap(aWidth, aHeight, 32,
          BMF_MINPLANES | BMF_CLEAR | BMF_DISPLAYABLE, aScreen->RastPort.BitMap);
        if (mBitMap && GetCyberMapAttr(mBitMap, CYBRMATTR_ISCYBERGFX) &&
            GetCyberMapAttr(mBitMap, CYBRMATTR_PIXFMT) == PIXFMT_BGRA32) {
          mFriendUpload = true;
          return true;
        }
        if (mBitMap) {
          WaitBlit();
          FreeBitMap(mBitMap);
          mBitMap = nullptr;
        }
      }
    }
  }

  // A 32-bit chunky bitmap in PIXFMT_ARGB32.  BMF_CLEAR is not in the plan's
  // flag list but keeps the very first blit (which can arrive as
  // IDCMP_REFRESHWINDOW before Gecko painted anything, open question 7) from
  // showing uninitialised memory.
  //
  // This raw-copy fallback must not set BMF_DISPLAYABLE: the driver ignores the
  // PIXFMT_ARGB32 request and returns the screen's PIXFMT_BGRA32 (bytes
  // B,G,R,A) instead.  cairo writes A,R,G,B into whatever memory it is given,
  // so the blit then handed ARGB-ordered bytes to a bitmap declared BGRA32 and
  // every colour came out with the red and blue channels exchanged (grey 0x83
  // showed as 131,131,255).  Without BMF_DISPLAYABLE the allocation is
  // PIXFMT_ARGB32, BltBitMapRastPort converts ARGB32 -> the screen's BGRA32,
  // and the result is correct -- the same path dev/projects/muiwindow uses.
  // The back buffer does not need to live in display memory.
  const uint32_t kFlags = BMF_MINPLANES | BMF_CLEAR | BMF_SPECIALFMT |
                          SHIFT_PIXFMT(PIXFMT_ARGB32);

  mBitMap = AllocBitMap(aWidth, aHeight, 32, kFlags, nullptr);
  if (!mBitMap) {
    // Not enough memory: retry without the explicit format, but only a
    // PIXFMT_ARGB32 result is drawable by cairo without a conversion.
    mBitMap = AllocBitMap(aWidth, aHeight, 32, BMF_MINPLANES | BMF_CLEAR,
                          nullptr);
  }
  if (!mBitMap) {
    Free();
    return false;
  }

  // The fallback may return a planar or differently ordered bitmap.  Cairo
  // always writes native ARGB words; a SurfaceFormat label cannot convert it.
  if (!GetCyberMapAttr(mBitMap, CYBRMATTR_ISCYBERGFX)) {
    MorphOSTrace("surface-alloc: non-CyberGraphX bitmap");
    Free();
    return false;
  }
  const uint32_t pixFmt = GetCyberMapAttr(mBitMap, CYBRMATTR_PIXFMT);
  if (pixFmt != PIXFMT_ARGB32) {
    MorphOSTrace("surface-alloc: unsupported pixfmt=%#x", (unsigned)pixFmt);
    Free();
    return false;
  }

  MorphOSTrace("surface-alloc %dx%d pixfmt=%#x fmt=%d", aWidth, aHeight,
               (unsigned)pixFmt, (int)SurfaceFormat::A8R8G8B8);
  return true;
}

void
WindowSurfaceMorphOS::Swap(WindowSurfaceMorphOS& aOther)
{
  // The whole state travels together, including the lock: the outgoing surface
  // keeps its lock and its Free() (which Unlock()s first) still releases it in
  // order.
  std::swap(mBitMap, aOther.mBitMap);
  std::swap(mGPU, aOther.mGPU);
  mDrawTarget.swap(aOther.mDrawTarget);
  std::swap(mWidth, aOther.mWidth);
  std::swap(mHeight, aOther.mHeight);
  std::swap(mLocked, aOther.mLocked);
  std::swap(mFriendUpload, aOther.mFriendUpload);
  std::swap(mSyncDue, aOther.mSyncDue);
}

void
WindowSurfaceMorphOS::TrimGpuCache()
{
  if (mGPU) {
    mGPU->FreeGpuResources();
  }
}

void
WindowSurfaceMorphOS::Free()
{
  if (mGPU) {
    // The target's last release may free GL objects of this context.
    mGPU->MakeCurrent();
  }
  Unlock();
  // Also cover snapshots taken outside a logical paint. Held DrawTargets own
  // their Cairo storage independently, but snapshots keep the established
  // detach-before-release contract.
  if (mDrawTarget) {
    mDrawTarget->DetachAllSnapshots();
  }
  mDrawTarget = nullptr;
  if (mGPU) {
    delete mGPU;
    mGPU = nullptr;
    mBitMap = nullptr;
  }
  if (mBitMap) {
    WaitBlit();
    FreeBitMap(mBitMap);
    mBitMap = nullptr;
  }
  mWidth = 0;
  mHeight = 0;
  mFriendUpload = false;
  mSyncDue = true;
}

bool
WindowSurfaceMorphOS::LockPixels(uint8_t** aData, int32_t* aStride)
{
  IntSize size;
  SurfaceFormat format;
  if (!mDrawTarget || mWidth <= 0 || mHeight <= 0 ||
      mWidth > INT32_MAX / 4 || !mDrawTarget->LockBits(aData, &size, aStride, &format)) {
    return false;
  }
  // LockBits reports the native-word Cairo format, not a byte-order label.
  // On MorphOS that is A,R,G,B. LockBits also detaches held snapshots before
  // callers may write the borrowed RAM pixels.
  if (!*aData || (reinterpret_cast<uintptr_t>(*aData) & 3) ||
      size != IntSize(mWidth, mHeight) ||
      format != SurfaceFormat::A8R8G8B8_UINT32 || *aStride <= 0 ||
      (*aStride & 3) || uint32_t(*aStride) < uint32_t(mWidth) * 4 ||
      uint32_t(*aStride) > SIZE_MAX / uint32_t(mHeight)) {
    mDrawTarget->ReleaseBits(*aData);
    return false;
  }
  return true;
}

bool
WindowSurfaceMorphOS::UploadRect(const IntRect& aRect)
{
  return UploadRects(&aRect, 1);
}

bool
WindowSurfaceMorphOS::UploadRects(const IntRect* aRects, size_t aCount)
{
  if (!mBitMap || mLocked || !aRects || aCount == 0) {
    return false;
  }
  for (size_t i = 0; i < aCount; ++i) {
    const IntRect& r = aRects[i];
    if (r.IsEmpty() ||
        r.x < 0 || r.y < 0 || r.x >= mWidth ||
        r.y >= mHeight || r.width > mWidth - r.x ||
        r.height > mHeight - r.y) {
      return false;
    }
  }
  if (mGPU) {
    // The GPU already drew into mBitMap; only its completion is owed. One
    // Flush/Finish covers the whole paint: the caller uploads every dirty rect
    // before it blits any of them, so no GL work reaches the queue between two
    // calls, and a per-rect sync only repeats a wait that has already happened.
    if (mSyncDue) {
      mGPU->MakeCurrent();
      MorphOSGPUCallLine("present: Skia flush");
      mDrawTarget->Flush();
      MorphOSGPUCallLine("present: Skia glFinish");
      mGPU->Finish();
      MorphOSGPUCallLine("  ^ Skia glFinish returned");
      mSyncDue = false;
    }
    return true;
  }

  uint8_t* source = nullptr;
  int32_t sourceStride = 0;
  if (!LockPixels(&source, &sourceStride)) {
    return false;
  }
  if (mFriendUpload) {
    // Recheck the borrowed layout before narrowing any arguments. There is
    // deliberately no raw ARGB-copy fallback into the BGRA friend bitmap.
    if (sourceStride > UINT16_MAX || mWidth > UINT16_MAX || mHeight > UINT16_MAX) {
      mDrawTarget->ReleaseBits(source);
      return false;
    }
    struct RastPort upload;
    InitRastPort(&upload);
    upload.BitMap = mBitMap;
    WaitBlit();
    // Native readback found this count unreliable; OWB ignores it as well.
    // Treat it like the existing void native blit, after validating all bounds.
    for (size_t i = 0; i < aCount; ++i) {
      const IntRect& r = aRects[i];
      (void)WritePixelArray(source,
        uint16_t(r.x), uint16_t(r.y), uint16_t(sourceStride), &upload,
        uint16_t(r.x), uint16_t(r.y),
        uint16_t(r.width), uint16_t(r.height), RECTFMT_ARGB);
    }
    // Complete native access before releasing the borrowed source. The
    // reported count is not a usable error/status channel.
    WaitBlit();
    mDrawTarget->ReleaseBits(source);
    return true;
  }
  // Cache all Cairo/geometry values and finish preceding blits before mapping.
  // No virtual calls, allocation, logging, clock, memcpy or SDK copy may occur
  // between the native lock and unlock below.
  const uint32_t minStride = uint32_t(mWidth) * 4;
  const size_t maxStride = SIZE_MAX / uint32_t(mHeight);
  WaitBlit();

  void* base = nullptr;
  uint32_t stride = 0;
  uint32_t pixFmt = 0;
  APTR handle = LockBitMapTags(mBitMap,
                               LBMI_BASEADDRESS, &base,
                               LBMI_BYTESPERROW, &stride,
                               LBMI_PIXFMT, &pixFmt,
                               TAG_DONE);
  if (!handle) {
    mDrawTarget->ReleaseBits(source);
    return false;
  }

  const bool valid = base && !(reinterpret_cast<uintptr_t>(base) & 3) &&
    pixFmt == PIXFMT_ARGB32 && stride <= INT32_MAX && !(stride & 3) &&
    stride >= minStride && stride <= maxStride;
  if (valid) {
    uint8_t* const dstBase = static_cast<uint8_t*>(base);
    for (size_t i = 0; i < aCount; ++i) {
      const uint32_t xBytes = uint32_t(aRects[i].x) * 4;
      const uint32_t yFirst = uint32_t(aRects[i].y);
      const uint32_t rows = uint32_t(aRects[i].height);
      const uint32_t words = uint32_t(aRects[i].width);
      for (uint32_t y = 0; y < rows; ++y) {
        const uint8_t* srcRow = source + size_t(yFirst + y) * sourceStride + xBytes;
        uint8_t* dstRow = dstBase + size_t(yFirst + y) * stride + xBytes;
        const uint32_t* src = reinterpret_cast<const uint32_t*>(srcRow);
        // Volatile word stores keep this bounded copy from becoming an out-of-
        // line memcpy call, including in the non-AltiVec e5500 build.
        volatile uint32_t* dst = reinterpret_cast<volatile uint32_t*>(dstRow);
        uint32_t x = 0;
        for (; x + 4 <= words; x += 4) {
          dst[x]     = src[x];
          dst[x + 1] = src[x + 1];
          dst[x + 2] = src[x + 2];
          dst[x + 3] = src[x + 3];
        }
        for (; x < words; ++x) {
          dst[x] = src[x];
        }
      }
    }
  }
  UnLockBitMap(handle);
  mDrawTarget->ReleaseBits(source);
  return valid;
}

bool
WindowSurfaceMorphOS::CopyStraightAlphaRect(
  WindowSurfaceMorphOS& aDestination, const IntRect& aRect)
{
  if (&aDestination == this || aRect.IsEmpty() ||
      mWidth != aDestination.mWidth || mHeight != aDestination.mHeight ||
      aRect.x < 0 || aRect.y < 0 || aRect.x >= mWidth ||
      aRect.y >= mHeight || aRect.width > mWidth - aRect.x ||
      aRect.height > mHeight - aRect.y || !Lock()) {
    return false;
  }
  if (!aDestination.Lock()) {
    Unlock();
    return false;
  }

  uint8_t* source = nullptr;
  uint8_t* destination = nullptr;
  int32_t sourceStride = 0;
  int32_t destinationStride = 0;
  if (!LockPixels(&source, &sourceStride)) {
    aDestination.Unlock();
    Unlock();
    return false;
  }
  if (!aDestination.LockPixels(&destination, &destinationStride)) {
    mDrawTarget->ReleaseBits(source);
    aDestination.Unlock();
    Unlock();
    return false;
  }

  // Both owned Cairo images contain native ARGB words: bytes A,R,G,B.
  // Do not use UnpremultiplyDataSurface's B8G8R8A8-only mapping contract.
  for (int32_t y = aRect.y; y < aRect.YMost(); ++y) {
    const uint8_t* src = source +
                         size_t(y) * sourceStride + size_t(aRect.x) * 4;
    uint8_t* dst = destination +
                    size_t(y) * destinationStride + size_t(aRect.x) * 4;
    for (int32_t x = 0; x < aRect.width; ++x, src += 4, dst += 4) {
      const uint8_t alpha = src[0];
      if (alpha == 255) {
        memcpy(dst, src, 4);
        continue;
      }
      if (alpha == 0) {
        memset(dst, 0, 4);
        continue;
      }
      dst[0] = alpha;
      const uint8_t* row = &gfxUtils::sUnpremultiplyTable[alpha * 256];
      for (size_t channel = 1; channel < 4; ++channel) {
        // Saturate invalid over-alpha input rather than wrapping the lookup table.
        dst[channel] = src[channel] >= alpha ? 255 : row[src[channel]];
      }
    }
  }

  aDestination.mDrawTarget->ReleaseBits(destination);
  mDrawTarget->ReleaseBits(source);
  aDestination.Unlock();
  Unlock();
  return true;
}

bool
WindowSurfaceMorphOS::Lock()
{
  if (!mBitMap || !mDrawTarget || mLocked) {
    return false;
  }
  if (mGPU) {
    // The previous frame's BltBitMapRastPort may still be reading mBitMap when
    // this paint starts; without the wait a fast scroll presents a surface the
    // blitter is still filling, which duplicated blocks and painted text over
    // text on ppa.pl. Default on; MOZ_MORPHOS_WAITBLIT=0 is the A/B opt-out.
    static const bool sWaitBlit = [] {
      return !MorphOSEnvValueIsZero(getenv("MOZ_MORPHOS_WAITBLIT"));
    }();
    if (sWaitBlit) {
      WaitBlit();
    }
    mGPU->MakeCurrent();
    // Drawing starts here; the first upload of this paint owes the sync.
    mSyncDue = true;
  }
  mLocked = true;
  return true;
}

DrawTarget*
WindowSurfaceMorphOS::GpuDrawTarget()
{
  if (!mGPU || !mDrawTarget ||
      mDrawTarget->GetType() != DrawTargetType::HARDWARE_RASTER) {
    return nullptr;
  }
  mGPU->MakeCurrent();
  return mDrawTarget;
}

bool
WindowSurfaceMorphOS::DumpPPM(const char* aPath)
{
  uint8_t* base = nullptr;
  int32_t stride = 0;
  if (!mLocked || !LockPixels(&base, &stride)) {
    return false;
  }
  FILE* f = fopen(aPath, "wb");
  if (!f) {
    mDrawTarget->ReleaseBits(base);
    return false;
  }
  fprintf(f, "P6\n%d %d\n255\n", mWidth, mHeight);
  for (int32_t y = 0; y < mHeight; ++y) {
    const uint8_t* row = base + size_t(y) * stride;
    for (int32_t x = 0; x < mWidth; ++x) {
      // Cairo's native ARGB word is bytes A,R,G,B on big-endian MorphOS.
      fwrite(row + size_t(x) * 4 + 1, 1, 3, f);
    }
  }
  fclose(f);
  mDrawTarget->ReleaseBits(base);
  MorphOSTrace("window: dumped %dx%d to %s", mWidth, mHeight, aPath);
  return true;
}

void
WindowSurfaceMorphOS::Unlock()
{
  if (!mLocked) {
    return;
  }
  if (mDrawTarget) {
    mDrawTarget->DetachAllSnapshots();
  }
  mLocked = false;
}

} // namespace widget
} // namespace mozilla
