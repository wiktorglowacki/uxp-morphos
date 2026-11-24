#!/usr/bin/env python3
"""Compile real drag-admission code; native events must stay on the main thread."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[3]
source = Path(sys.argv[1]) if len(sys.argv) > 1 else root / 'layout/xul/nsSliderFrame.cpp'
text = source.read_text()
start = text.index('nsSliderFrame::StartAPZDrag(')
end = text.index('  nsContainerFrame*', start)
entry = text[start:end]
# The admission controls precede geometry/metrics construction, which is not
# needed to prove whether a native event can be handed to a no-op APZ backend.
check = r'''
#include <cassert>
struct WidgetGUIEvent { struct { bool mHandledByAPZ; } mFlags; };
struct gfxPlatform {
  bool enabled = false;
  static gfxPlatform* GetPlatform() { static gfxPlatform p; return &p; }
  bool SupportsApzDragInput() { return enabled; }
};
struct nsSliderFrame { bool StartAPZDrag(WidgetGUIEvent*); };
bool
''' + entry + r'''
  return true; // Further geometry/metrics gates cannot broaden admission.
}
int main() {
  nsSliderFrame slider;
  for (bool pref : {false, true}) {
    gfxPlatform::GetPlatform()->enabled = pref;
    for (bool handled : {false, true}) {
      WidgetGUIEvent event{{handled}};
      assert(slider.StartAPZDrag(&event) == (pref && handled));
    }
  }
}
'''
# The previous method had no event argument. Keep that old method intact and
# adapt only the fixture caller so the regression demonstrates its over-admission.
if 'StartAPZDrag()' in entry:
    check = check.replace('bool StartAPZDrag(WidgetGUIEvent*);', 'bool StartAPZDrag();')
    check = check.replace('slider.StartAPZDrag(&event)', 'slider.StartAPZDrag()')
    check = check.replace('WidgetGUIEvent event{{handled}};', '')
with tempfile.TemporaryDirectory(prefix='apz-drag-admission-') as temp:
    cpp = Path(temp) / 'check.cpp'
    exe = Path(temp) / 'check'
    cpp.write_text('#include <initializer_list>\n' + check)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++11', '-Wall', '-Wextra',
                    '-Werror', str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS: actual entry requires both APZ-handled event and enabled drag preference')
