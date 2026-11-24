#!/usr/bin/env python3
"""Run the real shape radius/intercept functions with legacy enum values."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]

def function(text, name):
    start = text.index(name)
    start = text.rfind('\n', 0, start) + 1
    end = text.index('\n}', start) + 2
    return text[start:end]

float_source = (root / 'layout/generic/nsFloatManager.cpp').read_text()
shape_source = (root / 'layout/base/ShapeUtils.cpp').read_text()
constants = (root / 'layout/style/nsStyleConsts.h').read_text()
enum = re.search(r'enum class StyleShapeRadius[^}]+};', constants).group()
macros = '\n'.join(re.findall(r'^#define NS_RADIUS_.*$', constants, re.M))
radius = function(shape_source, 'ShapeUtils::ComputeShapeRadius(')
intercept = function(float_source, 'nsFloatManager::ShapeInfo::XInterceptAtY(')
band = function(float_source, 'nsFloatManager::ShapeInfo::ComputeEllipseLineInterceptDiff(')
support = r'''
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#define MOZ_ASSERT(c, ...) assert(c)
#define NS_ASSERTION(c, ...) assert(c)
using nscoord = int32_t;
'''
support += macros + '\nnamespace mozilla {\n' + enum + r'''
struct ShapeUtils {
  static nscoord ComputeShapeRadius(StyleShapeRadius, nscoord, nscoord, nscoord);
};
nscoord
''' + radius + '\n}\n' + r'''
struct nsFloatManager {
  struct ShapeInfo {
    static nscoord XInterceptAtY(nscoord, nscoord, nscoord);
    static nscoord ComputeEllipseLineInterceptDiff(nscoord, nscoord, nscoord,
      nscoord, nscoord, nscoord, nscoord, nscoord);
  };
};
nscoord
''' + intercept + '\nnscoord\n' + band
checks = r'''
int main() {
  using namespace mozilla;
  assert(ShapeUtils::ComputeShapeRadius(
    static_cast<StyleShapeRadius>(NS_RADIUS_CLOSEST_SIDE), 20, 0, 100) == 20);
  assert(ShapeUtils::ComputeShapeRadius(
    static_cast<StyleShapeRadius>(NS_RADIUS_FARTHEST_SIDE), 20, 0, 100) == 80);
  assert(ShapeUtils::ComputeShapeRadius(
    static_cast<StyleShapeRadius>(NS_RADIUS_CLOSEST_SIDE), -10, 0, 100) == 10);
  using Shape = nsFloatManager::ShapeInfo;
  assert(Shape::XInterceptAtY(0, 5, 5) == 5);
  assert(Shape::XInterceptAtY(3, 5, 5) == 4);
  assert(Shape::XInterceptAtY(5, 5, 5) == 0);
  assert(std::abs(Shape::XInterceptAtY(60000, 100000, 100000) - 80000) <= 1);
  assert(std::abs(Shape::XInterceptAtY(-60000, 100000, 100000) - 80000) <= 1);
  assert(Shape::XInterceptAtY(100000, 100000, 100000) == 0);
  assert(Shape::XInterceptAtY(0, 0, 1) == 0);
  assert(Shape::XInterceptAtY(0, 1, 1) == 1);
  assert(Shape::XInterceptAtY(1, 1, 1) == 0);
  assert(Shape::ComputeEllipseLineInterceptDiff(0, 10, 5, 5, 5, 5, 0, 0) == 5);
  assert(Shape::ComputeEllipseLineInterceptDiff(0, 10, 5, 5, 5, 5, 4, 6) == 0);
  assert(Shape::ComputeEllipseLineInterceptDiff(0, 10, 5, 0, 5, 0, 0, 10) == 0);
  assert(std::abs(Shape::ComputeEllipseLineInterceptDiff(
    0, 200000, 100000, 100000, 100000, 100000, 40000, 40000) - 20000) <= 1);
}
'''
with tempfile.TemporaryDirectory(prefix='css-shapes-') as temp:
    cpp = Path(temp) / 'check.cpp'
    exe = Path(temp) / 'check'
    cpp.write_text(support + checks)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++14', '-Wall', '-Wextra',
                    '-Werror', '-ftrapv', str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS: legacy closest/farthest radii, large signed ellipse intercepts, degenerate radii and rounded bands')
