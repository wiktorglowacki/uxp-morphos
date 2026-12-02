/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "WindowGPUMorphOS.h"

#include <algorithm>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

#include "DrawTargetSkia.h"
#include "SourceSurfaceSkia.h"
#include "gfxPlatform.h"
#include "GrContext.h"
#include "GrContextOptions.h"
#include "gl/GrGLAssembleInterface.h"
#include "gl/GrGLInterface.h"
#include "gl/GrGLTypes.h"

// SDK headers last: exec/types.h defines NULL/TRUE/FALSE. TinyGL is called
// through its PPC-native table with our own base, so libGL's automatic
// library opening is never linked in.
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/cybergraphics.h>
#include <proto/intuition.h>
#include <cybergraphx/cybergraphics.h>
#include <graphics/gfx.h>
#include <intuition/monitorclass.h>
#include <intuition/screens.h>
#include <tgl/gl.h>
#include <tgl/gla.h>

static struct Library* sTinyGLBase;
#define TINYGL_BASE_NAME sTinyGLBase
#include <ppcinline/tinygl.h>

using namespace mozilla::gfx;

namespace mozilla {
namespace widget {

typedef const GLubyte* (*GetStringProc)(GLenum);
typedef void (*GetIntegervProc)(GLenum, GLint*);
typedef GLenum (*GetErrorProc)(void);
typedef void (*FinishProc)(void);
#ifdef XP_MORPHOS
typedef void (*GenTexturesProc)(GLsizei, GLuint*);
typedef void (*DeleteTexturesProc)(GLsizei, const GLuint*);
typedef void (*BindTextureProc)(GLenum, GLuint);
typedef void (*ActiveTextureProc)(GLenum);
typedef void (*TexParameteriProc)(GLenum, GLenum, GLint);
typedef void (*BindFramebufferProc)(GLenum, GLuint);
typedef void (*CopyTexImage2DProc)(GLenum, GLint, GLenum, GLint, GLint,
                                   GLsizei, GLsizei, GLint);
#endif

// Every TGLGetProcAddress entry point reads its context from this slot at
// call time, so one resolved interface serves all contexts.
static GLContext* sCurrent;
static WindowGPU* sLive;
static GetStringProc sGetString;
static GetIntegervProc sGetIntegerv;
static GetErrorProc sGetError;
static FinishProc sFinish;
#ifdef XP_MORPHOS
static GenTexturesProc sGenTextures;
static DeleteTexturesProc sDeleteTextures;
static BindTextureProc sBindTexture;
static ActiveTextureProc sActiveTexture;
static TexParameteriProc sTexParameteri;
static BindFramebufferProc sBindFramebuffer;
static CopyTexImage2DProc sCopyTexImage2D;
static bool sVramCopyDisabled;
#endif
static const GrGLInterface* sInterface;
static bool sNormalizeVersion;
// Largest square render target this process has drawn into and read back.
static int sTestedTargetSize;
static bool sWindowTested;
static bool sRetainedTested;
// Native verdict for the hardware run: a few init records, never per frame.
// MorphOSTraceFile places the bare name in $MOZ_MORPHOS_LOG_DIR or PROGDIR:.
static const char kLog[] = "bluefox-gpu.log";
static const char* sLoggedFailure;  // a repeat of the same reason is not logged
static bool sLoggedSuccess;
static int sPixelRecords;
static bool sLoggedCopyRect[2];  // [failed, passed]

// Startup admission, never per frame. Aliased concave clips, an intersect and
// then a difference, must come out exactly; with fForceSWPathMasks they are
// cached software masks, so a wrong mask or a dropped draw fails here. The
// samples also cover the far edges of the target.
static void
DrawClipped(SkCanvas* aCanvas, bool aNotchRight, SkColor aColor,
            SkCanvas::ClipOp aOp = SkCanvas::kIntersect_Op)
{
  const SkScalar w = aCanvas->getBaseLayerSize().width();
  const SkScalar h = aCanvas->getBaseLayerSize().height();
  SkPath path;
  path.moveTo(0, 0);
  path.lineTo(w, 0);
  if (aNotchRight) {
    path.lineTo(w / 2, h / 2);
  }
  path.lineTo(w, h);
  path.lineTo(0, h);
  if (!aNotchRight) {
    path.lineTo(w / 2, h / 2);
  }
  path.close();
  aCanvas->save();
  aCanvas->clipPath(path, aOp, false);
  aCanvas->drawColor(aColor, SkBlendMode::kSrc);
  aCanvas->restore();
}

static bool
PixelIs(SkCanvas* aCanvas, int aX, int aY, SkColor aColor)
{
  const SkImageInfo info =
    SkImageInfo::Make(1, 1, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
  uint8_t rgba[4] = {};
  const bool read = aCanvas->readPixels(info, rgba, 4, aX, aY);
  if (read && rgba[0] == SkColorGetR(aColor) && rgba[1] == SkColorGetG(aColor) &&
      rgba[2] == SkColorGetB(aColor) && rgba[3] == SkColorGetA(aColor)) {
    return true;
  }
  if (sPixelRecords < 4) {
    ++sPixelRecords;
    MorphOSTraceFile(kLog, "skia-gpu: pixel %d,%d read=%d rgba=%02x%02x%02x%02x "
                     "expected argb=%08x", aX, aY, (int)read, rgba[0], rgba[1],
                     rgba[2], rgba[3], (unsigned)aColor);
  }
  return false;
}

// Failure only: the sampled column read back once and logged as runs of equal
// RGBA ("rgba@first-last"), at most two records, to show which rows a clipped
// fill missed.
static void
LogColumn(SkCanvas* aCanvas, int aX, int aHeight)
{
  uint32_t* column = static_cast<uint32_t*>(malloc(size_t(aHeight) * 4));
  const SkImageInfo info =
    SkImageInfo::Make(1, aHeight, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
  if (!column || !aCanvas->readPixels(info, column, 4, aX, 0)) {
    MorphOSTraceFile(kLog, "skia-gpu: column %d not read", aX);
    free(column);
    return;
  }
  char line[176];
  int used = 0, records = 0, start = 0;
  for (int y = 1; y <= aHeight && records < 2; ++y) {
    if (y < aHeight && column[y] == column[start]) {
      continue;
    }
    const uint8_t* p = reinterpret_cast<const uint8_t*>(column + start);
    char run[32];
    const int n = snprintf(run, sizeof(run), " %02x%02x%02x%02x@%d-%d",
                           p[0], p[1], p[2], p[3], start, y - 1);
    if (used + n + 6 >= int(sizeof(line))) {  // keep room for " +more"
      const bool last = ++records == 2;
      MorphOSTraceFile(kLog, "skia-gpu: column %d rgba runs:%s%s", aX, line,
                       last ? " +more" : "");
      used = 0;
      if (last) {
        break;
      }
    }
    memcpy(line + used, run, n + 1);
    used += n;
    start = y;
  }
  if (used && records < 2) {
    MorphOSTraceFile(kLog, "skia-gpu: column %d rgba runs:%s", aX, line);
  }
  free(column);
}

// Failure only, after the samples: an unclipped rect (vertex projection only)
// and a fill through an anti-aliased rect clip with a fractional edge (an
// analytic coverage effect, fragment position only, no mask texture), each
// logged as a column. Expected: green rows 0..h-1, blue rows 0..h/2.
static void
ProbeColumns(SkCanvas* aCanvas, int aWidth, int aHeight)
{
  aCanvas->clear(SK_ColorRED);
  SkPaint paint;
  paint.setBlendMode(SkBlendMode::kSrc);
  paint.setColor(SK_ColorGREEN);
  aCanvas->drawRect(SkRect::MakeLTRB(aWidth / 4, 0, aWidth / 2, aHeight), paint);
  aCanvas->save();
  aCanvas->clipRect(SkRect::MakeLTRB(aWidth / 2, 0, aWidth * 3 / 4, aHeight / 2 + 0.5f),
                    SkCanvas::kIntersect_Op, true);
  aCanvas->drawColor(SK_ColorBLUE, SkBlendMode::kSrc);
  aCanvas->restore();
  LogColumn(aCanvas, aWidth * 3 / 8, aHeight);
  LogColumn(aCanvas, aWidth * 5 / 8, aHeight);
}

static bool
DrawsCorrectly(SkSurface* aSurface)
{
  if (!aSurface) {
    return false;
  }
  SkCanvas* canvas = aSurface->getCanvas();
  const int w = aSurface->width();
  const int h = aSurface->height();
  canvas->clear(SK_ColorRED);
  if (!PixelIs(canvas, w / 2, h / 2, SK_ColorRED) ||
      !PixelIs(canvas, w - 1, h - 1, SK_ColorRED)) {
    return false;
  }
  DrawClipped(canvas, true, SK_ColorGREEN);
  DrawClipped(canvas, false, SK_ColorBLUE);
  int records = sPixelRecords;
  if (!PixelIs(canvas, 0, h / 2, SK_ColorGREEN)) {
    if (sPixelRecords != records) {  // only with a logged pixel record
      LogColumn(canvas, 0, h);
    }
    return false;
  }
  DrawClipped(canvas, false, SK_ColorWHITE, SkCanvas::kDifference_Op);
  const struct { int x, y; SkColor color; } samples[] = {
    { 0, h / 2, SK_ColorWHITE }, { w / 2, 0, SK_ColorBLUE },
    { w - 1, h / 2, SK_ColorBLUE }, { w / 2, h - 1, SK_ColorBLUE }
  };
  for (const auto& sample : samples) {
    records = sPixelRecords;
    if (!PixelIs(canvas, sample.x, sample.y, sample.color)) {
      if (sPixelRecords != records) {  // only with a logged pixel record
        LogColumn(canvas, sample.x, h);
        ProbeColumns(canvas, w, h);
      }
      return false;
    }
  }
  return true;
}

// Canvas SurfacePatterns use an image shader plus a software clip mask.
// The notch crosses the image bounds to prevent clip elimination; samples
// avoid bilinear transitions and sit >2 px from the notch.
static bool
ImageThroughMask(SkCanvas* aCanvas, bool aClip)
{
  const uint32_t r = 0xffff0000, g = 0xff00ff00, b = 0xff0000ff, y = 0xffffff00;
  const uint32_t quads[16] = { r, r, g, g, r, r, g, g, b, b, y, y, b, b, y, y };
  sk_sp<SkImage> image =
    SkImage::MakeRasterCopy(SkPixmap(SkImageInfo::MakeN32Premul(4, 4), quads, 16));
  if (!image) {
    return false;
  }
  SkMatrix m = SkMatrix::MakeScale(16, 8);  // 4x4 -> 64x32 at (48,160), like #pixels
  m.postTranslate(48, 160);
  SkPaint paint;
  paint.setBlendMode(SkBlendMode::kSrcOver);
  paint.setFilterQuality(kLow_SkFilterQuality);
  paint.setShader(image->makeShader(SkShader::kClamp_TileMode, SkShader::kClamp_TileMode, &m));
  SkPath notch;
  notch.moveTo(40, 152);
  notch.lineTo(120, 152);
  notch.lineTo(80, 176);
  notch.lineTo(120, 200);
  notch.lineTo(40, 200);
  notch.close();
  aCanvas->clear(SK_ColorTRANSPARENT);
  aCanvas->save();
  if (aClip) {
    aCanvas->clipPath(notch, SkCanvas::kIntersect_Op, false);
  }
  aCanvas->drawRect(SkRect::MakeXYWH(48, 160, 64, 32), paint);
  aCanvas->restore();
  const struct { int x, y; SkColor plain, clipped; } samples[] = {
    { 64, 168, r, r }, { 98, 161, g, g }, { 64, 184, b, b }, { 98, 190, y, y },
    { 96, 168, g, 0 }, { 100, 184, y, 0 }, { 44, 170, 0, 0 }
  };
  for (const auto& s : samples) {
    if (!PixelIs(aCanvas, s.x, s.y, aClip ? s.clipped : s.plain)) {
      return false;
    }
  }
  return true;
}

// A source whose rows are longer than its width, as filter outputs, SVG
// masks and video frames are: 90 px in a 96 px stride. The first call
// (left half set) uploads to a texture size nothing else has used, so it goes
// through glTexImage2D with data, which GrGLGpu trims on the CPU. The second
// (right half set) finds that texture as scratch and writes it with
// glTexSubImage2D and GL_UNPACK_ROW_LENGTH, the per-frame video path. The row
// padding is clear in both. A driver that ignores the row length shears rows
// by 6 px each, one that ignores GL_UNPACK_ALIGNMENT 1 for the 90-byte A8 rows
// by 2 px; row 7 is then off by 42 or 14 px and the samples miss. Needs 90x8.
static bool
PaddedRowsUpload(SkCanvas* aCanvas, bool aAlpha, bool aRightHalf)
{
  enum { kWidth = 90, kStride = 96, kHeight = 8 };
  static uint8_t a8[kStride * kHeight];
  static uint32_t n32[kStride * kHeight];
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kStride; ++x) {
      const bool set = x < kWidth && (x < kWidth / 2) != aRightHalf;
      a8[y * kStride + x] = set ? 0xff : 0;
      n32[y * kStride + x] = set ? 0xff00ff00 : 0;
    }
  }
  SkPaint paint;
  paint.setColor(SK_ColorGREEN);  // an A8 image draws the paint through itself
  // A drawn clear and a flush first: the flush lets the cache drop the key of
  // the previous call's image, gone at its return, so its texture is scratch.
  aCanvas->clear(SK_ColorTRANSPARENT);
  aCanvas->flush();
  sk_sp<SkImage> image = aAlpha
    ? SkImage::MakeRasterCopy(SkPixmap(SkImageInfo::MakeA8(kWidth, kHeight), a8, kStride))
    : SkImage::MakeRasterCopy(SkPixmap(SkImageInfo::MakeN32Premul(kWidth, kHeight),
                                       n32, kStride * 4));
  if (!image) {
    return false;
  }
  aCanvas->drawImage(image, 0, 0, &paint);
  aCanvas->flush();
  const SkColor left = aRightHalf ? SK_ColorTRANSPARENT : SK_ColorGREEN;
  const SkColor right = aRightHalf ? SK_ColorGREEN : SK_ColorTRANSPARENT;
  for (int y = 0; y < kHeight; y += kHeight - 1) {
    if (!PixelIs(aCanvas, 2, y, left) ||
        !PixelIs(aCanvas, 40, y, left) ||
        !PixelIs(aCanvas, 50, y, right) ||
        !PixelIs(aCanvas, 88, y, right)) {
      return false;
    }
  }
  return true;
}

// The scroll keep-area copy exactly as RotatedBuffer asks DrawTargetSkia for
// it: the whole buffer onto itself, shifted, so source and destination
// overlap; then back again, which reuses the scratch surface. Two green marks
// on red: A (48,96 64x64) moves, B (bottom left) lies outside the destination.
// Needs 128x208 like ImageThroughMask.
static bool
CopyRectMoves(GrContext* aContext, SkSurface* aPage, sk_sp<SkSurface>& aScratch)
{
  SkCanvas* canvas = aPage->getCanvas();
  const int w = aPage->width();
  const int h = aPage->height();
  SkPaint green;
  green.setBlendMode(SkBlendMode::kSrc);
  green.setColor(SK_ColorGREEN);
  canvas->clear(SK_ColorRED);
  canvas->drawRect(SkRect::MakeXYWH(48, 96, 64, 64), green);
  canvas->drawRect(SkRect::MakeXYWH(0, h - 48, 24, 48), green);
  const struct { int dx, dy; struct { int x, y; SkColor color; } samples[6]; } steps[] = {
    { 32, -64, {
      { 96, 40, SK_ColorGREEN },      // moved: A is now at 80,32
      { 96, 88, SK_ColorGREEN },
      { 64, 128, SK_ColorRED },       // vacated: where A was
      { 16, 16, SK_ColorRED },        // untouched: left of the destination
      { 8, h - 24, SK_ColorGREEN },   // untouched: B
      { w / 2, h - 8, SK_ColorRED } } },  // untouched: below the destination
    { -32, 64, {
      { 64, 128, SK_ColorGREEN },     // moved back
      { 120, 80, SK_ColorRED },       // vacated
      { 96, 40, SK_ColorGREEN },      // untouched: above the destination
      { 8, h - 24, SK_ColorGREEN },
      { w - 8, 16, SK_ColorRED },
      { w / 2, h - 8, SK_ColorRED } } }
  };
  for (const auto& step : steps) {
    if (!DrawTargetSkia::CopySurfaceRectOnGPU(aContext, aPage, aScratch,
                                              SkIRect::MakeWH(w, h),
                                              SkIPoint::Make(step.dx, step.dy))) {
      return false;
    }
    canvas->flush();
    for (const auto& sample : step.samples) {
      if (!PixelIs(canvas, sample.x, sample.y, sample.color)) {
        return false;
      }
    }
  }
  return true;
}

static const GLubyte*
GetStringForSkia(GLenum aName)
{
  // TinyGL reports GL 1.2 while exporting the GL 2.x/GLSL 1.20 entry points,
  // and Ganesh's assembler stops below 1.5 before looking at any of them.
  // Same normalization as SkiaGLGlue; GrGLInterface::validate still requires
  // every function that 2.0 implies.
  if (aName == GL_VERSION && sNormalizeVersion) {
    return reinterpret_cast<const GLubyte*>("2.0");
  }
  return sGetString(aName);
}

static GrGLFuncPtr
GetProcForSkia(void*, const char aName[])
{
  if (!strcmp(aName, "glGetString")) {
    return reinterpret_cast<GrGLFuncPtr>(GetStringForSkia);
  }
  return reinterpret_cast<GrGLFuncPtr>(TGLGetProcAddress(&sCurrent, aName));
}

static bool
ResolveBasics()
{
  if (!sGetString) {
    sGetIntegerv = reinterpret_cast<GetIntegervProc>(
      TGLGetProcAddress(&sCurrent, "glGetIntegerv"));
    sGetError = reinterpret_cast<GetErrorProc>(
      TGLGetProcAddress(&sCurrent, "glGetError"));
    sFinish = reinterpret_cast<FinishProc>(
      TGLGetProcAddress(&sCurrent, "glFinish"));
    sGetString = reinterpret_cast<GetStringProc>(
      TGLGetProcAddress(&sCurrent, "glGetString"));
#ifdef XP_MORPHOS
    sGenTextures = reinterpret_cast<GenTexturesProc>(
      TGLGetProcAddress(&sCurrent, "glGenTextures"));
    sDeleteTextures = reinterpret_cast<DeleteTexturesProc>(
      TGLGetProcAddress(&sCurrent, "glDeleteTextures"));
    sBindTexture = reinterpret_cast<BindTextureProc>(
      TGLGetProcAddress(&sCurrent, "glBindTexture"));
    sActiveTexture = reinterpret_cast<ActiveTextureProc>(
      TGLGetProcAddress(&sCurrent, "glActiveTexture"));
    if (!sActiveTexture) {
      sActiveTexture = reinterpret_cast<ActiveTextureProc>(
        TGLGetProcAddress(&sCurrent, "glActiveTextureARB"));
    }
    sTexParameteri = reinterpret_cast<TexParameteriProc>(
      TGLGetProcAddress(&sCurrent, "glTexParameteri"));
    sBindFramebuffer = reinterpret_cast<BindFramebufferProc>(
      TGLGetProcAddress(&sCurrent, "glBindFramebuffer"));
    if (!sBindFramebuffer) {
      sBindFramebuffer = reinterpret_cast<BindFramebufferProc>(
        TGLGetProcAddress(&sCurrent, "glBindFramebufferEXT"));
    }
    sCopyTexImage2D = reinterpret_cast<CopyTexImage2DProc>(
      TGLGetProcAddress(&sCurrent, "glCopyTexImage2D"));
#endif
  }
  return sGetString && sGetIntegerv && sGetError && sFinish;
}

static uint64_t
QueryMonitorVramBytes(struct Screen* aScreen)
{
  if (!aScreen) {
    return 0;
  }
  ULONG mon = 0;
  if (!GetAttr(SA_MonitorObject, aScreen, &mon) || !mon) {
    return 0;
  }
  ULONG vram = 0;
  if (!GetAttr(MA_MemorySize, reinterpret_cast<APTR>(mon), &vram)) {
    return 0;
  }
  return static_cast<uint64_t>(vram);
}

static void
ComputeResourceCacheLimits(uint64_t aVramBytes, int* aMaxResources,
                           size_t* aMaxBytes)
{
  const size_t kMiB = 1024u * 1024u;
  int maxResources = 1024;
  size_t maxBytes = 16u * kMiB;

  if (aVramBytes > 0 && aVramBytes <= 32ULL * kMiB) {
    maxResources = 256;
    maxBytes = 6u * kMiB;
  } else if (aVramBytes > 0 && aVramBytes <= 64ULL * kMiB) {
    maxResources = 512;
    maxBytes = 12u * kMiB;
  } else if (aVramBytes > 0 && aVramBytes <= 128ULL * kMiB) {
    maxResources = 1024;
    maxBytes = 16u * kMiB;
  } else if (aVramBytes > 128ULL * kMiB) {
    maxResources = 4096;
    maxBytes = 48u * kMiB;
  }

  const char* overrideEnv = getenv("MOZ_MORPHOS_GPU_CACHE_MB");
  if (overrideEnv && *overrideEnv) {
    char* end = nullptr;
    long mb = strtol(overrideEnv, &end, 10);
    while (end && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')) {
      ++end;
    }
    if (end && *end == '\0' && mb > 0) {
      if (mb < 4) {
        mb = 4;
      } else if (mb > 256) {
        mb = 256;
      }
      maxBytes = static_cast<size_t>(mb) * kMiB;
      maxResources = (mb <= 6) ? 256 : (mb <= 12) ? 512 : (mb <= 16) ? 1024 : 4096;
    }
  }

  *aMaxResources = maxResources;
  *aMaxBytes = maxBytes;
}

WindowGPU::WindowGPU(const void* aOwner)
  : mOwner(aOwner)
  , mNext(nullptr)
  , mBitMap(nullptr)
  , mWidth(0)
  , mHeight(0)
  , mGL(nullptr)
  , mInitialized(false)
  , mGrContext(nullptr)
#ifdef XP_MORPHOS
  , mVramTex{}
  , mMaxVramTexSlots(kVramTexSlots)
  , mVramTexTick(0)
#endif
{
}

WindowGPU*
WindowGPU::Create(struct Screen* aScreen, int32_t aWidth, int32_t aHeight,
                  const void* aOwner, RefPtr<DrawTarget>* aTarget)
{
  // The pref/env gate; admission self-tests below still decide. Cached for the
  // process, so a change of either needs a restart.
  if (!gfxPlatform::MorphOSGPUAccelerationEnabled() ||
      !aOwner || (sLive && sLive->mOwner != aOwner)) {
    return nullptr;
  }

  GLContext* previous = sCurrent;
  WindowGPU* gpu = new WindowGPU(aOwner);
  const char* failure = gpu->Init(aScreen, aWidth, aHeight, aTarget);
  if (failure) {
    delete gpu;
    gpu = nullptr;
  } else {
    gpu->mNext = sLive;
    sLive = gpu;
    sLoggedFailure = nullptr;
  }
  // Until the caller adopts this surface it still releases the previous one's
  // layers, so their context stays current.
  sCurrent = previous ? previous : gpu ? gpu->mGL : nullptr;

  if (failure ? failure != sLoggedFailure : !sLoggedSuccess) {
    if (failure) {
      sLoggedFailure = failure;
    } else {
      sLoggedSuccess = true;
    }
    MorphOSTraceFile(kLog, "skia-gpu: %s %dx%d", failure ? failure : "on, window paints on the GPU",
                 (int)aWidth, (int)aHeight);
  }
  return gpu;
}

const char*
WindowGPU::Init(struct Screen* aScreen, int32_t aWidth, int32_t aHeight,
                RefPtr<DrawTarget>* aTarget)
{
  // GL requires GL_MAX_VIEWPORT_DIMS to cover the display, so a target no
  // larger than the screen is drawable even where that query is missing.
  // Below 4 pixels the self-test has no distinct samples.
  if (!aScreen || !aScreen->RastPort.BitMap || aWidth < 4 || aHeight < 4 ||
      aWidth > aScreen->Width || aHeight > aScreen->Height) {
    return "off: window size";
  }

  const uint64_t vramBytes = QueryMonitorVramBytes(aScreen);
  if (vramBytes > 0 && vramBytes <= 32ULL * 1024u * 1024u &&
      uint64_t(aWidth) * uint64_t(aHeight) * 4u > 4ULL * 1024u * 1024u) {
    return "off: window exceeds 32MB VRAM budget";
  }
#ifdef XP_MORPHOS
  mMaxVramTexSlots = (vramBytes > 0 && vramBytes <= 32ULL * 1024u * 1024u) ? 1
                   : (vramBytes > 0 && vramBytes <= 64ULL * 1024u * 1024u) ? 2
                   : kVramTexSlots;
#endif

  if (!sTinyGLBase) {
    struct Library* base = OpenLibrary((CONST_STRPTR)"tinygl.library", 53);
    // 53.11: tag-based GLAInitializeContext and context version 3.
    if (base && base->lib_Version == 53 && base->lib_Revision < 11) {
      CloseLibrary(base);
      base = nullptr;
    }
    if (!base) {
      return "off: tinygl.library 53.11 not available";
    }
    // Stays open until Shutdown(): resolved entry points live in the library.
    sTinyGLBase = base;
  }

  // Documented flags only; a 32-bit friend of the screen, like Wayfarer's.
  mBitMap = AllocBitMap(aWidth, aHeight, 32,
                        BMF_DISPLAYABLE | BMF_MINPLANES | BMF_CLEAR,
                        aScreen->RastPort.BitMap);
  if (!mBitMap || !GetCyberMapAttr(mBitMap, CYBRMATTR_ISCYBERGFX) ||
      GetCyberMapAttr(mBitMap, CYBRMATTR_BPPIX) != 4) {
    return "off: no 32-bit displayable bitmap";
  }
  mWidth = aWidth;
  mHeight = aHeight;

  mGL = GLInit();
  if (!mGL) {
    return "off: GLInit failed";
  }
  TGLSetContextVersion(mGL, TGL_CONTEXT_VERSION_53_11);
  // fForceSWPathMasks disables hardware stencil paths, and Skia 2D does not
  // use a depth buffer; omit both to save VRAM on 64-128 MiB Radeon cards.
  struct TagItem tags[] = {
    { TGL_CONTEXT_BITMAP, (IPTR)mBitMap },
    { TGL_CONTEXT_NODEPTH, 1 },
    { TAG_DONE, 0 }
  };
  mInitialized = GLAInitializeContext(mGL, tags) != 0;
  if (!mInitialized) {
    return "off: no TinyGL context for the bitmap";
  }

  sCurrent = mGL;
  if (!ResolveBasics()) {
    return "off: TGLGetProcAddress failed";
  }
  // The R300 driver covers R300-R500; any other answer is a software
  // rasterizer and would only make painting slower.  The GL string belongs to
  // the context and is invalid once another window creates its own, so copy it
  // now: the admission log is written after that can have happened.
  static char sRenderer[128];
  const char* rendererRaw = reinterpret_cast<const char*>(sGetString(GL_RENDERER));
  if (rendererRaw) {
    size_t n = 0;
    while (n + 1 < sizeof(sRenderer) && rendererRaw[n]) {
      sRenderer[n] = rendererRaw[n];
      ++n;
    }
    sRenderer[n] = '\0';
  } else {
    sRenderer[0] = '\0';
  }
  const char* renderer = rendererRaw ? sRenderer : nullptr;
  if (!renderer || !strstr(renderer, "R300")) {
    return "off: renderer is not the R300 driver";
  }

  sGetError();
  GLint dims[2] = { 0, 0 };
  sGetIntegerv(GL_MAX_VIEWPORT_DIMS, dims);
  if (sGetError() == GL_NO_ERROR && (dims[0] < aWidth || dims[1] < aHeight)) {
    return "off: larger than GL_MAX_VIEWPORT_DIMS";
  }

  if (!sInterface) {
    int major = 0, minor = 0;
    const char* version = reinterpret_cast<const char*>(sGetString(GL_VERSION));
    const char* glsl =
      reinterpret_cast<const char*>(sGetString(GL_SHADING_LANGUAGE_VERSION));
    sNormalizeVersion =
      version && sscanf(version, "%d.%d", &major, &minor) == 2 && major < 2 &&
      glsl && sscanf(glsl, "%d.%d", &major, &minor) == 2 &&
      (major > 1 || minor >= 10);
    // Decides how Skia flips gl_FragCoord for the bottom-left window target:
    // TinyGL's layout(origin_upper_left), or RTHeight - gl_FragCoord.y.
    const char* extensions =
      reinterpret_cast<const char*>(sGetString(GL_EXTENSIONS));
    MorphOSTraceFile(kLog, "skia-gpu: GL_ARB_fragment_coord_conventions %s",
                     extensions && strstr(extensions, "GL_ARB_fragment_coord_conventions")
                       ? "advertised" : "absent");
    sInterface = GrGLAssembleInterface(nullptr, GetProcForSkia);
    if (!sInterface) {
      return "off: Skia rejected the TinyGL interface";
    }
  }
  // TinyGL 53.11 rejects GL_MAX_RENDERBUFFER_SIZE (and GL_MAX_VIEWPORT_DIMS)
  // with GL_INVALID_ENUM on R300 and X1950 alike. The query stays raw; when it
  // fails, Skia gets a bound this process has actually drawn at.
  GLint renderbufferMax = 0;
  sGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &renderbufferMax);
  const GLenum renderbufferError = sGetError();
  const bool queried = renderbufferError == GL_NO_ERROR && renderbufferMax > 0;
  // The real bound when the render-target query is rejected: texture and
  // renderbuffer limits are the same object on this driver.
  GLint textureMax = 0;
  sGetIntegerv(GL_MAX_TEXTURE_SIZE, &textureMax);
  if (sGetError() != GL_NO_ERROR || textureMax <= 0) {
    textureMax = 0;
  }
  const int needed = std::max(aWidth, aHeight);
  GLint stencilBits = 0;
  sGetIntegerv(GL_STENCIL_BITS, &stencilBits);
  if (sGetError() != GL_NO_ERROR || stencilBits < 0) {
    stencilBits = 0;
  }

  GrContextOptions options;
  // glClear into a framebuffer object writes nothing on TinyGL 53.11.
  options.fUseDrawInsteadOfClear = true;
  // QEMU captured TinyGL 53.11 FBO stencil draws at ZB_DEPTHOFFSET 0,
  // overlapping the front buffer. CPU masks avoid those stencil draws.
  options.fForceSWPathMasks = true;
  // Keep those masks: GrSoftwarePathRenderer then stores the mask of an
  // anti-aliased, axis-aligned, more than half visible shape as a unique-keyed
  // exact-fit A8 texture and finds it again by path data (up to 10 verbs, so a
  // cubic rounded rect) instead of rasterising and uploading it every paint.
  // Default on; MOZ_MORPHOS_PATHMASKCACHE=0 turns it off for an A/B.
  static const bool sPathMaskCache = [] {
    return !MorphOSEnvValueIsZero(getenv("MOZ_MORPHOS_PATHMASKCACHE"));
  }();
  options.fAllowPathMaskCaching = sPathMaskCache;
  // TinyGL 53.11 draws fragment-position programs wrongly once they are
  // reused after a viewport size change (captured-shader replay, run4).
  options.fKeyProgramsByRenderTargetSize = true;
  // TinyGL 53.11 FBOs give gl_FragCoord.y from the other edge (QEMU raw
  // replay run5); the retained-size image gate below fails closed otherwise.
  options.fFBOFragCoordTopLeft = true;
  // FBO scissors use the opposite edge too (scissor-origin-probe, QEMU/X1950).
  options.fFBOScissorTopLeft = true;
  // Bilinear 1:1 copies shift edges on X5000/X1950 (retained-composite-edge-probe).
  options.fNearestForIntegerTranslate = true;
  // Skia's BGRA pixels here are native ARGB words (PCU probe run2).
  options.fUseBGRA8888NativeWords = true;
  // GL_UNSIGNED_SHORT vertex attributes read back wrong; glyph atlas
  // coordinates go as floats (glyph-attribute-probe run1).
  options.fFloatGlyphTexCoords = true;
  if (!queried) {
    options.fMaxRenderTargetSizeFallback = std::max(needed, sTestedTargetSize);
  }
  mGrContext = GrContext::Create(kOpenGL_GrBackend,
                                 reinterpret_cast<GrBackendContext>(sInterface),
                                 options);
  if (!mGrContext) {
    return "off: GrContext::Create failed";
  }

  int cacheMaxResources = 0;
  size_t cacheMaxBytes = 0;
  ComputeResourceCacheLimits(vramBytes, &cacheMaxResources, &cacheMaxBytes);
  mGrContext->setResourceCacheLimits(cacheMaxResources, cacheMaxBytes);

  // Retained layer buffers must be GPU render targets as well; CPU buffers
  // would be uploaded whole after every change.
  const int maxTarget = mGrContext->caps()->maxRenderTargetSize();
  if (maxTarget < needed ||
      !mGrContext->caps()->isConfigRenderable(kBGRA_8888_GrPixelConfig, false)) {
    static const char kNoTargets[] = "off: no GPU render targets of window size";
    if (sLoggedFailure != kNoTargets) {
      MorphOSTraceFile(kLog, "skia-gpu: maxRenderTargetSize=%d", maxTarget);
    }
    return kNoTargets;
  }
  if (needed > sTestedTargetSize) {
    // Layer buffers are BGRA textures in framebuffer objects.
    if (!DrawsCorrectly(SkSurface::MakeRenderTarget(mGrContext, SkBudgeted::kNo,
          SkImageInfo::Make(needed, needed, kBGRA_8888_SkColorType,
                            kPremul_SkAlphaType)).get())) {
      return "off: render target self-test failed";
    }
    mGrContext->freeGpuResources();
    sTestedTargetSize = needed;
  }

  GrBackendRenderTargetDesc desc;
  desc.fWidth = aWidth;
  desc.fHeight = aHeight;
  desc.fConfig = kRGBA_8888_GrPixelConfig;
  desc.fOrigin = kBottomLeft_GrSurfaceOrigin;
  desc.fSampleCnt = 0;
  desc.fStencilBits = stencilBits;
  desc.fRenderTargetHandle = 0;  // default framebuffer = mBitMap
  if (!sWindowTested) {
    sk_sp<SkSurface> window =
      SkSurface::MakeFromBackendRenderTarget(mGrContext, desc, nullptr);
    if (!DrawsCorrectly(window.get())) {
      static const char kWindowFailed[] = "off: window framebuffer self-test failed";
      if (sLoggedFailure != kWindowFailed) {
        GLint viewport[4] = { 0, 0, 0, 0 };
        sGetIntegerv(GL_VIEWPORT, viewport);
        const GLenum error = sGetError();
        // The y-flip height Skia's bound program actually holds (expect 700.0f
        // = 442f0000 for a 700-row window); -1 when not found.
        typedef GLint (*LocationProc)(GLuint, const GLchar*);
        typedef void (*UniformfvProc)(GLuint, GLint, GLfloat*);
        LocationProc location = reinterpret_cast<LocationProc>(
          TGLGetProcAddress(&sCurrent, "glGetUniformLocation"));
        UniformfvProc uniformfv = reinterpret_cast<UniformfvProc>(
          TGLGetProcAddress(&sCurrent, "glGetUniformfv"));
        GLint program = 0, at = -1;
        GLfloat height = 0;
        uint32_t bits = 0;
        sGetIntegerv(GL_CURRENT_PROGRAM, &program);
        if (program > 0 && location && uniformfv &&
            (at = location(program, "uRTHeight")) >= 0) {
          uniformfv(program, at, &height);
          memcpy(&bits, &height, 4);
        }
        const GLenum uniformError = sGetError();
        MorphOSTraceFile(kLog, "skia-gpu: window GL_VIEWPORT %d,%d %dx%d error %#x, "
                         "bitmap %ux%u, program %d uRTHeight@%d=%08x error %#x",
                         (int)viewport[0], (int)viewport[1],
                         (int)viewport[2], (int)viewport[3], (unsigned)error,
                         (unsigned)GetCyberMapAttr(mBitMap, CYBRMATTR_WIDTH),
                         (unsigned)GetCyberMapAttr(mBitMap, CYBRMATTR_HEIGHT),
                         (int)program, (int)at, (unsigned)bits, (unsigned)uniformError);
      }
      return kWindowFailed;
    }
    // Page images reach the GPU as uploaded CPU pixels (native ARGB words,
    // this port's kN32); the gate above uploads none. Premultiplied words.
    static const uint32_t kWords[4] = { 0xff123456, 0xffe19b37, 0x80123456, 0 };
    sk_sp<SkImage> canary =
      SkImage::MakeRasterCopy(SkPixmap(SkImageInfo::MakeN32Premul(2, 2), kWords, 8));
    if (!canary) {
      return "off: CPU colour texture self-test failed";
    }
    SkPaint src;
    src.setBlendMode(SkBlendMode::kSrc);
    window->getCanvas()->drawImage(canary, 0, 0, &src);
    for (int i = 0; i < 4; ++i) {
      if (!PixelIs(window->getCanvas(), i % 2, i / 2, kWords[i])) {
        return "off: CPU colour texture self-test failed";
      }
    }
    if (aWidth >= 128 && aHeight >= 208) {  // smaller windows cannot hold the samples
      if (!ImageThroughMask(window->getCanvas(), false)) {
        return "off: image shader self-test failed";
      }
      if (!ImageThroughMask(window->getCanvas(), true)) {
        return "off: image through clip mask self-test failed";
      }
      if (!PaddedRowsUpload(window->getCanvas(), false, false)) {
        return "off: padded-row colour upload self-test failed";
      }
      if (!PaddedRowsUpload(window->getCanvas(), false, true)) {
        return "off: padded-row colour sub-image upload self-test failed";
      }
      if (!PaddedRowsUpload(window->getCanvas(), true, false)) {
        return "off: padded-row A8 upload self-test failed";
      }
      if (!PaddedRowsUpload(window->getCanvas(), true, true)) {
        return "off: padded-row A8 sub-image upload self-test failed";
      }
    }
    window->getCanvas()->clear(SK_ColorTRANSPARENT);
    window->getCanvas()->flush();
    if (!PixelIs(window->getCanvas(), 0, 0, SK_ColorTRANSPARENT)) {
      return "off: window clear self-test failed";
    }
    sWindowTested = true;
  }
  // Page canvases are drawn into retained BGRA buffers of window width by
  // window height less chrome, made as DrawTargetSkia::InitWithGrContext
  // makes them; verified once on the first full-size window.
  const int32_t pageHeight = aHeight - 97;
  if (!sRetainedTested && aWidth >= 128 && pageHeight >= 208) {
    {
      sk_sp<SkSurface> page = SkSurface::MakeRenderTarget(mGrContext, SkBudgeted::kYes,
        SkImageInfo::Make(aWidth, pageHeight, kBGRA_8888_SkColorType, kPremul_SkAlphaType));
      if (!page) {
        return "off: retained-size render target could not be made";
      }
      if (!ImageThroughMask(page->getCanvas(), false)) {
        return "off: retained image shader self-test failed";
      }
      if (!ImageThroughMask(page->getCanvas(), true)) {
        return "off: retained image through clip mask self-test failed";
      }
      // A partial clear as DrawTargetSkia::ClearRect makes it: an AA rect clip
      // that reduces to a GL scissor, near the top so a mirrored one misses.
      SkCanvas* canvas = page->getCanvas();
      canvas->clear(SK_ColorRED);
      canvas->save();
      canvas->clipRect(SkRect::MakeXYWH(48, 16, 32, 32), SkCanvas::kIntersect_Op, true);
      canvas->clear(SK_ColorGREEN);
      canvas->restore();
      if (!PixelIs(canvas, 64, 32, SK_ColorGREEN) ||
          !PixelIs(canvas, 64, pageHeight - 33, SK_ColorRED) ||
          !PixelIs(canvas, 16, 32, SK_ColorRED)) {
        return "off: retained partial clear self-test failed";
      }
      // The scroll keep-area copy fails closed on its own: a wrong pixel keeps
      // RotatedBuffer on the full repaint and the GPU lane stays on.
      sk_sp<SkSurface> scratch;
      const bool copies = CopyRectMoves(mGrContext, page.get(), scratch);
      DrawTargetSkia::SetGPUCopyRectSelfTest(copies);
      if (!sLoggedCopyRect[copies]) {
        sLoggedCopyRect[copies] = true;
        if (copies) {
          MorphOSTraceFile(kLog, "skia-gpu: gpu copyrect self-test passed %dx%d, scroll copy %s "
                           "(MOZ_MORPHOS_GPUCOPYRECT)", (int)aWidth, (int)pageHeight,
                           DrawTargetSkia::GPUCopyRectRequested() ? "on" : "off");
        } else {
          MorphOSTraceFile(kLog, "skia-gpu: off: gpu copyrect self-test failed %dx%d, scroll "
                           "repaints", (int)aWidth, (int)pageHeight);
        }
      }
    }
    // Release self-test FBOs before normal browsing starts.
    mGrContext->freeGpuResources();
    sRetainedTested = true;
  }
  RefPtr<DrawTargetSkia> dt = new DrawTargetSkia();
  if (!dt->InitWithBackendRenderTarget(mGrContext, desc)) {
    return "off: Skia could not wrap the bitmap framebuffer";
  }
  *aTarget = dt.forget();
  if (!sLoggedSuccess) {
    MorphOSTraceFile(kLog, "skia-gpu: complex paths and clips use CPU masks");
    MorphOSTraceFile(kLog, "skia-gpu: path mask cache %s (MOZ_MORPHOS_PATHMASKCACHE)",
                     sPathMaskCache ? "on" : "off");
    MorphOSTraceFile(kLog, "skia-gpu: renderer=\"%.64s\" stencil=%d "
                     "vram=%uMB cache=%uMB "
                     "maxRenderTargetSize=%d (GL_MAX_RENDERBUFFER_SIZE %s %d, "
                     "error %#x; GL_MAX_TEXTURE_SIZE %d)", renderer, (int)stencilBits,
                     (unsigned)(vramBytes / (1024 * 1024)),
                     (unsigned)(cacheMaxBytes / (1024 * 1024)),
                     maxTarget, queried ? "queried" : "unsupported; drew at",
                     queried ? (int)renderbufferMax : sTestedTargetSize,
                     (unsigned)renderbufferError, (int)textureMax);
  }
  return nullptr;
}

WindowGPU::~WindowGPU()
{
  for (WindowGPU** link = &sLive; *link; link = &(*link)->mNext) {
    if (*link == this) {
      *link = mNext;
      break;
    }
  }
  if (mGL) {
    sCurrent = mGL;
    if (mGrContext) {
      // Frees this context's GL objects now; Skia objects that outlive it
      // (layer buffers, snapshots) then release without any GL call.
      mGrContext->releaseResourcesAndAbandonContext();
      mGrContext->unref();
    }
#ifdef XP_MORPHOS
    if (mInitialized && sDeleteTextures) {
      for (int i = 0; i < mMaxVramTexSlots; ++i) {
        if (mVramTex[i].tex) {
          sDeleteTextures(1, &mVramTex[i].tex);
          mVramTex[i].tex = 0;
        }
      }
    }
#endif
    if (mInitialized) {
      if (sFinish) {
        sFinish();
      }
      GLADestroyContext(mGL);
    }
    GLClose(mGL);
  }
  if (mBitMap) {
    WaitBlit();
    FreeBitMap(mBitMap);
  }
  sCurrent = sLive ? sLive->mGL : nullptr;
}

/* static */ void
WindowGPU::Shutdown()
{
  if (sLive) {
    return;
  }
  sCurrent = nullptr;
  if (sInterface) {
    sInterface->unref();
    sInterface = nullptr;
  }
  sGetString = nullptr;
  sGetIntegerv = nullptr;
  sGetError = nullptr;
  sFinish = nullptr;
#ifdef XP_MORPHOS
  sGenTextures = nullptr;
  sDeleteTextures = nullptr;
  sBindTexture = nullptr;
  sActiveTexture = nullptr;
  sTexParameteri = nullptr;
  sBindFramebuffer = nullptr;
  sCopyTexImage2D = nullptr;
#endif
  if (sTinyGLBase) {
    CloseLibrary(sTinyGLBase);
    sTinyGLBase = nullptr;
  }
}

void
WindowGPU::MakeCurrent()
{
  sCurrent = mGL;
}

void
WindowGPU::Finish()
{
  // GL ordering ends at glFinish; graphics.library's blit is a different
  // queue, so WaitBlit would not cover the 3D engine.
  sCurrent = mGL;
#ifdef XP_MORPHOS
  if (mGrContext && !mGrContext->abandoned()) {
    for (int i = 0; i < mMaxVramTexSlots; ++i) {
      if (mVramTex[i].pendingFlush) {
        mGrContext->flush();
        sCurrent = mGL;
        break;
      }
    }
  }
#endif
  sFinish();
#ifdef XP_MORPHOS
  for (int i = 0; i < mMaxVramTexSlots; ++i) {
    mVramTex[i].pendingFlush = false;
  }
#endif
}

void
WindowGPU::FreeGpuResources()
{
  if (!mGrContext || !mGL || mGrContext->abandoned()) {
    return;
  }
  GLContext* previous = sCurrent;
  sCurrent = mGL;
  mGrContext->freeGpuResources();
#ifdef XP_MORPHOS
  if (mInitialized && sDeleteTextures) {
    bool deletedAny = false;
    for (int i = 0; i < mMaxVramTexSlots; ++i) {
      if (mVramTex[i].tex && !mVramTex[i].pendingFlush) {
        sDeleteTextures(1, &mVramTex[i].tex);
        mVramTex[i] = {};
        deletedAny = true;
      }
    }
    if (deletedAny) {
      mGrContext->resetContext(kTextureBinding_GrGLBackendState);
    }
  }
#endif
  sCurrent = previous;
}

#ifdef XP_MORPHOS
static bool
HaveVramCopyProcs()
{
  return sGenTextures && sDeleteTextures && sBindTexture && sActiveTexture &&
         sTexParameteri && sBindFramebuffer && sCopyTexImage2D && sGetError &&
         sFinish;
}

WindowGPU*
WindowGPU::FindForDrawTarget(gfx::DrawTarget* aDT)
{
  if (!aDT || aDT->IsRecording() || aDT->IsDualDrawTarget() ||
      aDT->IsTiledDrawTarget() ||
      aDT->GetBackendType() != gfx::BackendType::SKIA ||
      aDT->GetType() != gfx::DrawTargetType::HARDWARE_RASTER) {
    return nullptr;
  }
  GrContext* dtGr = static_cast<gfx::DrawTargetSkia*>(aDT)->GetGrContext();
  if (!dtGr) {
    return nullptr;
  }
  for (WindowGPU* gpu = sLive; gpu; gpu = gpu->mNext) {
    if (gpu->mGrContext == dtGr && !gpu->mGrContext->abandoned() &&
        gpu->mGL && gpu->mInitialized && gpu->mWidth > 0 && gpu->mHeight > 0) {
      return gpu;
    }
  }
  return nullptr;
}

bool
MorphOSGetSkiaGPUMaxBitMapSize(gfx::DrawTarget* aDT,
                               int32_t* aOutW, int32_t* aOutH)
{
  if (sVramCopyDisabled || !aOutW || !aOutH || !HaveVramCopyProcs()) {
    return false;
  }
  WindowGPU* gpu = WindowGPU::FindForDrawTarget(aDT);
  if (!gpu) {
    return false;
  }
  *aOutW = gpu->mWidth;
  *aOutH = gpu->mHeight;
  return true;
}

already_AddRefed<gfx::SourceSurface>
MorphOSImportBitMapToSkiaGPU(gfx::DrawTarget* aDT, struct BitMap* aBitMap,
                             int32_t aWidth, int32_t aHeight, bool aHasAlpha)
{
  if (sVramCopyDisabled || !aBitMap || aWidth <= 0 || aHeight <= 0 ||
      (aWidth & 3) != 0 || !HaveVramCopyProcs()) {
    return nullptr;
  }
  WindowGPU* gpu = WindowGPU::FindForDrawTarget(aDT);
  if (!gpu || aWidth > gpu->mWidth || aHeight > gpu->mHeight) {
    return nullptr;
  }
  const int maxSlots = gpu->mMaxVramTexSlots;
  if (maxSlots <= 0) {
    return nullptr;
  }

  gpu->MakeCurrent();
  auto flushSlots = [&]() {
    gpu->mGrContext->flush();
    gpu->MakeCurrent();
    sFinish();
    for (int i = 0; i < maxSlots; ++i) {
      gpu->mVramTex[i].pendingFlush = false;
    }
  };

  // Reuse a non-pending same-size slot to avoid TinyGL's fresh-texture
  // allocation overhead; prefer an empty slot before flushing a pending one so
  // multi-canvas pages avoid mid-frame flushes.
  WindowGPU::VramTexSlot* slot = nullptr;
  for (int i = 0; i < maxSlots; ++i) {
    WindowGPU::VramTexSlot& s = gpu->mVramTex[i];
    if (s.tex && s.key == aBitMap && s.width == aWidth && s.height == aHeight &&
        !s.pendingFlush) {
      slot = &s;
      break;
    }
  }
  if (!slot) {
    for (int i = 0; i < maxSlots; ++i) {
      WindowGPU::VramTexSlot& s = gpu->mVramTex[i];
      if (s.tex && s.width == aWidth && s.height == aHeight && !s.pendingFlush) {
        slot = &s;
        break;
      }
    }
  }
  if (!slot) {
    for (int i = 0; i < maxSlots; ++i) {
      if (!gpu->mVramTex[i].tex) {
        slot = &gpu->mVramTex[i];
        break;
      }
    }
  }
  if (!slot) {
    for (int i = 0; i < maxSlots; ++i) {
      WindowGPU::VramTexSlot& s = gpu->mVramTex[i];
      if (s.tex && s.width == aWidth && s.height == aHeight && s.pendingFlush) {
        if (!slot || s.key == aBitMap) {
          slot = &s;
          if (s.key == aBitMap) {
            break;
          }
        }
      }
    }
    if (slot) {
      flushSlots();
    }
  }
  bool deletedOldTex = false;
  if (!slot) {
    for (int i = 0; i < maxSlots; ++i) {
      WindowGPU::VramTexSlot& s = gpu->mVramTex[i];
      if (!s.pendingFlush && (!slot || s.lastUse < slot->lastUse)) {
        slot = &s;
      }
    }
    if (!slot) {
      flushSlots();
      slot = &gpu->mVramTex[0];
      for (int i = 1; i < maxSlots; ++i) {
        if (gpu->mVramTex[i].lastUse < slot->lastUse) {
          slot = &gpu->mVramTex[i];
        }
      }
    }
    if (slot->tex) {
      sDeleteTextures(1, &slot->tex);
      slot->tex = 0;
      slot->width = 0;
      slot->height = 0;
      slot->key = nullptr;
      deletedOldTex = true;
    }
  }

  for (int i = 0; i < 16 && sGetError() != GL_NO_ERROR; ++i) {
  }

  bool created = false;
  if (!slot->tex) {
    GLuint newTex = 0;
    sGenTextures(1, &newTex);
    if (!newTex) {
      if (deletedOldTex) {
        gpu->mGrContext->resetContext(kTextureBinding_GrGLBackendState);
      }
      return nullptr;
    }
    slot->tex = newTex;
    created = true;
  }
  sBindFramebuffer(GL_FRAMEBUFFER, 0);
  sActiveTexture(GL_TEXTURE0);
  sBindTexture(GL_TEXTURE_2D, slot->tex);
  if (created) {
    sTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    sTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    sTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    sTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }
  GLASetAttr(gpu->mGL, GLA_EXTERNAL_READBUFFER_BITMAP,
             static_cast<unsigned int>(reinterpret_cast<IPTR>(aBitMap)));
  // TinyGL glCopyTexSubImage2D ignores GLA_EXTERNAL_READBUFFER_BITMAP;
  // glCopyTexImage2D honors it while reusing the pooled texture object.
  sCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, aWidth, aHeight, 0);
  // Complete the VRAM read before clearing GLA_EXTERNAL_READBUFFER_BITMAP.
  sFinish();
  GLASetAttr(gpu->mGL, GLA_EXTERNAL_READBUFFER_BITMAP, 0);
  const GLenum err = sGetError();
  gpu->mGrContext->resetContext(kRenderTarget_GrGLBackendState |
                                kTextureBinding_GrGLBackendState);
  if (err != GL_NO_ERROR) {
    sDeleteTextures(1, &slot->tex);
    *slot = {};
    sVramCopyDisabled = true;
    MorphOSTraceFile(kLog, "skia-gpu: vram-present glCopyTexImage2D failed "
                     "(%dx%d, err=%#x), disabling VRAM WebGL import",
                     (int)aWidth, (int)aHeight, (unsigned)err);
    return nullptr;
  }

  slot->key = aBitMap;
  slot->width = aWidth;
  slot->height = aHeight;
  slot->lastUse = ++gpu->mVramTexTick;
  slot->pendingFlush = true;

  GrBackendTextureDesc desc;
  desc.fFlags = kNone_GrBackendTextureFlag;
  desc.fOrigin = kBottomLeft_GrSurfaceOrigin;
  desc.fWidth = aWidth;
  desc.fHeight = aHeight;
  desc.fConfig = kRGBA_8888_GrPixelConfig;
  desc.fSampleCnt = 0;
  GrGLTextureInfo texInfo;
  texInfo.fTarget = GL_TEXTURE_2D;
  texInfo.fID = slot->tex;
  desc.fTextureHandle = reinterpret_cast<GrBackendObject>(&texInfo);

  sk_sp<SkImage> img = SkImage::MakeFromTexture(
    gpu->mGrContext, desc,
    aHasAlpha ? kPremul_SkAlphaType : kOpaque_SkAlphaType);
  if (!img) {
    slot->pendingFlush = false;
    return nullptr;
  }

  RefPtr<gfx::SourceSurfaceSkia> surf = new gfx::SourceSurfaceSkia();
  if (!surf->InitFromImage(std::move(img),
                           aHasAlpha ? gfx::SurfaceFormat::B8G8R8A8
                                     : gfx::SurfaceFormat::B8G8R8X8)) {
    slot->pendingFlush = false;
    return nullptr;
  }
  return surf.forget();
}
#endif

} // namespace widget
} // namespace mozilla
