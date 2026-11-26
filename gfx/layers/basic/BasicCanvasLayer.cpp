/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "BasicCanvasLayer.h"
#include "AsyncCanvasRenderer.h"
#include "basic/BasicLayers.h"          // for BasicLayerManager
#include "basic/BasicLayersImpl.h"      // for GetEffectiveOperator
#include "mozilla/mozalloc.h"           // for operator new
#include "nsCOMPtr.h"                   // for already_AddRefed
#include "nsISupportsImpl.h"            // for Layer::AddRef, etc
#include "gfx2DGlue.h"
#include "GLScreenBuffer.h"
#include "GLContext.h"
#include "gfxUtils.h"
#include "mozilla/layers/PersistentBufferProvider.h"
#include "client/TextureClientSharedSurface.h"
#ifdef XP_MORPHOS
#include <stdlib.h>
#include "mozilla/Preferences.h"
#include "SharedSurface.h"

struct BitMap;
namespace mozilla {
namespace gl {
bool MorphOSWebGLBlitToBitMap(GLContext* aGL, SharedSurface* aFrontbuffer,
                              int32_t aMaxW, int32_t aMaxH,
                              struct BitMap** aOutBitMap,
                              int32_t* aOutW, int32_t* aOutH);
} // namespace gl
namespace widget {
bool MorphOSGetSkiaGPUMaxBitMapSize(gfx::DrawTarget* aDT,
                                    int32_t* aOutW, int32_t* aOutH);
already_AddRefed<gfx::SourceSurface>
MorphOSImportBitMapToSkiaGPU(gfx::DrawTarget* aDT, struct BitMap* aBitMap,
                             int32_t aWidth, int32_t aHeight, bool aHasAlpha);
} // namespace widget
} // namespace mozilla
#endif

class gfxContext;

using namespace mozilla::gfx;
using namespace mozilla::gl;

namespace mozilla {
namespace layers {

already_AddRefed<SourceSurface>
BasicCanvasLayer::UpdateSurface()
{
  if (mAsyncRenderer) {
    MOZ_ASSERT(!mBufferProvider);
    MOZ_ASSERT(!mGLContext);
    return mAsyncRenderer->GetSurface();
  }

  if (!mGLContext) {
    return nullptr;
  }

  SharedSurface* frontbuffer = nullptr;
  if (mGLFrontbuffer) {
    frontbuffer = mGLFrontbuffer.get();
  } else {
    GLScreenBuffer* screen = mGLContext->Screen();
    const auto& front = screen->Front();
    if (front) {
      frontbuffer = front->Surf();
    }
  }

  if (!frontbuffer) {
    NS_WARNING("Null frame received.");
    return nullptr;
  }

  IntSize readSize(frontbuffer->mSize);
  SurfaceFormat format = (GetContentFlags() & CONTENT_OPAQUE)
                          ? SurfaceFormat::B8G8R8X8
                          : SurfaceFormat::B8G8R8A8;
  bool needsPremult = frontbuffer->mHasAlpha && !mIsAlphaPremultiplied;

  RefPtr<DataSourceSurface> resultSurf = GetTempSurface(readSize, format);
  // There will already be a warning from inside of GetTempSurface, but
  // it doesn't hurt to complain:
  if (NS_WARN_IF(!resultSurf)) {
    return nullptr;
  }

  // Readback handles Flush/MarkDirty.
  if (!mGLContext->Readback(frontbuffer, resultSurf)) {
    return nullptr;
  }
  if (needsPremult) {
    gfxUtils::PremultiplyDataSurface(resultSurf, resultSurf);
  }
  MOZ_ASSERT(resultSurf);

  return resultSurf.forget();
}

#ifdef XP_MORPHOS
static bool
MorphOSWebGLVramPresentEnabled()
{
  static const bool sEnabled = [] {
    const char* env = getenv("MOZ_MORPHOS_WEBGL_VRAM_PRESENT");
    if (MorphOSEnvValueIsZero(env)) {
      return false;
    }
    if (MorphOSEnvValueIsOne(env)) {
      return true;
    }
    return Preferences::GetBool("morphos.webgl.vram-present", true);
  }();
  return sEnabled;
}
#endif

void
BasicCanvasLayer::Paint(DrawTarget* aDT,
                        const Point& aDeviceOffset,
                        Layer* aMaskLayer)
{
  if (IsHidden())
    return;

  bool vramPresented = false;
  int32_t vramW = 0;
  int32_t vramH = 0;
  RefPtr<SourceSurface> surface;
  if (IsDirty()) {
    Painted();

    FirePreTransactionCallback();
#ifdef XP_MORPHOS
    if (!mAsyncRenderer && mGLContext &&
        mGLContext->GetContextType() == GLContextType::MorphOS &&
        mOriginPos == gl::OriginPos::BottomLeft &&
        MorphOSWebGLVramPresentEnabled()) {
      SharedSurface* frontbuffer = nullptr;
      if (mGLFrontbuffer) {
        frontbuffer = mGLFrontbuffer.get();
      } else if (GLScreenBuffer* screen = mGLContext->Screen()) {
        if (const auto& front = screen->Front()) {
          frontbuffer = front->Surf();
        }
      }
      int32_t maxW = 0;
      int32_t maxH = 0;
      if (frontbuffer && !(frontbuffer->mHasAlpha && !mIsAlphaPremultiplied) &&
          widget::MorphOSGetSkiaGPUMaxBitMapSize(aDT, &maxW, &maxH)) {
        struct BitMap* bm = nullptr;
        int32_t copyW = 0;
        int32_t copyH = 0;
        if (MorphOSWebGLBlitToBitMap(mGLContext, frontbuffer, maxW, maxH,
                                     &bm, &copyW, &copyH)) {
          const bool hasAlpha = !(GetContentFlags() & CONTENT_OPAQUE) &&
                                frontbuffer->mHasAlpha;
          surface = widget::MorphOSImportBitMapToSkiaGPU(aDT, bm, copyW, copyH,
                                                         hasAlpha);
          if (surface) {
            vramPresented = true;
            vramW = copyW;
            vramH = copyH;
          }
        }
      }
    }
#endif
    if (!surface) {
      surface = UpdateSurface();
    }
    FireDidTransactionCallback();
  }

  bool bufferPoviderSnapshot = false;
  if (!surface && mBufferProvider) {
    surface = mBufferProvider->BorrowSnapshot();
    bufferPoviderSnapshot = !!surface;
  }

  if (!surface) {
    return;
  }

  const bool needsYFlip = !vramPresented && (mOriginPos == gl::OriginPos::BottomLeft);
  const bool needsVramScale = vramPresented &&
                              (vramW != mBounds.width || vramH != mBounds.height) &&
                              vramW > 0 && vramH > 0;

  Matrix oldTM;
  if (needsYFlip || needsVramScale) {
    oldTM = aDT->GetTransform();
    if (needsYFlip) {
      aDT->SetTransform(Matrix(oldTM).
                          PreTranslate(0.0f, mBounds.height).
                          PreScale(1.0f, -1.0f));
    } else {
      aDT->SetTransform(Matrix(oldTM).
                          PreScale(Float(mBounds.width) / Float(vramW),
                                   Float(mBounds.height) / Float(vramH)));
    }
  }

  FillRectWithMask(aDT, aDeviceOffset,
                   needsVramScale ? Rect(0, 0, vramW, vramH)
                                  : Rect(0, 0, mBounds.width, mBounds.height),
                   surface, mSamplingFilter,
                   DrawOptions(GetEffectiveOpacity(), GetEffectiveOperator(this)),
                   aMaskLayer);

  if (needsYFlip || needsVramScale) {
    aDT->SetTransform(oldTM);
  }

  if (bufferPoviderSnapshot) {
    mBufferProvider->ReturnSnapshot(surface.forget());
  }
}

already_AddRefed<CanvasLayer>
BasicLayerManager::CreateCanvasLayer()
{
  NS_ASSERTION(InConstruction(), "Only allowed in construction phase");
  RefPtr<CanvasLayer> layer = new BasicCanvasLayer(this);
  return layer.forget();
}

} // namespace layers
} // namespace mozilla
