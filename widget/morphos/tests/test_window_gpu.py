#!/usr/bin/env python3
"""Compile the actual WindowGPUMorphOS.cpp against TinyGL/Skia/SDK doubles.

Checks the pref/env gate, the one-owner rule, which context the GL entry points
see, failure cleanup and teardown order. Not a driver, GPU or pixel test.
"""

from pathlib import Path
import os
import re
import resource
import subprocess
import tempfile

here = Path(__file__).resolve().parent
engine = here.parents[2]
strip = lambda s: re.sub(r"^#include[^\n]*\n", "", s, flags=re.M)
header = strip((here.parent / "WindowGPUMorphOS.h").read_text())
source = strip((here.parent / "WindowGPUMorphOS.cpp").read_text())


def body(text, signature):
    """The shipped definition from its signature through the closing brace."""
    start = text.index(signature)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


prelude = r"""
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
static std::vector<std::string> events;
static std::vector<std::string> logLines;
static void MorphOSTraceFile(const char* file, const char* fmt, ...) {
  assert(!strcmp(file, "bluefox-gpu.log"));
  char line[224]; va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof(line), fmt, ap); va_end(ap);
  logLines.push_back(line);
}
// The gate itself is compiled from the shipped sources (appended after this
// prelude): the env trim, the pref/env rule and the gfxPlatform accessor. Only
// the profile is faked, with the same default the preference ships.
namespace mozilla {
struct Preferences {
  static bool GetBool(const char* aName, bool aDefault) {
    assert(!strcmp(aName, "morphos.gpu.acceleration"));
    const char* value = getenv("MOZ_TEST_GPU_PREF");
    return value ? value[0] == '1' : aDefault;
  }
};
}
struct gfxPlatform { static bool MorphOSGPUAccelerationEnabled(); };
int MorphOSGPULaneRequested(int aPrefEnabled, const char* aEnvValue);
static bool Logged(const char* text) {
  for (const auto& l : logLines) if (l.find(text) != std::string::npos) return true;
  return false;
}
typedef unsigned char GLubyte; typedef unsigned GLenum; typedef int GLint;
typedef unsigned GLuint; typedef char GLchar; typedef float GLfloat; typedef int GLsizei; typedef unsigned char GLboolean;
static GLint currentProgram = 7;  // the program bound at the failing readback
typedef const char* CONST_STRPTR; typedef unsigned long IPTR; typedef unsigned long ULONG; typedef void* APTR; typedef long GrBackendContext;
struct _GLContext { int id; };
typedef _GLContext GLContext;
struct Library { unsigned short lib_Version, lib_Revision; };
struct BitMap { int w, h; };
struct RastPort { struct BitMap* BitMap; };
struct Screen { struct RastPort RastPort; short Width, Height; };
struct TagItem { unsigned long ti_Tag; IPTR ti_Data; };
enum { GL_NO_ERROR=0, GL_INVALID_ENUM=0x500, GL_RENDERER=0x1F01, GL_VERSION=0x1F02, GL_MAX_RENDERBUFFER_SIZE=0x84E8, GL_EXTENSIONS=0x1F03,
       GL_SHADING_LANGUAGE_VERSION=0x8B8C, GL_MAX_VIEWPORT_DIMS=0x0D3A, GL_STENCIL_BITS=0x0D57,
       GL_MAX_TEXTURE_SIZE=0x0D33,
       TGL_CONTEXT_BITMAP=0x80000003, TGL_CONTEXT_STENCIL=0x80000004, TGL_CONTEXT_NODEPTH=0x80000005, TAG_DONE=0,
       SA_MonitorObject=0x80001001, MA_MemorySize=0x80002001,
       TGL_CONTEXT_VERSION_53_11=3, BMF_CLEAR=1, BMF_DISPLAYABLE=2, BMF_MINPLANES=16,
       CYBRMATTR_BPPIX=0x80000002, CYBRMATTR_ISCYBERGFX=0x80000008,
       CYBRMATTR_WIDTH=0x80000005, CYBRMATTR_HEIGHT=0x80000006, GL_VIEWPORT=0x0BA2, GL_CURRENT_PROGRAM=0x8B8D };
static int mockMonitorObj = 1;
static ULONG mockVramBytes = 128u * 1024u * 1024u;
static ULONG GetAttr(ULONG attrID, APTR obj, ULONG* storage) {
  if (!obj || !storage) return 0;
  if (attrID == SA_MonitorObject) {
    if (!mockVramBytes) return 0;
    *storage = reinterpret_cast<ULONG>(&mockMonitorObj);
    return 1;
  }
  if (attrID == MA_MemorySize) {
    assert(obj == &mockMonitorObj);
    *storage = mockVramBytes;
    return 1;
  }
  return 0;
}
static Library tinygl{53, 11};
static bool noLibrary, badRenderer;
static int partialClear, imageMissing, maskedImageEmpty, bgraUpload, dropForceSW, maskFail, windowMissesLastRow, stripedWindow, unsafeStencilDraws, brokenBelow = 1 << 30, rendererBufferMax, brokenPixels, brokenStencil, brokenClear, liveBitmaps, liveContexts, contextIds;
// The scroll copy: fboSampleBlank = a texture target drawn into another comes
// out transparent (the blank kept area); copyMirrored = its scissor counts
// from the other edge; failBudgetedAt = the n-th budgeted target (2 = the
// scratch) cannot be made; cowBroken = Skia's copy-on-write loses the old
// pixels. cowCount counts draws that found a snapshot held.
static int fboSampleBlank, copyMirrored, failBudgetedAt, budgetedTargets, snapshotFail, cowBroken, cowCount;
static std::vector<std::string> scratches;
static GLContext** slot;  // what TGLGetProcAddress's thunks read
static int Current() { return *slot ? (*slot)->id : 0; }
static int tinyglOpenCount, liveInterfaces;
static Library* OpenLibrary(CONST_STRPTR, int) {
  if (noLibrary) return nullptr;
  ++tinyglOpenCount;
  return &tinygl;
}
static void CloseLibrary(Library* lib) {
  assert(lib == &tinygl && tinyglOpenCount > 0);
  --tinyglOpenCount;
}
static BitMap* AllocBitMap(int w, int h, int, unsigned flags, BitMap* f) {
  assert(f && (flags & BMF_DISPLAYABLE)); ++liveBitmaps; return new BitMap{w, h};
}
static unsigned GetCyberMapAttr(BitMap* b, unsigned tag) {
  return tag == CYBRMATTR_BPPIX ? 4 : tag == CYBRMATTR_WIDTH ? b->w : tag == CYBRMATTR_HEIGHT ? b->h : 1;
}
static bool waited;
static void WaitBlit() { waited = true; }
static void FreeBitMap(BitMap* b) { assert(waited); waited = false; --liveBitmaps; delete b; events.push_back("free"); }
static GLContext* GLInit() { ++liveContexts; return new GLContext{++contextIds}; }
static void TGLSetContextVersion(GLContext*, unsigned v) { assert(v == 3); }
static int GLAInitializeContext(GLContext*, TagItem* t) { assert(t[0].ti_Tag == TGL_CONTEXT_BITMAP && t[0].ti_Data && t[1].ti_Tag == TGL_CONTEXT_NODEPTH && t[1].ti_Data == 1 && t[2].ti_Tag == TAG_DONE); return 1; }
static void GLADestroyContext(GLContext* c) { assert(Current() == c->id); events.push_back("destroy" + std::to_string(c->id)); }
static void GLClose(GLContext* c) { --liveContexts; delete c; }
static GLenum error;
static const GLubyte* glGetString(GLenum n) {
  assert(Current());
  const char* s = n == GL_RENDERER ? (badRenderer ? "Software" : "R300 TinyGL Driver by Mark Olsen")
                : n == GL_VERSION ? "1.2" : n == GL_SHADING_LANGUAGE_VERSION ? "1.20"
                : n == GL_EXTENSIONS ? "GL_EXT_framebuffer_object GL_ARB_fragment_coord_conventions" : "";
  return reinterpret_cast<const GLubyte*>(s);
}
static void glGetIntegerv(GLenum n, GLint* v) {
  assert(Current());
  // As measured on TinyGL 53.11: both limit queries fail with 0 + INVALID_ENUM.
  if (n == GL_VIEWPORT) { v[0] = 0; v[1] = 0; v[2] = 900; v[3] = 700; return; }
  if (n == GL_CURRENT_PROGRAM) { *v = currentProgram; return; }
  if (n == GL_MAX_TEXTURE_SIZE) { *v = 2048; return; }
  if (n == GL_MAX_VIEWPORT_DIMS || (n == GL_MAX_RENDERBUFFER_SIZE && !rendererBufferMax)) {
    *v = 0; error = GL_INVALID_ENUM;
  } else {
    *v = n == GL_MAX_RENDERBUFFER_SIZE ? rendererBufferMax : 8;
  }
}
static GLenum glGetError() { GLenum e = error; error = GL_NO_ERROR; return e; }
static void glFinish() { events.push_back("finish" + std::to_string(Current())); }
static int realCalls;
static const char kShader[] = "void main() { gl_FragColor = vec4(1.0); }";
static const GLint kShaderLength = sizeof(kShader) - 1;
static const GLfloat kVec4[4] = { 0.5f, -1.0f, 2.0f, 1.0f };
static const GLfloat kMat3[9] = { 16, 0, 0, 0, 8, 0, 48, 160, 1 };
static void realShaderSource(GLuint sh, GLsizei n, const GLchar* const* src, const GLint* len) {
  assert(sh == 11 && n == 1 && src[0] == kShader && len == &kShaderLength); ++realCalls;
}
static void* TGLGetProcAddress(GLContext** s, const char* name) {
  assert(!slot || slot == s); slot = s;
  if (!strcmp(name, "glGetString")) return (void*)glGetString;
  if (!strcmp(name, "glGetIntegerv")) return (void*)glGetIntegerv;
  if (!strcmp(name, "glGetError")) return (void*)glGetError;
  if (!strcmp(name, "glFinish")) return (void*)glFinish;
  // The real entry points the capture wraps; glUniform4f is missing on purpose.
  if (!strcmp(name, "glShaderSource")) return (void*)realShaderSource;
  if (!strcmp(name, "glAttachShader")) return (void*)+[](GLuint p, GLuint sh) { assert(p == 5 && sh == 11); ++realCalls; };
  if (!strcmp(name, "glUseProgram")) return (void*)+[](GLuint p) { assert(p == 5); ++realCalls; };
  if (!strcmp(name, "glUniform1f")) return (void*)+[](GLint at, GLfloat v) { assert(at == 2 && (v == 700.0f || v == 1.0f)); ++realCalls; };
  if (!strcmp(name, "glUniformMatrix3fv")) return (void*)+[](GLint at, GLsizei n, GLboolean t, const GLfloat* v) { assert(at == 4 && n == 1 && !t && v == kMat3); ++realCalls; };
  if (!strcmp(name, "glUniform4fv")) return (void*)+[](GLint at, GLsizei n, const GLfloat* v) { assert(at == 1 && n == 1 && v == kVec4); ++realCalls; };
  if (!strcmp(name, "glGetUniformLocation"))
    return (void*)+[](GLuint prog, const GLchar* n) -> GLint { return prog == 7 && !strcmp(n, "uRTHeight") ? 3 : -1; };
  if (!strcmp(name, "glGetUniformfv"))
    return (void*)+[](GLuint prog, GLint at, GLfloat* f) { assert(prog == 7 && at == 3); *f = 700.0f; };
  return nullptr;
}
typedef void (*GrGLFuncPtr)();
typedef GrGLFuncPtr (*GrGLGetProc)(void*, const char[]);
struct GrGLInterface {
  GrGLInterface() { ++liveInterfaces; }
  void unref() const { assert(liveInterfaces > 0); --liveInterfaces; delete this; }
};
static std::string assembledVersion;
// What Skia would call through the assembled interface.
static void (*mockShaderSource)(GLuint, GLsizei, const GLchar* const*, const GLint*);
static void (*mockAttachShader)(GLuint, GLuint);
static void (*mockUseProgram)(GLuint);
static void (*mockUniform1f)(GLint, GLfloat);
static void (*mockUniform4fv)(GLint, GLsizei, const GLfloat*);
static void (*mockUniformMatrix3fv)(GLint, GLsizei, GLboolean, const GLfloat*);
static GrGLFuncPtr mockUniform4f;
static const GrGLInterface* GrGLAssembleInterface(void*, GrGLGetProc get) {
  mockShaderSource = reinterpret_cast<decltype(mockShaderSource)>(get(nullptr, "glShaderSource"));
  mockAttachShader = reinterpret_cast<decltype(mockAttachShader)>(get(nullptr, "glAttachShader"));
  mockUseProgram = reinterpret_cast<decltype(mockUseProgram)>(get(nullptr, "glUseProgram"));
  mockUniform1f = reinterpret_cast<decltype(mockUniform1f)>(get(nullptr, "glUniform1f"));
  mockUniform4fv = reinterpret_cast<decltype(mockUniform4fv)>(get(nullptr, "glUniform4fv"));
  mockUniform4f = get(nullptr, "glUniform4f");
  mockUniformMatrix3fv = reinterpret_cast<decltype(mockUniformMatrix3fv)>(get(nullptr, "glUniformMatrix3fv"));
  auto getString = reinterpret_cast<const GLubyte* (*)(GLenum)>(get(nullptr, "glGetString"));
  assembledVersion = reinterpret_cast<const char*>(getString(GL_VERSION));
  return new GrGLInterface;
}
enum { kRGBA_8888_GrPixelConfig = 1, kBGRA_8888_GrPixelConfig = 2, kBottomLeft_GrSurfaceOrigin = 1 };
struct GrContextOptions { bool fForceSWPathMasks = false; bool fAllowPathMaskCaching = false; bool fUseDrawInsteadOfClear = false; int fMaxRenderTargetSizeFallback = 0; bool fKeyProgramsByRenderTargetSize = false; bool fUseBGRA8888NativeWords = false; bool fFloatGlyphTexCoords = false; bool fFBOFragCoordTopLeft = false; bool fFBOScissorTopLeft = false; bool fNearestForIntegerTranslate = false; };
struct GrCaps {
  GrContextOptions o;
  // GrGLCaps: min(texture 2048, renderbuffer query), then the option.
  int maxRenderTargetSize() const {
    return std::min(2048, o.fMaxRenderTargetSizeFallback > 0 ? o.fMaxRenderTargetSizeFallback : rendererBufferMax);
  }
  bool isConfigRenderable(int c, bool msaa) const { return c == kBGRA_8888_GrPixelConfig && !msaa; }
};
enum GrBackend { kOpenGL_GrBackend };
static GrCaps lastCaps;
static int lastCacheResources;
static size_t lastCacheBytes;
static int freeGpuResourcesCalls;
class GrContext {
 public:
  int ctx, refs = 1; GrCaps fCaps;
  int cacheMaxResources = 1024;
  size_t cacheLimit = 48u * 1024 * 1024, cacheUsed = 0;
  void getResourceCacheLimits(int* count, size_t* bytes) const {
    if (count) *count = cacheMaxResources;
    if (bytes) *bytes = cacheLimit;
  }
  void getResourceCacheUsage(int*, size_t* bytes) const {
    if (bytes) *bytes = cacheUsed;
  }
  void flush() { assert(Current() == ctx); }
  GrContext(int c, const GrContextOptions& o) : ctx(c) { fCaps.o = o; }
  static GrContext* Create(GrBackend, GrBackendContext, const GrContextOptions& o) {
    assert(o.fUseDrawInsteadOfClear && o.fForceSWPathMasks && o.fKeyProgramsByRenderTargetSize && o.fUseBGRA8888NativeWords && o.fFloatGlyphTexCoords && o.fFBOFragCoordTopLeft && o.fFBOScissorTopLeft && o.fNearestForIntegerTranslate);
    lastCaps.o = o; lastCaps.o.fForceSWPathMasks = !dropForceSW;
    return new GrContext(Current(), lastCaps.o);
  }
  const GrCaps* caps() const { return &fCaps; }
  void setResourceCacheLimits(int maxResources, size_t maxBytes) {
    assert(Current() == ctx);
    cacheMaxResources = maxResources;
    cacheLimit = maxBytes;
    lastCacheResources = maxResources;
    lastCacheBytes = maxBytes;
  }
  void freeGpuResources() {
    assert(Current() == ctx);
    ++freeGpuResourcesCalls;
  }
  bool gone = false; bool abandoned() const { return gone; }
  void releaseResourcesAndAbandonContext() { assert(Current() == ctx); gone = true; events.push_back("abandon" + std::to_string(ctx)); }
  void unref() { if (!--refs) delete this; }
};
struct GrBackendRenderTargetDesc { int fWidth, fHeight, fConfig, fOrigin, fSampleCnt, fStencilBits; long fRenderTargetHandle; };
typedef unsigned SkColor;
const SkColor SK_ColorRED = 0xffff0000, SK_ColorGREEN = 0xff00ff00, SK_ColorBLUE = 0xff0000ff, SK_ColorWHITE = 0xffffffff, SK_ColorTRANSPARENT = 0;
static unsigned SkColorGetR(SkColor c) { return c >> 16 & 255; }
static unsigned SkColorGetG(SkColor c) { return c >> 8 & 255; }
static unsigned SkColorGetB(SkColor c) { return c & 255; }
static unsigned SkColorGetA(SkColor c) { return c >> 24; }
enum class SkBlendMode { kSrc, kSrcOver }; enum SkFilterQuality { kLow_SkFilterQuality }; enum class SkBudgeted { kNo, kYes };
enum SkColorType { kRGBA_8888_SkColorType, kBGRA_8888_SkColorType }; enum SkAlphaType { kPremul_SkAlphaType };
struct SkImageInfo {
  bool scratch; int w, h; bool alphaOnly;
  int height() const { return h; }
  size_t minRowBytes() const { return size_t(w) * (alphaOnly ? 1 : 4); }
  static SkImageInfo Make(int w, int h, SkColorType, SkAlphaType) { return {false, w, h}; }
  static SkImageInfo MakeA8(int w, int h) { return {false, w, h, true}; }
  static SkImageInfo MakeN32Premul(int w, int h) { return {false, w, h}; }
};
struct SkPixmap { SkImageInfo info; const void* addr; size_t rowBytes; SkPixmap(const SkImageInfo& i, const void* a, size_t r) : info(i), addr(a), rowBytes(r) {} };
struct SkIRect { int l, t, r, b; static SkIRect MakeWH(int w, int h) { return {0, 0, w, h}; } static SkIRect MakeXYWH(int x, int y, int w, int h) { return {x, y, x + w, y + h}; }
  int x() const { return l; } int y() const { return t; } int width() const { return r - l; } int height() const { return b - t; } };
struct SkIPoint { int fX, fY; static SkIPoint Make(int x, int y) { return {x, y}; } int x() const { return fX; } int y() const { return fY; } };
enum SkClipOp { kReplace_SkClipOp = 5 };
static float SkIntToScalar(int v) { return float(v); }
struct SkRect { float l, t, r, b; static SkRect Make(const SkIRect& i) { return {float(i.l), float(i.t), float(i.r), float(i.b)}; } static SkRect MakeLTRB(float l, float t, float r, float b) { return {l, t, r, b}; } static SkRect MakeXYWH(float x, float y, float w, float h) { return {x, y, x + w, y + h}; } };
struct SkImage;
struct SkMatrix { float sx, sy, tx, ty; static SkMatrix MakeScale(float x, float y) { return {x, y, 0, 0}; } void postTranslate(float x, float y) { tx += x; ty += y; } };
struct SkShader { enum TileMode { kClamp_TileMode }; const SkImage* image; SkMatrix m; };
// Owning and move-only, which is all the shipped code needs of sk_sp.
template<class T> struct sk_sp { T* p = nullptr; sk_sp() {} sk_sp(T* a) : p(a) {} sk_sp(sk_sp&& o) : p(o.p) { o.p = nullptr; }
  sk_sp& operator=(sk_sp&& o) { if (this != &o) { delete p; p = o.p; o.p = nullptr; } return *this; }
  ~sk_sp() { delete p; } T* get() const { return p; } T* operator->() const { return p; } explicit operator bool() const { return p; } };
struct SkPaint {
  SkColor color = 0; bool hasShader = false; SkShader shader{};
  void setBlendMode(SkBlendMode) {} void setColor(SkColor c) { color = c; } void setFilterQuality(SkFilterQuality) {}
  void setShader(sk_sp<SkShader> s) { hasShader = true; shader = *s.p; }
};
struct SkPath { std::vector<float> xy; void moveTo(float x, float y) { xy = {x, y}; } void lineTo(float x, float y) { xy.push_back(x); xy.push_back(y); } void close() {} };
static std::vector<std::string> tests;
typedef float SkScalar;
struct SkISize { int w, h; int width() const { return w; } int height() const { return h; } };
// Pixel model: with fForceSWPathMasks a clipped fill covers the pixel centres
// its software mask covers (even-odd): inside for intersect, outside for
// difference. Without it Skia clips through the FBO stencil, which TinyGL
// 53.11 places at ZB_DEPTHOFFSET 0 (QEMU drawlog): the fill never lands in the
// target and the stencil write goes elsewhere. maskFail: no mask, draw dropped.
// brokenStencil: a mask that covers everything.
struct SkCanvas {
  enum ClipOp { kIntersect_Op, kDifference_Op };
  struct Fill { std::vector<float> xy; SkColor color; ClipOp op; std::vector<float> clipXY; };
  SkColor background = SK_ColorTRANSPARENT;
  int w, h, ctx; bool window = false; std::vector<Fill> fills; const SkPath* clip = nullptr; ClipOp clipOp = kIntersect_Op;
  SkCanvas(int a, int b, int c) : w(a), h(b), ctx(c) {}
  SkISize getBaseLayerSize() const { return {w, h}; }
  SkImageInfo imageInfo() const { return {true, w, h}; }  // only the scratch surface is made from it
  // Snapshots held outside the surface; a draw that finds one is Skia's
  // copy-on-write (SkSurface_Base::aboutToDraw), after which they are detached.
  int outstanding = 0, generation = 0;
  void touch() {
    if (!outstanding) return;
    ++cowCount; outstanding = 0; ++generation;
    if (cowBroken) { background = SK_ColorTRANSPARENT; fills.clear(); }
  }
  void resetMatrix() {}
  void clipRect(const SkRect& r, SkClipOp) { rectPath = Rect(r); clip = &rectPath; clipOp = kIntersect_Op; }
  void drawSnapshot(const SkImage& image, float x, float y);
  // A clear under a clip fills the clip only. partialClear (offscreen targets
  // only): 1 = lands at the mirrored rows (scissor from the other edge), 2 = lost.
  void clear(SkColor c) {
    assert(Current() == ctx);
    touch();
    if (clip) {
      if (!window && partialClear == 2) return;
      std::vector<float> xy = clip->xy;
      if (!window && partialClear == 1) for (size_t i = 1; i < xy.size(); i += 2) xy[i] = h - xy[i];
      fills.push_back({xy, c, clipOp});
      return;
    }
    if (!brokenClear) { background = c; fills.clear(); }
  }
  void save() {} void restore() { clip = nullptr; } void flush() {}
  void clipPath(const SkPath& p, ClipOp op, bool aa) { assert(!aa && p.xy.size() == 10); clip = &p; clipOp = op; }
  // The probe: an analytic AA rect clip and an unclipped rect, as polygons.
  SkPath rectPath;
  static SkPath Rect(const SkRect& r) { SkPath p; p.xy = {r.l, r.t, r.r, r.t, r.r, r.b, r.l, r.b}; return p; }
  void clipRect(const SkRect& r, ClipOp op, bool aa) { assert(aa); rectPath = Rect(r); clip = &rectPath; clipOp = op; }
  template<class I> void drawImage(const I& image, SkScalar x0, SkScalar y0, const SkPaint* paint) {
    if (image->from) { drawSnapshot(*image.get(), x0, y0); return; }
    touch();
    assert(!clip && x0 == 0 && y0 == 0);
    for (int i = 0; i < image->info.w * image->info.h; ++i) {
      SkColor c = image->words[i];
      if (image->info.alphaOnly) {
        assert(paint && (c == 0 || c == 255));  // the upload probe uses a binary mask
        c = c ? paint->color : SK_ColorTRANSPARENT;
      }
      // Measured R7 mapping: native ARGB word bytes read as GL_BGRA bytes.
      if (bgraUpload) c = (c & 255) << 24 | (c >> 8 & 255) << 16 | (c >> 16 & 255) << 8 | c >> 24;
      const float x = i % image->info.w, y = i / image->info.w;
      fills.push_back({Rect(SkRect::MakeLTRB(x, y, x + 1, y + 1)).xy, c, kIntersect_Op});
    }
  }
  void drawRect(const SkRect& r, const SkPaint& paint);
  bool compiled = false;
  void drawColor(SkColor c, SkBlendMode) {
    assert(clip);
    touch();
    if (!compiled) {  // one program per canvas: compile, link, upload
      compiled = true;
      const GLchar* src = kShader;
      mockUseProgram(5); mockShaderSource(11, 1, &src, &kShaderLength); mockAttachShader(5, 11);
      mockUniform1f(2, 700.0f); mockUniform4fv(1, 1, kVec4);
    }
    if (!lastCaps.o.fForceSWPathMasks) { ++unsafeStencilDraws; return; }
    if (!maskFail) fills.push_back({clip->xy, c, clipOp});
  }
  static bool Inside(const std::vector<float>& v, float x, float y) {
    bool in = false;
    for (size_t i = 0, j = v.size() - 2; i < v.size(); j = i, i += 2)
      if ((v[i + 1] > y) != (v[j + 1] > y) && x < (v[j] - v[i]) * (y - v[i + 1]) / (v[j + 1] - v[i + 1]) + v[i]) in = !in;
    return in;
  }
  // A 1-wide column of i.h rows from (x, y0), rowBytes 4.
  bool readPixels(const SkImageInfo& i, void* d, size_t rowBytes, int x, int y0) {
    assert(Current() == ctx && i.w == 1 && rowBytes == 4 && x >= 0 && x < w && y0 >= 0 && y0 + i.h <= h);
    for (int y = y0; y < y0 + i.h; ++y) {
    SkColor c = brokenPixels || y >= brokenBelow ? 0 : background;
    bool bit = false;
    // R3 on QEMU: clipped fills on the window framebuffer missed its last row.
    const bool lost = window && windowMissesLastRow && y == h - 1;
    for (size_t k = 0; !brokenPixels && !lost && y < brokenBelow && k < fills.size(); ++k) {
      const bool inside = Inside(fills[k].xy, x + .5f, y + .5f);
      bit = fills[k].op == kIntersect_Op ? inside : !inside;
      if (!fills[k].clipXY.empty() && !Inside(fills[k].clipXY, x + .5f, y + .5f)) continue;
      if (brokenStencil || bit) c = fills[k].color;
    }
    if (window && stripedWindow && !fills.empty() && x == w / 2 && y % 2 == 0) c = SK_ColorGREEN;
    uint8_t* b = static_cast<uint8_t*>(d) + 4 * (y - y0); b[0] = SkColorGetR(c); b[1] = SkColorGetG(c); b[2] = SkColorGetB(c); b[3] = c >> 24;
    }
    return true;
  }
};
struct SkImage {
  SkImageInfo info; size_t rowBytes; std::vector<uint32_t> words;
  // A surface snapshot: the canvas content frozen at that moment.
  SkCanvas* from; int gen; SkColor background; std::vector<SkCanvas::Fill> fills;
  ~SkImage() { if (from && gen == from->generation) --from->outstanding; }
  static sk_sp<SkImage> MakeRasterCopy(const SkPixmap& m) {
    assert(m.rowBytes >= size_t(m.info.w) * (m.info.alphaOnly ? 1 : 4));
    std::vector<uint32_t> pixels;
    for (int y = 0; y < m.info.h; ++y) {
      const uint8_t* row = static_cast<const uint8_t*>(m.addr) + y * m.rowBytes;
      if (m.info.alphaOnly) {
        pixels.insert(pixels.end(), row, row + m.info.w);
      } else {
        const uint32_t* words = reinterpret_cast<const uint32_t*>(row);
        pixels.insert(pixels.end(), words, words + m.info.w);
      }
    }
    return {new SkImage{m.info, m.rowBytes, pixels, nullptr, 0, 0, {}}};
  }
  sk_sp<SkShader> makeShader(SkShader::TileMode, SkShader::TileMode, const SkMatrix* m) const {
    return {new SkShader{this, *m}};
  }
};
// An image shader fills each texel's rectangle (scale + translate only) within
// the drawn rect; a clip keeps its polygon, as the software mask does.
// imageMissing: no texture. maskedImageEmpty: zero coverage through a mask.
// Either flag: 1 = on the window only, 2 = on offscreen targets only.
// A snapshot drawn with kSrc at an integer offset: its background and fills,
// moved, inside the image bounds and the rect clip. Clips here are rects.
static bool Box(const std::vector<float>& v, float* b) {
  b[0] = b[2] = v[0]; b[1] = b[3] = v[1];
  for (size_t i = 0; i < v.size(); i += 2) {
    b[0] = std::min(b[0], v[i]); b[2] = std::max(b[2], v[i]);
    b[1] = std::min(b[1], v[i + 1]); b[3] = std::max(b[3], v[i + 1]);
  }
  return b[0] < b[2] && b[1] < b[3];
}
void SkCanvas::drawSnapshot(const SkImage& im, float x, float y) {
  assert(Current() == ctx);
  touch();
  float r[4] = {x, y, x + im.info.w, y + im.info.h};
  if (clip) {
    float c[4];
    assert(clip->xy.size() == 8 && Box(clip->xy, c));
    if (!window && copyMirrored) { const float t = h - c[3]; c[3] = h - c[1]; c[1] = t; }
    r[0] = std::max(r[0], c[0]); r[1] = std::max(r[1], c[1]); r[2] = std::min(r[2], c[2]); r[3] = std::min(r[3], c[3]);
  }
  if (r[0] >= r[2] || r[1] >= r[3]) return;
  const std::vector<float> region = Rect(SkRect::MakeLTRB(r[0], r[1], r[2], r[3])).xy;
  if (!window && fboSampleBlank) { fills.push_back({region, SK_ColorTRANSPARENT, kIntersect_Op, {}}); return; }
  fills.push_back({region, im.background, kIntersect_Op, {}});
  for (Fill f : im.fills) {
    for (size_t i = 0; i < f.xy.size(); i += 2) { f.xy[i] += x; f.xy[i + 1] += y; }
    float c[4] = {r[0], r[1], r[2], r[3]};
    if (!f.clipXY.empty()) {
      float o[4];
      assert(f.clipXY.size() == 8 && Box(f.clipXY, o));
      c[0] = std::max(c[0], o[0] + x); c[1] = std::max(c[1], o[1] + y); c[2] = std::min(c[2], o[2] + x); c[3] = std::min(c[3], o[3] + y);
      if (c[0] >= c[2] || c[1] >= c[3]) continue;
    }
    f.clipXY = Rect(SkRect::MakeLTRB(c[0], c[1], c[2], c[3])).xy;
    fills.push_back(f);
  }
}
void SkCanvas::drawRect(const SkRect& r, const SkPaint& paint) {
  touch();
  if (!paint.hasShader) { assert(!clip); fills.push_back({Rect(r).xy, paint.color, kIntersect_Op}); return; }
  mockUseProgram(5); mockUniformMatrix3fv(4, 1, 0, kMat3);
  if (clip && !lastCaps.o.fForceSWPathMasks) { ++unsafeStencilDraws; return; }
  if ((clip ? maskedImageEmpty : imageMissing) == (window ? 1 : 2)) return;
  const SkImage& im = *paint.shader.image; const SkMatrix& m = paint.shader.m;
  for (int j = 0; j < im.info.h; ++j)
    for (int i = 0; i < im.info.w; ++i) {
      const SkRect t = SkRect::MakeLTRB(std::max(r.l, m.tx + m.sx * i), std::max(r.t, m.ty + m.sy * j),
                                        std::min(r.r, m.tx + m.sx * (i + 1)), std::min(r.b, m.ty + m.sy * (j + 1)));
      if (t.l < t.r && t.t < t.b)
        fills.push_back({Rect(t).xy, im.words[j * im.info.w + i], kIntersect_Op, clip ? clip->xy : std::vector<float>()});
    }
}
struct SkSurface {
  SkCanvas c;
  int width() const { return c.w; } int height() const { return c.h; } SkCanvas* getCanvas() { return &c; }
  static sk_sp<SkSurface> MakeRenderTarget(GrContext* g, SkBudgeted b, const SkImageInfo& i) {
    assert(g->caps()->maxRenderTargetSize() >= i.w);
    if (b == SkBudgeted::kYes && ++budgetedTargets == failBudgetedAt) return {nullptr};
    // The scroll copy's scratch surface is listed apart from the admission targets.
    (i.scratch ? scratches : tests).push_back("target" + std::to_string(i.w) + "x" + std::to_string(i.h));
    assert(!i.scratch || b == SkBudgeted::kYes);
    return {new SkSurface{SkCanvas(i.w, i.h, g->ctx)}};
  }
  sk_sp<SkImage> makeImageSnapshot(SkBudgeted) {
    if (snapshotFail) return {nullptr};
    SkImage* image = new SkImage{{false, c.w, c.h}, 0, {}, &c, c.generation, c.background, c.fills};
    ++c.outstanding;
    return {image};
  }
  static sk_sp<SkSurface> MakeFromBackendRenderTarget(GrContext* g, const GrBackendRenderTargetDesc& d, std::nullptr_t) {
    tests.push_back("window"); auto* s = new SkSurface{SkCanvas(d.fWidth, d.fHeight, g->ctx)}; s->c.window = true; return {s};
  }
};
namespace mozilla {
template<class T> struct already_AddRefed { T* p; };
template<class T> struct RefPtr {
  T* p = nullptr;
  RefPtr() {}
  RefPtr(T* a) : p(a) { if (p) p->AddRef(); }
  ~RefPtr() { if (p) p->Release(); }
  template<class U> RefPtr& operator=(already_AddRefed<U> a) { if (p) p->Release(); p = a.p; return *this; }
  RefPtr& operator=(std::nullptr_t) { if (p) p->Release(); p = nullptr; return *this; }
  already_AddRefed<T> forget() { T* t = p; p = nullptr; return {t}; }
  T* operator->() const { return p; }
  operator T*() const { return p; }
};
namespace gfx {
struct IntRect { int x, y, width, height; }; struct IntPoint { int x, y; };
enum class BackendType { CAIRO, SKIA };
struct DrawTarget {
  int refs = 0; virtual ~DrawTarget() {} void AddRef() { ++refs; } void Release() { if (!--refs) delete this; }
  virtual BackendType GetBackendType() const { return BackendType::CAIRO; }
  // The generic self-copy (snapshot + CopySurface): only counted here.
  int stockCopies = 0;
  virtual void CopyRect(const IntRect&, const IntPoint&) { ++stockCopies; }
};
// The members the shipped scroll-copy functions use; their bodies are
// appended from DrawTargetSkia.cpp below.
struct DrawTargetSkia : DrawTarget {
  GrBackendRenderTargetDesc desc{};
  bool InitWithBackendRenderTarget(GrContext* c, const GrBackendRenderTargetDesc& d) {
    assert(c && Current() == c->ctx && !d.fRenderTargetHandle); desc = d; return true;
  }
  BackendType GetBackendType() const override { return BackendType::SKIA; }
  struct Context { GrContext* p = nullptr; GrContext* get() const { return p; } GrContext* operator->() const { return p; } explicit operator bool() const { return p; } } mGrContext;
  sk_sp<SkSurface> mSurface, mCopyScratch;
  bool mOwnsGPUTexture = false;
  void* mSnapshot = nullptr;
  std::vector<int> mPushedLayers;
  int marks = 0;
  void MarkChanged() { ++marks; }
  void CopyRect(const IntRect& aSourceRect, const IntPoint& aDestination) override;
  const char* GPUCopyRectRefusal() const;
  bool CopyRectOnGPU(const IntRect& aSourceRect, const IntPoint& aDestination);
  static bool CopySurfaceRectOnGPU(GrContext* aContext, SkSurface* aSurface, sk_sp<SkSurface>& aScratch,
                                   const SkIRect& aSource, const SkIPoint& aDestination);
  static bool GPUCopyRectRequested();
  static void SetGPUCopyRectSelfTest(bool aPassed);
};
}}
"""

# The shipped gate: the real env trim and precedence rule from mfbt, and the
# real accessor that reads the pref and the environment.
compat = (engine / "mfbt/MorphOSCompat.c").read_text()
prelude += (
    "\n// gfxPlatformMorphOS.cpp has these at file scope.\n"
    "using namespace mozilla; using namespace mozilla::gfx;\n"
    + body(compat, "int\nMorphOSEnvValueIsOne(")
    + body(compat, "int\nMorphOSEnvValueIsZero(")
    + body(compat, "int\nMorphOSGPULaneRequested(")
    + body(
        (engine / "gfx/thebes/gfxPlatformMorphOS.cpp").read_text(),
        "bool\ngfxPlatform::MorphOSGPUAccelerationEnabled(",
    )
)
# The shipped scroll copy: gate, refusals, the two-step copy and the CopyRect
# override from DrawTargetSkia.cpp, and RotatedBuffer's decision helpers.
dts = (engine / "gfx/2d/DrawTargetSkia.cpp").read_text()
rotated = (engine / "gfx/layers/RotatedBuffer.cpp").read_text()
assert "static int sGPUCopyRectSelfTest;\n" in dts
assert "const bool gpuRealloc = gpuLane && !canReuseBuffer && HaveBuffer();\n" in rotated
assert "!(gpuRealloc && !sReallocKeep) &&\n" in rotated
assert (
    rotated.count(
        "result.mRegionToInvalidate = aLayer->GetValidRegion();\n"
        "    validRegion.SetEmpty();"
    )
    == 2
)  # content/alpha change + noSelfCopy move
assert (
    "if (!sReallocKeep) {\n"
    "      result.mRegionToInvalidate = aLayer->GetValidRegion();\n"
    "      validRegion.SetEmpty();\n"
    "    }"
) in rotated
prelude += (
    "\nnamespace mozilla { namespace gfx {\nstatic int sGPUCopyRectSelfTest;\n"
    + "".join(
        body(dts, signature) + "\n"
        for signature in (
            "static bool\nMorphOSCachedTargetFits(",
            "void\nDrawTargetSkia::SetGPUCopyRectSelfTest(",
            "bool\nDrawTargetSkia::GPUCopyRectRequested(",
            "const char*\nDrawTargetSkia::GPUCopyRectRefusal(",
            "bool\nDrawTargetSkia::CopySurfaceRectOnGPU(",
            "bool\nDrawTargetSkia::CopyRectOnGPU(",
            "void\nDrawTargetSkia::CopyRect(",
        )
    )
    + "}}\n"
    + "".join(
        body(rotated, signature) + "\n"
        for signature in (
            "static bool\nMorphOSRepaintInsteadOfSelfCopy(",
            "static const char*\nMorphOSGPUCopyRefusal(",
            "static bool\nMorphOSGPUCopy(",
        )
    )
)

checks = r"""
using namespace mozilla; using namespace mozilla::gfx; using mozilla::widget::WindowGPU;
static bool Reads(SkCanvas* c, int x, int y, SkColor want) {
  uint8_t p[4]; assert(c->readPixels(SkImageInfo::MakeN32Premul(1, 1), p, 4, x, y));
  return p[0] == SkColorGetR(want) && p[1] == SkColorGetG(want) && p[2] == SkColorGetB(want) && p[3] == SkColorGetA(want);
}
// The shipped scroll copy below WindowGPU: gate, refusals, the copy on the
// pixel model, failure reporting, and RotatedBuffer's decision.
static int CopyRectChecks() {
  const char* expect = getenv("EXPECT_GPUCOPYRECT");
  const bool requested = expect && expect[0] == '1';
  assert(DrawTargetSkia::GPUCopyRectRequested() == requested);
  GLContext gl{1}; GLContext* current = &gl; slot = &current;
  GrContextOptions options; options.fMaxRenderTargetSizeFallback = 2048;
  GrContext* context = new GrContext(1, options);
  const IntRect whole{0, 0, 300, 260};
  RefPtr<DrawTargetSkia> dt = new DrawTargetSkia;
  dt->mGrContext.p = context;
  dt->mSurface = SkSurface::MakeRenderTarget(context, SkBudgeted::kNo, SkImageInfo::MakeN32Premul(300, 260));
  dt->mOwnsGPUTexture = true;
  DrawTarget cairo;
  // RotatedBuffer: repaint instead of self-copy only on the GPU lane, with
  // NOSELFCOPY on, and when the buffer cannot take the GPU copy.
  for (int k = 0; k < 8; ++k)
    assert(MorphOSRepaintInsteadOfSelfCopy(k & 4, k & 2, k & 1) == (k == 6));
  assert(!strcmp(MorphOSGPUCopyRefusal(nullptr), "not a Skia target") &&
         !strcmp(MorphOSGPUCopyRefusal(&cairo), "not a Skia target"));
  if (!requested) {
    // Default, and anything but a trimmed "1": even a passed self-test changes
    // nothing; CopyRect is the generic self-copy and no scratch surface exists.
    DrawTargetSkia::SetGPUCopyRectSelfTest(true);
    assert(!strcmp(dt->GPUCopyRectRefusal(), "not requested") && !strcmp(MorphOSGPUCopyRefusal(dt), "not requested"));
    assert(!dt->CopyRectOnGPU(whole, IntPoint{0, -64}));
    dt->CopyRect(whole, IntPoint{0, -64});
    assert(dt->stockCopies == 1 && !dt->mCopyScratch && scratches.empty() && !dt->marks);
    puts("PASS gpu copyrect not requested: generic CopyRect, RotatedBuffer keeps the full repaint");
    dt = nullptr; context->unref(); slot = nullptr;
    return 0;
  }
  // Requested, but no self-test verdict yet: unavailable.
  assert(!strcmp(dt->GPUCopyRectRefusal(), "self-test not run"));
  dt->CopyRect(whole, IntPoint{0, -64});
  assert(dt->stockCopies == 1 && scratches.empty());
  DrawTargetSkia::SetGPUCopyRectSelfTest(true);
  assert(!dt->GPUCopyRectRefusal() && !MorphOSGPUCopyRefusal(dt));
  // Per-target refusals, none of which makes a GL object.
  dt->mOwnsGPUTexture = false; assert(!strcmp(dt->GPUCopyRectRefusal(), "no live GPU texture target")); dt->mOwnsGPUTexture = true;
  dt->mGrContext.p = nullptr; assert(!strcmp(dt->GPUCopyRectRefusal(), "no live GPU texture target")); dt->mGrContext.p = context;
  dt->mSnapshot = &gl; assert(!strcmp(dt->GPUCopyRectRefusal(), "snapshot held")); dt->mSnapshot = nullptr;
  dt->mPushedLayers.push_back(1); assert(!strcmp(dt->GPUCopyRectRefusal(), "layer pushed")); dt->mPushedLayers.clear();
  assert(scratches.empty() && !dt->GPUCopyRectRefusal());

  // The scroll case: the whole buffer onto itself, 64 rows up. Rows 0..99
  // green, the rest red, a blue mark in the strip that is not overwritten.
  SkCanvas* canvas = dt->mSurface->getCanvas();
  SkPaint paint;
  canvas->clear(SK_ColorRED);
  paint.setColor(SK_ColorGREEN); canvas->drawRect(SkRect::MakeXYWH(0, 0, 300, 100), paint);
  paint.setColor(SK_ColorBLUE); canvas->drawRect(SkRect::MakeXYWH(10, 220, 20, 20), paint);
  assert(MorphOSGPUCopy(dt, whole, IntPoint{0, -64}));
  assert(!cowCount && dt->stockCopies == 1 && dt->marks == 1 && !canvas->clip && !canvas->outstanding);
  assert(scratches.size() == 1 && scratches[0] == "target300x260" && !dt->mCopyScratch->getCanvas()->clip);
  assert(Reads(canvas, 150, 20, SK_ColorGREEN) && Reads(canvas, 150, 35, SK_ColorGREEN) &&  // was row 99
         Reads(canvas, 150, 36, SK_ColorRED) && Reads(canvas, 150, 80, SK_ColorRED) &&       // was green
         Reads(canvas, 20, 166, SK_ColorBLUE) &&                                              // the mark, moved
         Reads(canvas, 20, 230, SK_ColorBLUE) && Reads(canvas, 150, 230, SK_ColorRED));       // rows 196.. untouched
  // A sub-rect onto an overlapping place: only the destination rect changes,
  // and the scratch surface is reused although it holds the previous copy.
  SkSurface* scratch = dt->mCopyScratch.get();
  canvas->clear(SK_ColorRED);
  paint.setColor(SK_ColorGREEN); canvas->drawRect(SkRect::MakeXYWH(40, 40, 50, 100), paint);
  dt->CopyRect(IntRect{40, 40, 100, 100}, IntPoint{60, 70});
  assert(!cowCount && dt->stockCopies == 1 && dt->mCopyScratch.get() == scratch && scratches.size() == 1);
  assert(Reads(canvas, 50, 50, SK_ColorGREEN) && Reads(canvas, 50, 100, SK_ColorGREEN) &&    // left of the destination
         Reads(canvas, 70, 60, SK_ColorGREEN) &&                                              // above it
         Reads(canvas, 70, 100, SK_ColorGREEN) && Reads(canvas, 105, 100, SK_ColorGREEN) &&   // source x 40..89 -> 60..109
         Reads(canvas, 115, 100, SK_ColorRED) && Reads(canvas, 70, 165, SK_ColorGREEN) &&
         Reads(canvas, 70, 175, SK_ColorRED) && Reads(canvas, 165, 100, SK_ColorRED));
  puts("PASS gpu copyrect: overlapping moves land exactly, one reused scratch, no copy-on-write, canvas state restored");

  // The model does notice copy-on-write: the generic path's snapshot held across a draw.
  {
    sk_sp<SkImage> held = dt->mSurface->makeImageSnapshot(SkBudgeted::kNo);
    canvas->drawRect(SkRect::MakeXYWH(0, 0, 4, 4), paint);
    assert(cowCount == 1);
    cowCount = 0;
  }
  // Failure is reported with the target untouched, and CopyRect then takes the generic path.
  const size_t fills = canvas->fills.size();
  snapshotFail = 1;
  assert(!dt->CopyRectOnGPU(whole, IntPoint{0, -64}) && canvas->fills.size() == fills);
  dt->CopyRect(whole, IntPoint{0, -64});
  assert(dt->stockCopies == 2 && canvas->fills.size() == fills);
  snapshotFail = 0;
  RefPtr<DrawTargetSkia> other = new DrawTargetSkia;
  other->mGrContext.p = context;
  other->mSurface = SkSurface::MakeRenderTarget(context, SkBudgeted::kNo, SkImageInfo::MakeN32Premul(300, 260));
  other->mOwnsGPUTexture = true;
  other->mSurface->getCanvas()->clear(SK_ColorGREEN);
  budgetedTargets = 0; failBudgetedAt = 1;  // no scratch surface
  assert(!MorphOSGPUCopy(other, whole, IntPoint{0, -64}) && !other->mCopyScratch &&
         other->mSurface->getCanvas()->fills.empty() && Reads(other->mSurface->getCanvas(), 5, 5, SK_ColorGREEN));
  failBudgetedAt = 0;
  assert(MorphOSGPUCopy(other, whole, IntPoint{0, -64}) && scratches.size() == 2);  // one scratch per target
  puts("PASS gpu copyrect failure: no snapshot or no scratch surface -> false, nothing drawn, generic CopyRect instead");

  // Context gone: refused, and the scratch surface is dropped.
  context->gone = true;
  assert(!strcmp(dt->GPUCopyRectRefusal(), "no live GPU texture target") && !dt->CopyRectOnGPU(whole, IntPoint{0, -64}) && !dt->mCopyScratch);
  context->gone = false;
  // A failed self-test is final, whatever later contexts say.
  DrawTargetSkia::SetGPUCopyRectSelfTest(false);
  assert(!strcmp(dt->GPUCopyRectRefusal(), "self-test failed") && !strcmp(MorphOSGPUCopyRefusal(dt), "self-test failed"));
  DrawTargetSkia::SetGPUCopyRectSelfTest(true);
  assert(!strcmp(dt->GPUCopyRectRefusal(), "self-test failed"));
  dt->CopyRect(whole, IntPoint{0, -64});
  assert(dt->stockCopies == 3);
  puts("PASS gpu copyrect fail closed: lost context or a failed self-test -> unavailable for good");
  dt = nullptr; other = nullptr; context->unref(); slot = nullptr;
  return 0;
}
int main(int argc, char** argv) {
  if (argc > 1 && !strcmp(argv[1], "copyrect")) return CopyRectChecks();
  KeyChecks();
  FormatChecks();
  OriginChecks();
  FilterChecks();
  ScissorChecks();
  BitMap screenBitMap{1920, 1080};
  Screen screen{{&screenBitMap}, 1920, 1080};
  int a = 0, b = 0;
  RefPtr<DrawTarget> dt1, dt2, dt3;
  if (argc == 1) {  // the gate is off: pref unchecked, or MOZ_MORPHOS_SKIA_GPU=0
    assert(!WindowGPU::Create(&screen, 800, 600, &a, &dt1) && !dt1 && !liveBitmaps);
    puts("PASS gate off: no GPU work, the window stays on its software surface");
    return 0;
  }
  assert(!WindowGPU::Create(&screen, 800, 600, nullptr, &dt1) && !liveBitmaps);
  assert(!WindowGPU::Create(&screen, 2000, 600, &a, &dt1) && !liveBitmaps);
  brokenPixels = 1;  // QEMU: FBO draws read back 0
  assert(!WindowGPU::Create(&screen, 800, 600, &a, &dt1) && !dt1 && !liveBitmaps && !liveContexts);
  assert(tests.size() == 1 && tests[0] == "target800x800");
  // The early size refusal must not swallow the admission verdict.
  assert(Logged("off: window size 2000x600") &&
         Logged("pixel 400,400 read=1 rgba=00000000 expected argb=ffff0000") &&
         Logged("off: render target self-test failed 800x600") && logLines.size() == 4);
  // A failure before the sample loop logs no column; the extension is logged once.
  assert(Logged("GL_ARB_fragment_coord_conventions advertised") && !Logged("column"));
   brokenPixels = 0; brokenClear = 1; tests.clear();
   assert(!WindowGPU::Create(&screen, 800, 600, &a, &dt1) && !dt1 && !liveBitmaps && !liveContexts);
   brokenClear = 0; brokenStencil = 1; tests.clear();
  assert(!WindowGPU::Create(&screen, 800, 600, &a, &dt1) && !dt1 && !liveBitmaps && !liveContexts);
  puts("PASS unsupported renderbuffer query + failing FBO draw or wrong clip mask -> software, all freed");
  brokenStencil = 0; dropForceSW = 1; tests.clear();  // the old route: clips through FBO stencil
  assert(!WindowGPU::Create(&screen, 800, 600, &a, &dt1) && !dt1 && !liveBitmaps && !liveContexts);
  assert(unsafeStencilDraws > 0 && Logged("pixel 0,400 read=1 rgba=ff0000ff expected argb=ff00ff00"));
  // Failure only: the failing column as runs of equal RGBA.
  assert(Logged("skia-gpu: column 0 rgba runs: ff0000ff@0-799"));
  dropForceSW = 0; maskFail = 1; unsafeStencilDraws = 0; tests.clear();
  assert(!WindowGPU::Create(&screen, 800, 600, &a, &dt1) && !dt1 && !liveBitmaps && !liveContexts);
  puts("PASS clips through FBO stencil, or a mask that cannot be made -> refused before the target exists");
  maskFail = 0; brokenBelow = 600; tests.clear();  // 800x800 target, rows past 600 dead
  assert(!WindowGPU::Create(&screen, 800, 600, &a, &dt1) && !dt1 && !liveBitmaps && !liveContexts);
  brokenBelow = 1 << 30; tests.clear(); freeGpuResourcesCalls = 0;
  WindowGPU* first = WindowGPU::Create(&screen, 800, 600, &a, &dt1);
  assert(first && dt1 && Current() == contextIds && assembledVersion == "2.0");
  assert(!mockUniform4f && realCalls > 0);
  assert(tests.size() == 3 && tests[0] == "target800x800" && tests[1] == "window" && tests[2] == "target800x503");
  assert(lastCacheResources == 1024 && lastCacheBytes == 16u * 1024u * 1024u);
  assert(freeGpuResourcesCalls == 2);  // after square target self-test and retained/copyrect self-test
  assert(static_cast<DrawTargetSkia*>(dt1.p)->desc.fStencilBits == 8);
  assert(Logged("renderer=\"R300 TinyGL Driver by Mark Olsen\" stencil=8 vram=128MB cache=16MB maxRenderTargetSize=800 "
                "(GL_MAX_RENDERBUFFER_SIZE unsupported; drew at 800, error 0x500; "
                "GL_MAX_TEXTURE_SIZE 2048)") &&
         Logged("on, window paints on the GPU 800x600"));
  {  // Path-mask cache: on unless MOZ_MORPHOS_PATHMASKCACHE is "0"; the verdict is logged.
    const char* expect = getenv("EXPECT_PATHMASKCACHE");
    const bool on = !expect || expect[0] == '1';
    assert(lastCaps.o.fAllowPathMaskCaching == on &&
           Logged(on ? "skia-gpu: path mask cache on (MOZ_MORPHOS_PATHMASKCACHE)"
                     : "skia-gpu: path mask cache off (MOZ_MORPHOS_PATHMASKCACHE)"));
    if (expect) { printf("PASS path mask cache %s as expected\n", on ? "on" : "off"); return 0; }
  }
  // The scroll copy self-test ran on the retained-size target with its own
  // scratch surface, passed, and says whether the env asks for the copy; the
  // stock copy-on-write probe logged its verdict once.
  const bool copyRequested = DrawTargetSkia::GPUCopyRectRequested();
  GrContext* live = new GrContext(0, GrContextOptions());
  RefPtr<DrawTargetSkia> probe = new DrawTargetSkia;
  probe->mOwnsGPUTexture = true; probe->mGrContext.p = live;
  assert(scratches.size() == 1 && scratches[0] == "target800x503" &&
         Logged(copyRequested ? "skia-gpu: gpu copyrect self-test passed 800x503, scroll copy on (MOZ_MORPHOS_GPUCOPYRECT)"
                              : "skia-gpu: gpu copyrect self-test passed 800x503, scroll copy off (MOZ_MORPHOS_GPUCOPYRECT)"));
  assert(copyRequested ? !probe->GPUCopyRectRefusal() : !strcmp(probe->GPUCopyRectRefusal(), "not requested"));
  const size_t records = logLines.size();
  puts("PASS bound 800 advertised only after an 800x800 target and the window drew and read back");
  assert(!WindowGPU::Create(&screen, 300, 200, &b, &dt2) && !dt2 && liveBitmaps == 1);
  puts("PASS second window stays software while another owns the GPU");

  tests.clear(); events.clear();
  const int firstId = contextIds;
  WindowGPU* second = WindowGPU::Create(&screen, 1024, 768, &a, &dt2);
  const int secondId = contextIds;
  assert(second && Current() == firstId);  // old layers are still released first
  assert(tests.size() == 1 && tests[0] == "target1024x1024");
  dt1 = nullptr;
  delete first;
  assert(Current() == contextIds && events.size() >= 4);
  assert(events[0] == "abandon" + std::to_string(firstId) && events[2] == "destroy" + std::to_string(firstId) && events[3] == "free");
  puts("PASS resize: larger bound re-admitted; old context current for its teardown");

  tests.clear();
  WindowGPU* small = WindowGPU::Create(&screen, 640, 480, &a, &dt3);
  assert(small && tests.empty() && lastCaps.maxRenderTargetSize() == 1024);
   dt3 = nullptr; delete small;
   rendererBufferMax = 4096;  // a driver that answers the query
   brokenClear = 1; tests.clear();
   assert(!WindowGPU::Create(&screen, 1600, 900, &a, &dt3) && !dt3 && Current() == secondId);
   assert(tests.size() == 1 && tests[0] == "target1600x1600");
   assert(logLines.size() == records + 1 && Logged("off: render target self-test failed 1600x900"));
   brokenClear = 0; tests.clear();
   WindowGPU* queried = WindowGPU::Create(&screen, 1600, 900, &a, &dt3);
   assert(queried && tests.size() == 1 && tests[0] == "target1600x1600" && lastCaps.maxRenderTargetSize() == 2048);
   dt3 = nullptr; delete queried; rendererBufferMax = 0;
   puts("PASS admitted bound reused; queried limits stay raw but do not bypass pixel admission");

  badRenderer = true;
  assert(!WindowGPU::Create(&screen, 640, 480, &a, &dt3) && Current() == secondId);
  badRenderer = false;
  assert(liveBitmaps == 1 && liveContexts == 1);
  puts("PASS other renderer frees everything and keeps the live context current");

  events.clear();
  second->Finish();
  assert(events.back() == "finish" + std::to_string(secondId));
  dt2 = nullptr;
  delete second;
  assert(Current() == 0 && !liveBitmaps && !liveContexts);
   // A failed resize is logged even if the same reason preceded admission.
   assert(logLines.size() == records + 2 && Logged("off: renderer is not the R300 driver"));
  assert(!unsafeStencilDraws && Logged("complex paths and clips use CPU masks"));
  // R3 on QEMU: the FBO passes, clipped fills miss the window's last row.
  // Test-only resets: the window test reruns and pixel records are logged again.
  mozilla::widget::sWindowTested = false; mozilla::widget::sPixelRecords = 0;
  windowMissesLastRow = 1; tests.clear();
  assert(!WindowGPU::Create(&screen, 1600, 900, &a, &dt1) && !dt1 && !liveBitmaps && !liveContexts);
  assert(tests.size() == 1 && tests[0] == "window");  // 1600 was admitted earlier
  assert(Logged("pixel 800,899 read=1 rgba=ff0000ff expected argb=ff0000ff") &&
         Logged("skia-gpu: column 800 rgba runs: 0000ffff@0-898 ff0000ff@899-899") &&
         // The probe: unclipped rect at x=600, analytic AA rect clip at x=1000.
         Logged("skia-gpu: column 600 rgba runs: 00ff00ff@0-898 ff0000ff@899-899") &&
         Logged("skia-gpu: column 1000 rgba runs: 0000ffff@0-449 ff0000ff@450-899") &&
         Logged("skia-gpu: window GL_VIEWPORT 0,0 900x700 error 0, bitmap 1600x900, "
                "program 7 uRTHeight@3=442f0000 error 0"));
  // No program bound at the failure: logged as such, nothing queried.
  mozilla::widget::sLoggedFailure = nullptr; mozilla::widget::sPixelRecords = 0; currentProgram = 0;
  assert(!WindowGPU::Create(&screen, 1600, 900, &a, &dt1) && !liveBitmaps && !liveContexts);
  assert(Logged("bitmap 1600x900, program 0 uRTHeight@-1=00000000 error 0"));
  currentProgram = 7;
  // Many runs: at most two records, the second marked as cut.
  size_t before = logLines.size();
  mozilla::widget::sPixelRecords = 0;windowMissesLastRow = 0; stripedWindow = 1;
  assert(!WindowGPU::Create(&screen, 1600, 900, &a, &dt1) && !liveBitmaps && !liveContexts);
  stripedWindow = 0;
  int columns = 0;
  for (size_t i = before; i < logLines.size(); ++i) columns += logLines[i].find("column 800 rgba runs: 00ff00ff@0-0 0000ffff@1-1") != std::string::npos;
  size_t last = before;
  for (size_t i = before; i < logLines.size(); ++i)
    if (logLines[i].find("skia-gpu: column 800 rgba runs:") == 0) last = i;
  const std::string& cut = logLines[last];
  assert(columns == 1 && cut.find("skia-gpu: column 800 rgba runs: ") == 0 &&
         cut.compare(cut.size() - 6, 6, " +more") == 0);
  assert(logLines.size() == before + 5);  // pixel, two column records, two probe columns
  // Measured R7 colours: CPU words uploaded as GL_BGRA bytes. Refused after
  // the window gate, before any DrawTarget, everything freed.
  mozilla::widget::sLoggedFailure = nullptr; mozilla::widget::sPixelRecords = 0;
  bgraUpload = 1; tests.clear();
  assert(!WindowGPU::Create(&screen, 1600, 900, &a, &dt1) && !dt1 && !liveBitmaps && !liveContexts);
  bgraUpload = 0;
  assert(tests.size() == 1 && tests[0] == "window" &&
         Logged("pixel 0,0 read=1 rgba=3412ff56 expected argb=ff123456") &&
         Logged("off: CPU colour texture self-test failed 1600x900"));
  puts("PASS CPU colour texture canary: BGRA-read native words refused before the target exists");
  // R8/R10: page canvases drawn through a software clip mask end white. The
  // image shader alone, then through an aliased concave clip; either failing
  // refuses the window before any DrawTarget, everything freed.
  for (int k = 0; k < 2; ++k) {
    mozilla::widget::sLoggedFailure = nullptr; mozilla::widget::sPixelRecords = 0;
    (k ? maskedImageEmpty : imageMissing) = 1; tests.clear();
    assert(!WindowGPU::Create(&screen, 1600, 900, &a, &dt1) && !dt1 && !liveBitmaps && !liveContexts);
    imageMissing = maskedImageEmpty = 0;
    assert(tests.size() == 1 && tests[0] == "window" &&
           Logged("pixel 64,168 read=1 rgba=00000000 expected argb=ffff0000") &&
           Logged(k ? "off: image through clip mask self-test failed 1600x900"
                    : "off: image shader self-test failed 1600x900"));
  }
  // The retained-size pass runs once on the first full-size window; failing it
  // keeps sRetainedTested false and refuses the window.
  for (int k = 0; k < 2; ++k) {
    mozilla::widget::sRetainedTested = false;
    mozilla::widget::sLoggedFailure = nullptr; mozilla::widget::sPixelRecords = 0;
    (k ? maskedImageEmpty : imageMissing) = 2; tests.clear();
    assert(!WindowGPU::Create(&screen, 950, 700, &a, &dt1) && !dt1 && !liveBitmaps && !liveContexts);
    imageMissing = maskedImageEmpty = 0;
    assert(mozilla::widget::sWindowTested && !mozilla::widget::sRetainedTested);
    assert(tests.size() == (k ? 1u : 2u) && tests.back() == "target950x603" &&
           Logged("pixel 64,168 read=1 rgba=00000000 expected argb=ffff0000") &&
           Logged(k ? "off: retained image through clip mask self-test failed 950x700"
                    : "off: retained image shader self-test failed 950x700"));
  }
  tests.clear();
  WindowGPU* page = WindowGPU::Create(&screen, 950, 700, &a, &dt1);
  assert(page && dt1 && mozilla::widget::sRetainedTested &&
         tests.size() == 1 && tests[0] == "target950x603");
  dt1 = nullptr; delete page;
  assert(!liveBitmaps && !liveContexts && !unsafeStencilDraws);
  puts("PASS image shader and image through clip mask: window and retained 950x603 target, a missing or uncovered image refused before the target exists");
  // The retained partial clear: a scissor from the other edge, or none at all,
  // refuses the window before any DrawTarget, everything freed.
  for (int k = 1; k <= 2; ++k) {
    mozilla::widget::sRetainedTested = false;
    mozilla::widget::sLoggedFailure = nullptr; mozilla::widget::sPixelRecords = 0;
    partialClear = k; tests.clear();
    assert(!WindowGPU::Create(&screen, 950, 700, &a, &dt1) && !dt1 && !liveBitmaps && !liveContexts);
    partialClear = 0;
    assert(tests.size() == 1 && tests[0] == "target950x603" &&
           Logged("pixel 64,32 read=1 rgba=ff0000ff expected argb=ff00ff00") &&
           Logged("off: retained partial clear self-test failed 950x700"));
  }
  assert(!unsafeStencilDraws);
  puts("PASS retained partial clear: a mirrored or lost scissored clear refused before the target exists");
  // The scroll copy self-test fails closed without refusing the window: a
  // blank kept area, a mirrored scissor or no scratch surface each leave the
  // GPU lane on and the copy unavailable; one log line for the failure.
  {
    size_t lines = 0;
    for (int k = 0; k < 3; ++k) {
      mozilla::widget::sRetainedTested = false;
      mozilla::widget::sPixelRecords = 0; tests.clear(); scratches.clear();
      (k == 0 ? fboSampleBlank : k == 1 ? copyMirrored : failBudgetedAt) = k == 2 ? 2 : 1;
      budgetedTargets = 0;
      WindowGPU* gpu = WindowGPU::Create(&screen, 950, 700, &a, &dt1);
      fboSampleBlank = copyMirrored = failBudgetedAt = 0;
      assert(gpu && dt1 && tests.size() == 1 && tests[0] == "target950x603");
      assert(!strcmp(probe->GPUCopyRectRefusal(), copyRequested ? "self-test failed" : "not requested"));
      assert(Logged("skia-gpu: off: gpu copyrect self-test failed 950x603, scroll repaints"));
      if (k == 0) {
        assert(Logged("pixel 96,40 read=1 rgba=00000000 expected argb=ff00ff00"));
      } else {
        // The failure line is not repeated; a mirrored scissor adds its pixel record.
        assert(logLines.size() == lines + (k == 1));
      }
      lines = logLines.size();
      dt1 = nullptr; delete gpu;
    }
    // A later context that passes does not bring it back.
    mozilla::widget::sRetainedTested = false;
    WindowGPU* gpu = WindowGPU::Create(&screen, 950, 700, &a, &dt1);
    assert(gpu && !strcmp(probe->GPUCopyRectRefusal(), copyRequested ? "self-test failed" : "not requested"));
    dt1 = nullptr; delete gpu;
    assert(!liveBitmaps && !liveContexts);
    probe = nullptr; live->unref();
  }
  puts("PASS gpu copyrect self-test: wrong pixels or no scratch -> copy unavailable, window stays on the GPU");
  {  // VRAM cache tiers and FreeGpuResources().
    const struct { ULONG vramMB; int wantRes; size_t wantMB; } tiers[] = {
      { 64, 512, 12 }, { 128, 1024, 16 }, { 256, 4096, 48 }, { 0, 1024, 16 }
    };
    for (const auto& t : tiers) {
      mockVramBytes = t.vramMB * 1024u * 1024u;
      freeGpuResourcesCalls = 0;
      WindowGPU* g = WindowGPU::Create(&screen, 640, 480, &a, &dt1);
      assert(g && dt1 && lastCacheResources == t.wantRes &&
             lastCacheBytes == t.wantMB * 1024u * 1024u);
      g->FreeGpuResources();
      assert(freeGpuResourcesCalls == 1);
      dt1 = nullptr; delete g;
    }
    mockVramBytes = 128u * 1024u * 1024u;
    assert(!liveBitmaps && !liveContexts);
  }
  puts("PASS VRAM cache tiers (64/128/256/unknown MB) and FreeGpuResources");
  {  // WindowGPU::Shutdown() refuses while a surface is live, then closes tinygl.library once empty.
    assert(tinyglOpenCount == 1 && liveInterfaces == 1);
    WindowGPU* g = WindowGPU::Create(&screen, 640, 480, &a, &dt1);
    assert(g && dt1);
    WindowGPU::Shutdown();
    assert(tinyglOpenCount == 1 && liveInterfaces == 1);
    dt1 = nullptr; delete g;
    WindowGPU::Shutdown();
    assert(tinyglOpenCount == 0 && liveInterfaces == 0 && Current() == 0);
    WindowGPU::Shutdown();
    assert(tinyglOpenCount == 0 && liveInterfaces == 0);
    // Re-opening after Shutdown() re-acquires tinygl.library and sInterface cleanly.
    WindowGPU* again = WindowGPU::Create(&screen, 640, 480, &a, &dt1);
    assert(again && dt1 && tinyglOpenCount == 1 && liveInterfaces == 1);
    dt1 = nullptr; delete again;
    WindowGPU::Shutdown();
    assert(tinyglOpenCount == 0 && liveInterfaces == 0 && !liveBitmaps && !liveContexts);
  }
  puts("PASS WindowGPU::Shutdown closes tinygl.library and releases GrGLInterface when no owner is live");
  puts("PASS all");
  return 0;
}
"""

# The mock above trusts fForceSWPathMasks; these pin what makes that true.
skia = here.parents[2] / "gfx/skia/skia"
apply = (skia / "src/gpu/GrClipStackClip.cpp").read_text()
apply = apply[apply.index("bool GrClipStackClip::apply(") :]
branch = apply.index("if (context->caps()->forceSWPathMasks()) {")
assert (
    branch < apply.index("UseSWOnlyPath(") < apply.index("attachStencilAttachment(rt)")
)
assert (
    "if (maskOpaque) {\n            return true;\n        }"
    in apply[branch : branch + 700]
)
assert "if (!result) {\n            return false;" in apply[branch : branch + 700]
assert (
    "fForceSWPathMasks = options.fForceSWPathMasks;"
    in (skia / "src/gpu/GrCaps.cpp").read_text()
)
assert (
    "prcOptions.fDisableAllPathRenderers = options.fForceSWPathMasks;"
    in (skia / "src/gpu/GrContext.cpp").read_text()
)
assert "options.fForceSWPathMasks = true;" in source

# The real program-key block from GrProgramDesc::Build, compiled against a
# minimal builder: render target size enters the key only when the option is
# on and the program reads the fragment position.
build = (skia / "src/gpu/GrProgramDesc.cpp").read_text()
start = build.index(
    "    // Mozilla: see GrContextOptions::fKeyProgramsByRenderTargetSize."
)
end = build.index("\n    }\n", start) + len("\n    }\n")
assert end < build.index("DO NOT MOVE HEADER ABOVE THIS LINE")
keycheck = (
    r"""
namespace keycheck {
struct GrProcessor { enum { kFragmentPosition_RequiredFeature = 1, kSampleLocations_RequiredFeature = 2 }; };
struct RT { int w, h; int width() const { return w; } int height() const { return h; } };
struct Pipeline { RT* rt; RT* getRenderTarget() const { return rt; } };
struct Caps { bool on; bool keyProgramsByRenderTargetSize() const { return on; } };
struct Builder { std::vector<uint32_t> key; void add32(uint32_t v) { key.push_back(v); } };
static std::vector<uint32_t> Key(bool on, int requiredFeatures, int w, int h) {
  Caps glslCaps{on}; RT rt{w, h}; Pipeline pipeline{&rt}; Builder b;
"""
    + build[start:end]
    + r"""
  return b.key;
}
}
static void KeyChecks() {
  using keycheck::Key;
  const int frag = keycheck::GrProcessor::kFragmentPosition_RequiredFeature;
  assert(Key(false, frag, 900, 900).empty() && Key(false, frag, 900, 700).empty());
  assert(Key(true, 0, 900, 900).empty() && Key(true, 2, 900, 700).empty());
  assert(Key(true, frag, 900, 900) != Key(true, frag, 900, 700));  // height
  assert(Key(true, frag, 900, 700) != Key(true, frag, 950, 700));  // width
  assert(Key(true, frag, 900, 700) == Key(true, frag, 900, 700));  // stable
  puts("PASS program key: size only for fragment-position programs with the option");
}
"""
)

# The real origin selection from GrProgramDesc::Build against tiny doubles:
# all 32 combinations of option, texture target, origin, sample-location
# feature and multisampling; only option + texture + single sample + no
# sample locations inverts, and the target's own origin never changes.
start = build.index("        GrSurfaceOrigin origin = rt->origin();")
end = build.index("KeyForSurfaceOrigin(origin);\n", start) + len(
    "KeyForSurfaceOrigin(origin);\n"
)
assert (
    build.index(
        "if (requiredFeatures & (GrProcessor::kFragmentPosition_RequiredFeature"
    )
    < start
)
keycheck += (
    r"""
namespace origincheck {
enum GrSurfaceOrigin { kTopLeft_GrSurfaceOrigin = 1, kBottomLeft_GrSurfaceOrigin = 2 };
struct GrProcessor { enum { kFragmentPosition_RequiredFeature = 1, kSampleLocations_RequiredFeature = 2 }; };
struct GrGLSLFragmentShaderBuilder { static uint8_t KeyForSurfaceOrigin(GrSurfaceOrigin o) { return o; } };
struct Caps { bool on; bool fboFragCoordTopLeft() const { return on; } };
struct RT {
  GrSurfaceOrigin o; bool tex; int samples;
  GrSurfaceOrigin origin() const { return o; }
  const RT* asTexture() const { return tex ? this : nullptr; }
  bool isStencilBufferMultisampled() const { return samples > 0; }
};
struct Header { uint8_t fSurfaceOriginKey; };
static uint8_t Key(bool on, bool tex, GrSurfaceOrigin o, int requiredFeatures, int samples) {
  Caps glslCaps{on}; RT target{o, tex, samples}; const RT* rt = &target; Header h{0}, *header = &h;
"""
    + build[start:end]
    + r"""
  assert(rt->origin() == o);
  return header->fSurfaceOriginKey;
}
}
static void OriginChecks() {
  using origincheck::Key; using origincheck::GrProcessor; using origincheck::GrSurfaceOrigin;
  int inverted = 0;
  for (int on = 0; on < 2; ++on) for (int tex = 0; tex < 2; ++tex) for (int top = 0; top < 2; ++top)
  for (int loc = 0; loc < 2; ++loc) for (int msaa = 0; msaa < 2; ++msaa) {
    const GrSurfaceOrigin o = top ? origincheck::kTopLeft_GrSurfaceOrigin : origincheck::kBottomLeft_GrSurfaceOrigin;
    const int features = GrProcessor::kFragmentPosition_RequiredFeature |
                         (loc ? GrProcessor::kSampleLocations_RequiredFeature : 0);
    const bool invert = on && tex && !loc && !msaa;
    const uint8_t want = invert ? (top ? origincheck::kBottomLeft_GrSurfaceOrigin : origincheck::kTopLeft_GrSurfaceOrigin) : o;
    assert(Key(on, tex, o, features, msaa ? 4 : 0) == want);
    inverted += invert;
  }
  assert(inverted == 2);
  // The bottom-left window and a bottom-left FBO no longer share a key.
  assert(Key(true, false, origincheck::kBottomLeft_GrSurfaceOrigin, 1, 0) != Key(true, true, origincheck::kBottomLeft_GrSurfaceOrigin, 1, 0));
  assert(Key(false, false, origincheck::kBottomLeft_GrSurfaceOrigin, 1, 0) == Key(false, true, origincheck::kBottomLeft_GrSurfaceOrigin, 1, 0));
  puts("PASS fragment origin: opposite key only for opted-in single-sample texture targets; target origin unchanged");
}
"""
)

# The real GrSkFilterQualityToGrFilterMode (SkGr.cpp), compiled against
# stand-ins; a copy without the integer test must fail the fractional case.
device_source = (skia / "src/gpu/SkGpuDevice.cpp").read_text()
nine = device_source[
    device_source.index("void SkGpuDevice::drawProducerNine(") : device_source.index(
        "void SkGpuDevice::drawImageNine("
    )
]
assert "nearestForIntegerTranslate" not in nine, (
    "nine-patch view omits per-piece stretching"
)
image_shader = (skia / "src/image/SkImageShader.cpp").read_text()
assert "nearestForIntegerTranslate() && !args.fLocalMatrix" in image_shader, (
    "wrapped shader has an additional sampling matrix"
)
sk_gr = (skia / "src/gpu/SkGr.cpp").read_text()
start = sk_gr.index("GrTextureParams::FilterMode GrSkFilterQualityToGrFilterMode(")
end = sk_gr.index("\n}\n", start) + 3
filter_fn = sk_gr[start:end]
integer_test = (
    "SkScalarIsInt(matrix.getTranslateX()) && SkScalarIsInt(matrix.getTranslateY())"
)
assert filter_fn.count(integer_test) == 1
filter_prelude = r"""
struct GrTextureParams { enum FilterMode { kNone_FilterMode, kBilerp_FilterMode, kMipMap_FilterMode }; };
enum SkFilterQuality { kNone_SkFilterQuality, kLow_SkFilterQuality, kMedium_SkFilterQuality, kHigh_SkFilterQuality, kBad_SkFilterQuality };
const float SK_Scalar1 = 1;
inline bool SkScalarIsInt(float x) { return x == std::floor(x); }
struct SkMatrix {
  enum { kTranslate_Mask = 1, kScale_Mask = 2, kAffine_Mask = 4, kPerspective_Mask = 8 };
  float m[9];
  static SkMatrix Make(float sx, float kx, float tx, float ky, float sy, float ty, float p0 = 0, float p1 = 0, float p2 = 1) {
    return {{sx, kx, tx, ky, sy, ty, p0, p1, p2}};
  }
  static SkMatrix T(float x, float y) { return Make(1, 0, x, 0, 1, y); }
  int getType() const {
    return (m[2] || m[5] ? kTranslate_Mask : 0) | (m[0] != 1 || m[4] != 1 ? kScale_Mask : 0) |
           (m[1] || m[3] ? kAffine_Mask : 0) | (m[6] || m[7] || m[8] != 1 ? kPerspective_Mask : 0);
  }
  float getTranslateX() const { return m[2]; }
  float getTranslateY() const { return m[5]; }
  float getMinScale() const { return std::min(std::fabs(m[0]), std::fabs(m[4])); }
  void setConcat(const SkMatrix& a, const SkMatrix& b) {
    SkMatrix r;
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j)
      r.m[3 * i + j] = a.m[3 * i] * b.m[j] + a.m[3 * i + 1] * b.m[3 + j] + a.m[3 * i + 2] * b.m[6 + j];
    *this = r;
  }
};
static bool stubBicubic; static GrTextureParams::FilterMode stubMode;
struct GrBicubicEffect { static bool ShouldUseBicubic(const SkMatrix&, GrTextureParams::FilterMode* f) { *f = stubMode; return stubBicubic; } };
enum { kInvalidPaint_SkError };
struct SkErrorInternals { static void SetError(int, const char*) {} };
"""
keycheck += (
    "\nnamespace filtercheck {"
    + filter_prelude
    + filter_fn
    + "}\n"
    + "namespace filterneg {"
    + filter_prelude
    + filter_fn.replace(integer_test, "true")
    + "}\n"
    + r"""
static void FilterChecks() {
  using filtercheck::SkMatrix; typedef filtercheck::GrTextureParams P;
  const SkMatrix I = SkMatrix::T(0, 0);
  auto mode = [](int q, const SkMatrix& v, const SkMatrix& l, bool on, bool* bicubic) {
    return filtercheck::GrSkFilterQualityToGrFilterMode(filtercheck::SkFilterQuality(q), v, l, bicubic, on);
  };
  bool bi;
  const struct { SkMatrix v, l; int netInteger; } cases[] = {
    { I, I, 1 }, { SkMatrix::T(3, -5), I, 1 }, { SkMatrix::T(-7, 4), I, 1 },
    { SkMatrix::T(10.5f, 0), SkMatrix::T(-0.5f, 2), 1 },             // view * local nets integer
    { SkMatrix::T(10, 0), SkMatrix::T(0.5f, 0), 0 },                 // fraction 0.5
    { SkMatrix::Make(2, 0, 0, 0, 2, 0), I, 0 },                      // scale 2
    { SkMatrix::Make(0, -1, 0, 1, 0, 0), I, 0 },                     // rotation 90
    { SkMatrix::Make(1, 0, 0, 0, 1, 0, 0.001f, 0, 1), I, 0 },        // perspective
    { SkMatrix::Make(16, 0, 48, 0, 8, 160), I, 0 },                  // 4x4 image -> 64x32 at (48,160)
  };
  for (const auto& c : cases) {
    assert(mode(1, c.v, c.l, false, &bi) == P::kBilerp_FilterMode && !bi);
    assert(mode(1, c.v, c.l, true, &bi) == (c.netInteger ? P::kNone_FilterMode : P::kBilerp_FilterMode) && !bi);
    assert(mode(0, c.v, c.l, true, &bi) == P::kNone_FilterMode);      // point stays point
  }
  // Medium: minifying stays MIP; 1:1 at an integer offset is bilinear, then nearest with the option.
  assert(mode(2, SkMatrix::Make(0.5f, 0, 3, 0, 0.5f, 3), I, true, &bi) == P::kMipMap_FilterMode);
  assert(mode(2, SkMatrix::T(3, 4), I, false, &bi) == P::kBilerp_FilterMode);
  assert(mode(2, SkMatrix::T(3, 4), I, true, &bi) == P::kNone_FilterMode);
  // High: bicubic is left alone.
  filtercheck::stubBicubic = true; filtercheck::stubMode = P::kNone_FilterMode;
  assert(mode(3, SkMatrix::T(3, 4), I, true, &bi) == P::kNone_FilterMode && bi);
  filtercheck::stubBicubic = false; filtercheck::stubMode = P::kMipMap_FilterMode;
  assert(mode(3, SkMatrix::T(3, 4), I, true, &bi) == P::kMipMap_FilterMode && !bi);
  // Without the integer test the 0.5 offset would sample nearest: the check above catches it.
  bool nb;
  assert(filterneg::GrSkFilterQualityToGrFilterMode(filterneg::kLow_SkFilterQuality, filterneg::SkMatrix::T(10, 0),
                                                    filterneg::SkMatrix::T(0.5f, 0), &nb, true) ==
         filterneg::GrTextureParams::kNone_FilterMode);
  puts("PASS filter: nearest only for bilinear 1:1 integer offsets with the option; point, MIP, bicubic, scaled unchanged");
}
"""
)

# The real GrGLGpu::flushScissor and GrGLIRect, compiled against stand-ins.
gl_gpu = (skia / "src/gpu/gl/GrGLGpu.cpp").read_text()
start = gl_gpu.index("void GrGLGpu::flushScissor(")
end = gl_gpu.index("\n}\n", start) + 3
irect = (skia / "src/gpu/gl/GrGLIRect.h").read_text()
irect = irect[
    irect.index("struct GrGLIRect {") : irect.index(
        "\n};", irect.index("struct GrGLIRect {")
    )
    + 3
]
keycheck += (
    r"""
namespace scissorcheck {
typedef int GrGLint; typedef int GrGLsizei;
enum GrSurfaceOrigin { kTopLeft_GrSurfaceOrigin = 1, kBottomLeft_GrSurfaceOrigin = 2 };
struct SkIRect { int fLeft, fTop, fRight, fBottom; int x() const { return fLeft; } int y() const { return fTop; }
                 int width() const { return fRight - fLeft; } int height() const { return fBottom - fTop; } };
struct GrGLInterface { mutable int calls = 0; mutable int s[4];
  void Scissor(int x, int y, int w, int h) const { ++calls; s[0] = x; s[1] = y; s[2] = w; s[3] = h; }
  void Viewport(int, int, int, int) const {} void Enable(int) const {} };
#define GR_GL_CALL(gl, X) (gl)->X
#define GR_GL_GetIntegerv(gl, e, p) (void)0
#define GR_STATIC_ASSERT(x) static_assert(x, "")
#define SkASSERT(x) assert(x)
"""
    + irect
    + r"""
struct GrScissorState { bool on; SkIRect r; bool enabled() const { return on; } const SkIRect& rect() const { return r; } };
struct GrCaps { bool flag; bool fboScissorTopLeft() const { return flag; } };
struct GrGLRenderTarget {
  GrSurfaceOrigin o; bool tex; int samples;
  GrSurfaceOrigin origin() const { return o; }
  const GrGLRenderTarget* asTexture() const { return tex ? this : nullptr; }
  bool isStencilBufferMultisampled() const { return samples > 0; }
};
enum { kYes_TriState = 1, GR_GL_SCISSOR_TEST = 0xC11 };
struct GrGLGpu {
  GrCaps fCaps; GrGLInterface gl; int disabled = 0;
  struct { GrGLIRect fRect; int fEnabled; } fHWScissorSettings;
  const GrCaps* caps() const { return &fCaps; }
  const GrGLInterface* glInterface() const { return &gl; }
  void disableScissor() { ++disabled; }
  void flushScissor(const GrScissorState&, const GrGLIRect&, const GrGLRenderTarget*);
};
#define GL_CALL(X) this->glInterface()->X
"""
    + gl_gpu[start:end]
    + r"""
#undef GL_CALL
#undef GR_GL_CALL
#undef GR_GL_GetIntegerv
#undef GR_STATIC_ASSERT
#undef SkASSERT
}
static void ScissorChecks() {
  using scissorcheck::GrGLGpu; using scissorcheck::GrGLRenderTarget; using scissorcheck::GrGLIRect;
  using scissorcheck::GrScissorState; using scissorcheck::GrSurfaceOrigin;
  int mirrored = 0;
  for (int on = 0; on < 2; ++on) for (int tex = 0; tex < 2; ++tex) for (int top = 0; top < 2; ++top)
  for (int msaa = 0; msaa < 2; ++msaa) for (int off = 0; off < 2; ++off) {
    GrGLGpu gpu; gpu.fCaps.flag = on; gpu.fHWScissorSettings.fRect.invalidate(); gpu.fHWScissorSettings.fEnabled = 0;
    const GrSurfaceOrigin o = top ? scissorcheck::kTopLeft_GrSurfaceOrigin : scissorcheck::kBottomLeft_GrSurfaceOrigin;
    const GrGLRenderTarget rt{o, bool(tex), msaa ? 4 : 0};
    const GrGLIRect vp{off ? 5 : 0, off ? 7 : 0, 950, 603};             // custom viewport with an offset
    gpu.flushScissor(GrScissorState{true, {48, 16, 80, 48}}, vp, &rt);
    const bool invert = on && tex && !msaa;
    const bool bottomUp = (o == scissorcheck::kBottomLeft_GrSurfaceOrigin) != invert;
    assert(rt.origin() == o && gpu.gl.calls == 1 && !gpu.disabled);
    assert(gpu.gl.s[0] == vp.fLeft + 48 && gpu.gl.s[2] == 32 && gpu.gl.s[3] == 32);
    assert(gpu.gl.s[1] == vp.fBottom + (bottomUp ? 603 - 16 - 32 : 16));
    mirrored += invert;
  }
  assert(mirrored == 4);  // texture, single sample, option on: both origins, both viewports
  {  // a scissor covering the viewport still falls through to disable
    GrGLGpu gpu; gpu.fCaps.flag = true; gpu.fHWScissorSettings.fRect.invalidate(); gpu.fHWScissorSettings.fEnabled = 0;
    const GrGLRenderTarget rt{scissorcheck::kBottomLeft_GrSurfaceOrigin, true, 0};
    gpu.flushScissor(GrScissorState{true, {0, 0, 950, 603}}, GrGLIRect{0, 0, 950, 603}, &rt);
    assert(gpu.gl.calls == 0 && gpu.disabled == 1);
  }
  puts("PASS scissor: opposite edge only for opted-in single-sample texture targets, custom viewport kept, target origin unchanged");
}
"""
)

caps_source = (skia / "src/gpu/gl/GrGLCaps.cpp").read_text()
start = caps_source.index("    if (contextOptions.fUseBGRA8888NativeWords)")
end = caps_source.index("\n    }", start) + len("\n    }")
assert caps_source.index("this->initConfigTable(") < start
defines = (skia / "src/gpu/gl/GrGLDefines.h").read_text()
packed_define = next(
    line
    for line in defines.splitlines()
    if line.startswith("#define GR_GL_UNSIGNED_INT_8_8_8_8_REV ")
)
keycheck += (
    packed_define
    + r"""
namespace formatcheck {
enum { kRGBA_8888_GrPixelConfig, kBGRA_8888_GrPixelConfig, kSBGRA_8888_GrPixelConfig, kAlpha_8_GrPixelConfig };
static std::vector<uint32_t> Types(bool on) {
  GrContextOptions contextOptions;
  assert(!contextOptions.fUseBGRA8888NativeWords);
  contextOptions.fUseBGRA8888NativeWords = on;
  struct Formats { uint32_t fExternalType; };
  struct Config { Formats fFormats; } fConfigTable[4] = {{{0x1401}}, {{0x1401}}, {{0x1401}}, {{0x1401}}};
"""
    + caps_source[start:end]
    + r"""
  return {fConfigTable[0].fFormats.fExternalType, fConfigTable[1].fFormats.fExternalType,
          fConfigTable[2].fFormats.fExternalType, fConfigTable[3].fFormats.fExternalType};
}
}
static void FormatChecks() {
  assert(formatcheck::Types(false) == std::vector<uint32_t>({0x1401, 0x1401, 0x1401, 0x1401}));
  assert(formatcheck::Types(true) == std::vector<uint32_t>({0x1401, 0x8367, 0x8367, 0x1401}));
  puts("PASS native BGRA transfer type: opt-in REV for BGRA only; RGBA/A8 and default unchanged");
}
"""
)

# ImageThroughMask's expected colours, recomputed from its own image, matrix,
# rect and notch: GL_LINEAR at each pixel centre must only touch texels of one
# colour (edge rows clamp), and every sample must sit > 2 px from the notch.
helper = source[source.index("ImageThroughMask(SkCanvas* aCanvas, bool aClip)") :]
helper = helper[: helper.index("\n}\n")]
names = dict(re.findall(r"(\w) = (0x[0-9a-f]{8})", helper))
quads = [
    int(names[n], 16)
    for n in re.search(r"quads\[16\] = \{([^}]*)\}", helper)
    .group(1)
    .replace(" ", "")
    .split(",")
]
sx, sy = map(float, re.search(r"MakeScale\((\d+), (\d+)\)", helper).groups())
tx, ty = map(float, re.search(r"postTranslate\((\d+), (\d+)\)", helper).groups())
rx, ry, rw, rh = map(
    float, re.search(r"MakeXYWH\((\d+), (\d+), (\d+), (\d+)\)", helper).groups()
)
notch = [
    tuple(map(float, xy))
    for xy in re.findall(r"(?:moveTo|lineTo)\((\d+), (\d+)\)", helper)
]
samples = re.findall(
    r"\{ (\d+), (\d+), (\w), (\w) \}", helper[helper.index("samples[]") :]
)
assert len(quads) == 16 and len(notch) == 5 and len(samples) == 7


def texels(u, n):
    f = u - 0.5
    i0 = int(f // 1)
    return {
        min(max(i, 0), n - 1)
        for i, w in ((i0, 1 - (f - i0)), (i0 + 1, f - i0))
        if w > 0
    }


def inside(x, y):
    c = False
    for (x1, y1), (x2, y2) in zip(notch, notch[1:] + notch[:1]):
        if (y1 > y) != (y2 > y) and x < (x2 - x1) * (y - y1) / (y2 - y1) + x1:
            c = not c
    return c


def edge_distance(x, y):
    d = []
    for (x1, y1), (x2, y2) in zip(notch, notch[1:] + notch[:1]):
        t = max(
            0,
            min(
                1,
                ((x - x1) * (x2 - x1) + (y - y1) * (y2 - y1))
                / ((x2 - x1) ** 2 + (y2 - y1) ** 2),
            ),
        )
        d.append(((x - x1 - t * (x2 - x1)) ** 2 + (y - y1 - t * (y2 - y1)) ** 2) ** 0.5)
    return min(d)


for x, y, plain, clipped in samples:
    cx, cy = int(x) + 0.5, int(y) + 0.5
    want = 0
    if rx <= cx < rx + rw and ry <= cy < ry + rh:
        colours = {
            quads[j * 4 + i]
            for i in texels((cx - tx) / sx, 4)
            for j in texels((cy - ty) / sy, 4)
        }
        assert len(colours) == 1, (x, y, colours)
        want = colours.pop()
    assert (int(names[plain], 16) if plain != "0" else 0) == want, (x, y)
    assert (int(names[clipped], 16) if clipped != "0" else 0) == (
        want if inside(cx, cy) else 0
    ), (x, y)
    assert edge_distance(cx, cy) > 2, (x, y, edge_distance(cx, cy))
print(
    "PASS image-through-mask samples: one-colour bilinear footprints, clip side > 2 px from the notch"
)

with tempfile.TemporaryDirectory(prefix="window-gpu-") as d:
    cpp = Path(d) / "check.cpp"
    cpp.write_text(prelude + header + source + keycheck + checks)
    exe = Path(d) / "check"
    subprocess.run(
        [
            os.environ.get("CXX", "clang++"),
            "-std=c++11",
            "-O1",
            "-g",
            "-Wall",
            "-fsanitize=address,undefined",
            str(cpp),
            "-o",
            str(exe),
        ],
        check=True,
    )
    env = {
        k: v
        for k, v in os.environ.items()
        if k not in ("MOZ_MORPHOS_SKIA_GPU", "MOZ_TEST_GPU_PREF", "MOZ_MORPHOS_PATHMASKCACHE", "MOZ_MORPHOS_GPUCOPYRECT")
    }
    env["ASAN_OPTIONS"] = "halt_on_error=1"

    def run(mode, **vars):
        print(
            subprocess.run(
                [str(exe)] + ([mode] if mode else []),
                env=dict(env, **vars),
                check=True,
                stdout=subprocess.PIPE,
                text=True,
            ).stdout,
            end="",
        )

    # The user's off switch (or a tester's MOZ_MORPHOS_SKIA_GPU=0 over a checked
    # pref): no GPU target.
    run(None, MOZ_TEST_GPU_PREF="0")
    run(None, MOZ_TEST_GPU_PREF="1", MOZ_MORPHOS_SKIA_GPU="0")

    # A fresh profile: no pref set, no env, the shipped default is on.
    run("on")
    # Path-mask cache gate (default on; only a trimmed "0" turns it off). The
    # default run above asserted on with the variable unset.
    for value, expect in [("0", "0"), ("0\n", "0"), ("1", "1"), ("", "1"), ("00", "1")]:
        run("on", MOZ_MORPHOS_PATHMASKCACHE=value, EXPECT_PATHMASKCACHE=expect)
    # Scroll copy gate (default off; only a trimmed "1" asks for it), then the
    # whole admission run again with it requested.
    run("copyrect")
    for value, expect in [("0", "0"), ("", "0"), ("11", "0"), ("yes", "0"), ("1", "1"), ("1\n", "1")]:
        run("copyrect", MOZ_MORPHOS_GPUCOPYRECT=value, EXPECT_GPUCOPYRECT=expect)
    run("on", MOZ_MORPHOS_GPUCOPYRECT="1")

    # Negative controls for the scroll copy: each mutation of the shipped code
    # must fail the copyrect checks.
    mutations = {
        "snapshot held across the draw (copy-on-write)": [
            ("  paint.setBlendMode(SkBlendMode::kSrc);\n  {\n", "  paint.setBlendMode(SkBlendMode::kSrc);\n"),
            ("    scratch->flush();\n  }\n", "    scratch->flush();\n"),
        ],
        "destination offset reversed": [
            ("aDestination.y() - aSource.y()", "aSource.y() - aDestination.y()"),
        ],
        "no destination clip": [
            ("                   kReplace_SkClipOp);\n", "                   kReplace_SkClipOp);\n  canvas->restore(); canvas->save();\n"),
        ],
        "failed self-test not final": [
            ("aPassed && sGPUCopyRectSelfTest >= 0 ? 1 : -1", "aPassed ? 1 : -1"),
        ],
        "repaint decision ignores the copy": [
            ("return aGPULane && aNoSelfCopy && !aGPUCopy;", "return aGPULane && aNoSelfCopy;"),
        ],
    }
    for name, edits in mutations.items():
        mutant = prelude
        for old, new in edits:
            assert mutant.count(old) == 1, (name, old)
            mutant = mutant.replace(old, new)
        cpp.write_text(mutant + header + source + keycheck + checks)
        subprocess.run(
            [os.environ.get("CXX", "clang++"), "-std=c++11", "-O1", "-g", "-w",
             "-fsanitize=address,undefined", str(cpp), "-o", str(exe)],
            check=True,
        )
        r = subprocess.run(
            [str(exe), "copyrect"],
            env=dict(env, MOZ_MORPHOS_GPUCOPYRECT="1", EXPECT_GPUCOPYRECT="1"),
            preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_CORE, (0, 0)),
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        assert r.returncode != 0, "negative control passed: " + name
        print("PASS negative: " + name + " fails the copyrect checks")


# Retained layer buffers: the actual ContentClientBasic lookup and buffer
# choice and WindowSurfaceMorphOS::GpuDrawTarget, with the widget answering
# NS_NATIVE_GRAPHIC as nsWindow::GetNativeData does.
content = (engine / "gfx/layers/client/ContentClient.cpp").read_text()
window = (engine / "widget/morphos/nsWindow.cpp").read_text()
assert re.search(
    r"case NS_NATIVE_GRAPHIC:\n(?:\s*//[^\n]*\n)*\s*return mSurface\.GpuDrawTarget\(\);",
    window,
)
retained = (
    r"""
#define XP_MORPHOS 1
#include <cassert>
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#define MOZ_ASSERT assert
#define NS_NATIVE_GRAPHIC 1
static std::vector<std::string> logLines;
static void MorphOSTraceFile(const char* file, const char* fmt, ...) {
  assert(!strcmp(file, "bluefox-gpu.log"));
  char line[160]; va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof(line), fmt, ap); va_end(ap);
  logLines.push_back(line);
}
// The gate is compiled from the shipped sources (appended after this prelude);
// only the profile is faked, with the default the preference ships.
namespace mozilla {
struct Preferences {
  static bool GetBool(const char* aName, bool aDefault) {
    assert(!strcmp(aName, "morphos.gpu.acceleration"));
    const char* value = getenv("MOZ_TEST_GPU_PREF");
    return value ? value[0] == '1' : aDefault;
  }
};
}
int MorphOSGPULaneRequested(int aPrefEnabled, const char* aEnvValue);
template<class T> struct RefPtr {
  std::shared_ptr<T> p;
  RefPtr() {}
  RefPtr(std::nullptr_t) {}
  RefPtr(std::shared_ptr<T> q) : p(q) {}
  RefPtr forget() { RefPtr r = *this; p.reset(); return r; }
  T* operator->() const { return p.get(); }
  operator T*() const { return p.get(); }
};
namespace gfx {
enum class DrawTargetType { SOFTWARE_RASTER, HARDWARE_RASTER };
enum class SurfaceFormat { B8G8R8A8 };
enum class BackendType { CAIRO, SKIA };
struct IntSize { int width, height; IntSize(int w, int h) : width(w), height(h) {} };
struct IntRect { int x, y, width, height; };
static int current = 99, similarCalls;
static bool gpuFails;
struct DrawTarget {
  DrawTargetType type; int ctx;
  DrawTargetType GetType() const { return type; }
  BackendType GetBackendType() const { return ctx ? BackendType::SKIA : BackendType::CAIRO; }
  RefPtr<DrawTarget> CreateSimilarDrawTarget(IntSize, SurfaceFormat) const {
    assert(current == ctx); ++similarCalls;  // the window's context, made current
    return std::make_shared<DrawTarget>(DrawTarget{gpuFails ? DrawTargetType::SOFTWARE_RASTER : type, ctx});
  }
};
}
using namespace gfx;
enum class ContentType { COLOR };
typedef ContentType gfxContentType;
enum class LogReason { AlphaWithBasicClient };
struct Crash { template<class T> Crash& operator<<(T) { return *this; } };
static Crash gfxDevCrash(LogReason) { return {}; }
static int cpuBuffers;
struct gfxPlatform {
  static gfxPlatform* GetPlatform() { static gfxPlatform p; return &p; }
  static bool MorphOSGPUAccelerationEnabled();
  SurfaceFormat Optimal2DFormatForContent(ContentType) { return SurfaceFormat::B8G8R8A8; }
  RefPtr<DrawTarget> CreateDrawTargetForBackend(BackendType, IntSize, SurfaceFormat) {
    ++cpuBuffers; return std::make_shared<DrawTarget>(DrawTarget{DrawTargetType::SOFTWARE_RASTER, 0});
  }
};
struct WindowGPU { int ctx; void MakeCurrent() { current = ctx; } };
class WindowSurfaceMorphOS {
 public:
  WindowGPU* mGPU = nullptr;
  RefPtr<DrawTarget> mDrawTarget;
  DrawTarget* GpuDrawTarget();
};
"""
    + body(
        (engine / "widget/morphos/WindowSurfaceMorphOS.cpp").read_text(),
        "DrawTarget*\nWindowSurfaceMorphOS::GpuDrawTarget()",
    )
    + r"""
struct nsIWidget {
  WindowSurfaceMorphOS* surface;
  void* GetNativeData(unsigned key) { assert(key == NS_NATIVE_GRAPHIC); return surface->GpuDrawTarget(); }
};
struct BasicLayerManager {
  nsIWidget* widget;
  nsIWidget* GetRetainerWidget() { return widget; }
};
struct LayerManager { BasicLayerManager* basic; BasicLayerManager* AsBasicLayerManager() { return basic; } };
struct PaintedLayer { LayerManager* manager; LayerManager* Manager() { return manager; } };
struct RotatedContentBuffer {
  struct PaintState {};
  enum { BUFFER_COMPONENT_ALPHA = 2 };
  RefPtr<DrawTarget> buffer;
  virtual ~RotatedContentBuffer() {}
  virtual void CreateBuffer(ContentType, const IntRect&, uint32_t,
                            RefPtr<gfx::DrawTarget>*, RefPtr<gfx::DrawTarget>*) = 0;
  PaintState BeginPaint(PaintedLayer*, uint32_t) {
    RefPtr<DrawTarget> black, white;
    CreateBuffer(ContentType::COLOR, IntRect{0, 0, 8, 4}, 0, &black, &white);
    buffer = black;
    return {};
  }
};
struct ContentClientBasic : RotatedContentBuffer {
  BackendType mBackend = BackendType::CAIRO;
  DrawTarget* mGpuReference = nullptr;
  PaintState BeginPaintBuffer(PaintedLayer*, uint32_t);
  void CreateBuffer(ContentType, const IntRect&, uint32_t,
                    RefPtr<gfx::DrawTarget>*, RefPtr<gfx::DrawTarget>*) override;
};
"""
    + body(
        content,
        "RotatedContentBuffer::PaintState\nContentClientBasic::BeginPaintBuffer(",
    )
    + body(content, "void\nContentClientBasic::CreateBuffer(")
    + r"""
static DrawTargetType Paint(LayerManager& lm) {
  ContentClientBasic client;
  PaintedLayer layer{&lm};
  client.BeginPaintBuffer(&layer, 0);
  assert(!client.mGpuReference && client.buffer);  // raw only during BeginPaint
  return client.buffer->GetType();
}
int main(int argc, char**) {
  const bool logOn = argc > 1;
  WindowSurfaceMorphOS software;
  software.mDrawTarget = std::make_shared<DrawTarget>(DrawTarget{DrawTargetType::SOFTWARE_RASTER, 0});
  nsIWidget softWidget{&software};
  BasicLayerManager softBasic{&softWidget}, noWidget{nullptr};
  LayerManager soft{&softBasic}, noManager{nullptr}, widgetless{&noWidget};
  assert(Paint(soft) == DrawTargetType::SOFTWARE_RASTER);
  assert(Paint(noManager) == DrawTargetType::SOFTWARE_RASTER);
  assert(Paint(widgetless) == DrawTargetType::SOFTWARE_RASTER);
  assert(current == 99 && similarCalls == 0 && cpuBuffers == 3);  // no GL touched

  WindowGPU gpu{2};
  WindowSurfaceMorphOS window;
  window.mGPU = &gpu;
  window.mDrawTarget = std::make_shared<DrawTarget>(DrawTarget{DrawTargetType::HARDWARE_RASTER, 2});
  nsIWidget gpuWidget{&window};
  BasicLayerManager gpuBasic{&gpuWidget};  // no paint target: a refresh validate
  LayerManager hw{&gpuBasic};
  assert(Paint(hw) == DrawTargetType::HARDWARE_RASTER && similarCalls == 1 && cpuBuffers == 3);
  current = 99;
  gpuFails = true;  // Skia's quiet raster fallback stays a CPU buffer
  assert(Paint(hw) == DrawTargetType::SOFTWARE_RASTER && similarCalls == 2 && cpuBuffers == 4);

  if (logOn) {
    assert(logLines.size() == 5);
    assert(logLines[0] == "retained-buffer: cpu 8x4 reference=0");
    assert(logLines[3] == "retained-buffer: gpu 8x4 reference=1");
    assert(logLines[4] == "retained-buffer: cpu 8x4 reference=1");
    for (int i = 0; i < 20; ++i) Paint(soft);
    assert(logLines.size() == 16);  // bounded
  } else {
    assert(logLines.empty());
  }
  puts("PASS retained buffers: GPU from the widget without a paint target, context current; CPU otherwise");
}
"""
    + "\n// gfxPlatformMorphOS.cpp has this at file scope (its gfx namespace is\n"
    + "// replaced by the global one in this prelude).\n"
    + "using namespace mozilla;\n"
    + body(compat, "int\nMorphOSEnvValueIsOne(")
    + body(compat, "int\nMorphOSEnvValueIsZero(")
    + body(compat, "int\nMorphOSGPULaneRequested(")
    + body(
        (engine / "gfx/thebes/gfxPlatformMorphOS.cpp").read_text(),
        "bool\ngfxPlatform::MorphOSGPUAccelerationEnabled(",
    )
)
os.makedirs("/tmp/opencode", exist_ok=True)
with tempfile.TemporaryDirectory(prefix="retained-gpu-", dir="/tmp/opencode") as d:
    cpp = Path(d) / "retained.cpp"
    cpp.write_text(retained)
    exe = Path(d) / "retained"
    subprocess.run(
        [
            os.environ.get("CXX", "clang++"),
            "-std=c++11",
            "-O1",
            "-g",
            "-Wall",
            "-fsanitize=address,undefined",
            str(cpp),
            "-o",
            str(exe),
        ],
        check=True,
    )
    env = {
        k: v
        for k, v in os.environ.items()
        if k not in ("MOZ_MORPHOS_SKIA_GPU", "MOZ_TEST_GPU_PREF")
    }
    env["ASAN_OPTIONS"] = "halt_on_error=1"
    # The user's off switch: the retained-buffer trace stays silent.
    print(
        subprocess.run(
            [str(exe)],
            env=dict(env, MOZ_TEST_GPU_PREF="0"),
            check=True,
            stdout=subprocess.PIPE,
            text=True,
        ).stdout,
        end="",
    )
    # Fresh profile, no env: the shipped default traces.
    print(
        subprocess.run(
            [str(exe), "on"], env=env, check=True, stdout=subprocess.PIPE, text=True
        ).stdout,
        end="",
    )

# Glyph coordinates: the actual blob vertex writer (regen_vertices) and the
# actual batch copy. Default: blob bytes reach the GPU as written (unsigned
# shorts). With fFloatGlyphTexCoords: same position and colour, then the same
# normalized coordinates as floats, 4 bytes wider per vertex.
gpu = engine / "gfx/skia/skia/src/gpu"
regen = (gpu / "text/GrAtlasTextBlob_regenInBatch.cpp").read_text()
batch = (gpu / "batches/GrAtlasTextBatch.cpp").read_text()
regen_fn = regen[
    regen.index(
        "template <bool regenPos, bool regenCol, bool regenTexCoords>\ninline void regen_vertices"
    ) :
]
regen_fn = regen_fn[: regen_fn.index("\n}\n") + 3]
copy_fn = body(batch, "static unsigned char* CopyWithFloatTexCoords(")
for path, n in [
    ("effects/GrBitmapTextGeoProc.cpp", 1),
    ("effects/GrDistanceFieldGeoProc.cpp", 2),
]:
    assert (gpu / path).read_text().count(
        "floatTexCoords ? kVec2f_GrVertexAttribType"
    ) == n, path
assert (
    batch.count("floatTexCoords);") == 5
)  # setupDfProcessor, bitmap + 3 distance-field Makes
assert (
    "makeVertexSpace(gpuStride," in batch
    and "target->caps().floatGlyphTexCoords()" in batch
)
assert "options.fFloatGlyphTexCoords = true;" in source
glyph = (
    r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#define SkASSERT assert
#define SK_DistanceFieldInset 2
typedef float SkScalar; typedef uint32_t SkColor; typedef uint32_t GrColor;
struct SkPoint { float fX, fY; };
struct SkIPoint16 { int16_t fX, fY; };
struct Bounds { int w, h; int width() const { return w; } int height() const { return h; } };
struct GrGlyph { Bounds fBounds; SkIPoint16 fAtlasLocation; };
"""
    + regen_fn
    + copy_fn
    + r"""
static float F(const unsigned char* p) { float f; memcpy(&f, p, 4); return f; }
int main(int argc, char**) {
  const bool mutated = argc > 1;
  // A8 vertex: float2 pos, colour, ushort2 uv (stride 16); ARGB: no colour (12).
  for (size_t stride : {size_t(16), size_t(12)}) {
    unsigned char blob[4 * 16] = {};
    for (int i = 0; i < 4; ++i) { const float p[2] = {10.0f + i, 20.0f}; memcpy(blob + i * stride, p, 8); }
    GrGlyph g{{16, 8}, {512, 256}};  // a 16x8 glyph at (512,256) of the 2048^2 A8 atlas
    regen_vertices<false, true, true>((intptr_t)blob, &g, stride, false, 0, 0, 11, 11, 0x11223344u);
    unsigned char raw[4 * 16], fl[4 * 20];
    memcpy(raw, blob, 4 * stride);  // default path: the memcpy
    unsigned char* end = CopyWithFloatTexCoords(fl, blob, 4 * stride, stride);
    const size_t head = stride - 4, wide = stride + 4;
    assert(end == fl + 4 * wide);
    const uint16_t u0 = 512 * 65535 >> 11, v0 = 256 * 65535 >> 11;
    const uint16_t u1 = 528 * 65535 >> 11, v1 = 264 * 65535 >> 11;
    const uint16_t want[4][2] = {{u0, v0}, {u0, v1}, {u1, v1}, {u1, v0}};
    for (int i = 0; i < 4; ++i) {
      uint16_t us[2]; memcpy(us, raw + i * stride + head, 4);
      assert(us[0] == want[i][0] && us[1] == want[i][1]);           // default unchanged
      assert(!memcmp(fl + i * wide, raw + i * stride, head));         // pos (+ colour) kept
      if (stride == 16) { uint32_t c; memcpy(&c, fl + i * wide + 8, 4); assert(c == 0x11223344u); }
      const float fu = F(fl + i * wide + head), fv = F(fl + i * wide + head + 4);
      assert(fu == want[i][0] / 65535.0f && fv == want[i][1] / 65535.0f);
      assert(fu > 0.24f && fu < 0.26f && fv > 0.12f && fv < 0.13f);   // ~ (512..528)/2048, (256..264)/2048
      // Negative: the unsigned-short bytes read as the float attribute are not the coordinate.
      assert(F(raw + i * stride + head) != fu);
    }
  }
  if (mutated) return 0;
  puts("PASS glyph coords: default ushort layout unchanged; private float layout keeps pos/colour, normalized floats, stride +4");
}
"""
)
os.makedirs("/tmp/opencode", exist_ok=True)
with tempfile.TemporaryDirectory(prefix="glyph-float-", dir="/tmp/opencode") as d:
    for tag, text in [
        ("actual", glyph),
        (
            "no-normalize",
            glyph.replace(
                "uv[0] / 65535.0f, uv[1] / 65535.0f", "float(uv[0]), float(uv[1])"
            ),
        ),
    ]:
        assert text != glyph or tag == "actual"
        cpp = Path(d) / (tag + ".cpp")
        cpp.write_text(text)
        exe = Path(d) / tag
        subprocess.run(
            [
                os.environ.get("CXX", "clang++"),
                "-std=c++11",
                "-O1",
                "-g",
                "-Wall",
                "-fsanitize=address,undefined",
                str(cpp),
                "-o",
                str(exe),
            ],
            check=True,
        )
        r = subprocess.run(
            [str(exe)] + ([] if tag == "actual" else ["m"]),
            preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_CORE, (0, 0)),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            env={**os.environ, "ASAN_OPTIONS": "halt_on_error=1"},
        )
        if tag == "actual":
            assert r.returncode == 0, r.stderr
            print(r.stdout, end="")
        else:
            assert r.returncode != 0, "negative control passed"
            print("PASS negative: unnormalized float writes fail the glyph check")
