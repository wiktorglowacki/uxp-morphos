/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef WindowGPUMorphOS_h__
#define WindowGPUMorphOS_h__

#include "mozilla/RefPtr.h"
#include "mozilla/gfx/2D.h"

struct BitMap;
struct Screen;
struct _GLContext;
class GrContext;

namespace mozilla {
namespace widget {

/**
 * Skia GPU window target, on when the pref morphos.gpu.acceleration says so
 * (default on) and the tester's MOZ_MORPHOS_SKIA_GPU does not override it: a
 * TinyGL context renders into a displayable screen-friend BitMap, which Skia
 * wraps as the default framebuffer. The window blits that BitMap like the
 * software one; nothing is read back. Main thread only.
 */
class WindowGPU final
{
public:
  // Null, leaving the caller on its software surface, unless opted in and
  // every step succeeds. All live GPU surfaces belong to one owner window.
  static WindowGPU* Create(struct Screen* aScreen, int32_t aWidth,
                           int32_t aHeight, const void* aOwner,
                           RefPtr<gfx::DrawTarget>* aTarget);
  ~WindowGPU();

  // Before any Skia call that may touch this context's objects.
  void MakeCurrent();
  // Completes this context's GL rendering before the BitMap is blitted.
  void Finish();
  struct BitMap* BitMap() const { return mBitMap; }

private:
  explicit WindowGPU(const void* aOwner);
  const char* Init(struct Screen* aScreen, int32_t aWidth, int32_t aHeight,
                   RefPtr<gfx::DrawTarget>* aTarget);

  const void* mOwner;
  WindowGPU* mNext;
  struct BitMap* mBitMap;
  struct _GLContext* mGL;
  bool mInitialized;
  GrContext* mGrContext;
};

} // namespace widget
} // namespace mozilla

#endif /* WindowGPUMorphOS_h__ */
