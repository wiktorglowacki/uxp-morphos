/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef MOZILLA_GFX_SWIZZLE_H_
#define MOZILLA_GFX_SWIZZLE_H_

#include "Point.h"

namespace mozilla {
namespace gfx {

/**
 * Translate legacy tags for a buffer known to contain native ARGB words into
 * the byte layout expected by the swizzle routines. The retained Skia/Cairo
 * pipeline uses B8 tags for native words on big-endian systems too. Do not use
 * this for explicit byte buffers such as ImageData or GL readback.
 */
inline SurfaceFormat
NativeARGBByteFormat(SurfaceFormat aFormat)
{
#if MOZ_BIG_ENDIAN
  if (aFormat == SurfaceFormat::B8G8R8A8) {
    return SurfaceFormat::A8R8G8B8;
  }
  if (aFormat == SurfaceFormat::B8G8R8X8) {
    return SurfaceFormat::X8R8G8B8;
  }
#endif
  return aFormat;
}

/**
 * Premultiplies source and writes it to destination. Source and destination may be the same
 * to premultiply in-place. The source format must have an alpha channel.
 */
GFX2D_API bool PremultiplyData(const uint8_t* aSrc, int32_t aSrcStride, SurfaceFormat aSrcFormat,
                               uint8_t* aDst, int32_t aDstStride, SurfaceFormat aDstFormat,
                               const IntSize& aSize);

/**
 * Unpremultiplies source and writes it to destination. Source and destination may be the same
 * to unpremultiply in-place. Both the source and destination formats must have an alpha channel.
 */
GFX2D_API bool UnpremultiplyData(const uint8_t* aSrc, int32_t aSrcStride, SurfaceFormat aSrcFormat,
                                 uint8_t* aDst, int32_t aDstStride, SurfaceFormat aDstFormat,
                                 const IntSize& aSize);

/**
 * Swizzles source and writes it to destination. Source and destination may be the same
 * to swizzle in-place.
 */
GFX2D_API bool SwizzleData(const uint8_t* aSrc, int32_t aSrcStride, SurfaceFormat aSrcFormat,
                           uint8_t* aDst, int32_t aDstStride, SurfaceFormat aDstFormat,
                           const IntSize& aSize);

} // namespace gfx
} // namespace mozilla

#endif /* MOZILLA_GFX_SWIZZLE_H_ */
