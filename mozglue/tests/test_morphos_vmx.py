#!/usr/bin/env python3
"""Host regression for MorphOS VMX detection and actual scalar dispatch bodies.

VMX functions are spies, not vector emulation. Native vector execution and the
full UTF-8 decoder are covered separately by the existing uconv tests.
"""
import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]


def body(path, marker, last=False):
    text = (ROOT / path).read_text()
    start = text.rindex(marker) if last else text.index(marker)
    brace = text.index("{", start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


code = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#define __MORPHOS__ 1
#define HAVE_ALTIVEC 1
#include "SSE.h"
#undef MOZILLA_MAY_SUPPORT_SSE2
#undef MOZILLA_MAY_SUPPORT_MMX
#define NS_PTR_TO_INT32(p) intptr_t(p)
#include "nsTextFragmentImpl.h"
namespace mozilla { namespace sse_private { bool vmx_enabled; } }
using ULONG = uint32_t;
const ULONG SYSTEMINFOTYPE_PPC_ALTIVEC = 41;
static ULONG queryValue, queryBytes;
static ULONG NewGetSystemAttrsA(void* p, ULONG size, ULONG type, void* tags) {
  assert(size == sizeof(ULONG) && type == SYSTEMINFOTYPE_PPC_ALTIVEC && !tags);
  *static_cast<ULONG*>(p) = queryValue;
  return queryBytes;
}
static unsigned calls;
namespace mozilla { namespace VMX {
int32_t FirstNon8Bit(const char16_t* s, const char16_t* e) {
  ++calls;
  for (const char16_t* p = s; p != e; ++p) if (*p > 255) return p - s;
  return -1;
}
void Convert_ascii_run(const char*& s, char16_t*& d, int32_t n) {
  ++calls;
  while (n-- > 0 && !(static_cast<unsigned char>(*s) & 128)) *d++ = *s++;
}
} }
void FilterRows_VMX(uint8_t* d, const uint8_t* a, const uint8_t* b, int n, int f) {
  ++calls;
  for (int i = 0; i < n; ++i) d[i] = (a[i] * (256 - f) + b[i] * f) >> 8;
}
'''
for path, marker in [
    ("mozglue/build/SSE.cpp", "static bool\nhas_vmx()"),
    ("dom/base/nsTextFragment.cpp", "static inline int32_t\nFirstNon8BitUnvectorized("),
    ("dom/base/nsTextFragment.cpp", "static inline int32_t\nFirstNon8Bit("),
    ("intl/uconv/nsUTF8ToUnicode.cpp", "static inline void\nConvert_ascii_run ("),
    ("gfx/ycbcr/yuv_convert.cpp", "static void FilterRows_C("),
    ("gfx/ycbcr/yuv_convert.cpp", "static inline void FilterRows("),
    ("xpcom/string/nsUTF8Utils.h", "class LossyConvertEncoding8to16\n"),
    ("xpcom/string/nsUTF8Utils.h", "class LossyConvertEncoding16to8\n"),
]:
    # The decoder also has an earlier ARM implementation with this signature.
    code += "\n" + body(path, marker, last=path == "intl/uconv/nsUTF8ToUnicode.cpp") + ";\n"

code += r'''
void LossyConvertEncoding8to16::write_vmx(const char* s, uint32_t n) {
  ++calls;
  while (n--) *mDestination++ = static_cast<unsigned char>(*s++);
}
void LossyConvertEncoding16to8::write_vmx(const char16_t* s, uint32_t n) {
  ++calls;
  while (n--) *mDestination++ = static_cast<char>(*s++);
}
int main() {
  for (ULONG bytes : {0u, 1u, 3u, 4u, 8u}) {
    for (ULONG value : {0u, 1u, 32u}) {
      queryBytes = bytes; queryValue = value;
      assert(has_vmx() == (bytes == 4 && value != 0));
    }
  }
  unsigned cases = 0;
  for (bool enabled : {false, true}) {
    mozilla::sse_private::vmx_enabled = enabled;
    for (int n : {0, 1, 15, 16, 17, 31, 32, 33, 63, 64, 65}) {
      for (int offset : {0, 1, 7}) {
        alignas(16) char bytes[96];
        alignas(16) char16_t wide[96], out[96];
        for (int i = 0; i < 96; ++i) {
          bytes[i] = char((i * 37) & 255); wide[i] = char16_t(i * 4093);
          out[i] = 0x5a5a;
        }
        calls = 0;
        LossyConvertEncoding8to16 up(out + offset);
        up.write(bytes + offset, n);
        assert(calls == unsigned(enabled));
        for (int i = 0; i < n; ++i) assert(out[offset+i] == uint8_t(bytes[offset+i]));
        assert(out[offset+n] == 0x5a5a);
        calls = 0;
        LossyConvertEncoding16to8 down(bytes + offset);
        down.write(wide + offset, n);
        assert(calls == unsigned(enabled));
        for (int i = 0; i < n; ++i) assert(uint8_t(bytes[offset+i]) == uint8_t(wide[offset+i]));
        for (int i = 0; i < 96; ++i) wide[i] = 255;
        calls = 0;
        assert(FirstNon8Bit(wide + offset, wide + offset + n) == -1);
        assert(calls == unsigned(enabled));
        if (n) {
          wide[offset+n-1] = 0xd800; calls = 0;
          int result = FirstNon8Bit(wide + offset, wide + offset + n);
          assert(result >= 0 && result < n && calls == unsigned(enabled));
        }
        for (int stop : {0, n/2, n}) {
          std::fill(bytes, bytes+96, 'A');
          std::fill(out, out+96, 0x5a5a);
          bytes[offset+stop] = char(0xe2);
          const char* src = bytes + offset;
          char16_t* dst = out + offset;
          calls = 0;
          Convert_ascii_run(src, dst, n);
          assert(calls == unsigned(enabled));
          assert(src == bytes+offset+stop && dst == out+offset+stop);
          for (int i = 0; i < stop; ++i) assert(out[offset+i] == 'A');
          assert(out[offset+stop] == 0x5a5a);
        }
        ++cases;
      }
    }
    for (int f : {0, 1, 127, 128, 255}) {
      uint8_t a[32], b[32], out[32];
      for (int i = 0; i < 32; ++i) { a[i] = i * 7; b[i] = 255 - i * 3; }
      calls = 0;
      FilterRows(out, a, b, 32, f);
      assert(calls == unsigned(enabled));
      for (int i = 0; i < 32; ++i) assert(out[i] == (a[i]*(256-f)+b[i]*f)/256);
    }
  }
  printf("PASS: 15 query cases, %u string cases, 10 row cases; VMX calls are spies\n", cases);
}
'''

with tempfile.TemporaryDirectory(prefix="morphos-vmx-", dir=ROOT / "mozglue/tests") as directory:
    tmp = pathlib.Path(directory)
    (tmp / "mozilla").mkdir()
    (tmp / "mozilla/Types.h").write_text("#define MFBT_DATA\n")
    (tmp / "check.cpp").write_text(code)
    subprocess.run(["c++", "-std=c++11", "-O2", "-fno-strict-aliasing", "-Wall", "-Wextra", "-Werror",
                    "-I" + str(tmp), "-I" + str(ROOT / "mozglue/build"),
                    "-I" + str(ROOT / "dom/base"), str(tmp / "check.cpp"),
                    "-o", str(tmp / "check")], check=True)
    subprocess.run([str(tmp / "check")], check=True)

# Baseline compilation is essential: a runtime branch in a -maltivec TU is
# insufficient when the compiler can generate vector prologues or auto-vectorize.
build = (ROOT / "intl/uconv/moz.build").read_text()
assert "SOURCES['nsUTF8ToUnicode.cpp'].flags" not in build
assert "SOURCES['nsUTF8ToUnicodeVMX.cpp'].flags += ['-maltivec']" in build
assert "<altivec.h>" not in (ROOT / "intl/uconv/nsUTF8ToUnicode.cpp").read_text()
assert "OS_TARGET'] == 'MorphOS'" in (ROOT / "mozglue/build/moz.build").read_text()
print("PASS: baseline decoder/detector build separation")
