#!/usr/bin/env python3
"""Run the production system-pen conversion against the native API contract."""

from pathlib import Path
import re
import subprocess
import tempfile


source = (Path(__file__).resolve().parents[1] / "nsLookAndFeel.cpp").read_text()
helper = re.search(r"bool\nSystemPenColor\(.*?\n\}", source, re.S)
assert helper, "SystemPenColor helper was not found"

stub = r"""
#include <cassert>
#include <cstdint>
using ULONG = uint32_t;
using IPTR = intptr_t;
using nscolor = uint32_t;
struct DrawInfo {};
constexpr ULONG GDIA_Color = 0x00100000;
#define NS_RGB(r, g, b) (0xff000000u | (r) | ((g) << 8) | ((b) << 16))
ULONG nativeColor;
IPTR nativeSuccess;
ULONG GetDrawInfoAttr(DrawInfo*, ULONG attr, IPTR* success) {
  assert(attr == (GDIA_Color | 7));
  *success = nativeSuccess;
  return nativeColor;
}
"""

checks = r"""
int main() {
  nscolor color = 0;
  nativeSuccess = 1;
  nativeColor = 0xffffff;
  assert(SystemPenColor(nullptr, 7, color) && color == 0xffffffff);
  nativeColor = 0;
  assert(SystemPenColor(nullptr, 7, color) && color == 0xff000000);
  nativeColor = 0x80345678;
  assert(SystemPenColor(nullptr, 7, color) && color == 0xff785634);
  nativeSuccess = 0;
  nativeColor = 0xffffff;
  color = 0x12345678;
  assert(!SystemPenColor(nullptr, 7, color) && color == 0x12345678);
}
"""

with tempfile.TemporaryDirectory(prefix="morphos-pen-color-") as folder:
    cpp = Path(folder) / "check.cpp"
    binary = Path(folder) / "check"
    cpp.write_text(stub + helper.group() + checks)
    subprocess.run(["c++", "-std=c++11", "-Wall", "-Wextra", "-Werror",
                    str(cpp), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)

print("PASS SystemPenColor: success, white, black, RGB extraction, failure")
