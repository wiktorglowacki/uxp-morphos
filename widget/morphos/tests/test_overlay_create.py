#!/usr/bin/env python3
"""Compile the actual OverlayCreate and OverlayAttach against a doubled
cgxvideo: a refusal for lack of memory is retried after a second, any other
refusal is for good, and a retried create attaches."""
from pathlib import Path
import subprocess, tempfile
p = Path(__file__).resolve().parents[3]
window = (p / 'widget/morphos/nsWindow.cpp').read_text()
def body(signature):
    a = window.index(signature); b = window.index('\n}', a) + 2; return window[a:b]
create = body('bool\nnsWindow::OverlayCreate(')
attach = body('bool\nnsWindow::OverlayAttach(')
source = r'''
#include <cassert>
#include <cstdio>
#include <cstdint>
#include <initializer_list>
typedef unsigned long ULONG; typedef unsigned long IPTR;
#define TRUE 1
#define FALSE 0
#define TAG_DONE 0
enum { VOA_SrcType = 1, VOA_UseColorKey, VOA_UseBackfill, VOA_DoubleBuffer, VOA_UseFilter, VOA_SrcWidth,
       VOA_SrcHeight, VOA_Error, VOA_LeftIndent, VOA_TopIndent, VOA_RightIndent, VOA_BottomIndent, VOA_ColorKeyFill };
enum { SRCFMT_YCbCr420 = 4 };
enum { VOERR_OK = 0, VOERR_INVSCRMODE = 1, VOERR_NOOVLMEMORY = 2, VOERR_INVSRCFMT = 3, VOERR_NOMEMORY = 4 };
struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
struct Screen {}; struct Window { int Width = 1008, Height = 732, BorderLeft = 4, BorderRight = 4, BorderTop = 24, BorderBottom = 8; }; struct VLayerHandle {};
static VLayerHandle handle; static ULONG nextError = VOERR_OK; static bool refuseSilently = false;
static int creates = 0, attaches = 0, traces = 0;
static VLayerHandle* CreateVLayerHandleTagList(Screen*, TagItem* tags) {
  ++creates;
  for (TagItem* t = tags; t->ti_Tag != TAG_DONE; ++t)
    if (t->ti_Tag == VOA_Error) *reinterpret_cast<ULONG*>(t->ti_Data) = nextError;
  return nextError == VOERR_OK && !refuseSilently ? &handle : nullptr; }
static ULONG AttachVLayerTagList(VLayerHandle* h, Window*, TagItem*) { ++attaches; return h == &handle ? 0 : 1; }
static void SetVLayerAttrTagList(VLayerHandle*, TagItem*) {}
static void OverlayTrace(const char*, ...) { ++traces; }
static double now = 100.0;
struct TimeDuration { double s; static TimeDuration FromSeconds(double v) { return TimeDuration{v}; } };
struct TimeStamp { double t = 0; bool IsNull() const { return t == 0; } static TimeStamp Now() { TimeStamp r; r.t = now; return r; }
  TimeStamp operator+(TimeDuration d) const { TimeStamp r; r.t = t + d.s; return r; } bool operator<(const TimeStamp& o) const { return t < o.t; } };
struct IntRect { int x, y, width, height; int XMost() const { return x + width; } int YMost() const { return y + height; }
  bool IsEqualEdges(const IntRect& o) const { return x == o.x && y == o.y && width == o.width && height == o.height; } };
static const uint32_t kOverlayKeyUnset = 0xffffffffu;
static uint32_t sOverlayLayoutTraces = 0;
struct nsWindow {
  Screen* mScreen; Window* mWindow; void* mMuiWindow = nullptr; VLayerHandle* mOverlay = nullptr; IntRect mBounds{0, 0, 1000, 700}, mOverlayDest{0, 0, 0, 0};
  int32_t mAreaLeft = 4, mAreaTop = 24;
  uint32_t mOverlaySrcWidth = 0, mOverlaySrcHeight = 0, mOverlayKey = 0; int32_t mOverlaySerial = 5;
  bool mFullscreenBorderless = false, mOverlayUnavailable = false, mOverlayAttached = false, mOverlayKeyOnNative = true; TimeStamp mOverlayCreateAfter;
  bool OverlayCreate(uint32_t aSrcWidth, uint32_t aSrcHeight); bool OverlayAttach(const IntRect& aDest);
};
''' + create + '\n' + attach + r'''
int main() {
  Screen screen; Window win; nsWindow w; w.mScreen = &screen; w.mWindow = &win;
  // Plane memory taken (another program, the other BlueFox window): not latched, held off 1 s.
  nextError = VOERR_NOOVLMEMORY;
  assert(!w.OverlayCreate(854, 480) && creates == 1 && !w.mOverlayUnavailable && traces == 1);
  now += 0.5; assert(!w.OverlayCreate(854, 480) && creates == 1);
  now += 0.6; assert(!w.OverlayCreate(854, 480) && creates == 2 && !w.mOverlayUnavailable);
  nextError = VOERR_NOMEMORY; now += 1.1;
  assert(!w.OverlayCreate(854, 480) && creates == 3 && !w.mOverlayUnavailable);
  now += 0.9; assert(!w.OverlayCreate(854, 480) && creates == 3);
  // The memory is back: the retry creates and the plane attaches.
  nextError = VOERR_OK; now += 0.2;
  assert(w.OverlayCreate(854, 480) && creates == 4 && w.mOverlay == &handle && w.mOverlaySrcWidth == 854);
  assert(w.mOverlaySerial == 0 && w.mOverlayKey == kOverlayKeyUnset);
  assert(w.OverlayAttach(IntRect{10, 20, 950, 534}) && attaches == 1 && w.mOverlayAttached);
  // A refusal without a code (VOA_Error left at VOERR_OK): retried like memory.
  { nsWindow c; c.mScreen = &screen; c.mWindow = &win; refuseSilently = true; nextError = VOERR_OK; int before = creates;
    assert(!c.OverlayCreate(854, 480) && !c.mOverlayUnavailable && creates == before + 1);
    now += 0.9; assert(!c.OverlayCreate(854, 480) && creates == before + 1);
    now += 0.2; assert(!c.OverlayCreate(854, 480) && creates == before + 2 && !c.mOverlayUnavailable);
    refuseSilently = false; now += 1.1; assert(c.OverlayCreate(854, 480) && creates == before + 3); }
  // A permanent refusal latches, and nothing is asked of the driver again.
  for (ULONG e : {ULONG(VOERR_INVSCRMODE), ULONG(VOERR_INVSRCFMT), ULONG(VOERR_OK + 99)}) {
    nsWindow b; b.mScreen = &screen; b.mWindow = &win; nextError = e; int before = creates;
    assert(!b.OverlayCreate(854, 480) && b.mOverlayUnavailable && b.mOverlayCreateAfter.IsNull() && creates == before + 1);
  }
  puts("PASS overlay create: memory or uncoded refusal retried after 1 s (not before), permanent latched, retry attaches");
}
'''
with tempfile.TemporaryDirectory(prefix='morphos-overlay-create-') as folder:
    cpp = Path(folder) / 'create.cpp'; exe = cpp.with_suffix(''); cpp.write_text(source)
    subprocess.run(['c++', '-std=c++14', '-Wall', '-Wextra', '-Werror', str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
