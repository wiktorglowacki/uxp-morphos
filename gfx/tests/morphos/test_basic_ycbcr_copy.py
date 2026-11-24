#!/usr/bin/env python3
"""Run the production BasicPlanarYCbCrImage::CopyData with controlled allocators.

An optional source path permits checking the same cases against an old revision.
The VM A/V fixture separately exercises real decoding, conversion and rendering.
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[3]
source = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "gfx/layers/basic/BasicImages.cpp"
text = source.read_text()
start = text.index("bool\nBasicPlanarYCbCrImage::CopyData(")
end = text.index("\nalready_AddRefed<gfx::SourceSurface>", start)
method = text[start:end]

harness = r"""
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <memory>
#define NS_ERROR(message) do {} while (0)
struct Size { int width = 0, height = 0; };
struct Data { Size mYSize, mPicSize; };
using gfxImageFormat = int;
namespace mozilla {
class CheckedInt32 {
  int64_t mValue;
public:
  explicit CheckedInt32(int64_t value) : mValue(value) {}
  CheckedInt32 operator*(const CheckedInt32& other) const {
    return CheckedInt32(mValue * other.mValue);
  }
  bool isValid() const {
    return mValue >= INT32_MIN && mValue <= INT32_MAX;
  }
  int32_t value() const { return int32_t(mValue); }
};
}
static int conversions;
namespace gfx {
using IntSize = Size;
enum class SurfaceFormat { RGB };
SurfaceFormat ImageFormatToSurfaceFormat(int) { return SurfaceFormat::RGB; }
int SurfaceFormatToImageFormat(SurfaceFormat) { return 0; }
void GetYCbCrToRGBDestFormatAndSize(const Data& data, SurfaceFormat&, Size& size) {
  size = data.mPicSize;
}
void ConvertYCbCrToRGB(const Data&, SurfaceFormat, Size, uint8_t*, int) {
  ++conversions;
}
}
struct gfxASurface {
  static int FormatStrideForWidth(int, int width) { return width * 4; }
};
struct PlanarYCbCrImage { enum { MAX_DIMENSION = 16384 }; };
struct RecyclingPlanarYCbCrImage {
  bool copyOK = true;
  int copies = 0;
  bool CopyData(const Data&) { ++copies; return copyOK; }
};
struct BasicPlanarYCbCrImage : RecyclingPlanarYCbCrImage {
  bool mDelayedConversion = false, allocationFails = false;
  int allocations = 0, mStride = 0;
  Size mScaleHint, mSize;
  std::unique_ptr<uint8_t[]> mDecodedBuffer;
  int GetOffscreenFormat() { return 0; }
  void SetOffscreenFormat(int) {}
  std::unique_ptr<uint8_t[]> AllocateBuffer(int bytes) {
    ++allocations;
    return std::unique_ptr<uint8_t[]>(allocationFails ? nullptr : new uint8_t[bytes]);
  }
  bool CopyData(const Data&);
};
"""

checks = r"""
static void check(bool condition, const char* message) {
  if (!condition) { std::fprintf(stderr, "FAIL %s\n", message); std::exit(1); }
}
int main() {
  Data data{{854, 480}, {854, 480}};
  BasicPlanarYCbCrImage delayed;
  delayed.mDelayedConversion = true;
  check(delayed.CopyData(data), "delayed conversion reports a successful YCbCr copy");
  check(delayed.copies == 1 && delayed.allocations == 0 && conversions == 0,
        "delayed conversion does not allocate or convert RGB eagerly");
  for (bool delay : {false, true}) {
    BasicPlanarYCbCrImage failed;
    failed.copyOK = false;
    failed.mDelayedConversion = delay;
    check(!failed.CopyData(data), "base-copy failure is propagated in both modes");
    check(failed.allocations == 0 && conversions == 0,
          "base-copy failure cannot proceed to RGB conversion");
  }
  BasicPlanarYCbCrImage eager;
  check(eager.CopyData(data), "eager conversion still succeeds");
  check(eager.copies == 1 && eager.allocations == 1 && conversions == 1 &&
        eager.mStride == 854*4 && eager.mSize.width == 854 && eager.mSize.height == 480,
        "eager conversion retains its allocation and image layout");
  BasicPlanarYCbCrImage outOfMemory;
  outOfMemory.allocationFails = true;
  check(!outOfMemory.CopyData(data) && conversions == 1,
        "RGB allocation failure is reported without conversion");
  BasicPlanarYCbCrImage invalid;
  Data oversized{{16385, 480}, {854, 480}};
  check(!invalid.CopyData(oversized) && invalid.allocations == 0 && conversions == 1,
        "eager source dimension validation remains active");
  std::puts("BasicPlanarYCbCrImage CopyData regression PASS");
}
"""

with tempfile.TemporaryDirectory(prefix="morphos-basic-ycbcr-") as directory:
    cpp = Path(directory) / "test.cpp"
    binary = Path(directory) / "test"
    cpp.write_text(harness + method + checks)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++14", "-Wall", "-Wextra",
                    "-Werror", str(cpp), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
