/* Paint-wall attribution for nsWindow.cpp, included by it.  A diagnostic that
 * is tracked and compiled in: with MOZ_MORPHOS_PAINT_WALL unset every bucket
 * is inert (no clock reads, no counters, no output -- see the last paragraph),
 * so a plain build pays one env lookup and an empty bucket object.
 *
 * Output is appended to $MOZ_MORPHOS_LOG_DIR/paintwall.log (PROGDIR: when the
 * variable is unset, MorphOSLogPath) -- never to a bare PROGDIR: write, which a
 * read-only CD lane cannot honour -- and also to MorphOSTrace as a backstop.
 * A file, not the console: "Run >NIL: bluefox ..." discards stdout, and
 * reading the trace ring costs a second tool.  fopen+fprintf+fflush+fclose per
 * line: the file is closed between writes, so a wedged or killed process still
 * leaves every line it emitted.  The armed line truncates the file, so one
 * launch is one log.  The periodic tick ensures output even if the process
 * wedges before atexit.
 *
 * sLockWall brackets LockVLayer plus the attribute reads, sCopyWall brackets
 * the three YV12 row copies in OverlayPresent, and sLockSurfWall/sRasterWall/
 * sDamageWall plus sRegionPixels/sRegionRects split the paint bracket and
 * damage region.
 *
 * With MOZ_MORPHOS_PAINT_WALL unset there are no clock reads, no counters and
 * no output. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/* exec 50.42 scheduler statistics: TASKINFOTYPE_CPUTIME is 8 bytes of
 * timebase ticks for the running task, SYSTEMINFOTYPE_TBCLOCKFREQUENCY is the
 * 32-bit timebase rate.  Both live in headers the widget does not otherwise
 * include. */
#include <exec/system.h>

namespace {
// Main-thread wall totals; clock reads must remain outside native bitmap locks.
struct PaintWallBucket { uint64_t calls, ns; };
static PaintWallBucket sPaintWall = {0, 0}, sPresentWall = {0, 0};
// Split of the paint bracket: the per-rect surface upload and the native blit.
static PaintWallBucket sUploadWall = {0, 0}, sBlitWall = {0, 0};
/* Version 6: the rest of the paint bracket, which version 5 left as one
 * number.  sLockSurfWall is the surface lock at the top of Paint (where a
 * paint can wait for the blitter), sRasterWall is everything the widget hands
 * to cairo/Skia for the dirty region plus the flush that ends it, and
 * sDamageWall is the damage-region computation in Paint.  sRasterWall contains
 * sLockWall and sCopyWall: the overlay plane work runs inside the layer paint,
 * which is inside the raster. */
static PaintWallBucket sLockSurfWall = {0, 0}, sRasterWall = {0, 0},
                        sDamageWall = {0, 0};
/* The two costs that used to hide inside the paint bracket because they run in
 * OverlayPresent, which is called from the layer paint (BasicImageLayer.cpp),
 * not from the widget's present step: the driver lock, where the wait for the
 * previous SwapVLayerBuffer flip lands, and the YV12 PIO copy into the plane. */
static PaintWallBucket sLockWall = {0, 0}, sCopyWall = {0, 0};
/* Version 6d: UnlockVLayer and SwapVLayerBuffer, where the driver may blit a
 * GART plane to VRAM and wait for idle, and the presents that skipped all of
 * it because the plane already showed that frame (overlayRepeats). */
static PaintWallBucket sUnlockWall = {0, 0}, sSwapWall = {0, 0};
static uint64_t sOverlayRepeats = 0;
/* Version 6e: frames pushed to the plane without a window paint
 * (nsWindow::OverlayPushFrame): calls are overlayPushes, ns is pushWallNs.
 * They are outside the paint bracket, so paints/s no longer counts frames;
 * the lock, copy, unlock and swap buckets above hold presents and pushes. */
static PaintWallBucket sPushWall = {0, 0};
/* Version 6b: how much of the paint bracket the task actually spent on a CPU.
 * The wall buckets above are elapsed time; if paint is mostly wall and little
 * CPU, the time is being spent off-processor inside the bracket (preempted or
 * blocked in the driver), and no raster optimisation can remove it. */
static PaintWallBucket sCpuWall = {0, 0};
static uint64_t sCpuWallTicks = 0, sCpuZeroPaints = 0;
static uint64_t sCswitches = 0;
static uint32_t sTbClockHz = 0;
static uint64_t sArmedCpuTicks = 0, sArmedNs = 0;
// Separate from the values: a freshly started task's CPU counter can be 0, so
// "nonzero armed marks" is not the same question as "the marks were read".
static bool sArmedMarksValid = false;
static uint64_t sPaintWallInvalid = 0, sPaintWallCalibrationNs = 0;
static uint64_t sPaintWallMinPositiveNs = 0, sPaintWallZeros = 0;
static const unsigned kPaintWallCalibrationPairs = 64;
// 128 paints is ~10 s for a 78.66 ms paint, so a 20 s arm holds one or two
// ticks and does not depend on atexit running.  A power of two, so the check
// in the destructor is a mask and not a 64-bit modulo.  Version 6 lowered this
// from 256: 256 paints is 20 s on this page, i.e. the whole arm.
static const uint64_t kPaintWallTickPaints = 128;
static uint64_t sPaintWallRects = 0, sPaintWallPixels = 0;
// The damage region of each paint (clipped to the window), independent of what
// the 2a predicate leaves for the upload: this is the area the raster and the
// blit are asked to cover.
static uint64_t sRegionRects = 0, sRegionPixels = 0;
static uint32_t sPaintWallMinWidth = UINT32_MAX, sPaintWallMaxWidth = 0;
static uint32_t sPaintWallMinHeight = UINT32_MAX, sPaintWallMaxHeight = 0;

static void PaintWallGeometry(uint32_t width, uint32_t height)
{
  if (width < sPaintWallMinWidth) sPaintWallMinWidth = width;
  if (width > sPaintWallMaxWidth) sPaintWallMaxWidth = width;
  if (height < sPaintWallMinHeight) sPaintWallMinHeight = height;
  if (height > sPaintWallMaxHeight) sPaintWallMaxHeight = height;
}

static void PaintWallDamage(uint32_t width, uint32_t height)
{
  uint64_t pixels = uint64_t(width) * height;
  if (sPaintWallRects == UINT64_MAX || pixels > UINT64_MAX - sPaintWallPixels) {
    ++sPaintWallInvalid;
    return;
  }
  ++sPaintWallRects;
  sPaintWallPixels += pixels;
}

/* One call per paint with the region the paint is actually asked to cover.  The
 * type is qualified because this file is included before nsWindow.cpp's
 * using-directives, and it must stay free of any other dependency on them. */
static void PaintWallRegion(const mozilla::LayoutDeviceIntRegion& aRegion)
{
  for (auto iter = aRegion.RectIter(); !iter.Done(); iter.Next()) {
    const mozilla::LayoutDeviceIntRect& rect = iter.Get();
    if (rect.IsEmpty()) {
      continue;
    }
    const uint64_t pixels = uint64_t(rect.width) * uint64_t(rect.height);
    if (sRegionRects == UINT64_MAX || pixels > UINT64_MAX - sRegionPixels) {
      ++sPaintWallInvalid;
      return;
    }
    ++sRegionRects;
    sRegionPixels += pixels;
  }
}

static bool PaintWallEnabled()
{
  static const bool enabled = getenv("MOZ_MORPHOS_PAINT_WALL") != nullptr;
  return enabled;
}

static bool PaintWallClock(uint64_t& ns)
{
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0 || ts.tv_sec < 0 ||
      ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000) {
    ++sPaintWallInvalid;
    return false;
  }
  if (uint64_t(ts.tv_sec) > (UINT64_MAX - uint64_t(ts.tv_nsec)) / 1000000000) {
    ++sPaintWallInvalid;
    return false;
  }
  ns = uint64_t(ts.tv_sec) * 1000000000 + uint64_t(ts.tv_nsec);
  return true;
}

/* Task CPU time and involuntary context switches.  A read that does not return
 * the full field is a failure, not a zero: callers count it in invalid. */
static bool PaintWallCpuTicks(uint64_t& aTicks, uint32_t& aCsw)
{
  struct Task* task = FindTask(nullptr);
  if (!task) {
    return false;
  }
  uint64_t ticks = 0;
  if (NewGetTaskAttrs(task, &ticks, sizeof(ticks), TASKINFOTYPE_CPUTIME,
                      TAG_DONE) != sizeof(ticks)) {
    return false;
  }
  uint32_t csw = 0;
  // Best effort: an exec older than the scheduler statistics leaves csw at 0.
  if (NewGetTaskAttrs(task, &csw, sizeof(csw), TASKINFOTYPE_INVOLUNTARYCSW,
                      TAG_DONE) != sizeof(csw)) {
    csw = 0;
  }
  aTicks = ticks;
  aCsw = csw;
  return true;
}

/* Timebase ticks to nanoseconds, using the measured clock rate rather than an
 * assumed one.  Ticks are split first so the multiply cannot overflow. */
static uint64_t PaintWallTicksToNs(uint64_t aTicks)
{
  if (!sTbClockHz) {
    return 0;
  }
  const uint64_t seconds = aTicks / sTbClockHz;
  const uint64_t rest = aTicks % sTbClockHz;
  const uint64_t restNs = (rest * 1000000000ULL) / sTbClockHz;
  if (seconds > (UINT64_MAX - restNs) / 1000000000ULL) {
    ++sPaintWallInvalid;
    return UINT64_MAX;
  }
  return seconds * 1000000000ULL + restNs;
}

/* One line to $MOZ_MORPHOS_LOG_DIR/paintwall.log, then to the trace ring.  Both
 * sinks take the same text so an old trace reader still works. */
static void PaintWallLog(const char* aFormat, ...)
{
  static bool sLogStarted = false;
  static char sLogPath[256];
  char line[512];
  va_list args;
  va_start(args, aFormat);
  int length = vsnprintf(line, sizeof(line), aFormat, args);
  va_end(args);
  if (length < 0) {
    return;
  }
  if (!sLogPath[0]) {
    MorphOSLogPath("paintwall.log", sLogPath, sizeof(sLogPath));
  }
  // "w" on the first line: the armed line starts a fresh log per launch.
  FILE* file = fopen(sLogPath, sLogStarted ? "a" : "w");
  if (file) {
    fprintf(file, "%s\n", line);
    fflush(file);
    fclose(file);
  }
  sLogStarted = true;
  MorphOSTrace("%s", line);
}

/* One aggregate line, shared by the periodic tick and the final report, so a
 * reader can subtract two ticks.  Deciding numbers come first: MorphOSTrace
 * truncates a message at 223 characters, and with the version-6 buckets the
 * line is long enough that only the tail (presentSegments) can be cut.  The
 * file sink always holds the whole line. */
static void PaintWallEmit(const char* aTag)
{
  /* Arm-level totals: main-task CPU and elapsed time since the armed line, in
   * the same unit as the wall buckets.  cpuTotalNs/elapsedNs is a ratio the
   * per-paint deltas cannot give if the kernel bills CPU only at a switch. */
  uint64_t cpuTotalNs = 0, elapsedNs = 0;
  {
    uint64_t ticks = 0, now = 0;
    uint32_t csw = 0;
    if (sArmedMarksValid && PaintWallCpuTicks(ticks, csw) &&
        ticks >= sArmedCpuTicks) {
      cpuTotalNs = PaintWallTicksToNs(ticks - sArmedCpuTicks);
    }
    if (sArmedMarksValid && PaintWallClock(now) && now >= sArmedNs) {
      elapsedNs = now - sArmedNs;
    }
  }
  PaintWallLog("PF-PAINTWALL %s paintCalls=%llu invalid=%llu paintWallNs=%llu "
               "cpuWallNs=%llu cpuTotalNs=%llu elapsedNs=%llu "
               "rasterWallNs=%llu lockSurfWallNs=%llu damageWallNs=%llu "
               "lockWallNs=%llu copyWallNs=%llu unlockWallNs=%llu "
               "swapWallNs=%llu overlayRepeats=%llu overlayPushes=%llu "
               "pushWallNs=%llu presentWallNs=%llu "
               "uploadWallNs=%llu blitWallNs=%llu csw=%llu cpuSamples=%llu "
               "cpuZeroPaints=%llu rects=%llu pixels=%llu "
               "regionRects=%llu regionPixels=%llu presentSegments=%llu",
               aTag,
               (unsigned long long)sPaintWall.calls,
               (unsigned long long)sPaintWallInvalid,
               (unsigned long long)sPaintWall.ns,
               (unsigned long long)sCpuWall.ns,
               (unsigned long long)cpuTotalNs,
               (unsigned long long)elapsedNs,
               (unsigned long long)sRasterWall.ns,
               (unsigned long long)sLockSurfWall.ns,
               (unsigned long long)sDamageWall.ns,
               (unsigned long long)sLockWall.ns,
               (unsigned long long)sCopyWall.ns,
               (unsigned long long)sUnlockWall.ns,
               (unsigned long long)sSwapWall.ns,
               (unsigned long long)sOverlayRepeats,
               (unsigned long long)sPushWall.calls,
               (unsigned long long)sPushWall.ns,
               (unsigned long long)sPresentWall.ns,
               (unsigned long long)sUploadWall.ns,
               (unsigned long long)sBlitWall.ns,
               (unsigned long long)sCswitches,
               (unsigned long long)sCpuWall.calls,
               (unsigned long long)sCpuZeroPaints,
               (unsigned long long)sPaintWallRects,
               (unsigned long long)sPaintWallPixels,
               (unsigned long long)sRegionRects,
               (unsigned long long)sRegionPixels,
               (unsigned long long)sPresentWall.calls);
}

class AutoPaintWall {
public:
  explicit AutoPaintWall(PaintWallBucket& aBucket)
    : mBucket(aBucket), mEnabled(PaintWallEnabled()), mValid(false), mStart(0)
  {
    if (mEnabled) {
      if (mBucket.calls == UINT64_MAX) { ++sPaintWallInvalid; return; }
      ++mBucket.calls;
      mValid = PaintWallClock(mStart);
    }
  }
  ~AutoPaintWall()
  {
    uint64_t end;
    if (mEnabled && mValid && PaintWallClock(end)) {
      if (end < mStart) ++sPaintWallInvalid;
      else if (end - mStart > UINT64_MAX - mBucket.ns) ++sPaintWallInvalid;
      else mBucket.ns += end - mStart;
    }
    // Only the paint and push buckets tick: paints are what the arms are timed
    // against, pushes replace most of them for a playing video, and one line
    // per 128 of either cannot fill the 256 KiB trace buffer.
    if (mEnabled && (&mBucket == &sPaintWall || &mBucket == &sPushWall) &&
        !(mBucket.calls & (kPaintWallTickPaints - 1))) {
      PaintWallEmit("tick");
    }
  }
private:
  PaintWallBucket& mBucket;
  bool mEnabled, mValid;
  uint64_t mStart;
};

/* The same bracket as AutoPaintWall, but reading the task's CPU timebase
 * counter: the difference between the two is wall time the task did not spend
 * on a CPU.  Declared after the paint bucket so it is destroyed first and the
 * tick it may trigger already holds this paint's CPU time. */
class AutoCpuBracket {
public:
  AutoCpuBracket()
    : mEnabled(PaintWallEnabled()), mValid(false), mStartTicks(0), mStartCsw(0)
  {
    if (!mEnabled) {
      return;
    }
    mValid = PaintWallCpuTicks(mStartTicks, mStartCsw);
    if (mValid) {
      ++sCpuWall.calls;
    }
  }
  ~AutoCpuBracket()
  {
    if (!mEnabled) {
      return;
    }
    uint64_t endTicks;
    uint32_t endCsw;
    if (!mValid || !PaintWallCpuTicks(endTicks, endCsw) ||
        endTicks < mStartTicks) {
      // One invalid mark per paint whose bracket could not be read, whether
      // the start or the end read failed.
      ++sPaintWallInvalid;
      return;
    }
    const uint64_t delta = endTicks - mStartTicks;
    if (!delta) {
      ++sCpuZeroPaints;
    } else if (delta > UINT64_MAX - sCpuWallTicks) {
      ++sPaintWallInvalid;
      return;
    }
    sCpuWallTicks += delta;
    const uint64_t ns = PaintWallTicksToNs(sCpuWallTicks);
    sCpuWall.ns = ns;
    if (endCsw >= mStartCsw) {
      sCswitches += endCsw - mStartCsw;
    }
  }
private:
  bool mEnabled, mValid;
  uint64_t mStartTicks;
  uint32_t mStartCsw;
};

static void PaintWallFinish()
{
  // Separate line: the aggregate is already near MorphOSTrace's 223-character
  // message limit, and mixed geometry must not push a deciding field out.
  PaintWallLog("PF-PAINTWALL bounds minWidth=%u maxWidth=%u minHeight=%u "
               "maxHeight=%u",
               sPaintWallMinWidth == UINT32_MAX ? 0 : sPaintWallMinWidth,
               sPaintWallMaxWidth,
               sPaintWallMinHeight == UINT32_MAX ? 0 : sPaintWallMinHeight,
               sPaintWallMaxHeight);
  PaintWallEmit("final");
}

static bool PaintWallInit()
{
  int status = atexit(PaintWallFinish);
  PaintWallBucket calibration = {0, 0};
  uint64_t start, end;
  bool validStart = PaintWallClock(start);
  for (unsigned i = 0; i < kPaintWallCalibrationPairs; ++i) {
    uint64_t before = calibration.ns;
    { AutoPaintWall empty(calibration); }
    uint64_t delta = calibration.ns - before;
    if (!delta) ++sPaintWallZeros;
    else if (!sPaintWallMinPositiveNs || delta < sPaintWallMinPositiveNs)
      sPaintWallMinPositiveNs = delta;
  }
  bool validEnd = PaintWallClock(end);
  if (validStart && validEnd) {
    if (end < start) ++sPaintWallInvalid;
    else sPaintWallCalibrationNs = end - start;
  }

  /* Timebase rate and the arm's starting marks.  A zero rate leaves every CPU
   * bucket at 0 and says so here, so a zero reading is never read as "no CPU
   * time": nothing is converted until the rate is known. */
  uint32_t tbHz = 0;
  if (NewGetSystemAttrs(&tbHz, sizeof(tbHz), SYSTEMINFOTYPE_TBCLOCKFREQUENCY,
                        TAG_DONE) != sizeof(tbHz)) {
    tbHz = 0;
  }
  sTbClockHz = tbHz;
  uint32_t csw = 0;
  uint64_t cpuTicks = 0;
  const bool cpuValid = PaintWallCpuTicks(cpuTicks, csw);
  if (!cpuValid) {
    ++sPaintWallInvalid;
  }
  sArmedCpuTicks = cpuTicks;
  uint64_t now = 0;
  const bool nowValid = PaintWallClock(now);
  sArmedNs = nowValid ? now : 0;
  sArmedMarksValid = cpuValid && nowValid && tbHz != 0;

  // Empty-scope loop includes clock reads/loop bookkeeping; never subtract it.
  PaintWallLog("PF-PAINTWALL armed version=6e atexit=%d clock=MONOTONIC "
               "tbHz=%u cpuTicks=%llu pairs=%u emptyLoopNs=%llu "
               "minPositiveNs=%llu zeroPairs=%llu invalid=%llu",
               status, tbHz,
               (unsigned long long)sArmedCpuTicks,
               kPaintWallCalibrationPairs,
               (unsigned long long)sPaintWallCalibrationNs,
               (unsigned long long)sPaintWallMinPositiveNs,
               (unsigned long long)sPaintWallZeros,
               (unsigned long long)sPaintWallInvalid);
  return status == 0;
}
} // namespace
