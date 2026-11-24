/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "gtest/gtest.h"
#include "mozilla/gfx/Swizzle.h"

using namespace mozilla::gfx;

TEST(Moz2D, SwizzleScalarLayout)
{
  struct Channels {
    SurfaceFormat format;
    uint8_t r, g, b, a;
    bool opaque;
  };
  const Channels formats[] = {
    {SurfaceFormat::B8G8R8A8, 2, 1, 0, 3, false},
    {SurfaceFormat::R8G8B8A8, 0, 1, 2, 3, false},
    {SurfaceFormat::A8R8G8B8, 1, 2, 3, 0, false},
    {SurfaceFormat::B8G8R8X8, 2, 1, 0, 3, true},
    {SurfaceFormat::R8G8B8X8, 0, 1, 2, 3, true},
    {SurfaceFormat::X8R8G8B8, 1, 2, 3, 0, true}
  };
  for (uint32_t alpha = 0; alpha < 256; ++alpha) {
    for (uint32_t color = 0; color < 256; ++color) {
      for (unsigned srcIndex = 0; srcIndex < 3; ++srcIndex) {
        const Channels& src = formats[srcIndex];
        alignas(uint32_t) uint8_t input[4] = {};
        alignas(uint32_t) uint8_t output[4] = {};
        input[src.r] = color;
        input[src.g] = (color * 97) & 255;
        input[src.b] = 255 - color;
        input[src.a] = alpha;
        for (const Channels& dst : formats) {
          EXPECT_TRUE(PremultiplyData(input, 4, src.format, output, 4,
                                      dst.format, IntSize(1, 1)));
          EXPECT_TRUE(output[dst.r] == (alpha * input[src.r] + 254) / 255 &&
                      output[dst.g] == (alpha * input[src.g] + 254) / 255 &&
                      output[dst.b] == (alpha * input[src.b] + 254) / 255 &&
                      output[dst.a] == (dst.opaque ? 255 : alpha));
        }
        if (color <= alpha) {
          input[src.r] = color;
          input[src.g] = color / 2;
          input[src.b] = alpha - color;
          for (unsigned dstIndex = 0; dstIndex < 3; ++dstIndex) {
            const Channels& dst = formats[dstIndex];
            EXPECT_TRUE(UnpremultiplyData(input, 4, src.format, output, 4,
                                          dst.format, IntSize(1, 1)));
            uint32_t divisor = alpha ? alpha : 255;
            EXPECT_TRUE(output[dst.r] == input[src.r] * 255 / divisor &&
                        output[dst.g] == input[src.g] * 255 / divisor &&
                        output[dst.b] == input[src.b] * 255 / divisor &&
                        output[dst.a] == alpha);
          }
        }
      }
    }
  }
}
