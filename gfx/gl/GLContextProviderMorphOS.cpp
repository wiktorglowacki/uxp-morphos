/* -*- Mode: C++; tab-width: 20; indent-tabs-mode: nil; c-basic-offset: 4 -*-
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * WebGL on MorphOS through TinyGL (R300 driver), non-conformant by design.
 *
 * One TinyGL context per GLContext, on its own BitMap as large as the largest
 * drawing buffer (TinyGLMorphOS.c); all drawing goes into the GLScreenBuffer
 * FBOs and reaches the screen through BasicCanvasLayer's readback. What the
 * driver rejects or gets wrong is handled here, at the entry-point level, so
 * no shared GL code changes behaviour:
 *  - limits it cannot report, and any query it rejects (no error leaks);
 *  - vertex attribute state queries (all rejected): answered from tracking;
 *  - 16-bit vertex attributes and UNSIGNED_SHORT indices (read wrong):
 *    converted at draw time to FLOAT attributes and UNSIGNED_INT indices,
 *    from CPU copies of buffer data;
 *  - FBO scissor (measured from the other edge): flipped;
 *  - FBO attachment (needs a rebind before it renders);
 *  - ANGLE's "#extension GL_ARB_gpu_shader5 : enable" (a warning in every
 *    shader log): removed.
 * Off unless morphos.webgl.enabled is true. morphos.webgl.trace logs the
 * draw/clear/attach/scissor path to bluefox-webgl.log.
 */

#include "GLContextProvider.h"

#include <algorithm>
#include <ctype.h>
#include <map>
#include <memory>
#include <set>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include <sys/time.h>
#include <unistd.h>

#include "GLContext.h"
#include "SharedSurface.h"
#include "TinyGLMorphOS.h"
#include "mozilla/ArrayUtils.h"
#include "mozilla/Preferences.h"
#include "mozilla/TimeStamp.h"
#include "nsAppDirectoryServiceDefs.h"
#include "nsCOMPtr.h"
#include "nsDirectoryServiceUtils.h"
#include "nsIFile.h"
#include "nsString.h"
#include "nsThreadUtils.h"

namespace mozilla {
namespace gl {

static const char kLog[] = "bluefox-webgl.log";

// Cap on every drawing buffer, renderbuffer and texture, and the side of each
// context's BitMap. Draws into a larger FBO are fine (probe Q3), but TinyGL
// seems to limit the scissor box to the drawable: on a 16x16 BitMap a
// scissored clear of a 64x64 backbuffer wrote nothing (X5000 phase 2 run,
// #20; inferred, not measured). So the drawable is as large as anything a
// page can render into. It is also no larger than the screen, the Skia
// lane's rule for its drawables (WindowGPU::Init): GL requires
// MAX_VIEWPORT_DIMS to cover the display, so a drawable within the screen is
// one the driver can handle. Read once; the limits follow it.
static GLint
MaxDrawingBufferSide()
{
    static const GLint sSide = [] {
        const int32_t pref = std::min<int32_t>(
            std::max<int32_t>(Preferences::GetInt("morphos.webgl.max-size", 1024), 64), 2048);
        const int screen = MorphOSTinyGLScreenSide();
        const unsigned long vramMiB = MorphOSTinyGLVramMiB();
        const GLint vramSide =
            (vramMiB > 0 && vramMiB <= 32) ? 512 :
            (vramMiB > 32 && vramMiB <= 64) ? 768 : 2048;
        GLint side = screen > 0 ? std::min<int32_t>(pref, screen) : pref;
        side = std::min(side, vramSide);
        MorphOSTraceFile(kLog, "webgl: drawing-buffer side %d (morphos.webgl.max-size %d, "
                         "screen %d, vram %luMB)", (int)side, (int)pref, screen, vramMiB);
        return side;
    }();
    return sSide;
}

// ---------------------------------------------------------------------------
// Real entry points. Resolved in ProbeDriverOnce; Gecko gets the wrappers.

typedef GLenum (GLAPIENTRY *GetErrorProc)();
typedef void (GLAPIENTRY *GetIntegervProc)(GLenum, GLint*);
typedef void (GLAPIENTRY *GetFloatvProc)(GLenum, GLfloat*);
typedef void (GLAPIENTRY *GetBooleanvProc)(GLenum, realGLboolean*);
typedef void (GLAPIENTRY *CapProc)(GLenum);
typedef realGLboolean (GLAPIENTRY *IsEnabledProc)(GLenum);
typedef void (GLAPIENTRY *BindProc)(GLenum, GLuint);
typedef void (GLAPIENTRY *FramebufferTexture2DProc)(GLenum, GLenum, GLenum, GLuint, GLint);
typedef void (GLAPIENTRY *FramebufferRenderbufferProc)(GLenum, GLenum, GLenum, GLuint);
typedef void (GLAPIENTRY *RenderbufferStorageProc)(GLenum, GLenum, GLsizei, GLsizei);
typedef void (GLAPIENTRY *ScissorProc)(GLint, GLint, GLsizei, GLsizei);
typedef void (GLAPIENTRY *ActiveTextureProc)(GLenum);
typedef void (GLAPIENTRY *TexImage2DProc)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint,
                                          GLenum, GLenum, const GLvoid*);
typedef void (GLAPIENTRY *CopyTexImage2DProc)(GLenum, GLint, GLenum, GLint, GLint, GLsizei,
                                              GLsizei, GLint);
typedef void (GLAPIENTRY *BufferDataProc)(GLenum, GLsizeiptr, const GLvoid*, GLenum);
typedef void (GLAPIENTRY *BufferSubDataProc)(GLenum, GLintptr, GLsizeiptr, const GLvoid*);
typedef void (GLAPIENTRY *GenBuffersProc)(GLsizei, GLuint*);
typedef void (GLAPIENTRY *DeleteBuffersProc)(GLsizei, const GLuint*);
typedef void (GLAPIENTRY *VertexAttribPointerProc)(GLuint, GLint, GLenum, realGLboolean,
                                                   GLsizei, const GLvoid*);
typedef void (GLAPIENTRY *AttribArrayProc)(GLuint);
typedef void (GLAPIENTRY *VertexAttrib4fProc)(GLuint, GLfloat, GLfloat, GLfloat, GLfloat);
typedef void (GLAPIENTRY *GetVertexAttribivProc)(GLuint, GLenum, GLint*);
typedef void (GLAPIENTRY *GetVertexAttribfvProc)(GLuint, GLenum, GLfloat*);
typedef void (GLAPIENTRY *GetVertexAttribPointervProc)(GLuint, GLenum, GLvoid**);
typedef void (GLAPIENTRY *DrawArraysProc)(GLenum, GLint, GLsizei);
typedef void (GLAPIENTRY *DrawElementsProc)(GLenum, GLsizei, GLenum, const GLvoid*);
typedef void (GLAPIENTRY *ClearProc)(GLbitfield);
typedef void (GLAPIENTRY *ClearColorProc)(GLfloat, GLfloat, GLfloat, GLfloat);
typedef void (GLAPIENTRY *ColorMaskProc)(realGLboolean, realGLboolean, realGLboolean,
                                         realGLboolean);
typedef void (GLAPIENTRY *StencilMaskProc)(GLuint);
typedef void (GLAPIENTRY *TexParameteriProc)(GLenum, GLenum, GLint);
typedef void (GLAPIENTRY *TexParameterfProc)(GLenum, GLenum, GLfloat);
typedef const GLubyte* (GLAPIENTRY *GetStringProc)(GLenum);
typedef void (GLAPIENTRY *TexSubImage2DProc)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei,
                                             GLenum, GLenum, const GLvoid*);
typedef void (GLAPIENTRY *CopyTexSubImage2DProc)(GLenum, GLint, GLint, GLint, GLint, GLint,
                                                 GLsizei, GLsizei);
typedef void (GLAPIENTRY *CompressedTexImage2DProc)(GLenum, GLint, GLenum, GLsizei, GLsizei,
                                                    GLint, GLsizei, const GLvoid*);
typedef void (GLAPIENTRY *CompressedTexSubImage2DProc)(GLenum, GLint, GLint, GLint, GLsizei,
                                                       GLsizei, GLenum, GLsizei, const GLvoid*);
typedef void (GLAPIENTRY *VoidProc)();
typedef void (GLAPIENTRY *ReadPixelsProc)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum,
                                          GLvoid*);
typedef void (GLAPIENTRY *StencilFuncProc)(GLenum, GLint, GLuint);
typedef void (GLAPIENTRY *StencilOpProc)(GLenum, GLenum, GLenum);
typedef void (GLAPIENTRY *ViewportProc)(GLint, GLint, GLsizei, GLsizei);
typedef GLenum (GLAPIENTRY *CheckFramebufferStatusProc)(GLenum);
typedef void (GLAPIENTRY *ShaderSourceProc)(GLuint, GLsizei, const GLchar* const*, const GLint*);
typedef void (GLAPIENTRY *ProgramProc)(GLuint);
typedef void (GLAPIENTRY *AttachShaderProc)(GLuint, GLuint);
typedef GLuint (GLAPIENTRY *CreateShaderProc)(GLenum);
typedef GLuint (GLAPIENTRY *CreateProgramProc)();
typedef void (GLAPIENTRY *BindAttribLocationProc)(GLuint, GLuint, const GLchar*);
typedef void (GLAPIENTRY *PixelStoreiProc)(GLenum, GLint);
typedef void (GLAPIENTRY *GetShaderivProc)(GLuint, GLenum, GLint*);
typedef void (GLAPIENTRY *GetTexParameterivProc)(GLenum, GLenum, GLint*);
typedef void (GLAPIENTRY *GetProgramivProc)(GLuint, GLenum, GLint*);
typedef void (GLAPIENTRY *GetProgramInfoLogProc)(GLuint, GLsizei, GLsizei*, GLchar*);
typedef GLint (GLAPIENTRY *GetUniformLocationProc)(GLuint, const GLchar*);
typedef void (GLAPIENTRY *GetActiveUniformProc)(GLuint, GLuint, GLsizei, GLsizei*, GLint*,
                                                GLenum*, GLchar*);

static GetErrorProc sGetError;
static GetIntegervProc sGetIntegerv;
static GetFloatvProc sGetFloatv;
static GetBooleanvProc sGetBooleanv;
static CapProc sEnable;
static CapProc sDisable;
static CapProc sFrontFace;  // same signature
static IsEnabledProc sIsEnabled;
static BindProc sBindFramebuffer;
static FramebufferTexture2DProc sFramebufferTexture2D;
static FramebufferRenderbufferProc sFramebufferRenderbuffer;
static BindProc sBindRenderbuffer;
static RenderbufferStorageProc sRenderbufferStorage;
static ScissorProc sScissor;
static ActiveTextureProc sActiveTexture;
static BindProc sBindTexture;
static TexImage2DProc sTexImage2D;
static CopyTexImage2DProc sCopyTexImage2D;
static BindProc sBindBuffer;
static BufferDataProc sBufferData;
static BufferSubDataProc sBufferSubData;
static GenBuffersProc sGenBuffers;
static DeleteBuffersProc sDeleteBuffers;
static DeleteBuffersProc sDeleteFramebuffers;  // same signature
static DeleteBuffersProc sDeleteTextures;
static DeleteBuffersProc sDeleteRenderbuffers;
static VertexAttribPointerProc sVertexAttribPointer;
static AttribArrayProc sEnableVertexAttribArray;
static AttribArrayProc sDisableVertexAttribArray;
static VertexAttrib4fProc sVertexAttrib4f;
static DrawArraysProc sDrawArrays;
static DrawElementsProc sDrawElements;
static ClearProc sClear;
static ClearColorProc sClearColor;
static ColorMaskProc sColorMask;
static StencilMaskProc sStencilMask;
static CapProc sGenerateMipmap;  // same signature
static TexParameteriProc sTexParameteri;
static TexParameterfProc sTexParameterf;
static GetStringProc sGetString;
static TexSubImage2DProc sTexSubImage2D;
static CopyTexSubImage2DProc sCopyTexSubImage2D;
static CompressedTexImage2DProc sCompressedTexImage2D;
static CompressedTexSubImage2DProc sCompressedTexSubImage2D;
static ProgramProc sCompileShader;
static VoidProc sFlush;
static VoidProc sFinish;
static ReadPixelsProc sReadPixels;
static ProgramProc sDeleteProgram;
static StencilFuncProc sStencilFunc;
static StencilOpProc sStencilOp;
static ViewportProc sViewport;
static CheckFramebufferStatusProc sCheckFramebufferStatus;
static ShaderSourceProc sShaderSource;
static ProgramProc sLinkProgram;
static ProgramProc sUseProgram;
static GetProgramivProc sGetProgramiv;
static GetProgramInfoLogProc sGetProgramInfoLog;
static GetUniformLocationProc sGetUniformLocation;
static GetActiveUniformProc sGetActiveUniform;
static AttachShaderProc sAttachShader;
static AttachShaderProc sDetachShader;
static ProgramProc sDeleteShader;
static CreateShaderProc sCreateShader;
static CreateProgramProc sCreateProgram;
static BindAttribLocationProc sBindAttribLocation;
static GetShaderivProc sGetShaderiv;
static GetTexParameterivProc sGetTexParameteriv;
static PixelStoreiProc sPixelStorei;

// ---------------------------------------------------------------------------
// Limits. Each name is asked of the driver once; a rejected name gets the
// assumed value. The wrapper answers rejected, forced and clamped names
// itself; names the driver answers within bounds stay live (the stencil masks
// are state, not limits).

static const GLuint kMaxAttribs = 16;  // attributes the wrappers track

static const GLint kSide = -1;  // Limit::ceiling: MaxDrawingBufferSide()
// The same, unless morphos.webgl.textures-beyond-bitmap is true (read once):
// then the driver's texture limits stand (allows scissored clears in textures
// larger than the BitMap once verified on hardware).
static const GLint kTextureSide = -2;

struct Limit {
    GLenum name;
    const char* label;
    GLint assumed;      // used when the driver rejects the query
    GLint ceiling;      // never above this (kSide: the BitMap side); 0: none
    bool forced;        // never asked: a decision, not a fallback
    bool intercept;     // answered here instead of by the driver
    GLint value[2];     // what it answers; [1] only for viewport dims
};

static Limit sLimits[] = {
    // Probe Q8: 4 samplers link and draw, 5 and 6 fail to link ("Too many
    // fragment shader texture samplers") although the driver reports 6.
    { LOCAL_GL_MAX_TEXTURE_IMAGE_UNITS, "MAX_TEXTURE_IMAGE_UNITS", 4, 0, true, false, {} },
    { LOCAL_GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, "MAX_COMBINED_TEXTURE_IMAGE_UNITS", 4, 0, true,
      false, {} },
    // Driver 2048, but any texture can be an FBO attachment, and whether the
    // scissor works beyond the BitMap is not measured (MaxDrawingBufferSide):
    // textures are kept within the BitMap too. R300-R500 cube faces are
    // plain 2D surfaces with the 2D size limit.
    { LOCAL_GL_MAX_TEXTURE_SIZE, "MAX_TEXTURE_SIZE", 2048, kTextureSide, false, false, {} },
    { LOCAL_GL_MAX_CUBE_MAP_TEXTURE_SIZE, "MAX_CUBE_MAP_TEXTURE_SIZE", 2048, kTextureSide, false,
      false, {} },
    // Same object as the texture limit on this driver (Skia lane notes).
    { LOCAL_GL_MAX_RENDERBUFFER_SIZE, "MAX_RENDERBUFFER_SIZE", 2048, kSide, false, false, {} },
    { LOCAL_GL_MAX_VIEWPORT_DIMS, "MAX_VIEWPORT_DIMS", 2048, kSide, false, false, {} },
    // No vertex texture fetch before R600 ("Too many vertex shader texture
    // samplers" for one, probe Q11); also the WebGL minimum.
    { LOCAL_GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS, "MAX_VERTEX_TEXTURE_IMAGE_UNITS", 0, 0, false, false, {} },
    // WebGL minimums (128/16/8 vectors); 16 fragment vectors and 8 varyings
    // linked in probe Q11.
    { LOCAL_GL_MAX_VERTEX_UNIFORM_COMPONENTS, "MAX_VERTEX_UNIFORM_COMPONENTS", 512, 0, false, false, {} },
    { LOCAL_GL_MAX_FRAGMENT_UNIFORM_COMPONENTS, "MAX_FRAGMENT_UNIFORM_COMPONENTS", 64, 0, false, false, {} },
    { LOCAL_GL_MAX_VARYING_FLOATS, "MAX_VARYING_FLOATS", 32, 0, false, false, {} },
    // GL 3.2 names WebGL reads to size MAX_VARYING_VECTORS.
    { LOCAL_GL_MAX_VERTEX_OUTPUT_COMPONENTS, "MAX_VERTEX_OUTPUT_COMPONENTS", 32, 0, false, false, {} },
    { LOCAL_GL_MAX_FRAGMENT_INPUT_COMPONENTS, "MAX_FRAGMENT_INPUT_COMPONENTS", 32, 0, false, false, {} },
    // Rejected by the driver; one draw buffer is what WebGL 1 uses.
    { LOCAL_GL_MAX_DRAW_BUFFERS, "MAX_DRAW_BUFFERS", 1, 0, false, false, {} },
    // The wrappers track this many vertex attributes (16 on the X5000).
    { LOCAL_GL_MAX_VERTEX_ATTRIBS, "MAX_VERTEX_ATTRIBS", GLint(kMaxAttribs), GLint(kMaxAttribs),
      false, false, {} },
    // No MSAA.
    { LOCAL_GL_MAX_SAMPLES, "MAX_SAMPLES", 0, 0, true, false, {} },
    // WebGL reads the initial masks once and refuses every draw while front
    // and back differ (ValidateStencilParamsForDrawCall). The driver answers
    // the front ones (255) and rejects the back ones, which then copy the
    // front answers (ProbeDriverOnce). -1 (all ones) only if both are rejected.
    { LOCAL_GL_STENCIL_VALUE_MASK, "STENCIL_VALUE_MASK", -1, 0, false, false, {} },
    { LOCAL_GL_STENCIL_WRITEMASK, "STENCIL_WRITEMASK", -1, 0, false, false, {} },
    { LOCAL_GL_STENCIL_BACK_VALUE_MASK, "STENCIL_BACK_VALUE_MASK", -1, 0, false, false, {} },
    { LOCAL_GL_STENCIL_BACK_WRITEMASK, "STENCIL_BACK_WRITEMASK", -1, 0, false, false, {} },
};

// Float ranges WebGL reads with glGetFloatv; the driver rejects the ALIASED
// names (probe Q2). The GL 1.0 smooth ranges are tried next.
struct Range {
    GLenum name;
    GLenum legacy;
    const char* label;
    GLfloat assumed[2];
    bool intercept;
    GLfloat value[2];
};

static Range sRanges[] = {
    // Assumed: sizes the R300 rasterises as quads; 64 is a conservative top.
    { LOCAL_GL_ALIASED_POINT_SIZE_RANGE, LOCAL_GL_POINT_SIZE_RANGE, "ALIASED_POINT_SIZE_RANGE",
      { 1.0f, 64.0f }, false, {} },
    // Assumed: only 1-pixel lines are claimed.
    { LOCAL_GL_ALIASED_LINE_WIDTH_RANGE, LOCAL_GL_LINE_WIDTH_RANGE, "ALIASED_LINE_WIDTH_RANGE",
      { 1.0f, 1.0f }, false, {} },
};

static const GLenum kOptionalCaps[] = { LOCAL_GL_POINT_SPRITE, LOCAL_GL_PROGRAM_POINT_SIZE };
static bool sDroppedCaps[MOZ_ARRAY_LENGTH(kOptionalCaps)];

// morphos.webgl.invert-front-face (read once): see FrontFaceMorphOS.
static bool sInvertFrontFace;

static void
DrainErrors()
{
    for (int i = 0; i < 16 && sGetError() != LOCAL_GL_NO_ERROR; ++i) {
    }
}

// ---------------------------------------------------------------------------
// Trace (morphos.webgl.trace, read once at the first context): the path from
// WebGL to the framebuffer, to bluefox-webgl.log. Each kind of line has its
// own allowance so one busy kind cannot hide the others; the whole log stops
// after kTraceBudget lines.

static bool sTrace;          // morphos.webgl.trace >= 1
static int sCallTrace;       // the level when >= 2, else 0
static int sMaxDrawsPerFrame;  // morphos.webgl.max-draws-per-frame (0: no limit)
// morphos.webgl.emulate-draw-offsets (read once, default true): false sends
// glDrawArrays' first and UNSIGNED_INT index offsets to the driver as they
// are, to show its own behaviour on pages/p5-draw-offsets.html.
static bool sEmulateDrawOffsets = true;
// morphos.webgl.wide-indices (read once, default false; one test launch):
// lets glDrawArrays with first + count > 65536 (or > 65535 indices in one
// draw) send its generated index values above 65535 to TinyGL. Until verified
// on hardware, such draws are refused because UNSIGNED_INT indices were only
// verified on small draws and without OES_element_index_uint pages could not
// send larger ones before.
static bool sWideIndices;
// morphos.webgl.finish-checks (read once, default false; diagnosis): every
// glFlush becomes a glFinish and every glReadPixels gets one first, each
// with a call line before and after, so a GPU that stopped is caught at the
// first sync after the work that stopped it (TracedFinish).
static bool sFinishChecks;
// Stall watchdog. On the X5000 a fragment program with toon-style lighting
// links without an error, and the first glFinish or glReadPixels after one
// draw with it then takes about 1.1 s (the driver's own 1 s wait giving up);
// the machine needed a cold start afterwards. Nothing at link time shows it,
// so every sync this layer issues is timed (Watched): one that takes longer
// than morphos.webgl.stall-ms (read once, default 1000, 0 off) ends WebGL for
// this process (Stalled). The limit matches the driver's own 1 s wait: honest
// syncs are at most 31 ms on the X5000, but up to 591 ms under QEMU (a large
// present readback), so 500 ms was too low. The flag is process-wide and read
// by dom/canvas (WebGLContext::IsContextLost); the browser's own Skia lane
// neither reads nor sets it.
extern "C" { int gMorphOSWebGLStalled; }
static int sStallMs = 1000;
// morphos.webgl.refuse-stalled-shaders (read once, default true): a program
// whose fragment shader is known to stall the driver is not linked
// (KnownToStall), and the hash the watchdog records is kept in the profile
// (webgl-stalled-shaders.txt) for later runs. One slow sync is not proof
// (wall time on the main task includes host load under emulation and other
// tasks), so a shader is refused only once it has stalled in two runs: a run
// appends at most one line, and the file's lines are counted per hash.
static bool sRefuseStalledShaders = true;
static const unsigned kStalledRunsToRefuse = 2;
// hash -> runs it stalled in. Made at its first use, which only a WebGL
// context reaches, so no static constructor runs at start-up.
static std::map<uint64_t, unsigned>&
StallingShaders()
{
    static std::map<uint64_t, unsigned> sShaders;
    return sShaders;
}
// The provider's part of a stall: keep the hash, stop the GLContext's own
// entry points, tell dom/canvas. Null in the host check.
static void (*sOnStall)(uint64_t aFragmentShaderHash);
// Monotonic milliseconds (mozilla::TimeStamp; the host check has its own).
static double MonotonicMs();
static void Stalled(const char* aWhat, double aMs);
static void SyncReturnedInTime();
static void StopDriverCalls();

// Runs one driver call that waits for (or submits to) the GPU, and ends WebGL
// if it took longer than the stall limit. Only true GPU syncs (aSyncsGPU)
// clear the drawn-shader suspect list on a fast return.
template <class Call>
static void
Watched(const char* aWhat, Call&& aCall, bool aSyncsGPU = true)
{
    if (!sStallMs) {
        aCall();
        return;
    }
    const double start = MonotonicMs();
    aCall();
    const double ms = MonotonicMs() - start;
    if (ms <= sStallMs) {
        if (aSyncsGPU) {
            SyncReturnedInTime();
        }
    } else if (!gMorphOSWebGLStalled) {
        Stalled(aWhat, ms);
    }
}

// A program's fragment shader as it was linked: the text sent to the driver
// and its ShaderHash. Shared, so a program deleted after it drew can still
// be named at a stall.
struct Fragment {
    std::string source;
    uint64_t hash;
};

// FNV-1a, 64 bits, of the fragment shader text as it goes to the driver.
static uint64_t
ShaderHash(const std::string& aSource)
{
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    for (unsigned char c : aSource) {
        hash = (hash ^ c) * UINT64_C(0x100000001b3);
    }
    return hash;
}

// Fragment shaders known to stall this driver, by ShaderHash: none yet. The
// text test of the L2 bisect is InterpolatedInputs below.
static const uint64_t kStallingShaders[] = { 0 };

// The varying rule. On R500 hardware (e.g. X5000 RV570): a fragment shader
// that reads ONE interpolated input draws, with TWO (any pair) draws nothing,
// with THREE stalls the driver until a cold start; a varying used only as a
// texture coordinate counts too. Meanwhile, real R300/RV350 silicon (unlike
// QEMU's emulated R300) also locks up whenever a vertex shader exports an
// unread varying omitted from the fragment RS block, so StripUnreadVaryings
// and KeepVaryingsLive run whenever sR500Rules || sKeepVaryings holds. With
// sR500Rules on, a fallback program (without the keep-alive term) whose
// fragment shader reads more than morphos.webgl.max-arith-varyings (read once,
// default 1, 0 off) inputs is refused at link before the driver links it.
// morphos.webgl.r500-rules (read once): on, off or auto (R500Rules).
// The resident TinyGLR500Fix patch rewrites the rasterizer block on every
// draw and cures these programs on the X5000: while its port exists at link
// time and morphos.webgl.trust-r500fix (read once, default true) is on, the
// refusal steps aside for that link.
static int32_t sMaxArithVaryings = 1;
static bool sR500Rules = true;
static bool sTrustR500Fix = true;

// auto: on unless the board is an ATI one known NOT to be an R500 (PCI device
// 0x7100-0x72ff: R520, RV515/516, RV530/535, R580, RV570, RV560). The X5000's
// monitor object answered 0x1002:0x7280 (2026-10-29, gfxcaps-card); QEMU's
// Radeon 9700 is 0x1002:0x4e44 and PowerBook G4 RV350 is 0x1002:0x4e50. No
// answer (0:0) keeps the rule on so an unidentified R500 never stalls the
// machine, while morphos.webgl.keep-varyings (on by default) strips unread
// varyings and keeps declared varyings live across R300/R400 and R500 alike.
static bool
R500Rules(const char* aPref, unsigned long aVendor, unsigned long aProduct)
{
    if (!strcmp(aPref, "on") || !strcmp(aPref, "off")) {
        return aPref[1] == 'n';
    }
    return !(aVendor == 0x1002 && aProduct && (aProduct < 0x7100 || aProduct > 0x72ff));
}

// The interpolated inputs a fragment shader reads: the distinct varyings
// declared in the text, and gl_FragCoord and gl_PointCoord, named anywhere
// outside their declaration, a comment or a preprocessor line ("x.name" is a
// field, not the varying). gl_FrontFacing is no interpolator (and the driver
// refuses it). A tokenizer, not a parser: a varying named in dead code counts
// too, so it over-refuses and never under-counts (ponytail: the L2 "sink"
// program, five varyings summed and scaled by 0.0001, draws on the X5000 and
// is refused here; tracking where a value flows is a parser, add one only if
// a real page needs it).
static unsigned
InterpolatedInputs(const std::string& aSource)
{
    std::vector<std::string> tokens;
    const char* s = aSource.c_str();
    bool lineStart = true;
    while (*s) {
        if (s[0] == '/' && s[1] == '/') {
            s += strcspn(s, "\n");
        } else if (s[0] == '/' && s[1] == '*') {
            const char* end = strstr(s + 2, "*/");
            s = end ? end + 2 : s + strlen(s);
        } else if (*s == '\n') {
            lineStart = true;
            ++s;
        } else if (isspace((unsigned char)*s)) {
            ++s;
        } else if (*s == '#' && lineStart) {
            s += strcspn(s, "\n");
        } else {
            lineStart = false;
            const char* start = s++;
            if (isalnum((unsigned char)*start) || *start == '_') {
                while (isalnum((unsigned char)*s) || *s == '_') {
                    ++s;
                }
            }
            tokens.emplace_back(start, size_t(s - start));
        }
    }
    auto isName = [](const std::string& t) {
        static const char* const kKeywords[] = { "varying", "invariant", "centroid", "lowp",
                                                 "mediump", "highp", "float", "vec2", "vec3",
                                                 "vec4", "mat2", "mat3", "mat4" };
        if (!(isalpha((unsigned char)t[0]) || t[0] == '_')) {
            return false;
        }
        for (const char* keyword : kKeywords) {
            if (t == keyword) {
                return false;
            }
        }
        return true;
    };
    std::set<std::string> inputs = { "gl_FragCoord", "gl_PointCoord" };
    std::vector<bool> declaration(tokens.size());
    for (size_t i = 0; i < tokens.size(); ++i) {
        for (size_t j = i; tokens[i] == "varying" && j < tokens.size() && tokens[j] != ";"; ++j) {
            declaration[j] = true;
            if (isName(tokens[j])) {
                inputs.insert(tokens[j]);
            }
        }
    }
    std::set<std::string> used;
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (!declaration[i] && inputs.count(tokens[i]) && !(i && tokens[i - 1] == ".")) {
            used.insert(tokens[i]);
        }
    }
    return unsigned(used.size());
}

// A shader text cut into tokens for the two R500 rewrites below: the text
// with comments blanked (same offsets), each token with whether it is code
// (not on a preprocessor line nor inside a conditional), and how often each
// identifier occurs (declarations and preprocessor lines included). False
// for `##` or a line continuation anywhere: such a text is left as it is.
struct GlslToken {
    size_t at, size;
    bool code;            // not on a preprocessor line nor inside a conditional
    bool directive;       // on a preprocessor line
};
struct GlslScan {
    std::string text;
    std::vector<GlslToken> tokens;
    std::map<std::string, int> uses;
    int depth = 0;        // conditionals open at the end (0: balanced)
};

static bool
ScanGlsl(const std::string& aSource, GlslScan& aScan)
{
    std::string& scan = aScan.text;
    scan = aSource;
    for (size_t i = 0; i + 1 < scan.size();) {
        if (scan[i] == '/' && (scan[i + 1] == '/' || scan[i + 1] == '*')) {
            const bool line = scan[i + 1] == '/';
            const size_t close = line ? scan.find_first_of("\r\n", i) : scan.find("*/", i + 2);
            const size_t end = close == std::string::npos ? scan.size() : line ? close : close + 2;
            for (; i < end; ++i) {
                if (scan[i] != '\n' && scan[i] != '\r') {
                    scan[i] = ' ';
                }
            }
        } else {
            ++i;
        }
    }
    if (scan.find("##") != std::string::npos || scan.find("\\\n") != std::string::npos ||
        scan.find("\\\r") != std::string::npos) {
        return false;
    }
    std::vector<GlslToken>& tokens = aScan.tokens;
    std::map<std::string, int>& uses = aScan.uses;
    int& depth = aScan.depth;
    bool lineStart = true, directive = false, directiveWord = false;
    for (size_t i = 0; i < scan.size();) {
        const unsigned char c = scan[i];
        if (c == '\n') {
            lineStart = true;
            directive = false;
            ++i;
            continue;
        }
        if (isspace(c)) {
            ++i;
            continue;
        }
        if (c == '#' && lineStart) {
            directive = directiveWord = true;
        }
        lineStart = false;
        const size_t start = i++;
        const bool name = isalpha(c) || c == '_';
        if (isalnum(c) || c == '_') {
            while (i < scan.size() && (isalnum((unsigned char)scan[i]) || scan[i] == '_')) {
                ++i;
            }
        }
        const std::string text = scan.substr(start, i - start);
        if (name) {
            ++uses[text];
        }
        if (directive && name && directiveWord) {
            directiveWord = false;
            depth += !text.compare(0, 2, "if") ? 1 : text == "endif" ? -1 : 0;
        }
        tokens.push_back({ start, i - start, !directive && depth == 0, directive });
    }
    return true;
}

static bool
IsToken(const GlslScan& aScan, size_t aIndex, const char* aText)
{
    return aIndex < aScan.tokens.size() && aScan.tokens[aIndex].code &&
           !aScan.text.compare(aScan.tokens[aIndex].at, aScan.tokens[aIndex].size, aText);
}

static std::string
TokenText(const GlslScan& aScan, size_t aIndex)
{
    return aScan.text.substr(aScan.tokens[aIndex].at, aScan.tokens[aIndex].size);
}

// The code-level `[invariant] [centroid] varying [precision] type a[N], b;`
// statements of a scanned text: token of the first word, of the type, of the
// `;`, and each declarator's first (name) and last token.
struct VaryingDeclaration {
    size_t first, type, end;
    std::vector<std::pair<size_t, size_t>> declarators;
};

static std::vector<VaryingDeclaration>
VaryingDeclarations(const GlslScan& aScan)
{
    const std::vector<GlslToken>& tokens = aScan.tokens;
    const std::string& scan = aScan.text;
    auto is = [&](size_t aIndex, const char* aText) { return IsToken(aScan, aIndex, aText); };
    auto isName = [&](size_t aIndex) {
        return aIndex < tokens.size() && tokens[aIndex].code &&
               (isalpha((unsigned char)scan[tokens[aIndex].at]) || scan[tokens[aIndex].at] == '_');
    };
    std::vector<VaryingDeclaration> found;
    for (size_t first = 0; first < tokens.size(); ++first) {
        if (!(is(first, "varying") || is(first, "invariant") || is(first, "centroid"))) {
            continue;
        }
        size_t before = first;                   // a statement starts here
        while (before && tokens[before - 1].directive) {
            --before;
        }
        if (before && scan[tokens[before - 1].at] != ';' && scan[tokens[before - 1].at] != '}') {
            continue;
        }
        size_t j = first;
        while (is(j, "invariant") || is(j, "centroid")) {
            ++j;
        }
        if (!is(j++, "varying")) {
            continue;
        }
        if (is(j, "lowp") || is(j, "mediump") || is(j, "highp")) {
            ++j;
        }
        if (!isName(j++)) {
            continue;
        }
        const size_t type = j - 1;
        std::vector<std::pair<size_t, size_t>> declarators;   // first and last token
        bool sure = false;
        while (isName(j)) {
            const size_t name = j++;
            if (is(j, "[")) {
                while (j < tokens.size() && tokens[j].code && !is(j, "]") && !is(j, ";")) {
                    ++j;
                }
                if (!is(j++, "]")) {
                    break;
                }
            }
            declarators.emplace_back(name, j - 1);
            if (is(j, ";")) {
                sure = true;
                break;
            }
            if (!is(j++, ",")) {
                break;
            }
        }
        if (!sure) {
            continue;
        }
        found.push_back({ first, type, j, declarators });
        first = j;
    }
    return found;
}

// Unread varying strip (sR500Rules || sKeepVaryings): a fragment shader's
// `varying` declarations whose names appear nowhere else as a whole identifier
// are removed from the text. TinyGL builds the rasterizer block only for the
// inputs the fragment program reads but keeps the declared one in the vertex
// program, locking up real R300/RV350 silicon and putting RV570 out of step.
// With the declaration gone its linker drops the vertex output too.
// ANGLE declares every varying of the WebGL source, read or not. Handles
// `[invariant] [centroid] varying [precision] type a[N], b;`; comments do not
// count as a use (the rest of the text is left as it is). A name counts as
// used on preprocessor lines (#define bodies), and a declaration inside a
// preprocessor conditional is left; `##` or a line continuation anywhere
// leaves the whole text. Returns the names removed.
static std::vector<std::string>
StripUnreadVaryings(std::string& aSource)
{
    GlslScan s;
    if (!ScanGlsl(aSource, s)) {
        return {};
    }
    const std::vector<GlslToken>& tokens = s.tokens;
    struct Edit {
        size_t from, to;
        std::string with;
    };
    std::vector<Edit> edits;
    std::vector<std::string> removed;
    for (const VaryingDeclaration& declaration : VaryingDeclarations(s)) {
        const size_t typeEnd = tokens[declaration.type].at + tokens[declaration.type].size;
        std::string kept;
        size_t dropped = 0;
        for (const auto& d : declaration.declarators) {
            const std::string name = TokenText(s, d.first);
            if (s.uses[name] > 1) {
                const size_t to = tokens[d.second].at + tokens[d.second].size;
                kept += (kept.empty() ? " " : ", ") + aSource.substr(tokens[d.first].at,
                                                                     to - tokens[d.first].at);
            } else {
                removed.push_back(name);
                ++dropped;
            }
        }
        if (dropped) {
            const size_t from = tokens[declaration.first].at, to = tokens[declaration.end].at + 1;
            std::string with = kept.empty() ? std::string()
                                            : aSource.substr(from, typeEnd - from) + kept + ";";
            const auto lost = std::count(aSource.begin() + from, aSource.begin() + to, '\n') -
                              std::count(with.begin(), with.end(), '\n');
            with.append(size_t(lost), '\n');     // later lines keep their numbers
            edits.push_back({ from, to, with });
        }
    }
    for (auto e = edits.rbegin(); e != edits.rend(); ++e) {
        aSource.replace(e->from, e->to - e->from, e->with);
    }
    return removed;
}

// The keep-alive term. The strip above cannot see a varying read only in dead
// code: TinyGL's fragment compiler drops that read, the vertex program still
// writes it, and the R300/R500 rasterizer block misses a vertex output again,
// hanging the GPU. With morphos.webgl.keep-varyings (read once,
// default true) a fragment shader that still declares varyings gets its `main`
// renamed in place and a new main appended that calls it, then writes the sum
// of every declared varying to the output in a branch never taken
// (kKeepUniform is set to 0.0 after every link), so every declared varying is
// read on every path and no NaN or infinity can reach the output. An early
// `return` returns into the new main; `discard` ends the fragment anyway. The
// output is gl_FragData[0] when the text names gl_FragData (if both
// gl_FragColor and gl_FragData appear, the shader is left unchanged). No
// precision qualifier: ANGLE writes desktop GLSL without any. The names start
// with "webgl_mos_": WebGL shaders cannot use the webgl_ prefix
// (ValidateGLSLVariableName) and ANGLE's own are webgl_ plus hex digits or
// webgl_*_emu. The text is left as it is when `main` is not exactly one
// `void main()` definition in code (a #define or a prototype names it),
// conditionals are unbalanced, a `varying` is not a plain code-level
// declaration, an array size is not a decimal number, a #define line names
// gl_FragColor, gl_FragData or a varying, or a type is unknown. The vertex
// shader is checked at link (LinkProgram). Returns how many varyings were kept
// live (0: the text is unchanged).
static const char kKeepUniform[] = "webgl_mos_zero";
static bool sKeepVaryings = true;

static unsigned
KeepVaryingsLive(std::string& aSource)
{
    GlslScan s;
    if (!ScanGlsl(aSource, s) || s.depth != 0 || s.uses["main"] != 1) {
        return 0;
    }
    std::string sum;
    std::set<std::string> named = { "gl_FragColor", "gl_FragData" };
    unsigned kept = 0, varyingWords = 0;
    for (size_t i = 0; i < s.tokens.size(); ++i) {
        varyingWords += TokenText(s, i) == "varying";
    }
    const std::vector<VaryingDeclaration> declarations = VaryingDeclarations(s);
    if (declarations.size() != varyingWords) {
        return 0;
    }
    for (const VaryingDeclaration& declaration : declarations) {
        // float, vecN, matN: components per column; a matrix adds every column
        const std::string type = TokenText(s, declaration.type);
        const bool matrix = !type.compare(0, 3, "mat");
        int column = type == "float" ? 1 : 0;
        if (type.size() == 4 && (matrix || !type.compare(0, 3, "vec")) && type[3] >= '2' &&
            type[3] <= '4') {
            column = type[3] - '0';
        }
        if (!column) {
            return 0;
        }
        static const char* const kPad[] = { "", ", 0.0, 0.0, 0.0", ", 0.0, 0.0", ", 0.0", "" };
        for (const auto& d : declaration.declarators) {
            const std::string name = TokenText(s, d.first);
            const bool array = d.second != d.first;     // name [ N ]
            const std::string n = d.second == d.first + 3 ? TokenText(s, d.first + 2) : "";
            const unsigned count = !array ? 1 : n.size() && n.size() <= 3 &&
                                   n.find_first_not_of("0123456789") == std::string::npos &&
                                   (n.size() == 1 || n[0] != '0')   // 010 is octal
                                   ? unsigned(atoi(n.c_str())) : 0;
            if (!count) {
                return 0;
            }
            for (unsigned e = 0; e < count; ++e) {
                const std::string element = array ? name + "[" + std::to_string(e) + "]" : name;
                for (int c = 0; c < (matrix ? column : 1); ++c) {
                    const std::string v = matrix ? element + "[" + std::to_string(c) + "]" : element;
                    sum += (sum.empty() ? "" : " + ") +
                           (column == 4 ? v : "vec4(" + v + kPad[column] + ")");
                }
            }
            named.insert(name);
            ++kept;
        }
    }
    // A #define line naming the output or a varying, active or not, could
    // change what the term writes or reads. ANGLE's own (webgl_*_emu) name
    // neither.
    for (size_t i = 0; i + 1 < s.tokens.size(); ++i) {
        if (!s.tokens[i].directive || TokenText(s, i) != "#" || TokenText(s, i + 1) != "define") {
            continue;
        }
        const size_t eol = s.text.find('\n', s.tokens[i].at);
        for (size_t j = i + 2; j < s.tokens.size() && s.tokens[j].at < eol; ++j) {
            if (named.count(TokenText(s, j))) {
                return 0;
            }
        }
    }
    size_t main = 0;
    while (TokenText(s, main) != "main") {
        ++main;
    }
    size_t open = main + 2;
    if (IsToken(s, open, "void")) {
        ++open;
    }
    if (!kept || !IsToken(s, main, "main") || !main || !IsToken(s, main - 1, "void") ||
        !IsToken(s, main + 1, "(") || !IsToken(s, open, ")") || !IsToken(s, open + 1, "{")) {
        return 0;
    }
    if (s.uses.count("gl_FragColor") && s.uses.count("gl_FragData")) {
        return 0;
    }
    const char* out = s.uses.count("gl_FragData") ? "gl_FragData[0]" : "gl_FragColor";
    aSource.replace(s.tokens[main].at, 4, "webgl_mos_main");   // same line
    if (!aSource.empty() && aSource.back() != '\n') {
        aSource += '\n';
    }
    aSource += std::string("uniform float ") + kKeepUniform + ";\nvoid main() {\n"
               "    webgl_mos_main();\n    if (" + kKeepUniform + " > 1.0)\n        " + out +
               " = " + sum + ";\n}\n";
    return kept;
}

static bool
KeptLive(const std::string& aFragmentSource)
{
    return aFragmentSource.find(std::string("uniform float ") + kKeepUniform + ";") !=
           std::string::npos;
}

// The varyings the term built from aFragment (the text before it) reads
// that aVertex does not declare at code level, each after a space; all of
// them when the vertex text is unknown. A varying the vertex shader never
// writes survives the strip when a parameter, local or struct field has its
// name; the page's link passes Firefox (the varying is not statically used)
// but fails once the term reads it.
static std::string
UndeclaredInVertex(const std::string& aFragment, const std::string* aVertex)
{
    GlslScan f, v;
    std::set<std::string> declared;
    if (aVertex && ScanGlsl(*aVertex, v)) {
        for (const VaryingDeclaration& declaration : VaryingDeclarations(v)) {
            for (const auto& d : declaration.declarators) {
                declared.insert(TokenText(v, d.first));
            }
        }
    }
    std::string missing;
    ScanGlsl(aFragment, f);   // the term was built from it: it scans
    for (const VaryingDeclaration& declaration : VaryingDeclarations(f)) {
        for (const auto& d : declaration.declarators) {
            if (!declared.count(TokenText(f, d.first))) {
                missing += " " + TokenText(f, d.first);
            }
        }
    }
    return missing;
}

static bool
KnownToStall(const std::string& aFragmentSource)
{
    const uint64_t hash = ShaderHash(aFragmentSource);
    for (uint64_t known : kStallingShaders) {
        if (known && known == hash) {
            return true;
        }
    }
    const auto runs = StallingShaders().find(hash);
    return runs != StallingShaders().end() && runs->second >= kStalledRunsToRefuse;
}
// A bound on unsynchronised work. On the X5000, ~4.2 MB of vertex draws from
// FLOAT VBOs with no glFinish between them left the driver damaged machine-wide
// until a reboot; why is not known. The documented copy limit does not apply:
// TinyGL copies client arrays and non-float VBO arrays into a 4 MB GART ring
// (wrapping at 3 MB with no fence), but float VBOs live in VRAM and are
// fetched in place. A WebGL context never swaps, so nothing else bounds the
// work between syncs. morphos.webgl.vertex-budget-kb (read once, default 2048,
// at most kMaxVertexBudgetKiB, 0 off): a glFinish before a draw that would
// bring the vertex data (DrawBytes) since the last glFinish past this many KiB.
static const int32_t kMaxVertexBudgetKiB = 3072;
static uint64_t sVertexBudget = uint64_t(2048) << 10;
// Uploads are a different resource: TinyGL copies every glBufferData,
// glBufferSubData and texture upload into one 1 MB GART staging buffer and
// blits it to VRAM from there (report-r300.md section 2, MorphOS 3.20). In
// QEMU on 3.21 (L0b, L0c) the staging offset advances 0x1800 per 6,144-byte
// upload, goes back to the start at every glFinish, and wraps after 8 MB
// with a wait for idle; the X5000's R500 path is not measured.
// morphos.webgl.upload-budget-kb (read once, default 512, at most
// kMaxUploadBudgetKiB, 0 off): a glFinish before an upload that would bring
// the bytes staged since the last glFinish (UploadBytes) past this many KiB.
// 512 is half the buffer, so two budgets' worth never lap it whatever its
// wrap rule is.
static const int32_t kMaxUploadBudgetKiB = 1024;
static uint64_t sUploadBudget = uint64_t(512) << 10;
// How the wrapper's own syncs (both budgets, leaving a context) wait:
// morphos.webgl.budget-sync (read once). X5000 p8: the budget glFinish calls
// returned in 0.0 ms and step 7 still damaged the driver, so whether
// glFinish waits there is open (l0-replay L1x measures each mechanism).
// finish (default): glFinish. readpixels1: a 1x1 glReadPixels of the bound
// framebuffer. readpixels-full: a glReadPixels of the whole viewport. none:
// no driver call, the counts start again (the trace still shows where a
// sync would be). The page's gl.finish, Gecko's and finish-checks stay
// glFinish.
enum class BudgetSync { Finish, ReadPixels1, ReadPixelsFull, None };
static BudgetSync sBudgetSync = BudgetSync::Finish;
static const char* const kBudgetSyncNames[] = { "finish", "readpixels1", "readpixels-full",
                                                "none" };
// The work both budgets count, since the last sync (Finish, SyncForBudget).
// Process-wide, not per context: driver corruption is machine-wide, and two
// canvases must not each stay under a budget and exceed it together. Whether a
// glFinish in one TinyGL context waits for another's work is not known, so a
// context left with work counted gets a glFinish first (MakeShimCurrent): the
// counted work is then always the current context's, and its glFinish covers
// all of it. Destroying the current context zeroes them (its shim finishes its
// work).
static uint64_t sUnsyncedBytes, sUnsyncedUploads;
// morphos.webgl.max-vertices-per-draw (read once, default 0: off): a
// TRIANGLES, LINES or POINTS draw with more vertices (indices) is sent in
// chunks of whole primitives of at most this many; each chunk counts against
// the vertex budget on its own, so a glFinish can come between chunks.
static uint32_t sMaxVerticesPerDraw;
// morphos.webgl.arrays-max-vertices (read once, default 1020, 0: off). TinyGL
// sends a glDrawArrays of more than 1020 vertices as packets of at most 1020,
// and every packet starts at vertex 0 (e.g. 1536 becomes 1020 + 516 at the
// same array address), so vertices past 1020 are never drawn and the first
// ones are drawn twice (the same defect as "TinyGL ignores first"). An indexed
// draw goes out whole. A glDrawArrays of more vertices than this, any mode, is
// drawn through UNSIGNED_INT indices first .. first + count - 1, like one with
// first > 0; strips, fans and loops stay whole.
// The split of strips, fans, loops, lines and points is not measured: a
// lower value is the margin if one of them splits earlier.
static uint32_t sArraysMaxVertices = 1020;
static int sTraceLines;
static const int kTraceBudget = 800;

enum TraceKind { kTraceDraw, kTraceDrawError, kTraceAttach, kTraceScissor, kTraceViewport,
                 kTracePending, kTraceShader, kTraceLink, kTraceKinds };
static const int kTraceAllowance[kTraceKinds] = { 40, 40, 40, 40, 20, 40, 12, 20 };
static int sTraceUsed[kTraceKinds];

static bool
Tracing(TraceKind aKind)
{
    if (!sTrace || sTraceLines >= kTraceBudget || sTraceUsed[aKind] >= kTraceAllowance[aKind]) {
        return false;
    }
    ++sTraceUsed[aKind];
    if (++sTraceLines == kTraceBudget) {
        MorphOSTraceFile(kLog, "webgl-trace: line budget used up");
        return false;
    }
    return true;
}

// morphos.webgl.trace >= 2: a line per wrapped call that can reach the GPU
// (draws, clears, uploads, mipmaps, readbacks, program and framebuffer
// changes), written to the log (opened, flushed, closed) BEFORE the driver
// call, so the last line after a freeze names the call that froze. Level 3
// also waits 20 ms after each line, so a live reader (morphosctl file-tail of
// a log in RAM:, MOZ_MORPHOS_LOG_DIR=RAM:) has it before the machine stops.
// No rate limit per kind; kCallBudget lines in all. Each line carries the
// time of day in milliseconds: a stall shows as a gap, and the host's own
// log can be lined up with it. The present path (widget/morphos) writes its
// lines here too (MorphOSGPUCallLine), in order with WebGL's.
static int sCallLines;
static const int kCallBudget = 20000;
// Uniform uploads are traced coarsely: one line at the first of a run of
// them (UNIFORM_WRAPPERS below); any other traced call ends the run.
static bool sInUniformRun;

static void
WriteCallLine(const char* aLine)
{
    sInUniformRun = false;
    struct timeval now;
    gettimeofday(&now, nullptr);
    const long day = long(now.tv_sec % 86400);
    MorphOSTraceFile(kLog, "webgl-call: %02ld:%02ld:%02ld.%03ld %s", day / 3600, day / 60 % 60,
                     day % 60, long(now.tv_usec / 1000), aLine);
    if (sCallTrace >= 3) {
        usleep(20000);
    }
}

static void
CallLine(const char* aFormat, ...)
{
    if (sCallTrace < 2 || sCallLines > kCallBudget) {
        return;
    }
    if (++sCallLines > kCallBudget) {
        MorphOSTraceFile(kLog, "webgl-call: budget of %d lines used up", kCallBudget);
        return;
    }
    char line[200];
    va_list args;
    va_start(args, aFormat);
    vsnprintf(line, sizeof(line), aFormat, args);
    va_end(args);
    WriteCallLine(line);
}

// Milliseconds for the "returned after" lines; no clock read without the
// call trace.
static double
NowMs()
{
    if (sCallTrace < 2) {
        return 0;
    }
    struct timeval now;
    gettimeofday(&now, nullptr);
    return double(now.tv_sec) * 1000.0 + double(now.tv_usec) / 1000.0;
}

// A glFinish with a line before it and one after it that says how long it
// took: a last line "glFinish() ..." without its "returned" names the sync
// that never came back, so the GPU stopped on work sent before it.
static void
TracedFinish(const char* aWhy)
{
    CallLine("glFinish() %s", aWhy);
    const double start = NowMs();
    Watched("glFinish", [] { sFinish(); });
    CallLine("  ^ glFinish returned after %.1f ms", NowMs() - start);
}

// Multi-line text (shader source, link log) in one piece; MorphOSTraceFile
// would cut it at its line buffer.
static void
TraceText(const char* aTitle, unsigned aName, const char* aText)
{
    char path[512];
    MorphOSLogPath(kLog, path, sizeof(path));
    if (FILE* file = fopen(path, "a")) {
        fprintf(file, "webgl-trace: --- %s %u\n%s\nwebgl-trace: --- end %s %u\n",
                aTitle, aName, aText ? aText : "(null)", aTitle, aName);
        fclose(file);
    }
}

// ---------------------------------------------------------------------------
// Per-context state the wrappers keep. GL object names are per context.

// Scratch kept between draws (CPU copy and GPU buffer each), and the
// per-context VRAM budget for cached widened element VBOs.
static const size_t kKeepScratchBytes = size_t(1) << 20;
static size_t sMaxWideCacheBytes = size_t(8) << 20;

struct Shadow {          // CPU copy of one buffer object's data
    uint8_t* data = nullptr;
    size_t size = 0;
    GLuint wideVBO = 0;
    uint32_t wideCount = 0;
    uint32_t wideMin = 0;
    uint32_t wideMax = 0;
    bool wideDirty = true;
    uint8_t drawsSinceWrite = 0;
};

struct Attrib {
    bool enabled;
    GLint size;
    GLenum type;
    realGLboolean normalized;
    GLsizei stride;
    uintptr_t offset;
    GLuint buffer;
    GLfloat current[4];
    // The driver refused glVertexAttrib4f for this index, so it does not
    // hold current[]; draws feed it from an array (HoldConstants).
    bool held;
};

static const GLuint kMaxUnits = 16;

struct TinyGLShim {
    TinyGLShim()
    {
        memset(errors, 0, sizeof(errors));
        memset(scissor, 0, sizeof(scissor));
        memset(tex2D, 0, sizeof(tex2D));
        memset(texCube, 0, sizeof(texCube));
        for (Attrib& a : attribs) {
            a = Attrib{ false, 4, LOCAL_GL_FLOAT, 0, 0, 0, 0, { 0, 0, 0, 1 }, false };
        }
    }

    ~TinyGLShim()
    {
        for (auto& entry : buffers) {
            free(entry.second.data);
        }
        free(scratch);
        free(indexScratch);
        free(budgetPixels);
    }

    // Errors met by our own glGetError calls, owed to the next real caller.
    GLenum errors[4];
    int numErrors = 0;

    GLuint drawFB = 0;
    bool scissorSet = false;
    GLint scissor[4];
    // For the trace: what was last sent to the driver.
    GLint sentScissor[4] = { 0, 0, 0, 0 };
    bool viewportSet = false;
    GLint viewport[4] = { 0, 0, 0, 0 };
    bool scissorTest = false, depthTest = false, blend = false;
    bool stencilTest = false;  // the page's; never on at the driver
    bool colorMaskOff = false;  // all four channels masked
    bool rgbMasked = false;     // red, green or blue masked
    // For the trace's "driver state suspect" check (ReadPixelsMorphOS): the
    // current clear colour; the colour of framebuffer clearFB's last colour
    // clear, and whether that clear was whole (no scissor, no RGB mask), left
    // red, green or blue non-zero and no attachment changed since.
    GLfloat clearColor[3] = { 0, 0, 0 };
    GLfloat clearedColor[3] = { 0, 0, 0 };
    GLuint clearFB = 0;
    bool clearNonZero = false;
    GLuint program = 0;
    // Consecutive draws per program that raised a driver error; at
    // kLatchAfter the program is not drawn again (DrawAllowed, RunDraw).
    std::map<GLuint, uint8_t> drawErrors;
    // For the stall watchdog: each shader's source as sent to the driver,
    // the shaders attached to each program, the fragment source each program
    // was last linked with, and the programs whose link was refused.
    std::map<GLuint, std::string> shaderSource;
    std::map<GLuint, GLenum> shaderType;   // from glCreateShader
    GLint unpackAlignment = 4;             // GL_UNPACK_ALIGNMENT as Gecko set it
    GLint packAlignment = 4;               // GL_PACK_ALIGNMENT as Gecko set it
    // Shaders the page deleted while a program still had them attached: the
    // driver keeps those, and so is their text, until the last program lets
    // go (ForgetShaderIfUnused).
    std::set<GLuint> deletedShaders;
    std::map<GLuint, std::set<GLuint>> attached;
    std::map<GLuint, std::shared_ptr<const Fragment>> linkedFragment;
    // The one of the program in use (kept if that program is deleted while
    // in use, as the driver keeps the program), and the ones drawn with
    // since the last sync that returned in time: the suspects of a stall.
    // The sync that stalls is usually the present readback or a budget
    // glFinish before the NEXT draw, so the program in use at that moment
    // is not the one to blame.
    std::shared_ptr<const Fragment> currentFragment;
    bool currentFragmentNoted = false;
    std::vector<std::shared_ptr<const Fragment>> drawn;
    bool drawnOverflow = false;   // more than kMaxDrawn different ones
    static const size_t kMaxDrawn = 16;
    std::map<GLuint, std::string> refused;   // program -> the info log it answers
    // Programs whose driver list of active uniforms holds kKeepUniform, and
    // its index there: the page is answered without it (KeepTermLinked).
    std::map<GLuint, GLuint> hiddenUniform;
    // Fragment shaders that got the keep-alive term: their text before it and
    // with it, swapped at link as each program's vertex shader requires.
    // Programs linked with the term whose kKeepUniform is set at their next
    // bind (no program switch at link time).
    std::map<GLuint, std::string> preTermSource;
    std::map<GLuint, std::string> termSource;
    std::set<GLuint> zeroPending;
    // Draws since the last glReadPixels (a presented frame reads back once).
    unsigned drawsSinceRead = 0;

    // For the scissor flip and full-FB viewport checks: what each framebuffer
    // has attached (target: TEXTURE_2D, a cube face or RENDERBUFFER; name 0:
    // nothing) and the level-0 dimensions of textures (per target) and
    // renderbuffers. Refreshed whenever attachments or storage change.
    struct Attachment { GLenum target; GLuint name; };
    struct FBAttachments { Attachment color, depth; };
    struct Dim { GLint w, h; };
    std::map<GLuint, FBAttachments> fbAttach;
    std::map<std::pair<GLuint, GLenum>, Dim> texSize;
    std::map<GLuint, Dim> rbSize;
    GLuint activeUnit = 0;
    // Textures whose mip levels the driver refused to make, and the last
    // minification filter set on each texture (GenerateMipmapMorphOS).
    std::set<GLuint> levelZeroOnly;
    std::map<GLuint, GLint> minFilter;
    GLuint tex2D[kMaxUnits];
    GLuint texCube[kMaxUnits];
    GLuint renderbuffer = 0;
    GLint boundFBWidth = -1;
    GLint boundFBHeight = -1;

    Dim AttachmentSize(const Attachment& aAt) const
    {
        if (!aAt.name) {
            return { -1, -1 };
        }
        if (aAt.target == LOCAL_GL_RENDERBUFFER) {
            const auto it = rbSize.find(aAt.name);
            return it != rbSize.end() ? it->second : Dim{ -1, -1 };
        }
        const auto it = texSize.find({ aAt.name, aAt.target });
        return it != texSize.end() ? it->second : Dim{ -1, -1 };
    }

    void RefreshFBSize()
    {
        const auto fb = drawFB ? fbAttach.find(drawFB) : fbAttach.end();
        if (fb == fbAttach.end()) {
            boundFBWidth = -1;
            boundFBHeight = -1;
            return;
        }
        const Dim color = AttachmentSize(fb->second.color);
        const Dim dim = color.h >= 0 ? color : AttachmentSize(fb->second.depth);
        boundFBWidth = dim.w;
        boundFBHeight = dim.h;
    }

    // The bound framebuffer's height: its colour attachment's, else its
    // depth attachment's; -1 for the default framebuffer or when unknown.
    GLint FBHeight() const
    {
        return boundFBHeight;
    }

    // GL detaches a deleted texture or renderbuffer from the bound
    // framebuffer only; others keep the dead name, which has no height.
    bool DetachFromBoundFB(bool aRenderbuffer, GLuint aName)
    {
        const auto fb = drawFB ? fbAttach.find(drawFB) : fbAttach.end();
        bool detached = false;
        if (fb != fbAttach.end()) {
            for (Attachment* at : { &fb->second.color, &fb->second.depth }) {
                if (at->name == aName && (at->target == LOCAL_GL_RENDERBUFFER) == aRenderbuffer) {
                    *at = Attachment{ 0, 0 };
                    detached = true;
                }
            }
        }
        return detached;
    }

    GLuint arrayBuffer = 0;
    GLuint elementBuffer = 0;
    Shadow* boundElementShadow = nullptr;
    std::map<GLuint, Shadow> buffers;
    size_t wideCacheBytes = 0;
    Attrib attribs[kMaxAttribs];

    void ReleaseWideVBO(Shadow& aShadow)
    {
        if (aShadow.wideVBO) {
            sDeleteBuffers(1, &aShadow.wideVBO);
            const size_t bytes = size_t(aShadow.wideCount) * 4;
            wideCacheBytes = wideCacheBytes >= bytes ? wideCacheBytes - bytes : 0;
            aShadow.wideVBO = 0;
            aShadow.wideCount = 0;
            aShadow.wideDirty = true;
        }
    }
    uint16_t enabledMask = 0;
    uint16_t short16Mask = 0;
    uint16_t heldMask = 0;

    // Conversion output, reused across draws. One draw may use all of them,
    // so none shares a GPU buffer or CPU memory with another:
    // scratchVertices + scratch hold converted 16-bit attributes,
    // scratchIndices + indexScratch hold index copies, scratchConstants
    // holds constant attributes the driver refused.
    GLuint scratchVertices = 0;
    GLuint scratchIndices = 0;
    GLuint scratchConstants = 0;
    size_t constantsBytes = 0;  // of the draw in progress
    // Internal fullscreen quad blit for zero-readback VRAM presentation.
    GLuint blitProg = 0;
    GLuint blitVBO = 0;
    bool blitFailed = false;
    uint8_t* scratch = nullptr;
    size_t scratchSize = 0;
    uint32_t* indexScratch = nullptr;
    size_t indexScratchCount = 0;
    uint8_t* budgetPixels = nullptr;
    size_t budgetPixelsSize = 0;

    void Defer(GLenum aError)
    {
        if (aError != LOCAL_GL_NO_ERROR && numErrors < int(MOZ_ARRAY_LENGTH(errors))) {
            errors[numErrors++] = aError;
        }
    }

    // Moves pending driver errors here, so a call of ours that may fail
    // cannot be confused with them. aBefore names the call about to run.
    void DeferPending(const char* aBefore)
    {
        for (int i = 0; i < 16; ++i) {
            const GLenum error = sGetError();
            if (error == LOCAL_GL_NO_ERROR) {
                break;
            }
            if (Tracing(kTracePending)) {
                MorphOSTraceFile(kLog, "webgl-trace: driver error %#x pending before %s "
                                 "(from an earlier call)", (unsigned)error, aBefore);
            }
            Defer(error);
        }
    }

    uint8_t* Scratch(size_t aSize)
    {
        if (aSize > scratchSize) {
            uint8_t* grown = static_cast<uint8_t*>(realloc(scratch, aSize));
            if (!grown) {
                return nullptr;
            }
            scratch = grown;
            scratchSize = aSize;
        }
        return scratch;
    }

    uint32_t* IndexScratch(size_t aCount)
    {
        if (aCount > indexScratchCount) {
            uint32_t* grown = static_cast<uint32_t*>(realloc(indexScratch, aCount * sizeof(uint32_t)));
            if (!grown) {
                return nullptr;
            }
            indexScratch = grown;
            indexScratchCount = aCount;
        }
        return indexScratch;
    }

    // After a draw: a scratch area (CPU copy and GPU buffer) larger than
    // kKeepScratchBytes goes, so one large draw does not pin it.
    void ShrinkScratch();
    void ShrinkIndexScratch();

    GLuint BoundBuffer(GLenum aTarget) const
    {
        return aTarget == LOCAL_GL_ARRAY_BUFFER ? arrayBuffer
             : aTarget == LOCAL_GL_ELEMENT_ARRAY_BUFFER ? elementBuffer : 0;
    }

    static bool Is16Bit(const Attrib& a)
    {
        return a.enabled && a.buffer && a.size >= 1 && a.size <= 4 &&
               (a.type == LOCAL_GL_SHORT || a.type == LOCAL_GL_UNSIGNED_SHORT);
    }

    void UpdateAttribMasks(GLuint aIndex)
    {
        static_assert(kMaxAttribs <= 16, "attrib bitmasks are uint16_t");
        const uint16_t bit = uint16_t(1u << aIndex);
        const Attrib& a = attribs[aIndex];
        enabledMask = a.enabled ? (enabledMask | bit) : (enabledMask & ~bit);
        short16Mask = Is16Bit(a) ? (short16Mask | bit) : (short16Mask & ~bit);
        heldMask = a.held ? (heldMask | bit) : (heldMask & ~bit);
    }

    bool Any16BitAttrib() const { return short16Mask != 0; }
    bool AnyHeldConstant() const { return (heldMask & ~enabledMask) != 0; }
};

static TinyGLShim* sShim;  // the current context's
static MorphOSTinyGL* sShimGL;  // and its TinyGL context

// A sync took longer than the stall limit. The driver is taken to be
// damaged already: from here no call of this layer reaches it
// (StopDriverCalls), the provider stops the GLContext's other entry points,
// dom/canvas loses every WebGL context and refuses new ones, and the log
// names the fragment shader of the program in use, which is the suspect.
static void
SyncReturnedInTime()
{
    if (sShim) {
        sShim->drawn.clear();
        sShim->drawnOverflow = false;
        sShim->currentFragmentNoted = false;
    }
}

// Before a draw goes out: its program's fragment shader joins the suspects.
static void
NoteDraw(TinyGLShim& s)
{
    if (!sStallMs || !s.currentFragment || (s.currentFragmentNoted && !s.drawn.empty())) {
        return;
    }
    if (std::find(s.drawn.begin(), s.drawn.end(), s.currentFragment) != s.drawn.end()) {
        s.currentFragmentNoted = true;
        return;
    }
    if (s.drawn.size() >= TinyGLShim::kMaxDrawn) {
        s.drawnOverflow = true;
        s.currentFragmentNoted = true;
        return;
    }
    s.drawn.push_back(s.currentFragment);
    s.currentFragmentNoted = true;
}

static void
Stalled(const char* aWhat, double aMs)
{
    gMorphOSWebGLStalled = 1;
    StopDriverCalls();
    // The fragment shaders this context drew with since its last good sync,
    // one of each hash.
    std::vector<const Fragment*> suspects;
    bool more = false;
    if (sShim) {
        more = sShim->drawnOverflow;
        for (const auto& fragment : sShim->drawn) {
            bool seen = false;
            for (const Fragment* suspect : suspects) {
                seen = seen || suspect->hash == fragment->hash;
            }
            if (!seen) {
                suspects.push_back(fragment.get());
            }
        }
    }
    char hashes[17 * TinyGLShim::kMaxDrawn + 1] = "";
    for (const Fragment* suspect : suspects) {
        snprintf(hashes + strlen(hashes), sizeof(hashes) - strlen(hashes), " %016llx",
                 (unsigned long long)suspect->hash);
    }
    // Only a single suspect is kept for the refusal: with several, the
    // staller is not known and an innocent shader must not be refused.
    const uint64_t keep = suspects.size() == 1 && !more ? suspects[0]->hash : 0;
    MorphOSTraceFile(kLog, "webgl: STALL: %s took %.0f ms (morphos.webgl.stall-ms %d). No "
                     "further GL calls, WebGL contexts are lost and none is made in this run. "
                     "Fragment shaders drawn with since the last good sync: %u%s%s%s. The "
                     "machine may need a cold start.", aWhat, aMs, sStallMs,
                     (unsigned)suspects.size(), more ? " and more" : "",
                     suspects.empty() ? "" : ", hash", hashes);
    if (sOnStall) {
        sOnStall(keep);
    }
    unsigned number = 0;
    for (const Fragment* suspect : suspects) {
        char title[96];
        snprintf(title, sizeof(title), "fragment shader %016llx, drawn with before the stall, "
                 "suspect", (unsigned long long)suspect->hash);
        TraceText(title, ++number, suspect->source.c_str());
    }
}

// Every real glFinish of a WebGL context: the work sent before it is done,
// so both budgets count from zero again (sUnsyncedBytes).
static void
Finish(const char* aWhy)
{
    TracedFinish(aWhy);
    sUnsyncedBytes = 0;
    sUnsyncedUploads = 0;
}

// The wrapper's own syncs, by morphos.webgl.budget-sync: a glFinish (Finish),
// a readback of the bound framebuffer (1x1 at its origin, or the viewport),
// or no driver call; the counts start again in every case. A readback's own
// errors (an incomplete framebuffer) are dropped; the page's are deferred
// first (DeferPending), so they still reach it.
static void
SyncForBudget(const char* aWhy)
{
    if (sBudgetSync == BudgetSync::Finish) {
        Finish(aWhy);
        return;
    }
    if (sBudgetSync == BudgetSync::None) {
        CallLine("no sync %s (morphos.webgl.budget-sync none)", aWhy);
    } else {
        if (sShim) {
            sShim->DeferPending("a budget readback");
        }
        GLint rect[4] = { 0, 0, 1, 1 };
        if (sBudgetSync == BudgetSync::ReadPixelsFull) {
            sGetIntegerv(LOCAL_GL_VIEWPORT, rect);
            const GLint side = MaxDrawingBufferSide();
            rect[0] = std::max(rect[0], 0);
            rect[1] = std::max(rect[1], 0);
            rect[2] = std::min(std::max(rect[2], 1), side);
            rect[3] = std::min(std::max(rect[3], 1), side);
        }
        // Rows padded to 8 bytes cover any GL_PACK_ALIGNMENT. Not the shim's
        // scratch: an upload may be staged from it when this runs.
        uint8_t one[16];
        uint8_t* pixels = one;
        const size_t size = (size_t(rect[2]) * 4 + 8) * size_t(rect[3]);
        if (size > sizeof(one)) {
            if (sShim && size > sShim->budgetPixelsSize) {
                if (uint8_t* grown = static_cast<uint8_t*>(realloc(sShim->budgetPixels, size))) {
                    sShim->budgetPixels = grown;
                    sShim->budgetPixelsSize = size;
                } else {
                    rect[2] = rect[3] = 1;
                }
            }
            if (sShim && size <= sShim->budgetPixelsSize) {
                pixels = sShim->budgetPixels;
            } else {
                rect[2] = rect[3] = 1;
            }
        }
        CallLine("glReadPixels(%d, %d, %dx%d) %s (morphos.webgl.budget-sync)", (int)rect[0],
                 (int)rect[1], (int)rect[2], (int)rect[3], aWhy);
        const double start = NowMs();
        Watched("a budget glReadPixels", [&] {
            sReadPixels(rect[0], rect[1], rect[2], rect[3], LOCAL_GL_RGBA,
                        LOCAL_GL_UNSIGNED_BYTE, pixels);
        });
        CallLine("  ^ glReadPixels returned after %.1f ms", NowMs() - start);
        DrainErrors();
    }
    sUnsyncedBytes = 0;
    sUnsyncedUploads = 0;
}

// What TinyGL stages for an upload of aBytes, from above: whole 4 KiB pages.
// L0's 6,144-byte uploads moved the staging offset by exactly 0x1800, the
// blit read them as 512 x 3 texels (2 KiB rows), and the first one started
// 0x400 past the end of the vertex buffers' 0xa800 bytes: whole rows, and an
// alignment below 4 KiB.
static uint64_t
UploadBytes(uint64_t aBytes)
{
    return (aBytes + 4095) & ~uint64_t(4095);
}

// Before a driver call that stages aBytes, under the upload budget: a
// glFinish first when the staged bytes since the last one would pass it. An
// upload larger than the budget on its own gets a glFinish before it (unless
// nothing is unsynchronised) and after it (Staged); TinyGL splits it into
// 1 MB chunks with a wait each (report-r300.md). True for such an upload.
static bool
ChargeUpload(uint64_t aBytes)
{
    const uint64_t bytes = UploadBytes(aBytes);
    const bool alone = sUploadBudget && bytes > sUploadBudget;
    if (alone ? sUnsyncedUploads || sUnsyncedBytes
              : sUploadBudget && sUnsyncedUploads && sUnsyncedUploads + bytes > sUploadBudget) {
        SyncForBudget("(upload budget)");
    }
    static bool sLoggedLarge;
    if (alone && !sLoggedLarge) {
        sLoggedLarge = true;
        MorphOSTraceFile(kLog, "webgl: one upload of ~%llu KiB exceeds the upload budget of %llu "
                         "KiB: a glFinish before and after it", (unsigned long long)(bytes >> 10),
                         (unsigned long long)(sUploadBudget >> 10));
    }
    sUnsyncedUploads += bytes;
    static bool sLogged;
    if (sTrace && !alone && !sLogged && sUnsyncedUploads > (uint64_t(1) << 20)) {
        sLogged = true;
        MorphOSTraceFile(kLog, "webgl: ~%llu KiB staged by uploads since the last glFinish, more "
                         "than TinyGL's 1 MB staging buffer (morphos.webgl.upload-budget-kb)",
                         (unsigned long long)(sUnsyncedUploads >> 10));
    }
    return alone;
}

// Runs aUpload, one driver call that stages aBytes, under the upload budget
// (ChargeUpload).
template<typename Upload>
static void
Staged(uint64_t aBytes, Upload aUpload)
{
    const bool alone = ChargeUpload(aBytes);
    aUpload();
    if (alone) {
        SyncForBudget("(after an upload larger than the upload budget)");
    }
}

// Makes aGL, whose wrapper state is aShim, the current WebGL context. When
// another one was current with work counted, a glFinish in that one first
// (sUnsyncedBytes). False when aGL cannot be made current (another task).
static bool
MakeShimCurrent(MorphOSTinyGL* aGL, TinyGLShim* aShim)
{
    if (sShim && sShim != aShim && (sUnsyncedBytes || sUnsyncedUploads) &&
        MorphOSTinyGLMakeCurrent(sShimGL)) {
        SyncForBudget("(leaving a WebGL context)");
    }
    if (!MorphOSTinyGLMakeCurrent(aGL)) {
        return false;
    }
    if (sShim != aShim) {
        CallLine("MakeCurrent: WebGL context %p (was %p)", (void*)aShim, (void*)sShim);
    }
    sShim = aShim;
    sShimGL = aGL;
    return true;
}

// Uniform uploads, for the call trace only: one line at the first upload of
// a run (sInUniformRun); otherwise passed through untouched.
#define UNIFORM_WRAPPERS(X)                                                              \
    X(Uniform1f, (GLint l, GLfloat a), (l, a))                                          \
    X(Uniform2f, (GLint l, GLfloat a, GLfloat b), (l, a, b))                            \
    X(Uniform3f, (GLint l, GLfloat a, GLfloat b, GLfloat c), (l, a, b, c))              \
    X(Uniform4f, (GLint l, GLfloat a, GLfloat b, GLfloat c, GLfloat d), (l, a, b, c, d))\
    X(Uniform1i, (GLint l, GLint a), (l, a))                                            \
    X(Uniform2i, (GLint l, GLint a, GLint b), (l, a, b))                                \
    X(Uniform3i, (GLint l, GLint a, GLint b, GLint c), (l, a, b, c))                    \
    X(Uniform4i, (GLint l, GLint a, GLint b, GLint c, GLint d), (l, a, b, c, d))        \
    X(Uniform1fv, (GLint l, GLsizei n, const GLfloat* v), (l, n, v))                    \
    X(Uniform2fv, (GLint l, GLsizei n, const GLfloat* v), (l, n, v))                    \
    X(Uniform3fv, (GLint l, GLsizei n, const GLfloat* v), (l, n, v))                    \
    X(Uniform4fv, (GLint l, GLsizei n, const GLfloat* v), (l, n, v))                    \
    X(Uniform1iv, (GLint l, GLsizei n, const GLint* v), (l, n, v))                      \
    X(Uniform2iv, (GLint l, GLsizei n, const GLint* v), (l, n, v))                      \
    X(Uniform3iv, (GLint l, GLsizei n, const GLint* v), (l, n, v))                      \
    X(Uniform4iv, (GLint l, GLsizei n, const GLint* v), (l, n, v))                      \
    X(UniformMatrix2fv, (GLint l, GLsizei n, realGLboolean t, const GLfloat* v), (l, n, t, v)) \
    X(UniformMatrix3fv, (GLint l, GLsizei n, realGLboolean t, const GLfloat* v), (l, n, t, v)) \
    X(UniformMatrix4fv, (GLint l, GLsizei n, realGLboolean t, const GLfloat* v), (l, n, t, v))

#define UNIFORM_DEFINE(Name, Params, Args)                                               \
    typedef void (GLAPIENTRY *Name##Proc) Params;                                       \
    static Name##Proc s##Name;                                                          \
    static void GLAPIENTRY                                                              \
    Name##MorphOS Params                                                                \
    {                                                                                   \
        if (sCallTrace >= 2 && !sInUniformRun) {                                        \
            CallLine("uniform uploads, first gl" #Name "(%d)", (int)l);                 \
            sInUniformRun = true;                                                       \
        }                                                                               \
        s##Name Args;                                                                   \
    }
UNIFORM_WRAPPERS(UNIFORM_DEFINE)
#undef UNIFORM_DEFINE

// ---------------------------------------------------------------------------
// The driver entry points this layer calls, by name (ProbeDriverOnce fills
// them in), and how they are cut off after a stall.

#define REAL_ENTRY_POINTS(X) \
    X("glGetError", nullptr, sGetError) \
    X("glGetIntegerv", nullptr, sGetIntegerv) \
    X("glGetFloatv", nullptr, sGetFloatv) \
    X("glGetBooleanv", nullptr, sGetBooleanv) \
    X("glEnable", nullptr, sEnable) \
    X("glDisable", nullptr, sDisable) \
    X("glFrontFace", nullptr, sFrontFace) \
    X("glIsEnabled", nullptr, sIsEnabled) \
    X("glBindFramebuffer", "glBindFramebufferEXT", sBindFramebuffer) \
    X("glFramebufferTexture2D", "glFramebufferTexture2DEXT", sFramebufferTexture2D) \
    X("glFramebufferRenderbuffer", "glFramebufferRenderbufferEXT", sFramebufferRenderbuffer) \
    X("glBindRenderbuffer", "glBindRenderbufferEXT", sBindRenderbuffer) \
    X("glRenderbufferStorage", "glRenderbufferStorageEXT", sRenderbufferStorage) \
    X("glScissor", nullptr, sScissor) \
    X("glActiveTexture", "glActiveTextureARB", sActiveTexture) \
    X("glBindTexture", nullptr, sBindTexture) \
    X("glTexImage2D", nullptr, sTexImage2D) \
    X("glCopyTexImage2D", nullptr, sCopyTexImage2D) \
    X("glBindBuffer", "glBindBufferARB", sBindBuffer) \
    X("glBufferData", "glBufferDataARB", sBufferData) \
    X("glBufferSubData", "glBufferSubDataARB", sBufferSubData) \
    X("glGenBuffers", "glGenBuffersARB", sGenBuffers) \
    X("glDeleteBuffers", "glDeleteBuffersARB", sDeleteBuffers) \
    X("glDeleteFramebuffers", "glDeleteFramebuffersEXT", sDeleteFramebuffers) \
    X("glDeleteTextures", nullptr, sDeleteTextures) \
    X("glDeleteRenderbuffers", "glDeleteRenderbuffersEXT", sDeleteRenderbuffers) \
    X("glVertexAttribPointer", nullptr, sVertexAttribPointer) \
    X("glEnableVertexAttribArray", "glEnableVertexAttribArrayARB", sEnableVertexAttribArray) \
    X("glDisableVertexAttribArray", "glDisableVertexAttribArrayARB", sDisableVertexAttribArray) \
    X("glVertexAttrib4f", nullptr, sVertexAttrib4f) \
    X("glDrawArrays", nullptr, sDrawArrays) \
    X("glDrawElements", nullptr, sDrawElements) \
    X("glClear", nullptr, sClear) \
    X("glClearColor", nullptr, sClearColor) \
    X("glColorMask", nullptr, sColorMask) \
    X("glStencilMask", nullptr, sStencilMask) \
    X("glGenerateMipmap", "glGenerateMipmapEXT", sGenerateMipmap) \
    X("glTexParameteri", nullptr, sTexParameteri) \
    X("glTexParameterf", nullptr, sTexParameterf) \
    X("glGetString", nullptr, sGetString) \
    X("glTexSubImage2D", nullptr, sTexSubImage2D) \
    X("glCopyTexSubImage2D", nullptr, sCopyTexSubImage2D) \
    X("glCompressedTexImage2D", nullptr, sCompressedTexImage2D) \
    X("glCompressedTexSubImage2D", nullptr, sCompressedTexSubImage2D) \
    X("glCompileShader", "glCompileShaderARB", sCompileShader) \
    X("glFlush", nullptr, sFlush) \
    X("glFinish", nullptr, sFinish) \
    X("glReadPixels", nullptr, sReadPixels) \
    X("glDeleteProgram", nullptr, sDeleteProgram) \
    X("glStencilFunc", nullptr, sStencilFunc) \
    X("glStencilOp", nullptr, sStencilOp) \
    X("glViewport", nullptr, sViewport) \
    X("glCheckFramebufferStatus", "glCheckFramebufferStatusEXT", sCheckFramebufferStatus) \
    X("glShaderSource", "glShaderSourceARB", sShaderSource) \
    X("glLinkProgram", "glLinkProgramARB", sLinkProgram) \
    X("glUseProgram", "glUseProgramObjectARB", sUseProgram) \
    X("glGetProgramiv", "glGetProgramivARB", sGetProgramiv) \
    X("glGetProgramInfoLog", "glGetProgramInfoLogARB", sGetProgramInfoLog) \
    X("glGetUniformLocation", "glGetUniformLocationARB", sGetUniformLocation) \
    X("glGetActiveUniform", "glGetActiveUniformARB", sGetActiveUniform) \
    X("glAttachShader", "glAttachObjectARB", sAttachShader) \
    X("glDetachShader", "glDetachObjectARB", sDetachShader) \
    X("glDeleteShader", "glDeleteObjectARB", sDeleteShader) \
    X("glCreateShader", "glCreateShaderObjectARB", sCreateShader) \
    X("glPixelStorei", nullptr, sPixelStorei)

struct Real { const char* name; const char* alt; PRFuncPtr* real; };
#define REAL(name, alt, real) { name, alt, reinterpret_cast<PRFuncPtr*>(&real) },
static const Real kReals[] = { REAL_ENTRY_POINTS(REAL) };
#undef REAL
#define UNIFORM_REAL(Name, Params, Args) { "gl" #Name, nullptr, reinterpret_cast<PRFuncPtr*>(&s##Name) },
static const Real kUniformReals[] = { UNIFORM_WRAPPERS(UNIFORM_REAL) };
#undef UNIFORM_REAL

// What every entry point becomes after a stall: nothing, answering 0 (or
// nothing), with the entry point's own signature.
template <class R, class... A>
static R GLAPIENTRY
NoDriverCall(A...)
{
    return R();
}

template <class R, class... A>
static void
Stop(R (GLAPIENTRY*& aEntry)(A...))
{
    aEntry = NoDriverCall<R, A...>;
}

static void
StopDriverCalls()
{
#define STOP(name, alt, real) Stop(real);
    REAL_ENTRY_POINTS(STOP)
#undef STOP
#define UNIFORM_STOP(Name, Params, Args) Stop(s##Name);
    UNIFORM_WRAPPERS(UNIFORM_STOP)
#undef UNIFORM_STOP
    Stop(sCreateProgram);
    Stop(sBindAttribLocation);
    Stop(sGetShaderiv);
    Stop(sGetTexParameteriv);
}

// ---------------------------------------------------------------------------
// Probe (once per process, with a fresh context current; one driver).

static bool
ProbeDriverOnce(MorphOSTinyGL* aGL)
{
    static bool sProbed;
    if (sProbed) {
        return true;
    }
    if (!MorphOSTinyGLMakeCurrent(aGL)) {
        return false;
    }
    for (const Real& r : kUniformReals) {
        void* p = MorphOSTinyGLLookup(r.name);
        if (!p) {
            MorphOSTraceFile(kLog, "webgl: off: TinyGL has no %s", r.name);
            return false;
        }
        *r.real = reinterpret_cast<PRFuncPtr>(p);
    }
    for (const Real& r : kReals) {
        void* p = MorphOSTinyGLLookup(r.name);
        if (!p && r.alt) {
            p = MorphOSTinyGLLookup(r.alt);
        }
        if (!p) {
            MorphOSTraceFile(kLog, "webgl: off: TinyGL has no %s", r.name);
            return false;
        }
        *r.real = reinterpret_cast<PRFuncPtr>(p);
    }

    // Optional entry points used only by VRAM presentation: missing ones
    // disable vram-present cleanly without disabling WebGL.
    auto lookupOpt = [](const char* aName, const char* aAlt) -> void* {
        void* p = MorphOSTinyGLLookup(aName);
        return p || !aAlt ? p : MorphOSTinyGLLookup(aAlt);
    };
    sCreateProgram = reinterpret_cast<CreateProgramProc>(
        lookupOpt("glCreateProgram", "glCreateProgramObjectARB"));
    sBindAttribLocation = reinterpret_cast<BindAttribLocationProc>(
        lookupOpt("glBindAttribLocation", "glBindAttribLocationARB"));
    sGetShaderiv = reinterpret_cast<GetShaderivProc>(
        lookupOpt("glGetShaderiv", nullptr));
    sGetTexParameteriv = reinterpret_cast<GetTexParameterivProc>(
        lookupOpt("glGetTexParameteriv", nullptr));

    DrainErrors();
    sInvertFrontFace = Preferences::GetBool("morphos.webgl.invert-front-face", true);
    MorphOSTraceFile(kLog, "webgl: front face %s (morphos.webgl.invert-front-face)",
                     sInvertFrontFace ? "inverted" : "as given");
    const bool texturesBeyondBitmap =
        Preferences::GetBool("morphos.webgl.textures-beyond-bitmap", false);
    if (texturesBeyondBitmap) {
        MorphOSTraceFile(kLog, "webgl: texture limits not capped by the BitMap "
                         "(morphos.webgl.textures-beyond-bitmap)");
    }
    for (Limit& limit : sLimits) {
        GLint values[4] = { -777, -777, -777, -777 };
        GLenum error = LOCAL_GL_NO_ERROR;
        if (!limit.forced) {
            sGetIntegerv(limit.name, values);
            error = sGetError();
            DrainErrors();
        }
        // An unset or zero answer to a size limit counts as no answer.
        const bool driver = !limit.forced && error == LOCAL_GL_NO_ERROR &&
                            !(limit.assumed > 0 && values[0] <= 0);
        const GLint ceiling = limit.ceiling == kTextureSide
                              ? (texturesBeyondBitmap ? 0 : MaxDrawingBufferSide())
                              : limit.ceiling == kSide ? MaxDrawingBufferSide() : limit.ceiling;
        limit.intercept = !driver || ceiling > 0;
        for (int i = 0; i < 2; ++i) {
            GLint value = driver ? values[i] : limit.assumed;
            if (ceiling > 0) {
                value = std::min(value, ceiling);
            }
            limit.value[i] = value;
        }
        MorphOSTraceFile(kLog, "webgl: %s driver %d,%d error %#x -> %s %d,%d",
                         limit.label, (int)values[0], (int)values[1], (unsigned)error,
                         limit.forced ? "forced" : driver ? "driver" : "assumed",
                         (int)limit.value[0], (int)limit.value[1]);
    }
    // Back stencil masks the driver rejects take the front ones' values.
    for (Limit& back : sLimits) {
        const GLenum frontName = back.name == LOCAL_GL_STENCIL_BACK_VALUE_MASK
                                 ? LOCAL_GL_STENCIL_VALUE_MASK
                                 : back.name == LOCAL_GL_STENCIL_BACK_WRITEMASK
                                 ? LOCAL_GL_STENCIL_WRITEMASK : 0;
        if (!frontName || !back.intercept) {
            continue;
        }
        for (const Limit& front : sLimits) {
            if (front.name == frontName) {
                back.value[0] = front.value[0];
                MorphOSTraceFile(kLog, "webgl: %s -> %d, as %s", back.label,
                                 (int)back.value[0], front.label);
            }
        }
    }
    for (Range& range : sRanges) {
        GLfloat values[2] = { -1, -1 };
        sGetFloatv(range.name, values);
        GLenum error = sGetError();
        DrainErrors();
        const char* source = "driver";
        if (error != LOCAL_GL_NO_ERROR || values[1] < 1.0f) {
            values[0] = values[1] = -1;
            sGetFloatv(range.legacy, values);
            error = sGetError();
            DrainErrors();
            source = "legacy";
            if (error != LOCAL_GL_NO_ERROR || values[1] < 1.0f) {
                values[0] = range.assumed[0];
                values[1] = range.assumed[1];
                source = "assumed";
            } else {
                values[0] = 1.0f;  // the aliased minimum
            }
        }
        range.intercept = strcmp(source, "driver") != 0;
        range.value[0] = values[0];
        range.value[1] = values[1];
        MorphOSTraceFile(kLog, "webgl: %s -> %s %d..%d", range.label, source,
                         (int)values[0], (int)values[1]);
    }
    for (size_t i = 0; i < MOZ_ARRAY_LENGTH(kOptionalCaps); ++i) {
        sEnable(kOptionalCaps[i]);
        const GLenum enableError = sGetError();
        DrainErrors();
        sDisable(kOptionalCaps[i]);
        const GLenum disableError = sGetError();
        DrainErrors();
        sDroppedCaps[i] = enableError != LOCAL_GL_NO_ERROR ||
                          disableError != LOCAL_GL_NO_ERROR;
        MorphOSTraceFile(kLog, "webgl: cap %#x enable error %#x disable error %#x -> %s",
                         (unsigned)kOptionalCaps[i], (unsigned)enableError,
                         (unsigned)disableError, sDroppedCaps[i] ? "dropped" : "driver");
    }
    sProbed = true;
    return true;
}

// ---------------------------------------------------------------------------
// Errors and queries

static GLenum GLAPIENTRY
GetErrorMorphOS()
{
    TinyGLShim* s = sShim;
    if (s && s->numErrors) {
        const GLenum error = s->errors[0];
        memmove(s->errors, s->errors + 1, sizeof(GLenum) * --s->numErrors);
        return error;
    }
    return sGetError();
}

// A query the driver rejects for a name WebGL or Gecko considers valid is a
// driver gap, not a caller's error: consume it, answer 0 (TinyGL writes 0
// itself, X5000 logs; written here so no caller depends on that) and log
// the name once.
static void
LogRejectedQuery(const char* aKind, GLenum aName, GLenum aError)
{
    static GLenum sLogged[32];
    static size_t sCount;
    for (size_t i = 0; i < sCount; ++i) {
        if (sLogged[i] == aName) {
            return;
        }
    }
    if (sCount < MOZ_ARRAY_LENGTH(sLogged)) {
        sLogged[sCount++] = aName;
        MorphOSTraceFile(kLog, "webgl: driver rejected %s %#x with %#x; answered 0",
                         aKind, (unsigned)aName, (unsigned)aError);
    }
}

template<typename T, typename Call>
static void
GuardedQuery(const char* aKind, GLenum aName, T* aParams, Call aCall)
{
    TinyGLShim* s = sShim;
    if (!s) {
        aCall();
        return;
    }
    s->DeferPending(aKind);
    aCall();
    const GLenum error = sGetError();
    if (error != LOCAL_GL_NO_ERROR) {
        DrainErrors();
        aParams[0] = T(0);
        LogRejectedQuery(aKind, aName, error);
    }
}

static void GLAPIENTRY
GetIntegervMorphOS(GLenum aName, GLint* aParams)
{
    for (const Limit& limit : sLimits) {
        if (limit.intercept && limit.name == aName) {
            aParams[0] = limit.value[0];
            if (aName == LOCAL_GL_MAX_VIEWPORT_DIMS) {
                aParams[1] = limit.value[1];
            }
            return;
        }
    }
    // Back-face stencil state: the separate setters keep only the front one
    // (StencilMaskSeparateMorphOS) and the driver knows no back state, so
    // the back queries answer with the front values (the masks are in the
    // limits table above).
    switch (aName) {
    case LOCAL_GL_STENCIL_BACK_FUNC: aName = LOCAL_GL_STENCIL_FUNC; break;
    case LOCAL_GL_STENCIL_BACK_FAIL: aName = LOCAL_GL_STENCIL_FAIL; break;
    case LOCAL_GL_STENCIL_BACK_PASS_DEPTH_FAIL: aName = LOCAL_GL_STENCIL_PASS_DEPTH_FAIL; break;
    case LOCAL_GL_STENCIL_BACK_PASS_DEPTH_PASS: aName = LOCAL_GL_STENCIL_PASS_DEPTH_PASS; break;
    case LOCAL_GL_STENCIL_BACK_REF: aName = LOCAL_GL_STENCIL_REF; break;
    default: break;
    }
    // Rejected by the driver (X5000 logs); Gecko's scoped binders read it.
    if (aName == LOCAL_GL_RENDERBUFFER_BINDING && sShim) {
        aParams[0] = GLint(sShim->renderbuffer);
        return;
    }
    if (aName == LOCAL_GL_PACK_ALIGNMENT && sShim) {
        aParams[0] = sShim->packAlignment;
        return;
    }
    GuardedQuery("glGetIntegerv", aName, aParams, [&] { sGetIntegerv(aName, aParams); });
    // The page reads back what it set (FrontFaceMorphOS).
    if (aName == LOCAL_GL_FRONT_FACE && sInvertFrontFace &&
        (aParams[0] == LOCAL_GL_CW || aParams[0] == LOCAL_GL_CCW)) {
        aParams[0] = aParams[0] == LOCAL_GL_CW ? LOCAL_GL_CCW : LOCAL_GL_CW;
    }
}

static void GLAPIENTRY
GetFloatvMorphOS(GLenum aName, GLfloat* aParams)
{
    for (const Range& range : sRanges) {
        if (range.intercept && range.name == aName) {
            aParams[0] = range.value[0];
            aParams[1] = range.value[1];
            return;
        }
    }
    GuardedQuery("glGetFloatv", aName, aParams, [&] { sGetFloatv(aName, aParams); });
}

static void GLAPIENTRY
GetBooleanvMorphOS(GLenum aName, realGLboolean* aParams)
{
    if (aName == LOCAL_GL_STENCIL_TEST && sShim) {  // see EnableMorphOS
        aParams[0] = sShim->stencilTest;
        return;
    }
    GuardedQuery("glGetBooleanv", aName, aParams, [&] { sGetBooleanv(aName, aParams); });
}

// Extensions TinyGL advertises but does not do; left out of GL_EXTENSIONS,
// so Gecko and WebGL never offer them.
//  - GL_EXT_blend_minmax: blendEquation(MAX) blends as FUNC_ADD with ONE, ZERO
//    on the X5000 (returns source instead of max).
//  - GL_EXT_texture_compression_s3tc / GL_S3_s3tc: decoded as solid white on
//    X5000 and QEMU, so WebGL must not accept S3TC textures.
static const char* const kMaskedExtensions[] = { "GL_EXT_blend_minmax",
                                                 "GL_EXT_texture_compression_s3tc",
                                                 "GL_S3_s3tc" };

static const GLubyte* GLAPIENTRY
GetStringMorphOS(GLenum aName)
{
    const GLubyte* real = sGetString(aName);
    if (aName == LOCAL_GL_RENDERER && real && sTrace) {
        // The effective prefs, for test pages (WEBGL_debug_renderer_info), in
        // trace mode only: pages that read the renderer see the driver's name.
        static std::string sRenderer;
        if (sRenderer.empty()) {
            char suffix[128];
            snprintf(suffix, sizeof(suffix),
                     " [BlueFox: vertex budget %llu KiB, upload budget %llu KiB, split %u, "
                     "arrays %u, sync %s]",
                     (unsigned long long)(sVertexBudget >> 10),
                     (unsigned long long)(sUploadBudget >> 10), (unsigned)sMaxVerticesPerDraw,
                     (unsigned)sArraysMaxVertices, kBudgetSyncNames[size_t(sBudgetSync)]);
            sRenderer = std::string(reinterpret_cast<const char*>(real)) + suffix;
        }
        return reinterpret_cast<const GLubyte*>(sRenderer.c_str());
    }
    if (aName != LOCAL_GL_EXTENSIONS || !real) {
        return real;
    }
    static std::string sFiltered;  // one driver per process
    static bool sMade;
    if (!sMade) {
        sMade = true;
        std::string all(reinterpret_cast<const char*>(real));
        size_t at = 0;
        while (at < all.size()) {
            const size_t end = std::min(all.find(' ', at), all.size());
            const std::string name = all.substr(at, end - at);
            bool masked = false;
            for (const char* m : kMaskedExtensions) {
                masked |= name == m;
            }
            if (masked) {
                MorphOSTraceFile(kLog, "webgl: %s left out (the driver does not do it)",
                                 name.c_str());
            } else if (!name.empty()) {
                sFiltered += sFiltered.empty() ? name : " " + name;
            }
            at = end + 1;
        }
    }
    return reinterpret_cast<const GLubyte*>(sFiltered.c_str());
}

// ---------------------------------------------------------------------------
// Capabilities WebGL enables once at init; dropped if the driver rejects them.

static bool
IsDroppedCap(GLenum aCap)
{
    for (size_t i = 0; i < MOZ_ARRAY_LENGTH(kOptionalCaps); ++i) {
        if (kOptionalCaps[i] == aCap) {
            return sDroppedCaps[i];
        }
    }
    return false;
}

static void
TrackCap(GLenum aCap, bool aOn)
{
    if (TinyGLShim* s = sShim) {
        if (aCap == LOCAL_GL_SCISSOR_TEST) {
            s->scissorTest = aOn;
        } else if (aCap == LOCAL_GL_DEPTH_TEST) {
            s->depthTest = aOn;
        } else if (aCap == LOCAL_GL_BLEND) {
            s->blend = aOn;
        } else if (aCap == LOCAL_GL_STENCIL_TEST) {
            s->stencilTest = aOn;
        }
    }
}

// The stencil test never reaches the driver: no framebuffer has a stencil
// buffer on its side (stencil backbuffers are refused, stencil attachments
// are not passed on), where GL says the test passes, while what TinyGL does
// with the test on and no stencil buffer was never measured (probe Q4
// tested it with one attached). The page's setting is kept and answered
// (glIsEnabled, glGetBooleanv); Gecko's scoped state helpers read it back
// through glIsEnabled, so their restore keeps the page's value.
static bool
DriverCap(GLenum aCap)
{
    return !IsDroppedCap(aCap) && !(aCap == LOCAL_GL_STENCIL_TEST && sShim);
}

static realGLboolean GLAPIENTRY
IsEnabledMorphOS(GLenum aCap)
{
    if (aCap == LOCAL_GL_STENCIL_TEST && sShim) {
        return sShim->stencilTest;
    }
    return sIsEnabled(aCap);
}

static void GLAPIENTRY
EnableMorphOS(GLenum aCap)
{
    if (DriverCap(aCap)) {
        sEnable(aCap);
    }
    TrackCap(aCap, true);
}

static void GLAPIENTRY
DisableMorphOS(GLenum aCap)
{
    if (DriverCap(aCap)) {
        sDisable(aCap);
    }
    TrackCap(aCap, false);
}

// TinyGL flips the viewport in an FBO but not the scissor or gl_FragCoord,
// and it does not swap the winding to match, so face culling is mirrored on
// the X5000. Every WebGL draw goes into an FBO, so CW and CCW are swapped for
// every WebGL context (new contexts start inverted too, CreateHeadless).
// morphos.webgl.invert-front-face (default true, read once) turns it off.
// gl_FrontFacing is not available at all (the driver refuses to link a program
// that reads it: "Fragment uses input 12").
static void GLAPIENTRY
FrontFaceMorphOS(GLenum aMode)
{
    if (sInvertFrontFace && (aMode == LOCAL_GL_CW || aMode == LOCAL_GL_CCW)) {
        aMode = aMode == LOCAL_GL_CW ? LOCAL_GL_CCW : LOCAL_GL_CW;
    }
    sFrontFace(aMode);
}

// TinyGL is GL 1.2 without a two-sided stencil extension; the GL 2.0
// glStencil*Separate calls leave GL_INVALID_OPERATION (e.g. when Gecko clears
// an FBO with a stencil attachment and sets masks per face). Stencil has no
// effect here anyway, so the front face goes to the GL 1.0 call and the back
// face nowhere.
static bool
FrontStencil(GLenum aFace)
{
    return aFace == LOCAL_GL_FRONT || aFace == LOCAL_GL_FRONT_AND_BACK;
}

static void GLAPIENTRY
StencilMaskSeparateMorphOS(GLenum aFace, GLuint aMask)
{
    if (FrontStencil(aFace)) {
        sStencilMask(aMask);
    }
}

static void GLAPIENTRY
StencilFuncSeparateMorphOS(GLenum aFace, GLenum aFunc, GLint aRef, GLuint aMask)
{
    if (FrontStencil(aFace)) {
        sStencilFunc(aFunc, aRef, aMask);
    }
}

static void GLAPIENTRY
StencilOpSeparateMorphOS(GLenum aFace, GLenum aFail, GLenum aDepthFail, GLenum aPass)
{
    if (FrontStencil(aFace)) {
        sStencilOp(aFail, aDepthFail, aPass);
    }
}

// ---------------------------------------------------------------------------
// Framebuffers, scissor and the sizes the scissor flip needs

// In an FBO TinyGL measures the scissor box from the top edge (probe Q12:
// glScissor(0,0,4,2) in a 4x4 FBO cleared rows 2-3; the viewport is right),
// so the box goes down flipped against the bound FBO's height.
static void
SendFlippedScissor(TinyGLShim& s, const GLint* aBox)
{
    GLint y = aBox[1];
    const GLint height = s.FBHeight();
    if (height >= 0) {
        // 64-bit: scissor(0, 0x7fffffff, 1, 0x7fffffff) is legal. Clamped
        // far outside any FBO, which keeps an empty box empty.
        const int64_t flipped = int64_t(height) - (int64_t(aBox[1]) + aBox[3]);
        y = GLint(std::max<int64_t>(-0x40000000, std::min<int64_t>(flipped, 0x40000000)));
    }
    sScissor(aBox[0], y, aBox[2], aBox[3]);
    s.sentScissor[0] = aBox[0];
    s.sentScissor[1] = y;
    s.sentScissor[2] = aBox[2];
    s.sentScissor[3] = aBox[3];
    if (Tracing(kTraceScissor)) {
        MorphOSTraceFile(kLog, "webgl-trace: scissor %d,%d %dx%d in fb %u -> sent %d,%d %dx%d",
                         (int)aBox[0], (int)aBox[1], (int)aBox[2],
                         (int)aBox[3], (unsigned)s.drawFB, (int)aBox[0], (int)y,
                         (int)aBox[2], (int)aBox[3]);
    }
}

static void
ApplyScissor(TinyGLShim& s)
{
    if (!s.scissorSet) {
        return;
    }
    SendFlippedScissor(s, s.scissor);
}

static void GLAPIENTRY
ViewportMorphOS(GLint aX, GLint aY, GLsizei aWidth, GLsizei aHeight)
{
    sViewport(aX, aY, aWidth, aHeight);
    if (TinyGLShim* s = sShim) {
        if (aWidth >= 0 && aHeight >= 0) {
            s->viewport[0] = aX;
            s->viewport[1] = aY;
            s->viewport[2] = aWidth;
            s->viewport[3] = aHeight;
            s->viewportSet = true;
        }
        if (Tracing(kTraceViewport)) {
            MorphOSTraceFile(kLog, "webgl-trace: viewport %d,%d %dx%d in fb %u", (int)aX,
                             (int)aY, (int)aWidth, (int)aHeight, (unsigned)s->drawFB);
        }
    }
}

static void GLAPIENTRY
ScissorMorphOS(GLint aX, GLint aY, GLsizei aWidth, GLsizei aHeight)
{
    TinyGLShim* s = sShim;
    if (!s || aWidth < 0 || aHeight < 0) {
        sScissor(aX, aY, aWidth, aHeight);
        return;
    }
    s->scissor[0] = aX;
    s->scissor[1] = aY;
    s->scissor[2] = aWidth;
    s->scissor[3] = aHeight;
    s->scissorSet = true;
    ApplyScissor(*s);
}

static void GLAPIENTRY
BindFramebufferMorphOS(GLenum aTarget, GLuint aFB)
{
    CallLine("glBindFramebuffer(%#x, %u)", (unsigned)aTarget, (unsigned)aFB);
    sBindFramebuffer(aTarget, aFB);
    TinyGLShim* s = sShim;
    if (s && (aTarget == LOCAL_GL_FRAMEBUFFER || aTarget == LOCAL_GL_DRAW_FRAMEBUFFER)) {
        s->drawFB = aFB;
        s->RefreshFBSize();
        ApplyScissor(*s);
    }
}

// After an attachment TinyGL renders and clears into the FBO only once it has
// been bound again: 0, then the FBO (X5000 probe "refreshed-fbo-setup").
// aTarget: TEXTURE_2D, a cube face or RENDERBUFFER. Level 0 only, the one
// WebGL 1 and Gecko attach.
static void
Attached(TinyGLShim* s, GLenum aAttachment, GLenum aTarget, GLuint aName)
{
    if (s) {
        s->clearNonZero = false;  // the cleared pixels may be gone
    }
    if (!s || !s->drawFB) {
        return;
    }
    TinyGLShim::FBAttachments& fb = s->fbAttach[s->drawFB];
    if (aAttachment == LOCAL_GL_COLOR_ATTACHMENT0) {
        fb.color = { aTarget, aName };
    }
    if (aAttachment == LOCAL_GL_DEPTH_ATTACHMENT ||
        aAttachment == LOCAL_GL_DEPTH_STENCIL_ATTACHMENT) {
        fb.depth = { aTarget, aName };
    }
    sBindFramebuffer(LOCAL_GL_FRAMEBUFFER, 0);
    sBindFramebuffer(LOCAL_GL_FRAMEBUFFER, s->drawFB);
    s->RefreshFBSize();
    ApplyScissor(*s);
    if (Tracing(kTraceAttach)) {
        MorphOSTraceFile(kLog, "webgl-trace: attach %#x %#x name %u to fb %u (height %d), "
                         "status %#x", (unsigned)aAttachment, (unsigned)aTarget,
                         (unsigned)aName, (unsigned)s->drawFB, (int)s->FBHeight(),
                         (unsigned)sCheckFramebufferStatus(LOCAL_GL_FRAMEBUFFER));
    }
}

static bool
IsCubeFaceTarget(GLenum aTarget)
{
    return aTarget >= LOCAL_GL_TEXTURE_CUBE_MAP_POSITIVE_X &&
           aTarget <= LOCAL_GL_TEXTURE_CUBE_MAP_NEGATIVE_Z;
}

static void GLAPIENTRY
FramebufferTexture2DMorphOS(GLenum aTarget, GLenum aAttachment, GLenum aTexTarget,
                            GLuint aTexture, GLint aLevel)
{
    CallLine("glFramebufferTexture2D(%#x, %#x, %u)", (unsigned)aAttachment,
             (unsigned)aTexTarget, (unsigned)aTexture);
    // TinyGL does not support cube-map faces as FBO attachments; forwarding
    // them leaves broken FBO state that can hang the GPU on subsequent draws.
    if (aTexture != 0 && IsCubeFaceTarget(aTexTarget)) {
        static bool sLogged;
        if (!sLogged) {
            sLogged = true;
            MorphOSTraceFile(kLog, "webgl: cube-map FBO attachments are unsupported by TinyGL "
                             "(returning FRAMEBUFFER_UNSUPPORTED)");
        }
        if (TinyGLShim* s = sShim) {
            s->clearNonZero = false;
            if (s->drawFB) {
                TinyGLShim::FBAttachments& fb = s->fbAttach[s->drawFB];
                if (aAttachment == LOCAL_GL_COLOR_ATTACHMENT0) {
                    fb.color = { aTexTarget, aTexture };
                }
                if (aAttachment == LOCAL_GL_DEPTH_ATTACHMENT ||
                    aAttachment == LOCAL_GL_DEPTH_STENCIL_ATTACHMENT) {
                    fb.depth = { aTexTarget, aTexture };
                }
                s->RefreshFBSize();
            }
        }
        return;
    }
    sFramebufferTexture2D(aTarget, aAttachment, aTexTarget, aTexture, aLevel);
    Attached(sShim, aAttachment, aTexTarget, aTexture);
}

static GLenum GLAPIENTRY
CheckFramebufferStatusMorphOS(GLenum aTarget)
{
    if (TinyGLShim* s = sShim) {
        const auto fb = s->drawFB ? s->fbAttach.find(s->drawFB) : s->fbAttach.end();
        if (fb != s->fbAttach.end()) {
            const auto isCube = [](const TinyGLShim::Attachment& aAt) {
                return aAt.name != 0 && IsCubeFaceTarget(aAt.target);
            };
            if (isCube(fb->second.color) || isCube(fb->second.depth)) {
                return LOCAL_GL_FRAMEBUFFER_UNSUPPORTED;
            }
        }
    }
    return sCheckFramebufferStatus(aTarget);
}

// No stencil attachment reaches TinyGL. Without packed depth-stencil Gecko
// emulates a DEPTH_STENCIL renderbuffer with a DEPTH_COMPONENT24 and a
// separate STENCIL_INDEX8 one, and with the stencil one attached the depth
// test is wrong (far beats near) while stencil is ignored anyway. Left out,
// the FBO is colour + depth and depth works (three.js render targets ask for
// stencil by default). A packed attachment, if one ever comes, goes on as
// depth.
static void GLAPIENTRY
FramebufferRenderbufferMorphOS(GLenum aTarget, GLenum aAttachment,
                               GLenum aRenderbufferTarget, GLuint aRenderbuffer)
{
    if (aAttachment == LOCAL_GL_STENCIL_ATTACHMENT) {
        static bool sLogged;
        if (!sLogged) {
            sLogged = true;
            MorphOSTraceFile(kLog, "webgl: stencil attachments are not passed to TinyGL "
                             "(they break depth, probe Q4)");
        }
        return;
    }
    if (aAttachment == LOCAL_GL_DEPTH_STENCIL_ATTACHMENT) {
        aAttachment = LOCAL_GL_DEPTH_ATTACHMENT;
    }
    CallLine("glFramebufferRenderbuffer(%#x, %u)", (unsigned)aAttachment,
             (unsigned)aRenderbuffer);
    sFramebufferRenderbuffer(aTarget, aAttachment, aRenderbufferTarget, aRenderbuffer);
    Attached(sShim, aAttachment, LOCAL_GL_RENDERBUFFER, aRenderbuffer);
}

// A texture or renderbuffer re-specified (glTexImage2D, glCopyTexImage2D,
// glRenderbufferStorage) while attached to the bound framebuffer is
// attached again and the framebuffer refreshed, as after an attachment
// (Attached). TinyGL keeps the old storage as the render target until the
// attachment is refreshed (otherwise clears/draws can land in stale storage).
// Framebuffers not bound now get their refresh at their next bind. Then the
// scissor follows the new height.
static void
Respecified(TinyGLShim& s, GLenum aTarget, GLuint aName)
{
    s.clearNonZero = false;  // new storage: the cleared pixels may be gone
    if (IsCubeFaceTarget(aTarget)) {
        return;
    }
    const auto fb = s.drawFB ? s.fbAttach.find(s.drawFB) : s.fbAttach.end();
    bool again = false;
    if (fb != s.fbAttach.end()) {
        const std::pair<GLenum, const TinyGLShim::Attachment*> points[] = {
            { LOCAL_GL_COLOR_ATTACHMENT0, &fb->second.color },
            { LOCAL_GL_DEPTH_ATTACHMENT, &fb->second.depth } };
        for (const auto& point : points) {
            if (point.second->target != aTarget || point.second->name != aName) {
                continue;
            }
            if (!again) {
                // The re-specification's own error stays the page's; errors
                // of the refresh (a cube face the driver never took) are not.
                s.DeferPending("an attachment refresh");
                // TexImage2DMorphOS unbinds it for the re-specification.
                sBindFramebuffer(LOCAL_GL_FRAMEBUFFER, s.drawFB);
            }
            CallLine("  ^ attached again to fb %u (re-specified while attached)",
                     (unsigned)s.drawFB);
            if (aTarget == LOCAL_GL_RENDERBUFFER) {
                sFramebufferRenderbuffer(LOCAL_GL_FRAMEBUFFER, point.first, aTarget, aName);
            } else {
                sFramebufferTexture2D(LOCAL_GL_FRAMEBUFFER, point.first, aTarget, aName, 0);
            }
            again = true;
        }
    }
    if (again) {
        sBindFramebuffer(LOCAL_GL_FRAMEBUFFER, 0);
        sBindFramebuffer(LOCAL_GL_FRAMEBUFFER, s.drawFB);
        DrainErrors();
        s.RefreshFBSize();
        ApplyScissor(s);
    }
}

static void GLAPIENTRY
BindRenderbufferMorphOS(GLenum aTarget, GLuint aRenderbuffer)
{
    sBindRenderbuffer(aTarget, aRenderbuffer);
    if (sShim) {
        sShim->renderbuffer = aRenderbuffer;
    }
}

static void GLAPIENTRY
RenderbufferStorageMorphOS(GLenum aTarget, GLenum aFormat, GLsizei aWidth, GLsizei aHeight)
{
    CallLine("glRenderbufferStorage(%#x, %dx%d)", (unsigned)aFormat, (int)aWidth, (int)aHeight);
    sRenderbufferStorage(aTarget, aFormat, aWidth, aHeight);
    TinyGLShim* s = sShim;
    if (s && s->renderbuffer) {
        s->rbSize[s->renderbuffer] = { aWidth, aHeight };
        Respecified(*s, LOCAL_GL_RENDERBUFFER, s->renderbuffer);
    }
}

// The maps forget deleted names: a name the driver hands out again must not
// inherit the old object's attachments or size, and GLContext::Readback
// makes and deletes a framebuffer for every presented frame.
static void GLAPIENTRY
DeleteFramebuffersMorphOS(GLsizei aCount, const GLuint* aNames)
{
    CallLine("glDeleteFramebuffers(%d, first %u)", (int)aCount, aCount > 0 ? (unsigned)aNames[0] : 0u);
    sDeleteFramebuffers(aCount, aNames);
    TinyGLShim* s = sShim;
    for (GLsizei i = 0; s && i < aCount; ++i) {
        if (!aNames[i]) {
            continue;
        }
        s->fbAttach.erase(aNames[i]);
        if (s->drawFB == aNames[i]) {  // GL binds 0 in its place
            s->drawFB = 0;
            s->boundFBWidth = -1;
            s->boundFBHeight = -1;
            ApplyScissor(*s);
        }
    }
}

static void GLAPIENTRY
DeleteTexturesMorphOS(GLsizei aCount, const GLuint* aNames)
{
    CallLine("glDeleteTextures(%d, first %u)", (int)aCount, aCount > 0 ? (unsigned)aNames[0] : 0u);
    sDeleteTextures(aCount, aNames);
    TinyGLShim* s = sShim;
    bool detached = false;
    for (GLsizei i = 0; s && i < aCount; ++i) {
        const GLuint name = aNames[i];
        if (!name) {
            continue;
        }
        s->levelZeroOnly.erase(name);
        s->minFilter.erase(name);
        auto it = s->texSize.lower_bound({ name, 0 });
        while (it != s->texSize.end() && it->first.first == name) {
            it = s->texSize.erase(it);
        }
        for (GLuint u = 0; u < kMaxUnits; ++u) {
            if (s->tex2D[u] == name) {
                s->tex2D[u] = 0;
            }
            if (s->texCube[u] == name) {
                s->texCube[u] = 0;
            }
        }
        detached |= s->DetachFromBoundFB(false, name);
    }
    if (detached) {
        s->RefreshFBSize();
        ApplyScissor(*s);
    }
}

static void GLAPIENTRY
DeleteRenderbuffersMorphOS(GLsizei aCount, const GLuint* aNames)
{
    CallLine("glDeleteRenderbuffers(%d, first %u)", (int)aCount,
             aCount > 0 ? (unsigned)aNames[0] : 0u);
    sDeleteRenderbuffers(aCount, aNames);
    TinyGLShim* s = sShim;
    bool detached = false;
    for (GLsizei i = 0; s && i < aCount; ++i) {
        const GLuint name = aNames[i];
        if (!name) {
            continue;
        }
        s->rbSize.erase(name);
        if (s->renderbuffer == name) {
            s->renderbuffer = 0;
        }
        detached |= s->DetachFromBoundFB(true, name);
    }
    if (detached) {
        s->RefreshFBSize();
        ApplyScissor(*s);
    }
}

static void GLAPIENTRY
ActiveTextureMorphOS(GLenum aUnit)
{
    sActiveTexture(aUnit);
    if (sShim && aUnit >= LOCAL_GL_TEXTURE0 && aUnit < LOCAL_GL_TEXTURE0 + kMaxUnits) {
        sShim->activeUnit = aUnit - LOCAL_GL_TEXTURE0;
    }
}

static void GLAPIENTRY
BindTextureMorphOS(GLenum aTarget, GLuint aTexture)
{
    CallLine("glBindTexture(%#x, %u) unit %u", (unsigned)aTarget, (unsigned)aTexture,
             sShim ? (unsigned)sShim->activeUnit : 0u);
    sBindTexture(aTarget, aTexture);
    if (TinyGLShim* s = sShim) {
        if (aTarget == LOCAL_GL_TEXTURE_2D) {
            s->tex2D[s->activeUnit] = aTexture;
        } else if (aTarget == LOCAL_GL_TEXTURE_CUBE_MAP) {
            s->texCube[s->activeUnit] = aTexture;
        }
    }
}

// The texture a level-0 upload to aTarget defines (a 2D target or a cube
// face), or 0.
static GLuint
DefinedTexture(const TinyGLShim& s, GLenum aTarget)
{
    return aTarget == LOCAL_GL_TEXTURE_2D ? s.tex2D[s.activeUnit]
         : aTarget >= LOCAL_GL_TEXTURE_CUBE_MAP_POSITIVE_X &&
           aTarget <= LOCAL_GL_TEXTURE_CUBE_MAP_NEGATIVE_Z
         ? s.texCube[s.activeUnit] : 0;
}

static void
TextureDefined(GLenum aTarget, GLint aLevel, GLsizei aWidth, GLsizei aHeight)
{
    TinyGLShim* s = sShim;
    if (!s || aLevel != 0) {
        return;
    }
    const GLuint name = DefinedTexture(*s, aTarget);
    if (!name) {
        return;
    }
    s->texSize[{ name, aTarget }] = { aWidth, aHeight };
    Respecified(*s, aTarget, name);
}

// A texture upload's staged bytes, from above: 4 a texel whatever the format
// (TinyGL may convert to 32 bits, or decompress), 16 for FLOAT and 8 for half
// float data (aType 0 for compressed data). Nothing without pixels: WebGL
// fills a texture made without them through a later upload.
static uint64_t
TexelBytes(GLsizei aWidth, GLsizei aHeight, const GLvoid* aPixels, GLenum aType)
{
    const uint64_t texel = aType == LOCAL_GL_FLOAT ? 16
                         : aType == LOCAL_GL_HALF_FLOAT || aType == LOCAL_GL_HALF_FLOAT_OES ? 8 : 4;
    return aPixels && aWidth > 0 && aHeight > 0 ? uint64_t(aWidth) * uint64_t(aHeight) * texel : 0;
}

// A copy from the framebuffer, counted as an upload of w x h x 4 bytes in
// case TinyGL reads it back and stages it.
static uint64_t
CopyBytes(GLsizei aWidth, GLsizei aHeight)
{
    return aWidth > 0 && aHeight > 0 ? uint64_t(aWidth) * uint64_t(aHeight) * 4 : 0;
}

// ---------------------------------------------------------------------------
// GL_UNPACK_ALIGNMENT. TinyGL reads the rows of client pixel data tight,
// whatever the alignment says: X5000 p13 (bluefox56-audit x5000-p13,
// pages/p13-unpack-alignment.html), every case with padded rows wrong, in
// glTexImage2D and glTexSubImage2D alike (RGB 2x2 at alignment 4: texel 0,1
// read 7,7,90 where the padding bytes were 7), every case without padding
// right. WebGL 1 has no row length or skips, only the alignment, and Gecko
// passes the page's on (typed-array uploads, also after its own flip or
// premultiply conversion, which keeps the page's stride) or sets one it
// derived from a surface's stride (DOM sources); its internal uploads use 1.
// So the layer tracks the alignment and, when it pads the rows of an upload,
// hands the driver a tight copy with the alignment at 1 for that call: right
// for a driver that ignores the alignment and for one that honours it.

static void GLAPIENTRY
PixelStoreiMorphOS(GLenum aName, GLint aValue)
{
    sPixelStorei(aName, aValue);
    if (sShim && (aValue == 1 || aValue == 2 || aValue == 4 || aValue == 8)) {
        if (aName == LOCAL_GL_UNPACK_ALIGNMENT) {
            sShim->unpackAlignment = aValue;
        } else if (aName == LOCAL_GL_PACK_ALIGNMENT) {
            sShim->packAlignment = aValue;
        }
    }
}

// Bytes of one texel of client data; 0 when the pair is not one WebGL 1
// sends, and then nothing is repacked.
static uint32_t
ClientTexelBytes(GLenum aFormat, GLenum aType)
{
    uint32_t components;
    switch (aFormat) {
    case LOCAL_GL_ALPHA:
    case LOCAL_GL_LUMINANCE:
    case LOCAL_GL_DEPTH_COMPONENT:
        components = 1;
        break;
    case LOCAL_GL_LUMINANCE_ALPHA:
        components = 2;
        break;
    case LOCAL_GL_RGB:
        components = 3;
        break;
    case LOCAL_GL_RGBA:
    case LOCAL_GL_BGRA:
        components = 4;
        break;
    default:
        return 0;
    }
    switch (aType) {
    case LOCAL_GL_UNSIGNED_BYTE:
        return components;
    case LOCAL_GL_UNSIGNED_SHORT:
    case LOCAL_GL_HALF_FLOAT:
    case LOCAL_GL_HALF_FLOAT_OES:
        return components * 2;
    case LOCAL_GL_FLOAT:
    case LOCAL_GL_UNSIGNED_INT:
        return components * 4;
    case LOCAL_GL_UNSIGNED_SHORT_5_6_5:
    case LOCAL_GL_UNSIGNED_SHORT_4_4_4_4:
    case LOCAL_GL_UNSIGNED_SHORT_5_5_5_1:
        return 2;
    default:
        return 0;
    }
}

// The pixels of one upload as the driver must get them. When the alignment
// pads the rows, a copy without the padding (freed with this object) and
// the driver's alignment at 1 while it lives. Failed(): the copy could not
// be made; the upload is then refused with GL_OUT_OF_MEMORY.
class TightRows
{
public:
    TightRows(GLsizei aWidth, GLsizei aHeight, GLenum aFormat, GLenum aType,
              const GLvoid* aPixels)
      : mPixels(aPixels)
    {
        const uint64_t alignment = sShim ? uint64_t(sShim->unpackAlignment) : 4;
        const uint64_t row = aWidth > 0 ? uint64_t(aWidth) * ClientTexelBytes(aFormat, aType) : 0;
        const uint64_t stride = (row + alignment - 1) / alignment * alignment;
        // One row has no padding that matters; equal strides are tight.
        if (!aPixels || !row || aHeight <= 1 || stride == row) {
            return;
        }
        // 2048 x 2048 RGBA FLOAT, the largest texture this layer allows.
        static const uint64_t kMaxCopy = uint64_t(64) << 20;
        const uint64_t size = row * uint64_t(aHeight);
        mCopy = size <= kMaxCopy ? static_cast<uint8_t*>(malloc(size_t(size))) : nullptr;
        if (!mCopy) {
            mFailed = true;
            return;
        }
        const uint8_t* source = static_cast<const uint8_t*>(aPixels);
        for (GLsizei y = 0; y < aHeight; ++y) {
            memcpy(mCopy + size_t(row) * y, source + size_t(stride) * y, size_t(row));
        }
        mPixels = mCopy;
        mRestore = GLint(alignment);
        sPixelStorei(LOCAL_GL_UNPACK_ALIGNMENT, 1);
    }

    ~TightRows()
    {
        if (mCopy) {
            sPixelStorei(LOCAL_GL_UNPACK_ALIGNMENT, mRestore);
            free(mCopy);
        }
    }

    const GLvoid* Pixels() const { return mPixels; }

    // True, with the error left for the page, when the copy failed.
    bool Failed() const
    {
        if (mFailed && sShim) {
            sShim->Defer(LOCAL_GL_OUT_OF_MEMORY);
            MorphOSTraceFile(kLog, "webgl: no memory to repack an upload with padded rows: "
                             "refused with GL_OUT_OF_MEMORY");
        }
        return mFailed;
    }

private:
    const GLvoid* mPixels;
    uint8_t* mCopy = nullptr;
    GLint mRestore = 4;
    bool mFailed = false;
};

static void GLAPIENTRY
TexImage2DMorphOS(GLenum aTarget, GLint aLevel, GLint aInternalFormat, GLsizei aWidth,
                  GLsizei aHeight, GLint aBorder, GLenum aFormat, GLenum aType,
                  const GLvoid* aPixels)
{
    CallLine("glTexImage2D(%#x, %d, %#x, %dx%d, %#x, %#x)", (unsigned)aTarget, (int)aLevel,
             (unsigned)aInternalFormat, (int)aWidth, (int)aHeight, (unsigned)aFormat,
             (unsigned)aType);
    const TightRows rows(aWidth, aHeight, aFormat, aType, aPixels);
    if (rows.Failed()) {
        return;
    }
    // A texture re-specified while attached to the bound framebuffer can fail
    // to render afterwards even with a refresh, whereas re-specifying with the
    // framebuffer unbound works. Unbind the framebuffer for the driver's
    // glTexImage2D; Respecified binds, attaches and refreshes it afterwards.
    TinyGLShim* s = sShim;
    bool unbind = false;
    if (s && aLevel == 0 && s->drawFB && !IsCubeFaceTarget(aTarget)) {
        const GLuint name = DefinedTexture(*s, aTarget);
        const auto fb = s->fbAttach.find(s->drawFB);
        unbind = name && fb != s->fbAttach.end() &&
                 ((fb->second.color.target == aTarget && fb->second.color.name == name) ||
                  (fb->second.depth.target == aTarget && fb->second.depth.name == name));
    }
    if (unbind) {
        sBindFramebuffer(LOCAL_GL_FRAMEBUFFER, 0);
    }
    Staged(TexelBytes(aWidth, aHeight, aPixels, aType), [&] {
        sTexImage2D(aTarget, aLevel, aInternalFormat, aWidth, aHeight, aBorder, aFormat, aType,
                    rows.Pixels());
    });
    TextureDefined(aTarget, aLevel, aWidth, aHeight);
}

static void GLAPIENTRY
CopyTexImage2DMorphOS(GLenum aTarget, GLint aLevel, GLenum aInternalFormat, GLint aX,
                      GLint aY, GLsizei aWidth, GLsizei aHeight, GLint aBorder)
{
    CallLine("glCopyTexImage2D(%#x, %d, %dx%d)", (unsigned)aTarget, (int)aLevel, (int)aWidth,
             (int)aHeight);
    Staged(CopyBytes(aWidth, aHeight), [&] {
        sCopyTexImage2D(aTarget, aLevel, aInternalFormat, aX, aY, aWidth, aHeight, aBorder);
    });
    TextureDefined(aTarget, aLevel, aWidth, aHeight);
}

static void GLAPIENTRY
TexSubImage2DMorphOS(GLenum aTarget, GLint aLevel, GLint aX, GLint aY, GLsizei aWidth,
                     GLsizei aHeight, GLenum aFormat, GLenum aType, const GLvoid* aPixels)
{
    CallLine("glTexSubImage2D(%#x, %d, %d,%d %dx%d, %#x, %#x)", (unsigned)aTarget, (int)aLevel,
             (int)aX, (int)aY, (int)aWidth, (int)aHeight, (unsigned)aFormat, (unsigned)aType);
    const TightRows rows(aWidth, aHeight, aFormat, aType, aPixels);
    if (rows.Failed()) {
        return;
    }
    Staged(TexelBytes(aWidth, aHeight, aPixels, aType), [&] {
        sTexSubImage2D(aTarget, aLevel, aX, aY, aWidth, aHeight, aFormat, aType, rows.Pixels());
    });
}

// Compressed uploads still count against the upload budget, though S3TC is
// masked in kMaskedExtensions: this keeps the accounting for any future format.
static void GLAPIENTRY
CompressedTexImage2DMorphOS(GLenum aTarget, GLint aLevel, GLenum aInternalFormat, GLsizei aWidth,
                            GLsizei aHeight, GLint aBorder, GLsizei aSize, const GLvoid* aData)
{
    CallLine("glCompressedTexImage2D(%#x, %d, %#x, %dx%d, %d bytes)", (unsigned)aTarget,
             (int)aLevel, (unsigned)aInternalFormat, (int)aWidth, (int)aHeight, (int)aSize);
    Staged(TexelBytes(aWidth, aHeight, aData, 0), [&] {
        sCompressedTexImage2D(aTarget, aLevel, aInternalFormat, aWidth, aHeight, aBorder, aSize,
                              aData);
    });
}

static void GLAPIENTRY
CompressedTexSubImage2DMorphOS(GLenum aTarget, GLint aLevel, GLint aX, GLint aY, GLsizei aWidth,
                               GLsizei aHeight, GLenum aFormat, GLsizei aSize, const GLvoid* aData)
{
    CallLine("glCompressedTexSubImage2D(%#x, %d, %d,%d %dx%d, %d bytes)", (unsigned)aTarget,
             (int)aLevel, (int)aX, (int)aY, (int)aWidth, (int)aHeight, (int)aSize);
    Staged(TexelBytes(aWidth, aHeight, aData, 0), [&] {
        sCompressedTexSubImage2D(aTarget, aLevel, aX, aY, aWidth, aHeight, aFormat, aSize, aData);
    });
}

static void GLAPIENTRY
CopyTexSubImage2DMorphOS(GLenum aTarget, GLint aLevel, GLint aXOffset, GLint aYOffset, GLint aX,
                         GLint aY, GLsizei aWidth, GLsizei aHeight)
{
    CallLine("glCopyTexSubImage2D(%#x, %d, %dx%d)", (unsigned)aTarget, (int)aLevel, (int)aWidth,
             (int)aHeight);
    Staged(CopyBytes(aWidth, aHeight), [&] {
        sCopyTexSubImage2D(aTarget, aLevel, aXOffset, aYOffset, aX, aY, aWidth, aHeight);
    });
}

// glGenerateMipmap leaves GL_INVALID_OPERATION on TinyGL for every texture
// tried on the X5000, while WebGL counts the mip chain as made. A texture sampled with a mipmapping filter
// and levels the driver does not have is undefined on the GPU, and on this
// machine a GPU fault takes the whole system down. So, for a texture whose
// levels the driver refused ("level 0 only"):
//  - its minification filter never reaches the driver as a mipmapping one:
//    the filter in force is clamped to its base filter at once, and every
//    later glTexParameteri/f of it is clamped too (TexParameteriMorphOS).
//    That matters because Gecko sets the page's filter again right after
//    glGenerateMipmap (WebGLTexture::GenerateMipmap), and because a driver
//    may take TEXTURE_MAX_LEVEL without honouring it;
//  - TEXTURE_MAX_LEVEL 0 as well, for a driver that does honour it;
//  - the driver is not asked again for that texture until it is deleted,
//    and the retry with the target enabled for fixed function (a known need
//    of some ATI drivers) is not repeated once it failed.
// Sampling is then right but without filtering across mip levels. The
// driver's error is not passed on: from the page's side the texture is
// usable, as WebGL says. Logged once per texture, 32 lines at most.

static GLuint
BoundTexture(const TinyGLShim& s, GLenum aTarget)
{
    return aTarget == LOCAL_GL_TEXTURE_2D ? s.tex2D[s.activeUnit]
         : aTarget == LOCAL_GL_TEXTURE_CUBE_MAP ? s.texCube[s.activeUnit] : 0;
}

static GLint
BaseFilter(GLint aFilter)
{
    return aFilter == LOCAL_GL_NEAREST_MIPMAP_NEAREST || aFilter == LOCAL_GL_NEAREST_MIPMAP_LINEAR
           ? GLint(LOCAL_GL_NEAREST)
         : aFilter == LOCAL_GL_LINEAR_MIPMAP_NEAREST || aFilter == LOCAL_GL_LINEAR_MIPMAP_LINEAR
           ? GLint(LOCAL_GL_LINEAR) : aFilter;
}

static void GLAPIENTRY
TexParameteriMorphOS(GLenum aTarget, GLenum aName, GLint aValue)
{
    TinyGLShim* s = sShim;
    if (s && aName == LOCAL_GL_TEXTURE_MIN_FILTER) {
        const GLuint name = BoundTexture(*s, aTarget);
        if (name) {
            s->minFilter[name] = aValue;
            if (s->levelZeroOnly.count(name)) {
                aValue = BaseFilter(aValue);
            }
        }
    }
    sTexParameteri(aTarget, aName, aValue);
}

static void GLAPIENTRY
TexParameterfMorphOS(GLenum aTarget, GLenum aName, GLfloat aValue)
{
    if (aName == LOCAL_GL_TEXTURE_MIN_FILTER) {
        TexParameteriMorphOS(aTarget, aName, GLint(aValue));
        return;
    }
    sTexParameterf(aTarget, aName, aValue);
}

// A glGenerateMipmap the driver accepted may have built the levels on the
// CPU and staged them, uncounted: with the upload budget on, sync after it.
static void
MipmapsMade()
{
    if (sUploadBudget) {
        SyncForBudget("(after glGenerateMipmap)");
    }
}

static void GLAPIENTRY
GenerateMipmapMorphOS(GLenum aTarget)
{
    CallLine("glGenerateMipmap(%#x)", (unsigned)aTarget);
    TinyGLShim* s = sShim;
    if (!s) {
        sGenerateMipmap(aTarget);
        return;
    }
    const GLuint name = BoundTexture(*s, aTarget);
    if (name && s->levelZeroOnly.count(name)) {
        return;  // refused before; the clamp stands
    }
    s->DeferPending("glGenerateMipmap");
    sGenerateMipmap(aTarget);
    const GLenum first = sGetError();
    if (first == LOCAL_GL_NO_ERROR) {
        MipmapsMade();
        return;
    }
    DrainErrors();
    static bool sRetryUseless;
    if (!sRetryUseless) {
        const GLenum cap = aTarget == LOCAL_GL_TEXTURE_CUBE_MAP ? LOCAL_GL_TEXTURE_CUBE_MAP
                                                                : LOCAL_GL_TEXTURE_2D;
        sEnable(cap);
        sGenerateMipmap(aTarget);
        const GLenum second = sGetError();
        DrainErrors();
        sDisable(cap);
        DrainErrors();
        if (second == LOCAL_GL_NO_ERROR) {
            static bool sLogged;
            if (!sLogged) {
                sLogged = true;
                MorphOSTraceFile(kLog, "webgl: glGenerateMipmap(%#x) rejected with %#x, made "
                                 "with the target enabled", (unsigned)aTarget, (unsigned)first);
            }
            MipmapsMade();
            return;
        }
        sRetryUseless = true;
    }
    if (name) {
        s->levelZeroOnly.insert(name);
    }
    sTexParameteri(aTarget, LOCAL_GL_TEXTURE_MAX_LEVEL, 0);
    const GLenum maxLevelError = sGetError();
    DrainErrors();
    const auto filter = name ? s->minFilter.find(name) : s->minFilter.end();
    sTexParameteri(aTarget, LOCAL_GL_TEXTURE_MIN_FILTER,
                   BaseFilter(filter != s->minFilter.end() ? filter->second
                                                           : GLint(LOCAL_GL_NEAREST_MIPMAP_LINEAR)));
    DrainErrors();
    static int sLogged;
    if (sLogged < 32) {
        ++sLogged;
        MorphOSTraceFile(kLog, "webgl: glGenerateMipmap(%#x) of texture %u rejected with %#x: "
                         "level 0 only, minification without mipmaps%s%s", (unsigned)aTarget,
                         (unsigned)name, (unsigned)first,
                         maxLevelError ? ", TEXTURE_MAX_LEVEL refused" : "",
                         sLogged == 32 ? " (further textures not logged)" : "");
    }
}

// ---------------------------------------------------------------------------
// Buffers: CPU copies of their data, for the draw-time conversions below.

static void GLAPIENTRY
BindBufferMorphOS(GLenum aTarget, GLuint aBuffer)
{
    sBindBuffer(aTarget, aBuffer);
    TinyGLShim* s = sShim;
    if (!s) {
        return;
    }
    if (aTarget == LOCAL_GL_ARRAY_BUFFER) {
        s->arrayBuffer = aBuffer;
    } else if (aTarget == LOCAL_GL_ELEMENT_ARRAY_BUFFER) {
        s->elementBuffer = aBuffer;
        const auto it = aBuffer ? s->buffers.find(aBuffer) : s->buffers.end();
        s->boundElementShadow = it != s->buffers.end() ? &it->second : nullptr;
    }
}

static void GLAPIENTRY
BufferDataMorphOS(GLenum aTarget, GLsizeiptr aSize, const GLvoid* aData, GLenum aUsage)
{
    CallLine("glBufferData(%#x, %ld)", (unsigned)aTarget, (long)aSize);
    Staged(aSize > 0 ? uint64_t(aSize) : 0, [&] { sBufferData(aTarget, aSize, aData, aUsage); });
    TinyGLShim* s = sShim;
    const GLuint buffer = s ? s->BoundBuffer(aTarget) : 0;
    if (!buffer || aSize < 0) {
        return;
    }
    Shadow& shadow = s->buffers[buffer];
    shadow.wideDirty = true;
    shadow.drawsSinceWrite = 0;
    free(shadow.data);
    // Fallible: without a copy this buffer has no entry and is drawn
    // unconverted (Convert16BitAttribs).
    shadow.data = static_cast<uint8_t*>(aSize ? malloc(size_t(aSize)) : nullptr);
    shadow.size = shadow.data ? size_t(aSize) : 0;
    if (shadow.wideVBO && (aSize < 2 || uint64_t(aSize) * 2 > kKeepScratchBytes || !shadow.data)) {
        s->ReleaseWideVBO(shadow);
    }
    if (shadow.data) {
        if (aData) {
            memcpy(shadow.data, aData, shadow.size);
        } else {
            memset(shadow.data, 0, shadow.size);
        }
        if (buffer == s->elementBuffer) {
            s->boundElementShadow = &shadow;
        }
    } else if (aSize) {
        if (buffer == s->elementBuffer) {
            s->boundElementShadow = nullptr;
        }
        s->buffers.erase(buffer);
        MorphOSTraceFile(kLog, "webgl: no memory for a %ld-byte buffer copy", (long)aSize);
    } else if (buffer == s->elementBuffer) {
        s->boundElementShadow = &shadow;
    }
}

static void GLAPIENTRY
BufferSubDataMorphOS(GLenum aTarget, GLintptr aOffset, GLsizeiptr aSize, const GLvoid* aData)
{
    CallLine("glBufferSubData(%#x, %ld, %ld)", (unsigned)aTarget, (long)aOffset, (long)aSize);
    Staged(aSize > 0 ? uint64_t(aSize) : 0,
           [&] { sBufferSubData(aTarget, aOffset, aSize, aData); });
    TinyGLShim* s = sShim;
    if (!s) {
        return;
    }
    const GLuint buffer = s->BoundBuffer(aTarget);
    Shadow* shadow = nullptr;
    if (buffer) {
        if (aTarget == LOCAL_GL_ELEMENT_ARRAY_BUFFER && buffer == s->elementBuffer) {
            shadow = s->boundElementShadow;
        } else {
            const auto it = s->buffers.find(buffer);
            if (it != s->buffers.end()) {
                shadow = &it->second;
            }
        }
    }
    if (shadow && aData && aOffset >= 0 && aSize >= 0 &&
        uint64_t(aOffset) + uint64_t(aSize) <= shadow->size) {
        if (aSize > 0 && shadow->data) {
            memcpy(shadow->data + aOffset, aData, size_t(aSize));
        }
        shadow->wideDirty = true;
        shadow->drawsSinceWrite = 0;
    }
}

static void GLAPIENTRY
DeleteBuffersMorphOS(GLsizei aCount, const GLuint* aBuffers)
{
    CallLine("glDeleteBuffers(%d, first %u)", (int)aCount, aCount > 0 ? (unsigned)aBuffers[0] : 0u);
    sDeleteBuffers(aCount, aBuffers);
    TinyGLShim* s = sShim;
    for (GLsizei i = 0; s && i < aCount; ++i) {
        const auto shadow = s->buffers.find(aBuffers[i]);
        if (shadow != s->buffers.end()) {
            if (&shadow->second == s->boundElementShadow) {
                s->boundElementShadow = nullptr;
            }
            s->ReleaseWideVBO(shadow->second);
            free(shadow->second.data);
            s->buffers.erase(shadow);
        }
        if (s->arrayBuffer == aBuffers[i]) {
            s->arrayBuffer = 0;
        }
        if (s->elementBuffer == aBuffers[i]) {
            s->elementBuffer = 0;
            s->boundElementShadow = nullptr;
        }
        for (GLuint idx = 0; idx < kMaxAttribs; ++idx) {
            if (s->attribs[idx].buffer == aBuffers[i]) {
                s->attribs[idx].buffer = 0;
                s->UpdateAttribMasks(idx);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Vertex attributes: tracked, because the driver answers none of the
// glGetVertexAttrib* queries (all return GL_INVALID_OPERATION).

static void GLAPIENTRY
VertexAttribPointerMorphOS(GLuint aIndex, GLint aSize, GLenum aType, realGLboolean aNormalized,
                           GLsizei aStride, const GLvoid* aPointer)
{
    sVertexAttribPointer(aIndex, aSize, aType, aNormalized, aStride, aPointer);
    if (sShim && aIndex < kMaxAttribs) {
        Attrib& a = sShim->attribs[aIndex];
        a.size = aSize;
        a.type = aType;
        a.normalized = aNormalized;
        a.stride = aStride;
        a.offset = reinterpret_cast<uintptr_t>(aPointer);
        a.buffer = sShim->arrayBuffer;
        sShim->UpdateAttribMasks(aIndex);
    }
}

static void GLAPIENTRY
EnableVertexAttribArrayMorphOS(GLuint aIndex)
{
    sEnableVertexAttribArray(aIndex);
    if (sShim && aIndex < kMaxAttribs) {
        sShim->attribs[aIndex].enabled = true;
        sShim->UpdateAttribMasks(aIndex);
    }
}

static void GLAPIENTRY
DisableVertexAttribArrayMorphOS(GLuint aIndex)
{
    sDisableVertexAttribArray(aIndex);
    if (sShim && aIndex < kMaxAttribs) {
        sShim->attribs[aIndex].enabled = false;
        sShim->UpdateAttribMasks(aIndex);
    }
}

// The driver refuses glVertexAttrib4f with GL_INVALID_OPERATION, and
// glVertexAttrib4fARB too (even with the array disabled and a program in use).
// The call is checked: on an error the ARB entry point is tried once and
// kept if it works; otherwise the value is held here (Attrib::held) and each
// draw feeds it to the program from an array (HoldConstants). The page sees
// no error. Logged once with the index.
static void GLAPIENTRY
VertexAttrib4fMorphOS(GLuint aIndex, GLfloat aX, GLfloat aY, GLfloat aZ, GLfloat aW)
{
    if (sShim) {
        sShim->DeferPending("glVertexAttrib4f");
    }
    sVertexAttrib4f(aIndex, aX, aY, aZ, aW);
    const GLenum error = sShim ? sGetError() : LOCAL_GL_NO_ERROR;
    if (error != LOCAL_GL_NO_ERROR) {
        DrainErrors();
        static bool sTriedArb;
        void* arb = sTriedArb ? nullptr : MorphOSTinyGLLookup("glVertexAttrib4fARB");
        sTriedArb = true;
        GLenum arbError = error;
        if (arb && arb != reinterpret_cast<void*>(sVertexAttrib4f)) {
            reinterpret_cast<VertexAttrib4fProc>(arb)(aIndex, aX, aY, aZ, aW);
            arbError = sGetError();
            DrainErrors();
            if (arbError == LOCAL_GL_NO_ERROR) {
                sVertexAttrib4f = reinterpret_cast<VertexAttrib4fProc>(arb);
            }
        }
        static bool sLogged;
        if (!sLogged) {
            sLogged = true;
            MorphOSTraceFile(kLog, "webgl: driver rejected glVertexAttrib4f(%u) with %#x; "
                             "glVertexAttrib4fARB %s", (unsigned)aIndex, (unsigned)error,
                             !arb ? "not tried" : arbError ? "rejected too; constant attributes "
                             "are drawn from an array" : "works, used");
        }
        if (arbError != LOCAL_GL_NO_ERROR && aIndex >= kMaxAttribs) {
            sShim->Defer(error);  // not tracked, so not held
        }
        if (aIndex < kMaxAttribs) {
            sShim->attribs[aIndex].held = arbError != LOCAL_GL_NO_ERROR;
            sShim->UpdateAttribMasks(aIndex);
        }
    } else if (sShim && aIndex < kMaxAttribs) {
        sShim->attribs[aIndex].held = false;
        sShim->UpdateAttribMasks(aIndex);
    }
    if (sShim && aIndex < kMaxAttribs) {
        GLfloat* current = sShim->attribs[aIndex].current;
        current[0] = aX;
        current[1] = aY;
        current[2] = aZ;
        current[3] = aW;
    }
}

static const Attrib*
TrackedAttrib(GLuint aIndex)
{
    if (!sShim || aIndex >= kMaxAttribs) {
        if (sShim) {
            sShim->Defer(LOCAL_GL_INVALID_VALUE);
        }
        return nullptr;
    }
    return &sShim->attribs[aIndex];
}

static void GLAPIENTRY
GetVertexAttribivMorphOS(GLuint aIndex, GLenum aName, GLint* aParams)
{
    const Attrib* a = TrackedAttrib(aIndex);
    if (!a) {
        return;
    }
    switch (aName) {
    case LOCAL_GL_VERTEX_ATTRIB_ARRAY_ENABLED: *aParams = a->enabled; break;
    case LOCAL_GL_VERTEX_ATTRIB_ARRAY_SIZE: *aParams = a->size; break;
    case LOCAL_GL_VERTEX_ATTRIB_ARRAY_STRIDE: *aParams = a->stride; break;
    case LOCAL_GL_VERTEX_ATTRIB_ARRAY_TYPE: *aParams = GLint(a->type); break;
    case LOCAL_GL_VERTEX_ATTRIB_ARRAY_NORMALIZED: *aParams = a->normalized; break;
    case LOCAL_GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING: *aParams = GLint(a->buffer); break;
    case LOCAL_GL_CURRENT_VERTEX_ATTRIB:
        for (int i = 0; i < 4; ++i) {
            aParams[i] = GLint(a->current[i]);
        }
        break;
    default:
        *aParams = 0;
        sShim->Defer(LOCAL_GL_INVALID_ENUM);
        break;
    }
}

static void GLAPIENTRY
GetVertexAttribfvMorphOS(GLuint aIndex, GLenum aName, GLfloat* aParams)
{
    if (aName == LOCAL_GL_CURRENT_VERTEX_ATTRIB) {
        if (const Attrib* a = TrackedAttrib(aIndex)) {
            memcpy(aParams, a->current, sizeof(a->current));
        }
        return;
    }
    GLint value = 0;
    GetVertexAttribivMorphOS(aIndex, aName, &value);
    *aParams = GLfloat(value);
}

static void GLAPIENTRY
GetVertexAttribPointervMorphOS(GLuint aIndex, GLenum aName, GLvoid** aPointer)
{
    const Attrib* a = TrackedAttrib(aIndex);
    if (!a) {
        return;
    }
    if (aName != LOCAL_GL_VERTEX_ATTRIB_ARRAY_POINTER) {
        sShim->Defer(LOCAL_GL_INVALID_ENUM);
        return;
    }
    *aPointer = reinterpret_cast<GLvoid*>(a->offset);
}

// ---------------------------------------------------------------------------
// Draws. Probe Q9 on the X5000: FLOAT and UNSIGNED_BYTE attributes and
// UNSIGNED_BYTE/UNSIGNED_INT indices are right; SHORT and UNSIGNED_SHORT
// attributes and UNSIGNED_SHORT indices come out wrong (the card is
// little-endian and the driver's swap does not fit 16-bit data). So for a
// draw that uses them, the 16-bit attributes of vertices [0, aVertices) are
// converted to FLOAT and the indices to UNSIGNED_INT, from the CPU copies.

// In trace mode, a draw or clear is fenced by glGetError on both sides, so
// its own error is known; the error is still handed to the caller (Defer).
class TracedCall
{
public:
    TracedCall(const char* aName, const char* aArgsFormat, ...)
      : mShim(sTrace ? sShim : nullptr)
      , mName(aName)
    {
        if (!mShim && !sCallTrace) {
            return;
        }
        va_list args;
        va_start(args, aArgsFormat);
        vsnprintf(mArgs, sizeof(mArgs), aArgsFormat, args);
        va_end(args);
        if (sShim) {
            CallLine("%s(%s) program %u fb %u", aName, mArgs, (unsigned)sShim->program,
                     (unsigned)sShim->drawFB);
        }
        if (mShim) {
            mShim->DeferPending(aName);
        }
    }

    // RunDraw has taken the draw's own error already.
    void DrawError(GLenum aError) { mDrawError = aError; }

    // The draw did not run (DrawAllowed); said in both traces.
    void Skipped(const char* aWhy)
    {
        mSkipped = aWhy;
        CallLine("  ^ skipped (%s)", aWhy);
    }

    ~TracedCall()
    {
        if (!mShim) {
            return;
        }
        GLenum error = mDrawError;
        if (error == LOCAL_GL_NO_ERROR) {
            error = sGetError();
            DrainErrors();
            mShim->Defer(error);
        }
        if (mSkipped) {
            if (Tracing(kTraceDraw)) {
                MorphOSTraceFile(kLog, "webgl-trace: %s(%s) skipped (%s) | program %u", mName,
                                 mArgs, mSkipped, (unsigned)mShim->program);
            }
            return;
        }
        if (!Tracing(error ? kTraceDrawError : kTraceDraw)) {
            return;
        }
        const TinyGLShim& s = *mShim;
        MorphOSTraceFile(kLog, "webgl-trace: %s(%s) error %#x | fb %u status %#x | viewport "
                         "%d,%d %dx%d | scissor %s sent %d,%d %dx%d | depth %d blend %d | "
                         "program %u", mName, mArgs, (unsigned)error, (unsigned)s.drawFB,
                         (unsigned)sCheckFramebufferStatus(LOCAL_GL_FRAMEBUFFER),
                         (int)s.viewport[0], (int)s.viewport[1], (int)s.viewport[2],
                         (int)s.viewport[3], s.scissorTest ? "on" : "off",
                         (int)s.sentScissor[0], (int)s.sentScissor[1], (int)s.sentScissor[2],
                         (int)s.sentScissor[3], (int)s.depthTest, (int)s.blend,
                         (unsigned)s.program);
    }

private:
    TinyGLShim* const mShim;
    const char* const mName;
    char mArgs[64] = "";
    GLenum mDrawError = LOCAL_GL_NO_ERROR;
    const char* mSkipped = nullptr;
};

// A driver hang takes this machine down, so draws are defensive:
//  - a program whose last kLatchAfter draws each raised a driver error is
//    not drawn again: the page gets GL_INVALID_OPERATION for each later
//    draw, the log one line, and a page that would repeat the draw every
//    frame shows nothing instead of sending the driver the same failing work.
//    One error alone does not latch (it may be a texture or framebuffer
//    state the driver checks at draw time, or one large draw); a clean draw
//    resets the count; a new link or a delete of the program clears it;
//  - morphos.webgl.max-draws-per-frame (testing) skips draws past the limit
//    until the next glReadPixels (every presented frame makes one) or the
//    next colour clear (every frame of the target demos makes one).
// Both apply to every draw of the context, Gecko's own blit quads included
// (GLBlitHelper: GPU video and image uploads), which cannot be told apart
// cheaply here; with the limit set, such an upload can be skipped.
static const uint8_t kLatchAfter = 3;

static bool
DrawAllowed(TinyGLShim& s, TracedCall& aTraced)
{
    if (s.program && !s.drawErrors.empty()) {
        const auto errors = s.drawErrors.find(s.program);
        if (errors != s.drawErrors.end() && errors->second >= kLatchAfter) {
            s.Defer(LOCAL_GL_INVALID_OPERATION);
            aTraced.Skipped("program latched");
            return false;
        }
    }
    if (sMaxDrawsPerFrame > 0 && ++s.drawsSinceRead > unsigned(sMaxDrawsPerFrame)) {
        aTraced.Skipped("draw limit");
        static bool sLogged;
        if (!sLogged) {
            sLogged = true;
            MorphOSTraceFile(kLog, "webgl: draw limit %d per frame reached "
                             "(morphos.webgl.max-draws-per-frame); further draws skipped",
                             sMaxDrawsPerFrame);
        }
        return false;
    }
    return true;
}

// The vertex data of a draw that reads aVertices vertices, estimated from
// above for any copy model: every enabled array at its stride, at least 16
// bytes a vertex (a stream may be widened to four floats), and every
// held constant (HoldConstants feeds it as an array) at 16, plus 16 bytes of
// alignment each. For float VBOs TinyGL copies nothing (see sVertexBudget);
// the figure is then a measure of the work sent. A non-float array (BYTE,
// UNSIGNED_BYTE) is converted by TinyGL (whether from vertex 0 or by range is
// unmeasured), so it counts aUpper vertices: the draw's highest vertex + 1.
static uint64_t
DrawBytes(const TinyGLShim& s, uint64_t aVertices, uint64_t aUpper)
{
    if (!aVertices && !aUpper) {
        return 0;
    }
    uint64_t bytes = 0;
    uint16_t active = s.enabledMask | s.heldMask;
    while (active) {
        const unsigned i = __builtin_ctz(active);
        active &= active - 1;
        const Attrib& a = s.attribs[i];
        const uint64_t perVertex = a.enabled ? std::max<uint64_t>(16, uint64_t(std::max<GLsizei>(a.stride, 0)))
                                 : a.held ? 16 : 0;
        if (perVertex) {
            const uint64_t vertices = a.enabled && a.type != LOCAL_GL_FLOAT
                                      ? std::max(aVertices, aUpper) : aVertices;
            bytes += vertices * perVertex + 16;
        }
    }
    return bytes;
}

// Before each driver draw: with the budget on, a glFinish first when the draw
// would bring the work since the last one past it; once, a line when one draw
// alone is larger than the budget (a glFinish cannot split it). In trace mode
// one line when the count passes 3 MiB without a glFinish.
static void
ChargeBudget(TinyGLShim& s, uint64_t aVertices, uint64_t aUpper)
{
    const uint64_t bytes = DrawBytes(s, aVertices, aUpper);
    if (sVertexBudget && sUnsyncedBytes && sUnsyncedBytes + bytes > sVertexBudget) {
        SyncForBudget("(vertex budget)");
    }
    static bool sLoggedLarge;
    if (sVertexBudget && bytes > sVertexBudget && !sLoggedLarge) {
        sLoggedLarge = true;
        MorphOSTraceFile(kLog, "webgl: one draw of ~%llu KiB of vertex data exceeds the vertex "
                         "budget of %llu KiB (morphos.webgl.max-vertices-per-draw splits draws)",
                         (unsigned long long)(bytes >> 10),
                         (unsigned long long)(sVertexBudget >> 10));
    }
    sUnsyncedBytes += bytes;
    static bool sLogged;
    if (sTrace && !sLogged && sUnsyncedBytes > (uint64_t(3) << 20)) {
        sLogged = true;
        MorphOSTraceFile(kLog, "webgl: ~%llu KiB of vertex data since the last glFinish "
                         "(X5000: the driver was damaged at ~4200 KiB; "
                         "morphos.webgl.vertex-budget-kb)",
                         (unsigned long long)(sUnsyncedBytes >> 10));
    }
}

// Runs one driver draw of aVertices vertices (for the budget): errors of
// earlier calls (ours included) go to the page first, so an error right after
// the draw is the draw's own. True when the draw raised no error. aLast:
// false for every chunk of a split draw but the last, so that clean chunks do
// not clear the program's error count before the page draw is complete.
template<typename Draw>
static bool
RunDraw(TinyGLShim& s, TracedCall& aTraced, uint64_t aVertices, uint64_t aUpper, bool aLast,
        Draw aDraw)
{
    ChargeBudget(s, aVertices, aUpper);
    s.DeferPending("a draw");
    // On R300 (e.g. QEMU Radeon 9700, !sR500Rules) the viewport transform does
    // not clip primitives to the viewport rectangle when GL_SCISSOR_TEST is
    // off. Clip the draw to the viewport (intersected with the page's scissor
    // box when GL_SCISSOR_TEST is on), skipping when the viewport already
    // covers the bound FBO or the active scissor is inside the viewport.
    bool clipViewport = !sR500Rules && s.viewportSet;
    if (clipViewport && s.boundFBWidth > 0 && s.boundFBHeight > 0 &&
        s.viewport[0] <= 0 && s.viewport[1] <= 0 &&
        int64_t(s.viewport[0]) + s.viewport[2] >= s.boundFBWidth &&
        int64_t(s.viewport[1]) + s.viewport[3] >= s.boundFBHeight) {
        clipViewport = false;
    }
    if (clipViewport && s.scissorTest && s.scissorSet &&
        int64_t(s.scissor[0]) >= int64_t(s.viewport[0]) &&
        int64_t(s.scissor[1]) >= int64_t(s.viewport[1]) &&
        int64_t(s.scissor[0]) + s.scissor[2] <= int64_t(s.viewport[0]) + s.viewport[2] &&
        int64_t(s.scissor[1]) + s.scissor[3] <= int64_t(s.viewport[1]) + s.viewport[3]) {
        clipViewport = false;
    }
    if (clipViewport) {
        GLint box[4] = { s.viewport[0], s.viewport[1], s.viewport[2], s.viewport[3] };
        if (s.scissorTest && s.scissorSet) {
            const int64_t x0 = std::max<int64_t>(box[0], s.scissor[0]);
            const int64_t y0 = std::max<int64_t>(box[1], s.scissor[1]);
            const int64_t x1 = std::min<int64_t>(int64_t(box[0]) + box[2],
                                                 int64_t(s.scissor[0]) + s.scissor[2]);
            const int64_t y1 = std::min<int64_t>(int64_t(box[1]) + box[3],
                                                 int64_t(s.scissor[1]) + s.scissor[3]);
            box[0] = GLint(x0);
            box[1] = GLint(y0);
            box[2] = GLint(std::max<int64_t>(0, x1 - x0));
            box[3] = GLint(std::max<int64_t>(0, y1 - y0));
        }
        SendFlippedScissor(s, box);
        if (!s.scissorTest) {
            sEnable(LOCAL_GL_SCISSOR_TEST);
        }
    }
    aDraw();
    const GLenum error = sGetError();
    if (clipViewport) {
        if (!s.scissorTest) {
            sDisable(LOCAL_GL_SCISSOR_TEST);
        }
        if (s.scissorSet) {
            ApplyScissor(s);
        } else {
            const GLint side = MaxDrawingBufferSide();
            sScissor(0, 0, side, side);
            s.sentScissor[0] = 0;
            s.sentScissor[1] = 0;
            s.sentScissor[2] = side;
            s.sentScissor[3] = side;
        }
        DrainErrors();
    }
    if (error == LOCAL_GL_NO_ERROR) {
        if (aLast && s.program && !s.drawErrors.empty()) {
            s.drawErrors.erase(s.program);
        }
        return true;
    }
    DrainErrors();
    s.Defer(error);
    aTraced.DrawError(error);
    if (s.program && ++s.drawErrors[s.program] == kLatchAfter) {
        MorphOSTraceFile(kLog, "webgl: program %u raised %#x in %u draws in a row; its draws "
                         "are skipped from now on (GL_INVALID_OPERATION)", (unsigned)s.program,
                         (unsigned)error, (unsigned)kLatchAfter);
    }
    return false;
}

// The vertices (indices) per chunk of a draw split by
// morphos.webgl.max-vertices-per-draw or TinyGL's 16-bit DRAW_VBUF_2 count
// limit (!sWideIndices), whole primitives; aCount when the draw is not split
// (limit off, small enough, or a strip, loop or fan, which cannot be cut
// without repeating vertices).
static GLsizei
ChunkSize(GLenum aMode, GLsizei aCount)
{
    const GLsizei per = aMode == LOCAL_GL_TRIANGLES ? 3 : aMode == LOCAL_GL_LINES ? 2
                      : aMode == LOCAL_GL_POINTS ? 1 : 0;
    uint32_t limit = sMaxVerticesPerDraw;
    if (!sWideIndices) {
        limit = limit ? std::min<uint32_t>(limit, 65535u) : 65535u;
    }
    if (!limit || !per || aCount <= 0 || uint32_t(aCount) <= limit) {
        return aCount;
    }
    return std::max<GLsizei>(per, GLsizei(limit) / per * per);
}

static void GLAPIENTRY
ColorMaskMorphOS(realGLboolean aRed, realGLboolean aGreen, realGLboolean aBlue,
                 realGLboolean aAlpha)
{
    sColorMask(aRed, aGreen, aBlue, aAlpha);
    if (sShim) {
        sShim->colorMaskOff = !aRed && !aGreen && !aBlue && !aAlpha;
        sShim->rgbMasked = !aRed || !aGreen || !aBlue;
    }
}

static void GLAPIENTRY
ClearColorMorphOS(GLfloat aRed, GLfloat aGreen, GLfloat aBlue, GLfloat aAlpha)
{
    sClearColor(aRed, aGreen, aBlue, aAlpha);
    if (sShim) {
        sShim->clearColor[0] = aRed;
        sShim->clearColor[1] = aGreen;
        sShim->clearColor[2] = aBlue;
    }
}

// Bits GL would ignore are dropped before TinyGL sees them:
//  - stencil, always: no framebuffer has a stencil buffer on the driver's
//    side (stencil backbuffers are refused, stencil attachments are not
//    passed on, FramebufferRenderbufferMorphOS), and three.js and the TDL
//    samples clear all three buffers every frame;
//  - colour, with every channel masked: the TDL samples end each frame with
//    an alpha-only clear, which WebGL's fake-no-alpha (alpha:false on an RGBA
//    backbuffer) narrows to no channel at all. A clear that ignored the mask
//    would blacken the frame.
static void GLAPIENTRY
ClearMorphOS(GLbitfield aMask)
{
    aMask &= ~GLbitfield(LOCAL_GL_STENCIL_BUFFER_BIT);
    if (sShim && sShim->colorMaskOff) {
        aMask &= ~GLbitfield(LOCAL_GL_COLOR_BUFFER_BIT);
    }
    if (sShim && (aMask & LOCAL_GL_COLOR_BUFFER_BIT)) {
        TinyGLShim& s = *sShim;
        s.drawsSinceRead = 0;  // a new frame for the draw limit
        s.clearFB = s.drawFB;
        // At least 0.5/255 in a channel: the pixel cannot read back as 0.
        s.clearNonZero = !s.scissorTest && !s.rgbMasked &&
                         (s.clearColor[0] >= 0.002f || s.clearColor[1] >= 0.002f ||
                          s.clearColor[2] >= 0.002f);
        memcpy(s.clearedColor, s.clearColor, sizeof(s.clearColor));
    }
    TracedCall traced("glClear", "%#x", (unsigned)aMask);
    if (aMask) {
        sClear(aMask);
    }
}

// One draw converts at most this much (floats x 4 bytes); a draw that would
// need more fails with GL_OUT_OF_MEMORY. 32 MiB is 2.8M vec3 vertices.
static const uint64_t kMaxConvertBytes = uint64_t(32) << 20;

void
TinyGLShim::ShrinkScratch()
{
    if (scratchSize <= kKeepScratchBytes) {
        return;
    }
    free(scratch);
    scratch = nullptr;
    scratchSize = 0;
    sDeleteBuffers(1, &scratchVertices);
    scratchVertices = 0;
}

void
TinyGLShim::ShrinkIndexScratch()
{
    if (indexScratchCount * sizeof(uint32_t) <= kKeepScratchBytes) {
        return;
    }
    free(indexScratch);
    indexScratch = nullptr;
    indexScratchCount = 0;
}

// Uploads aSize bytes into the scratch buffer *aName (made if 0) on
// aTarget and leaves it bound there. False, with GL_OUT_OF_MEMORY owed to the
// page and the page's buffer bound again, when the driver gives no name or
// refuses the store: the draw must not run then, or it would fetch from no
// store or the previous, smaller one. Whether TinyGL reports a failed
// glBufferData at all is not known; this costs two glGetError per rewritten
// draw.
static bool
ScratchUpload(TinyGLShim& s, GLenum aTarget, GLuint* aName, GLsizeiptr aSize, const void* aData)
{
    s.DeferPending("a scratch upload");
    if (!*aName) {
        sGenBuffers(1, aName);
    }
    GLenum error = LOCAL_GL_NO_ERROR;
    if (*aName) {
        sBindBuffer(aTarget, *aName);
        Staged(uint64_t(aSize), [&] { sBufferData(aTarget, aSize, aData, LOCAL_GL_STREAM_DRAW); });
        error = sGetError();
    }
    if (*aName && error == LOCAL_GL_NO_ERROR) {
        return true;
    }
    DrainErrors();
    sBindBuffer(aTarget, s.BoundBuffer(aTarget));
    static bool sLogged;  // once: a page may retry every frame
    if (!sLogged) {
        sLogged = true;
        MorphOSTraceFile(kLog, "webgl: draw refused (GL_OUT_OF_MEMORY): scratch upload of %ld "
                         "bytes failed (buffer %u, driver error %#x)", (long)aSize,
                         (unsigned)*aName, (unsigned)error);
    }
    s.Defer(LOCAL_GL_OUT_OF_MEMORY);
    return false;
}

// Vertices whose data for attribute a lies inside a buffer of aSize bytes,
// counted as WebGL counts them (WebGLContext::ValidateBufferFetching).
static uint64_t
VerticesHeld(const Attrib& a, size_t aSize)
{
    const size_t vertexBytes = size_t(a.size) * 2;
    const size_t stride = a.stride ? size_t(a.stride) : vertexBytes;
    if (a.offset > aSize || vertexBytes > aSize - a.offset) {
        return 0;
    }
    return 1 + (aSize - a.offset - vertexBytes) / stride;
}

// What Convert16BitAttribs did to each attribute; Restore16BitAttribs undoes it.
enum AttribChange : uint8_t { kKept, kConverted, kDisabled };

// Converts the enabled 16-bit attributes of vertices [0, aVertices) to FLOAT.
// WebGL checks every attribute the program uses against the draw's vertex
// count (WebGLContextDraw.cpp, ValidateBufferFetching); an enabled array it
// does not use only needs a buffer. So an attribute whose copy holds fewer
// than aVertices vertices is not read by this draw: it is disabled for the
// draw instead of converted, and nothing outside a buffer is ever read or
// written. Except attribute 0: with it disabled, compatibility GL specifies
// no vertex at all (GL 2.1, 2.8), and TinyGL then drew intermittently with
// error 0. A short attribute 0 is converted instead, its missing vertices as
// zeros (the program does not read it). False, with GL_OUT_OF_MEMORY owed to
// page, when the conversion exceeds kMaxConvertBytes or memory runs out: the
// draw must not run then.
static bool
Convert16BitAttribs(TinyGLShim& s, uint64_t aVertices, AttribChange* aChange)
{
    uint64_t floats = 0;
    for (GLuint i = 0; i < kMaxAttribs; ++i) {
        const Attrib& a = s.attribs[i];
        aChange[i] = kKept;
        if (!TinyGLShim::Is16Bit(a)) {
            continue;
        }
        const auto shadow = s.buffers.find(a.buffer);
        if (shadow == s.buffers.end()) {
            continue;  // no CPU copy (out of memory): drawn unconverted
        }
        if (i != 0 && VerticesHeld(a, shadow->second.size) < aVertices) {
            aChange[i] = kDisabled;
        } else {
            aChange[i] = kConverted;
            floats += uint64_t(a.size) * aVertices;
        }
    }
    GLfloat* out = nullptr;
    if (floats) {
        if (floats * sizeof(GLfloat) > kMaxConvertBytes ||
            !(out = reinterpret_cast<GLfloat*>(s.Scratch(size_t(floats) * sizeof(GLfloat))))) {
            static bool sLogged;  // once: a page may retry every frame
            if (!sLogged) {
                sLogged = true;
                MorphOSTraceFile(kLog, "webgl: draw refused (GL_OUT_OF_MEMORY): 16-bit "
                                 "attributes of %llu vertices need %llu bytes as floats",
                                 (unsigned long long)aVertices,
                                 (unsigned long long)(floats * sizeof(GLfloat)));
            }
            s.Defer(LOCAL_GL_OUT_OF_MEMORY);
            return false;
        }
    }
    size_t start = 0;
    size_t starts[kMaxAttribs];
    for (GLuint i = 0; i < kMaxAttribs; ++i) {
        if (aChange[i] != kConverted) {
            continue;
        }
        // Vertices below `held` lie inside the copy (VerticesHeld); only a
        // short attribute 0 has any beyond, written as zeros.
        const Attrib& a = s.attribs[i];
        const Shadow& copy = s.buffers.find(a.buffer)->second;
        const uint8_t* data = copy.data;
        const uint64_t held = std::min<uint64_t>(aVertices, VerticesHeld(a, copy.size));
        const size_t stride = a.stride ? size_t(a.stride) : size_t(a.size) * 2;
        const bool isSigned = a.type == LOCAL_GL_SHORT;
        for (size_t v = 0; v < size_t(aVertices); ++v) {
            if (v >= held) {
                for (GLint c = 0; c < a.size; ++c) {
                    out[start + v * a.size + c] = 0;
                }
                continue;
            }
            const uint8_t* at = data + a.offset + v * stride;
            for (GLint c = 0; c < a.size; ++c) {
                uint16_t raw;
                memcpy(&raw, at + c * 2, 2);  // native order
                GLfloat f;
                if (isSigned) {
                    // ES 2.0 signed normalisation: (2c + 1) / (2^16 - 1).
                    f = a.normalized ? (2.0f * int16_t(raw) + 1.0f) / 65535.0f
                                     : GLfloat(int16_t(raw));
                } else {
                    f = a.normalized ? raw / 65535.0f : GLfloat(raw);
                }
                out[start + v * a.size + c] = f;
            }
        }
        starts[i] = start;
        start += size_t(a.size) * size_t(aVertices);
    }
    if (floats && !ScratchUpload(s, LOCAL_GL_ARRAY_BUFFER, &s.scratchVertices,
                                 GLsizeiptr(floats * sizeof(GLfloat)), out)) {
        return false;  // no pointer changed yet: the caller restores nothing
    }
    for (GLuint i = 0; i < kMaxAttribs; ++i) {
        if (aChange[i] == kConverted) {
            sVertexAttribPointer(i, s.attribs[i].size, LOCAL_GL_FLOAT, 0, 0,
                                 reinterpret_cast<const GLvoid*>(starts[i] * sizeof(GLfloat)));
        } else if (aChange[i] == kDisabled) {
            sDisableVertexAttribArray(i);
        }
    }
    return true;
}

static void
Restore16BitAttribs(TinyGLShim& s, const AttribChange* aChange)
{
    bool rebind = false;
    for (GLuint i = 0; i < kMaxAttribs; ++i) {
        const Attrib& a = s.attribs[i];
        if (aChange[i] == kConverted) {
            sBindBuffer(LOCAL_GL_ARRAY_BUFFER, a.buffer);
            sVertexAttribPointer(i, a.size, a.type, a.normalized, a.stride,
                                 reinterpret_cast<const GLvoid*>(a.offset));
            rebind = true;
        } else if (aChange[i] == kDisabled) {
            sEnableVertexAttribArray(i);
        }
    }
    if (rebind) {
        sBindBuffer(LOCAL_GL_ARRAY_BUFFER, s.arrayBuffer);
        s.ShrinkScratch();
    }
}

// Constant attributes the driver would not take (Attrib::held): for the
// draw, each one with its array disabled reads aVertices copies of its value
// from scratchConstants; GL has no stride that repeats one vertex, so the
// array is as long as the draw's vertex range. Every held index is fed,
// whether the program reads it or not (a disabled array it does not read
// costs memory, nothing else). False, with GL_OUT_OF_MEMORY owed to the
// page, past kMaxConvertBytes or without memory: the draw must not run then.
static bool
HoldConstants(TinyGLShim& s, uint64_t aVertices, bool* aHeld)
{
    uint64_t arrays = 0;
    for (GLuint i = 0; i < kMaxAttribs; ++i) {
        aHeld[i] = s.attribs[i].held && !s.attribs[i].enabled;
        arrays += aHeld[i];
    }
    if (!arrays || !aVertices) {
        return true;
    }
    const uint64_t floats = arrays * aVertices * 4;
    GLfloat* data = floats * sizeof(GLfloat) <= kMaxConvertBytes
                    ? static_cast<GLfloat*>(malloc(size_t(floats) * sizeof(GLfloat))) : nullptr;
    if (!data) {
        static bool sLogged;  // once: a page may retry every frame
        if (!sLogged) {
            sLogged = true;
            MorphOSTraceFile(kLog, "webgl: draw refused (GL_OUT_OF_MEMORY): constant attributes "
                             "for %llu vertices", (unsigned long long)aVertices);
        }
        s.Defer(LOCAL_GL_OUT_OF_MEMORY);
        for (GLuint i = 0; i < kMaxAttribs; ++i) {
            aHeld[i] = false;  // nothing to release
        }
        return false;
    }
    size_t at = 0;
    size_t starts[kMaxAttribs];
    for (GLuint i = 0; i < kMaxAttribs; ++i) {
        if (!aHeld[i]) {
            continue;
        }
        starts[i] = at;
        for (uint64_t v = 0; v < aVertices; ++v, at += 4) {
            memcpy(data + at, s.attribs[i].current, sizeof(s.attribs[i].current));
        }
    }
    const bool uploaded = ScratchUpload(s, LOCAL_GL_ARRAY_BUFFER, &s.scratchConstants,
                                        GLsizeiptr(floats * sizeof(GLfloat)), data);
    free(data);
    if (!uploaded) {
        for (GLuint i = 0; i < kMaxAttribs; ++i) {
            aHeld[i] = false;  // nothing to release
        }
        return false;
    }
    for (GLuint i = 0; i < kMaxAttribs; ++i) {
        if (aHeld[i]) {
            sVertexAttribPointer(i, 4, LOCAL_GL_FLOAT, 0, 0,
                                 reinterpret_cast<const GLvoid*>(starts[i] * sizeof(GLfloat)));
            sEnableVertexAttribArray(i);
        }
    }
    sBindBuffer(LOCAL_GL_ARRAY_BUFFER, s.arrayBuffer);
    s.constantsBytes = size_t(floats) * sizeof(GLfloat);
    return true;
}

// After the draw: the held arrays are disabled again and get the page's
// pointer back (GL keeps a disabled array's pointer for a later enable).
// A large scratchConstants is shrunk, never deleted: a held index without a
// page pointer still names it, and a deleted name turns that pointer into a
// client address. Shrinking only after the draw.
static void
ReleaseConstants(TinyGLShim& s, const bool* aHeld)
{
    bool rebind = false;
    for (GLuint i = 0; i < kMaxAttribs; ++i) {
        if (!aHeld[i]) {
            continue;
        }
        sDisableVertexAttribArray(i);
        const Attrib& a = s.attribs[i];
        if (a.buffer) {
            sBindBuffer(LOCAL_GL_ARRAY_BUFFER, a.buffer);
            sVertexAttribPointer(i, a.size, a.type, a.normalized, a.stride,
                                 reinterpret_cast<const GLvoid*>(a.offset));
            rebind = true;
        }
    }
    if (rebind) {
        sBindBuffer(LOCAL_GL_ARRAY_BUFFER, s.arrayBuffer);
    }
    if (s.constantsBytes > kKeepScratchBytes) {
        sBindBuffer(LOCAL_GL_ARRAY_BUFFER, s.scratchConstants);
        sBufferData(LOCAL_GL_ARRAY_BUFFER, 16, nullptr, LOCAL_GL_STREAM_DRAW);
        sBindBuffer(LOCAL_GL_ARRAY_BUFFER, s.arrayBuffer);
    }
    s.constantsBytes = 0;
}

// A draw whose indices cannot be copied (no CPU copy of the element buffer,
// more than kMaxConvertBytes of 32-bit indices, or no memory) is not drawn.
// UNSIGNED_SHORT indices the driver would read wrong and fetch vertices at
// arbitrary indices up to 65535, outside the page's buffers; 16-bit
// attributes it would read wrong; a first or offset it would ignore. Only
// after an allocation failure or past the cap; the page gets
// GL_OUT_OF_MEMORY.
static void
RefuseIndexedDraw(TinyGLShim& s, const char* aWhy)
{
    static bool sLogged;  // once: a page may retry every frame
    if (!sLogged) {
        sLogged = true;
        MorphOSTraceFile(kLog, "webgl: draw refused (GL_OUT_OF_MEMORY): %s", aWhy);
    }
    s.Defer(LOCAL_GL_OUT_OF_MEMORY);
}

// Reusable CPU room for aCount 32-bit indices, or null with GL_OUT_OF_MEMORY
// owed to the page past kMaxConvertBytes or without memory. Not s.scratch:
// the converted attributes of the same draw live there.
static uint32_t*
IndexCopy(TinyGLShim& s, GLsizei aCount, const char* aWhy)
{
    uint32_t* indices = uint64_t(aCount) * 4 <= kMaxConvertBytes
                        ? s.IndexScratch(size_t(aCount)) : nullptr;
    if (!indices) {
        RefuseIndexedDraw(s, aWhy);
    }
    return indices;
}

// Draws aCount UNSIGNED_INT indices from a CPU array through the scratch
// element buffer, at offset 0, and binds the page's element buffer again.
// UNSIGNED_INT indices at offset 0 are the form proven on the X5000 (Q9).
// aCount is at most kMaxConvertBytes / 4 (IndexCopy); a copy larger than
// kKeepScratchBytes does not stay on the GPU. aVertices is the caller's
// estimate for the budget, aLast as for RunDraw. True when it drew without
// error.
static bool
DrawUintIndices(TinyGLShim& s, TracedCall& aTraced, GLenum aMode, GLsizei aCount,
                const uint32_t* aIndices, uint64_t aVertices, uint64_t aUpper, bool aLast)
{
    CallLine("  ^ as glDrawElements(%#x, %d, UNSIGNED_INT, 0) from an index copy",
             (unsigned)aMode, (int)aCount);
    if (!ScratchUpload(s, LOCAL_GL_ELEMENT_ARRAY_BUFFER, &s.scratchIndices,
                       GLsizeiptr(aCount) * 4, aIndices)) {
        aTraced.Skipped("index upload failed");
        return false;
    }
    const bool drawn = RunDraw(s, aTraced, aVertices, aUpper, aLast,
                               [&] { sDrawElements(aMode, aCount, LOCAL_GL_UNSIGNED_INT, nullptr); });
    sBindBuffer(LOCAL_GL_ELEMENT_ARRAY_BUFFER, s.elementBuffer);
    if (size_t(aCount) * 4 > kKeepScratchBytes) {
        sDeleteBuffers(1, &s.scratchIndices);
        s.scratchIndices = 0;
    }
    return drawn;
}

// Whether TinyGL would draw this glDrawArrays range wrong: first > 0 (it
// ignores first) or more than sArraysMaxVertices vertices (it restarts every
// 1020-vertex packet at vertex 0).
static bool
ArraysNeedIndices(GLint aFirst, GLsizei aCount)
{
    return aCount > 0 && aFirst >= 0 &&
           ((aFirst > 0 && sEmulateDrawOffsets) ||
            (sArraysMaxVertices && uint32_t(aCount) > sArraysMaxVertices));
}

// One glDrawArrays range the way TinyGL takes it: from vertex 0 as it is,
// through UNSIGNED_INT indices when ArraysNeedIndices. Counted by its own
// vertices, whole draw or chunk (float VBOs are not copied, and the ring
// converts the range only); the index upload counts against the upload budget
// (ScratchUpload). aLast as for RunDraw. True when it drew without error.
static bool
DrawArraysRange(TinyGLShim& s, TracedCall& aTraced, GLenum aMode, GLint aFirst, GLsizei aCount,
                bool aLast)
{
    const uint64_t vertices = aFirst < 0 || aCount <= 0 ? 0 : uint64_t(aCount);
    if (!ArraysNeedIndices(aFirst, aCount)) {
        return RunDraw(s, aTraced, vertices, vertices ? uint64_t(std::max(aFirst, 0)) + vertices : 0,
                       aLast, [&] { sDrawArrays(aMode, aFirst, aCount); });
    }
    static bool sLogged, sLoggedLarge;
    if (aFirst > 0 && sEmulateDrawOffsets && !sLogged) {
        sLogged = true;
        MorphOSTraceFile(kLog, "webgl: glDrawArrays with first > 0 drawn through "
                         "UNSIGNED_INT indices (TinyGL ignores first)");
    }
    // Logged independently of first; such a draw honours first even with
    // morphos.webgl.emulate-draw-offsets false.
    if (sArraysMaxVertices && uint32_t(aCount) > sArraysMaxVertices && !sLoggedLarge) {
        sLoggedLarge = true;
        MorphOSTraceFile(kLog, "webgl: glDrawArrays of more than %u vertices drawn through "
                         "UNSIGNED_INT indices from first, also with draw offsets not emulated "
                         "(TinyGL restarts each 1020-vertex packet at vertex 0; "
                         "morphos.webgl.arrays-max-vertices)", (unsigned)sArraysMaxVertices);
    }
    uint32_t* indices = IndexCopy(s, aCount, "glDrawArrays through indices, too many indices to make");
    if (!indices) {
        return false;
    }
    for (GLsizei i = 0; i < aCount; ++i) {
        indices[i] = uint32_t(aFirst) + uint32_t(i);  // < 2^32: both are GLints
    }
    const bool drawn = DrawUintIndices(s, aTraced, aMode, aCount, indices, vertices,
                                       uint64_t(aFirst) + uint64_t(aCount), aLast);
    s.ShrinkIndexScratch();
    return drawn;
}

// TinyGL draws from vertex 0 whatever glDrawArrays' first is (error 0). A draw
// with first > 0 becomes an indexed draw of first .. first + count - 1,
// through UNSIGNED_INT indices at offset 0, up to index 65535 (sWideIndices);
// so does one of more than sArraysMaxVertices vertices (TinyGL's 1020-vertex
// packets). Moving the arrays' pointers by first vertices instead would need
// no indices, but non-zero attribute offsets into bound buffers are unmeasured
// on TinyGL.
static void GLAPIENTRY
DrawArraysMorphOS(GLenum aMode, GLint aFirst, GLsizei aCount)
{
    TracedCall traced("glDrawArrays", "%#x, %d, %d", (unsigned)aMode, (int)aFirst, (int)aCount);
    TinyGLShim* s = sShim;
    if (!s) {
        sDrawArrays(aMode, aFirst, aCount);
        return;
    }
    if (!DrawAllowed(*s, traced)) {
        return;
    }
    NoteDraw(*s);
    const uint64_t vertices = aFirst >= 0 && aCount > 0 ? uint64_t(aFirst) + uint64_t(aCount) : 0;
    // Index values above 65535, or more than 65535 indices in one draw
    // (DRAW_VBUF_2 has a 16-bit count), go out only with
    // morphos.webgl.wide-indices.
    if (ArraysNeedIndices(aFirst, aCount) && !sWideIndices &&
        (vertices > 65536 || aCount > 65535)) {
        static bool sLogged;
        if (!sLogged) {
            sLogged = true;
            MorphOSTraceFile(kLog, "webgl: glDrawArrays(first %d, count %d) refused "
                             "(GL_OUT_OF_MEMORY): its indices would pass 65535 or number more "
                             "than 65535, unmeasured on TinyGL (morphos.webgl.wide-indices)",
                             (int)aFirst, (int)aCount);
        }
        s->Defer(LOCAL_GL_OUT_OF_MEMORY);
        traced.Skipped("indices above 65535 or more than 65535");
        return;
    }
    const bool convert = vertices && s->Any16BitAttrib();
    AttribChange changes[kMaxAttribs] = {};
    if (convert && !Convert16BitAttribs(*s, vertices, changes)) {
        return;
    }
    bool held[kMaxAttribs] = {};
    if (!HoldConstants(*s, vertices, held)) {
        if (convert) {
            Restore16BitAttribs(*s, changes);
        }
        return;
    }
    // Chunks after the first start at first > 0, so they go through indices:
    // not split where those would pass 65535 or are not emulated.
    const GLsizei chunk = (vertices > 65536 && !sWideIndices) || !sEmulateDrawOffsets
                          ? aCount : ChunkSize(aMode, aCount);
    if (chunk >= aCount) {
        DrawArraysRange(*s, traced, aMode, aFirst, aCount, true);
    } else {
        for (GLsizei done = 0; done < aCount; done += chunk) {
            const GLsizei n = std::min(chunk, aCount - done);
            CallLine("  ^ chunk of %d from vertex %d", (int)n, (int)(aFirst + done));
            if (!DrawArraysRange(*s, traced, aMode, aFirst + done, n, done + n >= aCount)) {
                break;
            }
        }
    }
    ReleaseConstants(*s, held);
    if (convert) {
        Restore16BitAttribs(*s, changes);
    }
}

// Indices go to the driver as the page gave them only in the forms measured
// right on the X5000: UNSIGNED_BYTE at any offset (p2-draw #7 draws its right
// quad from byte offset 6) and UNSIGNED_INT at offset 0 (Q9). UNSIGNED_SHORT
// indices are read wrong (Q9) and UNSIGNED_INT at an offset is unmeasured
// (glDrawArrays' first is ignored, so offsets are not trusted); those are
// copied, widened to UNSIGNED_INT, and drawn from the scratch buffer.
static void GLAPIENTRY
DrawElementsMorphOS(GLenum aMode, GLsizei aCount, GLenum aType, const GLvoid* aIndices)
{
    TracedCall traced("glDrawElements", "%#x, %d, %#x, %lu", (unsigned)aMode, (int)aCount,
                      (unsigned)aType, (unsigned long)reinterpret_cast<uintptr_t>(aIndices));
    TinyGLShim* s = sShim;
    if (!s) {
        sDrawElements(aMode, aCount, aType, aIndices);
        return;
    }
    if (!DrawAllowed(*s, traced)) {
        return;
    }
    NoteDraw(*s);
    const size_t offset = reinterpret_cast<uintptr_t>(aIndices);
    Shadow* shadow = s->boundElementShadow;
    const size_t indexSize = aType == LOCAL_GL_UNSIGNED_BYTE ? 1
                           : aType == LOCAL_GL_UNSIGNED_SHORT ? 2 : 4;
    // The indices, when the CPU copy holds them (WebGL has validated the
    // range, so only a missing copy lacks them).
    const uint8_t* src = shadow && aCount > 0 &&
                         uint64_t(offset) + uint64_t(aCount) * indexSize <= shadow->size
                         ? shadow->data + offset : nullptr;
    const auto indexAt = [&](GLsizei i) -> uint32_t {
        if (indexSize == 1) {
            return src[i];
        }
        if (indexSize == 2) {
            uint16_t u16;
            memcpy(&u16, src + size_t(i) * 2, 2);  // native order
            return u16;
        }
        uint32_t u32;
        memcpy(&u32, src + size_t(i) * 4, 4);
        return u32;
    };
    // A split draw goes through index copies, one per chunk; without a CPU
    // copy of the indices it is not split.
    const GLsizei chunk = src ? ChunkSize(aMode, aCount) : aCount;
    // More than 65535 indices in one driver draw would wrap TinyGL's 16-bit
    // DRAW_VBUF_2 count; refuse unless wide-indices is enabled.
    if (!sWideIndices && std::min(chunk, aCount) > 65535) {
        static bool sLogged;
        if (!sLogged) {
            sLogged = true;
            MorphOSTraceFile(kLog, "webgl: glDrawElements(count %d) refused "
                             "(GL_INVALID_OPERATION): more than 65535 indices in one draw "
                             "(morphos.webgl.wide-indices)", (int)aCount);
        }
        s->Defer(LOCAL_GL_INVALID_OPERATION);
        traced.Skipped("more than 65535 indices");
        return;
    }
    // Static UNSIGNED_SHORT element VBO widening cache: after one draw without
    // a write, promote the full buffer once into a static UNSIGNED_INT VBO so
    // repeated draws skip CPU widening, ScratchUpload and upload-budget syncs.
    if (s->elementBuffer != 0 && aType == LOCAL_GL_UNSIGNED_SHORT && offset == 0 &&
        chunk >= aCount && src && aCount > 0 &&
        !(s->short16Mask & s->enabledMask) && !s->heldMask) {
        if (!shadow->wideDirty && shadow->wideVBO && uint32_t(aCount) <= shadow->wideCount) {
            CallLine("  ^ as glDrawElements(%#x, %d, UNSIGNED_INT, 0) from cached wide VBO %u",
                     (unsigned)aMode, (int)aCount, (unsigned)shadow->wideVBO);
            sBindBuffer(LOCAL_GL_ELEMENT_ARRAY_BUFFER, shadow->wideVBO);
            const uint64_t cachedVerts =
                std::max<uint64_t>(uint64_t(aCount),
                                   uint64_t(shadow->wideMax - shadow->wideMin) + 1);
            RunDraw(*s, traced, cachedVerts, uint64_t(shadow->wideMax) + 1, true,
                    [&] { sDrawElements(aMode, aCount, LOCAL_GL_UNSIGNED_INT, nullptr); });
            sBindBuffer(LOCAL_GL_ELEMENT_ARRAY_BUFFER, s->elementBuffer);
            return;
        }
        const size_t fullCount = shadow->size / 2;
        const size_t wideBytes = fullCount * 4;
        const size_t oldBytes = shadow->wideVBO ? size_t(shadow->wideCount) * 4 : 0;
        const size_t baseCacheBytes =
            s->wideCacheBytes >= oldBytes ? s->wideCacheBytes - oldBytes : 0;
        if (shadow->drawsSinceWrite >= 1 && fullCount > 0 &&
            uint64_t(shadow->size) * 2 <= kKeepScratchBytes &&
            wideBytes <= sMaxWideCacheBytes &&
            baseCacheBytes <= sMaxWideCacheBytes - wideBytes) {
            uint32_t* wideBuf = s->IndexScratch(fullCount);
            if (wideBuf) {
                uint32_t wMin = UINT32_MAX, wMax = 0;
                const uint8_t* raw = shadow->data;
                for (size_t i = 0; i < fullCount; ++i) {
                    uint16_t u16;
                    memcpy(&u16, raw + i * 2, 2);  // native order
                    const uint32_t index = u16;
                    wideBuf[i] = index;
                    wMin = std::min(wMin, index);
                    wMax = std::max(wMax, index);
                }
                s->DeferPending("a cached index upload");
                if (!shadow->wideVBO) {
                    sGenBuffers(1, &shadow->wideVBO);
                }
                GLenum error = LOCAL_GL_NO_ERROR;
                if (shadow->wideVBO) {
                    sBindBuffer(LOCAL_GL_ELEMENT_ARRAY_BUFFER, shadow->wideVBO);
                    Staged(uint64_t(wideBytes), [&] {
                        sBufferData(LOCAL_GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(wideBytes), wideBuf,
                                    LOCAL_GL_STATIC_DRAW);
                        error = sGetError();
                    });
                }
                if (shadow->wideVBO && error == LOCAL_GL_NO_ERROR) {
                    s->wideCacheBytes = baseCacheBytes + wideBytes;
                    shadow->wideCount = uint32_t(fullCount);
                    shadow->wideMin = wMin;
                    shadow->wideMax = wMax;
                    shadow->wideDirty = false;
                    CallLine("  ^ as glDrawElements(%#x, %d, UNSIGNED_INT, 0) promoting wide VBO %u",
                             (unsigned)aMode, (int)aCount, (unsigned)shadow->wideVBO);
                    const uint64_t cachedVerts =
                        std::max<uint64_t>(uint64_t(aCount), uint64_t(wMax - wMin) + 1);
                    RunDraw(*s, traced, cachedVerts, uint64_t(wMax) + 1, true,
                            [&] { sDrawElements(aMode, aCount, LOCAL_GL_UNSIGNED_INT, nullptr); });
                    sBindBuffer(LOCAL_GL_ELEMENT_ARRAY_BUFFER, s->elementBuffer);
                    return;
                }
                // Cache promotion is an optimization only: release and fall
                // through to the standard scratch path so a cache OOM never
                // fails a valid draw.
                DrainErrors();
                s->ReleaseWideVBO(*shadow);
                sBindBuffer(LOCAL_GL_ELEMENT_ARRAY_BUFFER, s->elementBuffer);
            }
        }
        if (shadow->drawsSinceWrite < 2) {
            ++shadow->drawsSinceWrite;
        }
    }
    const bool copyIndices = chunk < aCount || aType == LOCAL_GL_UNSIGNED_SHORT ||
                             (aType == LOCAL_GL_UNSIGNED_INT && offset != 0 && sEmulateDrawOffsets);
    uint32_t minIndex = UINT32_MAX, maxIndex = 0;
    uint32_t* wide = nullptr;
    if (src && copyIndices) {
        wide = IndexCopy(*s, aCount, "indices to copy, no memory for the 32-bit copy");
        if (!wide) {
            return;
        }
        if (indexSize == 2) {
            for (GLsizei i = 0; i < aCount; ++i) {
                uint16_t u16;
                memcpy(&u16, src + size_t(i) * 2, 2);  // native order
                const uint32_t index = u16;
                wide[i] = index;
                minIndex = std::min(minIndex, index);
                maxIndex = std::max(maxIndex, index);
            }
        } else if (indexSize == 1) {
            for (GLsizei i = 0; i < aCount; ++i) {
                const uint32_t index = src[i];
                wide[i] = index;
                minIndex = std::min(minIndex, index);
                maxIndex = std::max(maxIndex, index);
            }
        } else {
            for (GLsizei i = 0; i < aCount; ++i) {
                uint32_t u32;
                memcpy(&u32, src + size_t(i) * 4, 4);
                wide[i] = u32;
                minIndex = std::min(minIndex, u32);
                maxIndex = std::max(maxIndex, u32);
            }
        }
    } else if (src) {
        for (GLsizei i = 0; i < aCount; ++i) {
            const uint32_t index = indexAt(i);
            minIndex = std::min(minIndex, index);
            maxIndex = std::max(maxIndex, index);
        }
    }
    // For the budget: the larger of count and the draw's own index range;
    // without a CPU copy of the indices, 256 for UNSIGNED_BYTE, else 65536.
    const uint64_t vertices = aCount <= 0 ? 0
                            : std::max<uint64_t>(uint64_t(aCount),
                                                 src ? uint64_t(maxIndex - minIndex) + 1
                                                 : aType == LOCAL_GL_UNSIGNED_BYTE ? 256 : 65536);
    // Non-float arrays count from vertex 0 (DrawBytes): up to the highest index.
    const uint64_t upper = aCount <= 0 ? 0
                         : src ? uint64_t(maxIndex) + 1
                         : aType == LOCAL_GL_UNSIGNED_BYTE ? 256 : 65536;
    if (!s->elementBuffer || aCount <= 0 ||
        (!copyIndices && !s->Any16BitAttrib() && !s->AnyHeldConstant())) {
        RunDraw(*s, traced, vertices, upper, true,
                [&] { sDrawElements(aMode, aCount, aType, aIndices); });
        return;
    }
    if (!src) {
        // Without copied indices only 16-bit or held constant attributes get
        // here (see the test above), whose vertex count needs the indices.
        RefuseIndexedDraw(*s, copyIndices ? "indices to copy, no copy of the element buffer"
                                          : "16-bit or constant attributes, no copy of the "
                                            "element buffer");
        return;
    }

    AttribChange changes[kMaxAttribs] = {};
    if (s->Any16BitAttrib() && !Convert16BitAttribs(*s, uint64_t(maxIndex) + 1, changes)) {
        if (wide) {
            s->ShrinkIndexScratch();
        }
        return;
    }
    bool held[kMaxAttribs] = {};
    if (!HoldConstants(*s, uint64_t(maxIndex) + 1, held)) {
        Restore16BitAttribs(*s, changes);
        if (wide) {
            s->ShrinkIndexScratch();
        }
        return;
    }
    if (!copyIndices) {
        RunDraw(*s, traced, vertices, upper, true,
                [&] { sDrawElements(aMode, aCount, aType, aIndices); });
    } else if (wide) {
        if (chunk >= aCount) {
            DrawUintIndices(*s, traced, aMode, aCount, wide, vertices, upper, true);
        }
        for (GLsizei done = 0; chunk < aCount && done < aCount; done += chunk) {
            // A chunk is counted over its own index range.
            const GLsizei n = std::min(chunk, aCount - done);
            uint32_t least = wide[done], most = wide[done];
            for (GLsizei i = done + 1; i < done + n; ++i) {
                least = std::min(least, wide[i]);
                most = std::max(most, wide[i]);
            }
            CallLine("  ^ chunk of %d from index %d", (int)n, (int)done);
            if (!DrawUintIndices(*s, traced, aMode, n, wide + done,
                                 std::max<uint64_t>(uint64_t(n), uint64_t(most - least) + 1),
                                 uint64_t(most) + 1,
                                 done + n >= aCount)) {
                break;
            }
        }
        s->ShrinkIndexScratch();
    }
    ReleaseConstants(*s, held);
    Restore16BitAttribs(*s, changes);
}

// Every presented frame reads the backbuffer back once (BasicCanvasLayer,
// GLContext::Readback), so a glReadPixels starts a new frame for the draw
// limit; a page's own readPixels does too.
static void GLAPIENTRY
ReadPixelsMorphOS(GLint aX, GLint aY, GLsizei aWidth, GLsizei aHeight, GLenum aFormat,
                  GLenum aType, GLvoid* aPixels)
{
    TinyGLShim* s = sShim;
    CallLine("glReadPixels(%d, %d, %dx%d, %#x, %#x) fb %u, work ~%llu KiB, uploads ~%llu KiB "
             "since glFinish", (int)aX, (int)aY, (int)aWidth, (int)aHeight, (unsigned)aFormat,
             (unsigned)aType, s ? (unsigned)s->drawFB : 0u, (unsigned long long)(sUnsyncedBytes >> 10),
             (unsigned long long)(sUnsyncedUploads >> 10));
    if (s) {
        s->drawsSinceRead = 0;
    }
    if (sFinishChecks) {
        Finish("before glReadPixels (finish-checks)");
    }
    const double start = NowMs();
    Watched("glReadPixels", [&] {
        sReadPixels(aX, aY, aWidth, aHeight, aFormat, aType, aPixels);
    });
    CallLine("  ^ glReadPixels returned after %.1f ms", NowMs() - start);
    // After ~4.2 MB of draws with no glFinish on the X5000, readbacks right
    // after a clear and a draw returned 0,0,0,0, even in later processes.
    if (sTrace && s && aPixels && aWidth == 1 && aHeight == 1 && aFormat == LOCAL_GL_RGBA &&
        aType == LOCAL_GL_UNSIGNED_BYTE && s->clearNonZero && s->clearFB == s->drawFB) {
        const uint8_t* p = static_cast<const uint8_t*>(aPixels);
        static bool sLogged;
        if (!sLogged && !(p[0] | p[1] | p[2] | p[3])) {
            sLogged = true;
            MorphOSTraceFile(kLog, "webgl: driver state suspect: a 1x1 readback of fb %u returned "
                             "0,0,0,0 after a clear to %.2f,%.2f,%.2f (work ~%llu KiB, uploads "
                             "~%llu KiB since the last glFinish); unless the page drew 0,0,0,0 "
                             "there, reboot before trusting any later result", (unsigned)s->drawFB,
                             (double)s->clearedColor[0], (double)s->clearedColor[1],
                             (double)s->clearedColor[2], (unsigned long long)(sUnsyncedBytes >> 10),
                             (unsigned long long)(sUnsyncedUploads >> 10));
        }
    }
    if (aPixels && aWidth > 0 && aHeight > 0 && !gMorphOSWebGLStalled) {
        sUnsyncedBytes = 0;
    }
}

// ---------------------------------------------------------------------------
// Shaders and programs

// ANGLE writes "#extension GL_ARB_gpu_shader5 : enable" into every WebGL 1
// shader for desktop GLSL below 4.00 (TranslatorGLSL.cpp), for constant
// sampler array indexing. TinyGL has no such extension and puts a warning
// into every compile and link log (X5000 phase 2 run); the line is emptied.
// When sR500Rules || sKeepVaryings holds, a fragment shader also loses the
// varyings it never reads (StripUnreadVaryings) and, with sKeepVaryings on,
// gets the keep-alive term (KeepVaryingsLive). The driver gets one string.
static void GLAPIENTRY
ShaderSourceMorphOS(GLuint aShader, GLsizei aCount, const GLchar* const* aStrings,
                    const GLint* aLengths)
{
    if (aCount < 0 || !aStrings) {
        sShaderSource(aShader, aCount, aStrings, aLengths);   // the driver's error, if any
        return;
    }
    static const char kGpuShader5[] = "#extension GL_ARB_gpu_shader5 : enable\n";
    std::string source;
    for (GLsizei i = 0; i < aCount; ++i) {
        if (aStrings[i] && aLengths && aLengths[i] >= 0) {
            source.append(aStrings[i], size_t(aLengths[i]));
        } else if (aStrings[i]) {
            source += aStrings[i];
        }
    }
    const size_t at = source.find(kGpuShader5);
    if (at != std::string::npos) {
        source.erase(at, sizeof(kGpuShader5) - 2);   // keeps the '\n': line numbers stay
    }
    if (sShim && (sR500Rules || sKeepVaryings)) {
        const auto type = sShim->shaderType.find(aShader);
        if (type != sShim->shaderType.end() && type->second == LOCAL_GL_FRAGMENT_SHADER) {
            std::string names;
            for (const std::string& name : StripUnreadVaryings(source)) {
                names += " " + name;
            }
            if (!names.empty()) {
                MorphOSTraceFile(kLog, "webgl: fragment shader %u: unread varyings removed "
                                 "(%s):%s", (unsigned)aShader,
                                 sR500Rules ? "R500 rules" : "morphos.webgl.keep-varyings",
                                 names.c_str());
            }
            const std::string preTerm = source;
            const unsigned kept = sKeepVaryings ? KeepVaryingsLive(source) : 0;
            if (kept) {
                sShim->preTermSource[aShader] = preTerm;
                sShim->termSource[aShader] = source;
                MorphOSTraceFile(kLog, "webgl: fragment shader %u: %u varyings kept live "
                                 "(%smorphos.webgl.keep-varyings)", (unsigned)aShader, kept,
                                 sR500Rules ? "R500 rules, " : "");
            }
        }
    }
    const char* text = source.c_str();
    if (Tracing(kTraceShader)) {
        TraceText("source of shader", aShader, text);
    }
    if (sShim) {
        sShim->shaderSource[aShader] = source;   // what the driver gets: watchdog, refusal
        if (!KeptLive(source)) {
            sShim->preTermSource.erase(aShader);
            sShim->termSource.erase(aShader);
        }
    }
    const GLint length = GLint(source.size());   // a NUL inside does not cut the text
    sShaderSource(aShader, 1, &text, &length);
}

static GLuint GLAPIENTRY
CreateShaderMorphOS(GLenum aType)
{
    const GLuint shader = sCreateShader(aType);
    if (sShim && shader) {
        sShim->shaderType[shader] = aType;
        sShim->shaderSource.erase(shader);     // a name the driver gave out again
        sShim->preTermSource.erase(shader);
        sShim->termSource.erase(shader);
        sShim->deletedShaders.erase(shader);
    }
    return shader;
}

static void GLAPIENTRY
AttachShaderMorphOS(GLuint aProgram, GLuint aShader)
{
    sAttachShader(aProgram, aShader);
    if (sShim) {
        sShim->attached[aProgram].insert(aShader);
    }
}

// A deleted shader that no program has attached any more is gone in the
// driver; its text and type go too. three.js deletes both shaders right
// after linking, so without this every source stayed for the context's life.
static void
ForgetShaderIfUnused(TinyGLShim& s, GLuint aShader)
{
    if (!s.deletedShaders.count(aShader)) {
        return;
    }
    for (const auto& program : s.attached) {
        if (program.second.count(aShader)) {
            return;
        }
    }
    s.shaderSource.erase(aShader);
    s.preTermSource.erase(aShader);
    s.termSource.erase(aShader);
    s.shaderType.erase(aShader);
    s.deletedShaders.erase(aShader);
}

static void GLAPIENTRY
DetachShaderMorphOS(GLuint aProgram, GLuint aShader)
{
    sDetachShader(aProgram, aShader);
    if (sShim) {
        sShim->attached[aProgram].erase(aShader);
        ForgetShaderIfUnused(*sShim, aShader);
    }
}

static void GLAPIENTRY
DeleteShaderMorphOS(GLuint aShader)
{
    sDeleteShader(aShader);
    if (sShim && sShim->shaderType.count(aShader)) {
        sShim->deletedShaders.insert(aShader);
        ForgetShaderIfUnused(*sShim, aShader);
    }
}

// The shader of aType among a program's attached shaders whose text is
// known, by the type it was created with (a fragment shader need not write
// gl_FragColor: an empty main or a discard is legal); 0: none.
static GLuint
AttachedShader(const TinyGLShim& aShim, GLuint aProgram, GLenum aType)
{
    const auto attached = aShim.attached.find(aProgram);
    if (attached == aShim.attached.end()) {
        return 0;
    }
    for (GLuint shader : attached->second) {
        const auto type = aShim.shaderType.find(shader);
        if (type != aShim.shaderType.end() && type->second == aType &&
            aShim.shaderSource.count(shader)) {
            return shader;
        }
    }
    return 0;
}

static const std::string*
FragmentSourceOf(const TinyGLShim& aShim, GLuint aProgram)
{
    const GLuint shader = AttachedShader(aShim, aProgram, LOCAL_GL_FRAGMENT_SHADER);
    return shader ? &aShim.shaderSource.at(shader) : nullptr;
}

static const char kRefusedLog[] = "refused: known to stall this driver "
                                  "(morphos.webgl.refuse-stalled-shaders)";

// A refused program was never sent to glLinkProgram; the driver may still
// hold an earlier successful link of it, so its status and log are answered
// here.
static const std::string*
RefusedLog(GLuint aProgram)
{
    const auto refused = sShim ? sShim->refused.find(aProgram) : decltype(sShim->refused.end())();
    return sShim && refused != sShim->refused.end() ? &refused->second : nullptr;
}

static void GLAPIENTRY
GetProgramivMorphOS(GLuint aProgram, GLenum aName, GLint* aParams)
{
    const std::string* refused = RefusedLog(aProgram);
    if (refused && (aName == LOCAL_GL_LINK_STATUS || aName == LOCAL_GL_VALIDATE_STATUS ||
                    aName == LOCAL_GL_INFO_LOG_LENGTH)) {
        *aParams = aName == LOCAL_GL_INFO_LOG_LENGTH ? GLint(refused->size() + 1) : 0;
        return;
    }
    sGetProgramiv(aProgram, aName, aParams);
    // ACTIVE_UNIFORM_MAX_LENGTH is left: only a buffer size to Firefox, and
    // no WebGL getProgramParameter name.
    if (aName == LOCAL_GL_ACTIVE_UNIFORMS && sShim && sShim->hiddenUniform.count(aProgram) &&
        *aParams > 0) {
        --*aParams;
    }
}

static void GLAPIENTRY
GetActiveUniformMorphOS(GLuint aProgram, GLuint aIndex, GLsizei aSize, GLsizei* aLength,
                        GLint* aCount, GLenum* aType, GLchar* aName)
{
    const auto hidden = sShim ? sShim->hiddenUniform.find(aProgram)
                              : decltype(sShim->hiddenUniform.end())();
    if (sShim && hidden != sShim->hiddenUniform.end() && aIndex >= hidden->second &&
        aIndex != GLuint(-1)) {
        ++aIndex;                       // the page's list without kKeepUniform
    }
    sGetActiveUniform(aProgram, aIndex, aSize, aLength, aCount, aType, aName);
}

static void GLAPIENTRY
GetProgramInfoLogMorphOS(GLuint aProgram, GLsizei aSize, GLsizei* aLength, GLchar* aLog)
{
    if (const std::string* refused = RefusedLog(aProgram)) {
        const std::string& text = *refused;
        const GLsizei length = aSize > 0 ? std::min<GLsizei>(aSize - 1, GLsizei(text.size())) : 0;
        if (aLog && aSize > 0) {
            memcpy(aLog, text.data(), size_t(length));
            aLog[length] = 0;
        }
        if (aLength) {
            *aLength = length;
        }
        return;
    }
    sGetProgramInfoLog(aProgram, aSize, aLength, aLog);
}

static void GLAPIENTRY
CompileShaderMorphOS(GLuint aShader)
{
    CallLine("glCompileShader(%u)", (unsigned)aShader);
    sCompileShader(aShader);
}

static void GLAPIENTRY
FlushMorphOS()
{
    if (sFinishChecks) {
        Finish("for glFlush (finish-checks)");
        return;
    }
    CallLine("glFlush()");
    Watched("glFlush", [] { sFlush(); }, false);
}

static void GLAPIENTRY
FinishMorphOS()
{
    Finish("(gl.finish or Gecko)");
}


// kKeepUniform set to 0.0 in aProgram, the program bound. The caller
// takes the errors.
static void
SetKeepUniform(GLuint aProgram)
{
    sShim->zeroPending.erase(aProgram);
    const GLint at = sGetUniformLocation(aProgram, kKeepUniform);
    if (at >= 0) {
        sUniform1f(at, 0.0f);
    } else {
        MorphOSTraceFile(kLog, "webgl: program %u: the driver answers no location for %s; not set",
                         (unsigned)aProgram, kKeepUniform);
    }
}

// The fragment shader aShader gets its text from before or with the
// keep-alive term again, recompiled; both variants stay stored so a shared
// fragment shader can switch back for another program's link. Our errors are
// drained: the page's were taken at the link.
static void
RecompileShaderVariant(GLuint aShader, const std::string& aVariant)
{
    std::string& source = sShim->shaderSource.at(aShader);
    if (source == aVariant) {
        return;
    }
    source = aVariant;
    const char* text = source.c_str();
    const GLint length = GLint(source.size());
    if (Tracing(kTraceShader)) {
        TraceText("source of shader", aShader, text);
    }
    sShaderSource(aShader, 1, &text, &length);
    sCompileShader(aShader);
    DrainErrors();
}

static void
GiveBackPreTerm(GLuint aShader, std::map<GLuint, std::string>::iterator aPreTerm)
{
    RecompileShaderVariant(aShader, aPreTerm->second);
}

// After a link of a program whose fragment shader carries the keep-alive
// term. Linked: kKeepUniform set to 0.0 now if the program is the one bound
// (its next draws use the new executable), else at its next bind
// (UseProgramMorphOS); no program is switched here, as a bound program
// whose relink failed cannot be bound again. Its index in the driver's list
// of active uniforms is kept, so the page is answered without it. Firefox
// lists every name the driver answers, one the validator does not know under
// the driver's own name (WebGLProgram.cpp QueryProgramInfo: "Validator likely
// missing"). TinyGL lists none; Firefox's declared-uniform stand-in then lists
// only ANGLE's names, and nothing is hidden. Not linked: one log line with the
// driver's log. The caller has taken the driver's pending errors; ours are
// dropped. Returns true when the fragment shader got its text without the term
// back (GiveBackPreTerm): the caller links once more (e.g. for a varying the
// vertex shader declares but never writes).
static bool
KeepTermLinked(GLuint aProgram)
{
    GLint linked = 0;
    sGetProgramiv(aProgram, LOCAL_GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[256] = { 0 };
        sGetProgramInfoLog(aProgram, sizeof(log) - 1, nullptr, log);
        for (char& c : log) {
            c = c == '\n' || c == '\r' ? ' ' : c;
        }
        const GLuint fs = AttachedShader(*sShim, aProgram, LOCAL_GL_FRAGMENT_SHADER);
        const auto preTerm = sShim->preTermSource.find(fs);
        const bool retry = preTerm != sShim->preTermSource.end();
        MorphOSTraceFile(kLog, "webgl: link of program %u with the keep-alive term failed: %s%s",
                         (unsigned)aProgram, log,
                         retry ? "; relinked without the keep-alive term" : "");
        if (retry) {
            GiveBackPreTerm(fs, preTerm);
            return true;
        }
    } else {
        GLint current = GLint(sShim->program);   // kept if the driver does not answer
        sGetIntegerv(LOCAL_GL_CURRENT_PROGRAM, &current);
        if (GLuint(current) == aProgram) {
            SetKeepUniform(aProgram);
        } else {
            sShim->zeroPending.insert(aProgram);
        }
        GLint count = 0;
        sGetProgramiv(aProgram, LOCAL_GL_ACTIVE_UNIFORMS, &count);
        for (GLint i = 0; i < count; ++i) {
            char name[sizeof(kKeepUniform) + 1] = { 0 };
            GLsizei length = 0;
            GLint size = 0;
            GLenum type = 0;
            sGetActiveUniform(aProgram, GLuint(i), sizeof(name), &length, &size, &type, name);
            if (length == GLsizei(sizeof(kKeepUniform) - 1) && !strcmp(name, kKeepUniform)) {
                sShim->hiddenUniform[aProgram] = GLuint(i);
                break;
            }
        }
    }
    DrainErrors();
    return false;
}

// Driver errors of a link are consumed and logged (glLinkProgram raises no GL
// error on a shader compiler/linker failure in OpenGL ES 2.0 / WebGL 1.0, and
// TinyGL's GL_INVALID_OPERATION must not leak to the page or later draws), and
// a relinked program gets its draws back.
static void
LinkProgram(GLuint aProgram, bool aRetry = false)
{
    unsigned inputs = 0;
    bool fixed = false;   // over the varying limit, linked because TinyGLR500Fix runs
    bool kept = false;    // its fragment shader carries the keep-alive term
    std::shared_ptr<const Fragment> linked;
    if (sShim) {
        sShim->DeferPending("glLinkProgram");
        // If the term reads a varying the vertex shader does not declare,
        // recompile the fragment shader without the term; if a shared fragment
        // shader was given back for another program, restore its term text when
        // this program's vertex shader declares all of them.
        const GLuint fs = AttachedShader(*sShim, aProgram, LOCAL_GL_FRAGMENT_SHADER);
        const auto preTerm = sShim->preTermSource.find(fs);
        if (!aRetry && fs && preTerm != sShim->preTermSource.end()) {
            const GLuint vs = AttachedShader(*sShim, aProgram, LOCAL_GL_VERTEX_SHADER);
            const std::string missing =
                UndeclaredInVertex(preTerm->second, vs ? &sShim->shaderSource.at(vs) : nullptr);
            if (!missing.empty()) {
                MorphOSTraceFile(kLog, "webgl: program %u: vertex shader %u declares no%s; "
                                 "fragment shader %u recompiled without the keep-alive term",
                                 (unsigned)aProgram, (unsigned)vs, missing.c_str(), (unsigned)fs);
                GiveBackPreTerm(fs, preTerm);
            } else {
                const auto term = sShim->termSource.find(fs);
                if (term != sShim->termSource.end()) {
                    RecompileShaderVariant(fs, term->second);
                }
            }
        }
        const std::string* fragment = FragmentSourceOf(*sShim, aProgram);
        if (fragment) {
            linked = std::make_shared<const Fragment>(Fragment{ *fragment, ShaderHash(*fragment) });
            inputs = InterpolatedInputs(*fragment);
            kept = KeptLive(*fragment);
        }
        sShim->refused.erase(aProgram);
        sShim->hiddenUniform.erase(aProgram);
        sShim->zeroPending.erase(aProgram);
        if (fragment && sRefuseStalledShaders && KnownToStall(*fragment)) {
            sShim->refused[aProgram] = kRefusedLog;
            sShim->drawErrors.erase(aProgram);
            MorphOSTraceFile(kLog, "webgl: link of program %u refused: its fragment shader "
                             "(hash %016llx) is known to stall this driver", (unsigned)aProgram,
                             (unsigned long long)linked->hash);
            return;
        }
        // The keep-alive term matches the rasterizer block to the vertex
        // outputs, as TinyGLR500Fix does: no refusal.
        const bool over = fragment && sR500Rules && sMaxArithVaryings > 0 &&
                          inputs > unsigned(sMaxArithVaryings) && !kept;
        fixed = over && sTrustR500Fix && MorphOSTinyGLR500FixActive();
        if (over && !fixed) {
            char text[160];
            snprintf(text, sizeof(text), "refused: this graphics driver cannot run a fragment "
                     "shader that reads %u interpolated inputs "
                     "(morphos.webgl.max-arith-varyings)", inputs);
            sShim->refused[aProgram] = text;
            sShim->drawErrors.erase(aProgram);
            MorphOSTraceFile(kLog, "webgl: link of program %u refused: its fragment shader "
                             "(hash %016llx) reads %u interpolated inputs, more than "
                             "morphos.webgl.max-arith-varyings %d", (unsigned)aProgram,
                             (unsigned long long)linked->hash, inputs, (int)sMaxArithVaryings);
            return;
        }
    }
    sLinkProgram(aProgram);
    if (!sShim) {
        return;
    }
    const GLenum error = sGetError();
    if (error != LOCAL_GL_NO_ERROR) {
        DrainErrors();
    }
    // The page sees the status and log of the last link only, and no driver
    // link error (WebGL validates the program handle before glLinkProgram).
    if (kept && KeepTermLinked(aProgram)) {
        LinkProgram(aProgram, true);   // no term now: no second retry
        return;
    }
    if (error != LOCAL_GL_NO_ERROR) {
        MorphOSTraceFile(kLog, "webgl: driver error %#x from glLinkProgram(%u)",
                         (unsigned)error, (unsigned)aProgram);
    }
    if (!sShim->drawErrors.empty()) {
        sShim->drawErrors.erase(aProgram);
    }
    GLint linkStatus = 0;
    sGetProgramiv(aProgram, LOCAL_GL_LINK_STATUS, &linkStatus);
    if (linkStatus) {
        sShim->linkedFragment[aProgram] = linked;
        if (aProgram == sShim->program) {
            sShim->currentFragment = linked;
            sShim->currentFragmentNoted = false;
        }
    }
    if (!sTrace) {
        DrainErrors();
        return;
    }
    char log[1024] = { 0 };
    sGetProgramInfoLog(aProgram, sizeof(log) - 1, nullptr, log);
    DrainErrors();
    if (Tracing(kTraceLink)) {
        MorphOSTraceFile(kLog, "webgl-trace: link program %u: %s (reads %u "
                         "interpolated inputs%s)", (unsigned)aProgram,
                         linkStatus ? "linked" : "NOT linked", inputs,
                         kept ? "; varyings kept live" : fixed ? "; TinyGLR500Fix active" : "");
        if (log[0]) {
            TraceText("link log of program", aProgram, log);
        }
    }
}

static void GLAPIENTRY
LinkProgramMorphOS(GLuint aProgram)
{
    CallLine("glLinkProgram(%u)", (unsigned)aProgram);
    LinkProgram(aProgram);
}

static void GLAPIENTRY
UseProgramMorphOS(GLuint aProgram)
{
    CallLine("glUseProgram(%u)", (unsigned)aProgram);
    sUseProgram(aProgram);
    if (sShim) {
        if (aProgram != sShim->program) {
            sShim->program = aProgram;
            sShim->currentFragmentNoted = false;
            const auto linked = sShim->linkedFragment.find(aProgram);
            sShim->currentFragment =
                linked != sShim->linkedFragment.end() ? linked->second : nullptr;
        }
        if (!sShim->zeroPending.empty() && sShim->zeroPending.count(aProgram)) {
            // linked with the term since its last bind
            sShim->DeferPending("the keep-alive uniform");   // the page's, this bind's included
            SetKeepUniform(aProgram);
            DrainErrors();
        }
    }
}

static void GLAPIENTRY
DeleteProgramMorphOS(GLuint aProgram)
{
    CallLine("glDeleteProgram(%u)", (unsigned)aProgram);
    sDeleteProgram(aProgram);
    if (sShim) {
        if (!sShim->drawErrors.empty()) {
            sShim->drawErrors.erase(aProgram);
        }
        const auto attached = sShim->attached.find(aProgram);
        if (attached != sShim->attached.end()) {
            const std::set<GLuint> shaders = attached->second;
            sShim->attached.erase(attached);
            for (GLuint shader : shaders) {
                ForgetShaderIfUnused(*sShim, shader);
            }
        }
        sShim->linkedFragment.erase(aProgram);
        sShim->refused.erase(aProgram);
        sShim->hiddenUniform.erase(aProgram);
        if (!sShim->zeroPending.empty()) {
            sShim->zeroPending.erase(aProgram);
        }
    }
}

// ---------------------------------------------------------------------------

class GLContextMorphOS final : public GLContext
{
public:
    MOZ_DECLARE_REFCOUNTED_VIRTUAL_TYPENAME(GLContextMorphOS, override)

    GLContextMorphOS(CreateContextFlags aFlags, MorphOSTinyGL* aTinyGL)
      : GLContext(aFlags, SurfaceCaps::Any(), nullptr, true)
      , mTinyGL(aTinyGL)
    {
        SetProfileVersion(ContextProfile::OpenGLCompatibility, 120);
    }

    ~GLContextMorphOS() override
    {
        if (gMorphOSWebGLStalled) {
            if (sCurrentContext == this) {
                sCurrentContext = nullptr;
            }
            // After a stall nothing goes to the driver, not even the
            // context's release: the TinyGL context and its BitMap are left
            // to the cold start the machine needs anyway.
            StopCalls();
            MarkDestroyed();
            if (sShim == &mShim) {
                sShim = nullptr;
                sShimGL = nullptr;
            }
            return;
        }
        if (MakeCurrent()) {
            for (auto& entry : mShim.buffers) {
                mShim.ReleaseWideVBO(entry.second);
            }
            GLuint scratch[] = { mShim.scratchVertices, mShim.scratchIndices,
                                 mShim.scratchConstants, mShim.blitVBO };
            sDeleteBuffers(4, scratch);
            mShim.blitVBO = 0;
            if (mShim.blitProg) {
                sDeleteProgram(mShim.blitProg);
                mShim.blitProg = 0;
            }
        }
        // Frees the screen buffer's GL objects with this context current.
        MarkDestroyed();
        if (sCurrentContext == this) {
            sCurrentContext = nullptr;
        }
        const bool current = sShim == &mShim;
        if (current) {
            sShim = nullptr;
            sShimGL = nullptr;
        }
        MorphOSTinyGLDestroy(mTinyGL);
        if (current) {
            // The counted work was this context's, and the shim's
            // ReleaseContext has finished it.
            sUnsyncedBytes = 0;
            sUnsyncedUploads = 0;
        }
    }

    GLContextType GetContextType() const override { return GLContextType::MorphOS; }

    bool Init() override
    {
        return SetupLookupFunction() && InitWithPrefix("gl", true);
    }

    bool SetupLookupFunction() override;

    bool MakeCurrentImpl(bool aForce) override
    {
        if (gMorphOSWebGLStalled) {
            StopCalls();
            return false;
        }
        if (!aForce && sCurrentContext == this && sShim == &mShim &&
            MorphOSTinyGLIsCurrent(mTinyGL)) {
            return true;
        }
        // A pointer store: the driver reads the slot at every call.
        // Keep the previous sCurrentContext intact while MakeShimCurrent
        // drains/syncs the outgoing context; set sCurrentContext only on success.
        if (!MakeShimCurrent(mTinyGL, &mShim)) {
            if (gMorphOSWebGLStalled) {
                StopCalls();
            }
            return false;
        }
        sCurrentContext = this;
        if (gMorphOSWebGLStalled) {
            StopCalls();
            return false;
        }
        return true;
    }

    // After a stall: every GL entry point of this context, wrapped or not,
    // becomes NoSymbolCall, so nothing of Gecko's reaches the driver through
    // it again (teardown included). GLContextSymbols is function pointers
    // only, some six hundred of them, so they are not listed by type as the
    // layer's own are (StopDriverCalls): one function answering 0 stands in
    // for all, called through the members' own types. The arguments are
    // dropped, which the PowerPC SysV convention allows (the caller owns
    // them); out-parameters stay as the caller initialised them.
    static uintptr_t GLAPIENTRY NoSymbolCall() { return 0; }
    void StopCalls()
    {
        static_assert(sizeof(GLContextSymbols) % sizeof(PRFuncPtr) == 0,
                      "GLContextSymbols holds function pointers only");
        PRFuncPtr* entry = reinterpret_cast<PRFuncPtr*>(&mSymbols);
        for (size_t i = 0; i < sizeof(GLContextSymbols) / sizeof(PRFuncPtr); ++i) {
            entry[i] = reinterpret_cast<PRFuncPtr>(NoSymbolCall);
        }
    }

    // The context made current last: the one a stall is detected in.
    static GLContextMorphOS* sCurrentContext;

    bool IsCurrent() override
    {
        // Never current after a stall: MakeCurrent then comes to
        // MakeCurrentImpl, which cuts this context off.
        return !gMorphOSWebGLStalled && sShim == &mShim && MorphOSTinyGLIsCurrent(mTinyGL);
    }

    bool SupportsRobustness() const override { return false; }

    void GetWSIInfo(nsCString* const out) const override
    {
        out->AppendLiteral("TinyGL BitMap context (MorphOS)");
    }

private:
    MorphOSTinyGL* const mTinyGL;
    TinyGLShim mShim;
};

GLContextMorphOS* GLContextMorphOS::sCurrentContext;

static double
MonotonicMs()
{
    static const TimeStamp sStart = TimeStamp::Now();
    return (TimeStamp::Now() - sStart).ToMilliseconds();
}

// The stalling fragment shaders' hashes, one hex number a line, in the
// profile. Found once, at the first context, so a stall only appends.
static char sStalledShadersPath[512];   // plain storage: no static constructor

} // namespace gl
} // namespace mozilla

// dom/canvas/WebGLContext.cpp: loses every WebGL context, from a runnable.
extern "C" void MorphOSWebGLDriverStalled();

namespace mozilla {
namespace gl {

static void
OnStall(uint64_t aHash)
{
    // The hash first: the machine may not get much further.
    if (aHash && sRefuseStalledShaders && sStalledShadersPath[0]) {
        if (FILE* file = fopen(sStalledShadersPath, "a")) {
            fprintf(file, "%016llx\n", (unsigned long long)aHash);
            fclose(file);
        }
    }
    if (GLContextMorphOS::sCurrentContext) {
        GLContextMorphOS::sCurrentContext->StopCalls();
    }
    MorphOSWebGLDriverStalled();
}

static void
LoadStalledShaders()
{
    nsCOMPtr<nsIFile> file;
    nsAutoCString path;
    if (NS_FAILED(NS_GetSpecialDirectory(NS_APP_USER_PROFILE_50_DIR, getter_AddRefs(file))) ||
        NS_FAILED(file->AppendNative(NS_LITERAL_CSTRING("webgl-stalled-shaders.txt"))) ||
        NS_FAILED(file->GetNativePath(path)) || path.Length() >= sizeof(sStalledShadersPath)) {
        return;
    }
    memcpy(sStalledShadersPath, path.get(), path.Length() + 1);
    if (FILE* in = fopen(sStalledShadersPath, "r")) {
        unsigned long long hash;
        // ponytail: no cap on the file; one line per cold start, by hand
        // deletable. Cap it if it ever grows.
        while (fscanf(in, "%llx", &hash) == 1) {
            ++StallingShaders()[uint64_t(hash)];
        }
        fclose(in);
    }
}

static PRFuncPtr GLAPIENTRY
LookupTinyGL(const char* aName)
{
    void* real = MorphOSTinyGLLookup(aName);
    if (!real) {
        return nullptr;
    }
    struct Wrap {
        const char* name;
        PRFuncPtr wrapper;
    };
#define WRAP(name, wrapper) { name, reinterpret_cast<PRFuncPtr>(wrapper) }
    // Every real entry point behind these was resolved by ProbeDriverOnce.
    static const Wrap kWraps[] = {
        WRAP("glGetError", GetErrorMorphOS),
        WRAP("glGetIntegerv", GetIntegervMorphOS),
        WRAP("glGetFloatv", GetFloatvMorphOS),
        WRAP("glGetBooleanv", GetBooleanvMorphOS),
        WRAP("glGetString", GetStringMorphOS),
        WRAP("glEnable", EnableMorphOS),
        WRAP("glDisable", DisableMorphOS),
        WRAP("glIsEnabled", IsEnabledMorphOS),
        WRAP("glFrontFace", FrontFaceMorphOS),
        WRAP("glScissor", ScissorMorphOS),
        WRAP("glBindFramebuffer", BindFramebufferMorphOS),
        WRAP("glBindFramebufferEXT", BindFramebufferMorphOS),
        WRAP("glFramebufferTexture2D", FramebufferTexture2DMorphOS),
        WRAP("glFramebufferTexture2DEXT", FramebufferTexture2DMorphOS),
        WRAP("glCheckFramebufferStatus", CheckFramebufferStatusMorphOS),
        WRAP("glCheckFramebufferStatusEXT", CheckFramebufferStatusMorphOS),
        WRAP("glFramebufferRenderbuffer", FramebufferRenderbufferMorphOS),
        WRAP("glFramebufferRenderbufferEXT", FramebufferRenderbufferMorphOS),
        WRAP("glBindRenderbuffer", BindRenderbufferMorphOS),
        WRAP("glBindRenderbufferEXT", BindRenderbufferMorphOS),
        WRAP("glRenderbufferStorage", RenderbufferStorageMorphOS),
        WRAP("glRenderbufferStorageEXT", RenderbufferStorageMorphOS),
        WRAP("glActiveTexture", ActiveTextureMorphOS),
        WRAP("glActiveTextureARB", ActiveTextureMorphOS),
        WRAP("glBindTexture", BindTextureMorphOS),
        WRAP("glPixelStorei", PixelStoreiMorphOS),
        WRAP("glTexImage2D", TexImage2DMorphOS),
        WRAP("glCopyTexImage2D", CopyTexImage2DMorphOS),
        WRAP("glGenerateMipmap", GenerateMipmapMorphOS),
        WRAP("glTexParameteri", TexParameteriMorphOS),
        WRAP("glTexParameterf", TexParameterfMorphOS),
        WRAP("glGenerateMipmapEXT", GenerateMipmapMorphOS),
        WRAP("glBindBuffer", BindBufferMorphOS),
        WRAP("glBindBufferARB", BindBufferMorphOS),
        WRAP("glBufferData", BufferDataMorphOS),
        WRAP("glBufferSubData", BufferSubDataMorphOS),
        WRAP("glDeleteBuffers", DeleteBuffersMorphOS),
        WRAP("glDeleteFramebuffers", DeleteFramebuffersMorphOS),
        WRAP("glDeleteFramebuffersEXT", DeleteFramebuffersMorphOS),
        WRAP("glDeleteTextures", DeleteTexturesMorphOS),
        WRAP("glDeleteRenderbuffers", DeleteRenderbuffersMorphOS),
        WRAP("glDeleteRenderbuffersEXT", DeleteRenderbuffersMorphOS),
        WRAP("glDeleteBuffersARB", DeleteBuffersMorphOS),
        WRAP("glVertexAttribPointer", VertexAttribPointerMorphOS),
        WRAP("glEnableVertexAttribArray", EnableVertexAttribArrayMorphOS),
        WRAP("glEnableVertexAttribArrayARB", EnableVertexAttribArrayMorphOS),
        WRAP("glDisableVertexAttribArray", DisableVertexAttribArrayMorphOS),
        WRAP("glDisableVertexAttribArrayARB", DisableVertexAttribArrayMorphOS),
        WRAP("glVertexAttrib4f", VertexAttrib4fMorphOS),
        WRAP("glGetVertexAttribiv", GetVertexAttribivMorphOS),
        WRAP("glGetVertexAttribivARB", GetVertexAttribivMorphOS),
        WRAP("glGetVertexAttribfv", GetVertexAttribfvMorphOS),
        WRAP("glGetVertexAttribfvARB", GetVertexAttribfvMorphOS),
        WRAP("glGetVertexAttribPointerv", GetVertexAttribPointervMorphOS),
        WRAP("glDrawArrays", DrawArraysMorphOS),
        WRAP("glDrawElements", DrawElementsMorphOS),
        WRAP("glClear", ClearMorphOS),
        WRAP("glClearColor", ClearColorMorphOS),
        WRAP("glColorMask", ColorMaskMorphOS),
        WRAP("glStencilMaskSeparate", StencilMaskSeparateMorphOS),
        WRAP("glStencilFuncSeparate", StencilFuncSeparateMorphOS),
        WRAP("glStencilOpSeparate", StencilOpSeparateMorphOS),
        WRAP("glViewport", ViewportMorphOS),
        WRAP("glShaderSource", ShaderSourceMorphOS),
        WRAP("glShaderSourceARB", ShaderSourceMorphOS),
        WRAP("glCreateShader", CreateShaderMorphOS),
        WRAP("glCreateShaderObjectARB", CreateShaderMorphOS),
        WRAP("glAttachShader", AttachShaderMorphOS),
        WRAP("glAttachObjectARB", AttachShaderMorphOS),
        WRAP("glDetachShader", DetachShaderMorphOS),
        WRAP("glDetachObjectARB", DetachShaderMorphOS),
        WRAP("glDeleteShader", DeleteShaderMorphOS),
        WRAP("glGetProgramiv", GetProgramivMorphOS),
        WRAP("glGetProgramivARB", GetProgramivMorphOS),
        WRAP("glGetProgramInfoLog", GetProgramInfoLogMorphOS),
        WRAP("glGetProgramInfoLogARB", GetProgramInfoLogMorphOS),
        WRAP("glGetActiveUniform", GetActiveUniformMorphOS),
        WRAP("glGetActiveUniformARB", GetActiveUniformMorphOS),
        WRAP("glLinkProgram", LinkProgramMorphOS),
        WRAP("glLinkProgramARB", LinkProgramMorphOS),
        WRAP("glUseProgram", UseProgramMorphOS),
        WRAP("glUseProgramObjectARB", UseProgramMorphOS),
        WRAP("glDeleteProgram", DeleteProgramMorphOS),
        WRAP("glReadPixels", ReadPixelsMorphOS),
        WRAP("glTexSubImage2D", TexSubImage2DMorphOS),
        WRAP("glCopyTexSubImage2D", CopyTexSubImage2DMorphOS),
        WRAP("glCompressedTexImage2D", CompressedTexImage2DMorphOS),
        WRAP("glCompressedTexSubImage2D", CompressedTexSubImage2DMorphOS),
        WRAP("glCompileShader", CompileShaderMorphOS),
        WRAP("glCompileShaderARB", CompileShaderMorphOS),
        WRAP("glFlush", FlushMorphOS),
        WRAP("glFinish", FinishMorphOS),
    };
    for (const Wrap& wrap : kWraps) {
        if (!strcmp(aName, wrap.name)) {
            return wrap.wrapper;
        }
    }
    if (sCallTrace >= 2) {
        static const Wrap kUniformWraps[] = {
#define UNIFORM_WRAP(Name, Params, Args) WRAP("gl" #Name, Name##MorphOS),
            UNIFORM_WRAPPERS(UNIFORM_WRAP)
#undef UNIFORM_WRAP
        };
        for (const Wrap& wrap : kUniformWraps) {
            if (!strcmp(aName, wrap.name)) {
                return wrap.wrapper;
            }
        }
    }
#undef WRAP
    return reinterpret_cast<PRFuncPtr>(real);
}

bool
GLContextMorphOS::SetupLookupFunction()
{
    mLookupFunc = LookupTinyGL;
    return true;
}

// ---------------------------------------------------------------------------
// Provider

static void
Refuse(nsACString* const aFailureId, const char* aId, const char* aReason)
{
    aFailureId->AssignASCII(aId);
    static const char* sLastReason;  // a repeat of the same reason is not logged
    if (aReason != sLastReason) {
        sLastReason = aReason;
        MorphOSTraceFile(kLog, "webgl: off: %s (%s)", aReason, aId);
    }
}

// Release builds skip the shutdown cycle collection, so a WebGL context alive
// at quit (page in front or in the back/forward cache) is never destroyed,
// and on MorphOS its TinyGL context, BitMap and library open stay until
// reboot. This releases them when the process ends, from atexit: libnix runs
// atexit handlers before it closes its libraries and frees memory, and after
// all of XPCOM shutdown. Not from GLContextProviderMorphOS::Shutdown():
// gfxPlatform::Shutdown runs before xpcModuleDtor (nsLayoutModule.cpp,
// LayoutModuleDtor), whose final GC can still destroy WebGL contexts, and
// their teardown (WebGLContext::DestroyResourcesAndContext) calls GL through
// these contexts; with the driver context gone that would reach TinyGL with
// no context.
static void
ReleaseAtExit()
{
    if (gMorphOSWebGLStalled) {
        MorphOSTraceFile(kLog, "webgl: the driver stalled in this run: nothing released at exit");
        return;
    }
    const int released = MorphOSTinyGLShutdown();
    MorphOSTraceFile(kLog, "webgl: %d live handles at exit, released", released);
}

already_AddRefed<GLContext>
GLContextProviderMorphOS::CreateHeadless(CreateContextFlags aFlags,
                                         nsACString* const aFailureId)
{
    // TinyGL contexts belong to the creating task, the one that paints; prefs
    // are read on the main thread only.
    if (!NS_IsMainThread()) {
        Refuse(aFailureId, "FEATURE_FAILURE_MORPHOS_THREAD", "not the main thread");
        return nullptr;
    }
    // Read at every creation, so the switch applies without a restart. Off
    // leaves no trace: no log line and no file, as in a build without WebGL.
    if (!Preferences::GetBool("morphos.webgl.enabled", false)) {
        aFailureId->AssignLiteral("FEATURE_FAILURE_MORPHOS_WEBGL_PREF");
        return nullptr;
    }
    if (gMorphOSWebGLStalled) {
        Refuse(aFailureId, "FEATURE_FAILURE_MORPHOS_STALLED",
               "the driver stalled earlier in this run (see the STALL line)");
        return nullptr;
    }

    static const bool sTraceRead = [] {
        // An int since p4 (0 off, 1 draw-path trace, 2 also a line before each
        // GPU call, 3 also a 20 ms pause after it). A bool value from an older
        // profile is refused when the profile loads (the default is an int),
        // so it reads as 0; the line below says what was read.
        const int32_t level = Preferences::GetInt("morphos.webgl.trace", 0);
        sTrace = level >= 1;
        sCallTrace = level >= 2 ? level : 0;
        sMaxDrawsPerFrame = std::max(0, Preferences::GetInt("morphos.webgl.max-draws-per-frame", 0));
        sEmulateDrawOffsets = Preferences::GetBool("morphos.webgl.emulate-draw-offsets", true);
        sFinishChecks = Preferences::GetBool("morphos.webgl.finish-checks", false);
        sWideIndices = Preferences::GetBool("morphos.webgl.wide-indices", false);
        sVertexBudget = uint64_t(std::min(std::max(0, Preferences::GetInt(
            "morphos.webgl.vertex-budget-kb", 2048)), kMaxVertexBudgetKiB)) << 10;
        sUploadBudget = uint64_t(std::min(std::max(0, Preferences::GetInt(
            "morphos.webgl.upload-budget-kb", 512)), kMaxUploadBudgetKiB)) << 10;
        const unsigned long vramMiB = MorphOSTinyGLVramMiB();
        sMaxWideCacheBytes =
            (vramMiB >= 1 && vramMiB <= 32) ? (size_t(1) << 20) :
            (vramMiB >= 33 && vramMiB <= 64) ? (size_t(2) << 20) :
            (vramMiB >= 65 && vramMiB <= 128) ? (size_t(4) << 20) :
            (size_t(8) << 20);
        sMaxVerticesPerDraw =
            uint32_t(std::max(0, Preferences::GetInt("morphos.webgl.max-vertices-per-draw", 0)));
        sArraysMaxVertices =
            uint32_t(std::max(0, Preferences::GetInt("morphos.webgl.arrays-max-vertices", 1020)));
        sStallMs = std::max(0, Preferences::GetInt("morphos.webgl.stall-ms", 1000));
        sRefuseStalledShaders = Preferences::GetBool("morphos.webgl.refuse-stalled-shaders", true);
        sOnStall = OnStall;
        if (sRefuseStalledShaders) {
            LoadStalledShaders();
        }
        unsigned refused = 0;
        for (const auto& shader : StallingShaders()) {
            refused += shader.second >= kStalledRunsToRefuse;
        }
        MorphOSTraceFile(kLog, "webgl: stall limit %d ms (0: off), stalling shaders %s: %u in "
                         "the profile, %u of them stalled in %u runs or more", sStallMs,
                         sRefuseStalledShaders ? "refused at link" : "NOT refused",
                         (unsigned)StallingShaders().size(), refused, kStalledRunsToRefuse);
        sMaxArithVaryings = std::max(0, Preferences::GetInt("morphos.webgl.max-arith-varyings", 1));
        const nsAdoptingCString r500 = Preferences::GetCString("morphos.webgl.r500-rules");
        const char* r500Pref = r500.IsEmpty() ? "auto" : r500.get();
        unsigned long vendor = 0, product = 0;
        MorphOSTinyGLBoardID(&vendor, &product);
        sR500Rules = R500Rules(r500Pref, vendor, product);
        sTrustR500Fix = Preferences::GetBool("morphos.webgl.trust-r500fix", true);
        sKeepVaryings = Preferences::GetBool("morphos.webgl.keep-varyings", true);
        MorphOSTraceFile(kLog, "webgl: R500 rules %s (morphos.webgl.r500-rules %s, board "
                         "%04lx:%04lx): a fragment shader reading more than %d "
                         "interpolated inputs is %s (morphos.webgl.max-arith-varyings, 0: off); "
                         "unread fragment varyings %s; declared varyings %s "
                         "(morphos.webgl.keep-varyings %s); TinyGLR500Fix %s, %s while it runs "
                         "(morphos.webgl.trust-r500fix)", sR500Rules ? "on" : "off", r500Pref,
                         vendor, product, (int)sMaxArithVaryings,
                         sR500Rules && sMaxArithVaryings ? "refused at link" : "linked",
                         (sR500Rules || sKeepVaryings) ? "removed" : "kept",
                         sKeepVaryings ? (sR500Rules ? "kept live, those programs linked"
                                                     : "kept live")
                                       : "not kept live",
                         sKeepVaryings ? "on" : "off",
                         MorphOSTinyGLR500FixActive() ? "present" : "absent",
                         sTrustR500Fix ? "linked" : "still refused");
        const nsAdoptingCString sync = Preferences::GetCString("morphos.webgl.budget-sync");
        bool syncKnown = sync.IsEmpty();   // not set: the default, finish
        for (size_t i = 0; i < MOZ_ARRAY_LENGTH(kBudgetSyncNames); ++i) {
            if (sync.EqualsASCII(kBudgetSyncNames[i])) {
                sBudgetSync = BudgetSync(i);
                syncKnown = true;
            }
        }
        MorphOSTraceFile(kLog, "webgl: trace level %d, draw limit %d per frame (0: none)%s%s%s, "
                         "vertex budget %llu KiB, upload budget %llu KiB, max vertices per draw "
                         "%u (0: off), arrays max vertices %u (0: off), budget sync %s%s", (int)level,
                         sMaxDrawsPerFrame,
                         sEmulateDrawOffsets ? "" : ", draw offsets NOT emulated",
                         sFinishChecks ? ", glFinish before readbacks and for glFlush" : "",
                         sWideIndices ? ", index values above 65535 allowed" : "",
                         (unsigned long long)(sVertexBudget >> 10),
                         (unsigned long long)(sUploadBudget >> 10), (unsigned)sMaxVerticesPerDraw,
                         (unsigned)sArraysMaxVertices, kBudgetSyncNames[size_t(sBudgetSync)],
                         syncKnown ? "" : " (morphos.webgl.budget-sync not known)");
        return true;
    }();
    (void)sTraceRead;

    // Before the first create: that opens the library.
    static const bool sAtExit = atexit(ReleaseAtExit) == 0;
    (void)sAtExit;
    const char* failure = nullptr;
    MorphOSTinyGL* tinyGL = MorphOSTinyGLCreate(MaxDrawingBufferSide(), &failure);
    if (!tinyGL) {
        Refuse(aFailureId, "FEATURE_FAILURE_MORPHOS_TINYGL", failure);
        return nullptr;
    }
    if (!ProbeDriverOnce(tinyGL)) {
        MorphOSTinyGLDestroy(tinyGL);
        Refuse(aFailureId, "FEATURE_FAILURE_MORPHOS_TINYGL", "an entry point is missing");
        return nullptr;
    }

    RefPtr<GLContextMorphOS> gl = new GLContextMorphOS(aFlags, tinyGL);
    if (!gl->Init()) {
        Refuse(aFailureId, "FEATURE_FAILURE_MORPHOS_INIT",
               "GLContext::InitWithPrefix failed (a core GL name is missing?)");
        return nullptr;
    }
    if (sInvertFrontFace && gl->MakeCurrent()) {
        FrontFaceMorphOS(LOCAL_GL_CCW);  // GL's initial state, as the page sees it
    }
    static bool sLoggedOn;
    if (!sLoggedOn) {
        sLoggedOn = true;
        MorphOSTraceFile(kLog, "webgl: on: GL %u GLSL %u renderer \"%.120s\" drawing buffers <= %d",
                         gl->Version(), gl->ShadingLanguageVersion(),
                         (const char*)gl->fGetString(LOCAL_GL_RENDERER),
                         (int)MaxDrawingBufferSide());
    }
    return gl.forget();
}

already_AddRefed<GLContext>
GLContextProviderMorphOS::CreateOffscreen(const gfx::IntSize& aSize,
                                          const SurfaceCaps& aMinCaps,
                                          CreateContextFlags aFlags,
                                          nsACString* const aFailureId)
{
    // Not the main thread (a worker's OffscreenCanvas, which needs
    // gfx.offscreencanvas.enabled): refused without a line, since the pref
    // cannot be read here and "off" must not write the log.
    if (!NS_IsMainThread()) {
        aFailureId->AssignLiteral("FEATURE_FAILURE_MORPHOS_THREAD");
        return nullptr;
    }
    // Off: nothing below runs and nothing is logged (CreateHeadless, which
    // also refuses, is not reached; it has the thread check for its callers).
    if (!Preferences::GetBool("morphos.webgl.enabled", false)) {
        aFailureId->AssignLiteral("FEATURE_FAILURE_MORPHOS_WEBGL_PREF");
        return nullptr;
    }
    // Refused before any TinyGL context is made, so WebGL's caps fallback
    // queue reaches a buildable set after one context, not five.
    if (aFlags & CreateContextFlags::PREFER_ES3) {
        Refuse(aFailureId, "FEATURE_FAILURE_MORPHOS_WEBGL2", "WebGL 2 is not supported");
        return nullptr;
    }
    if (aMinCaps.antialias) {
        aFailureId->AssignLiteral("FEATURE_FAILURE_MORPHOS_NO_MSAA");
        return nullptr;
    }
    // Probe Q4: DEPTH_COMPONENT16/24 FBOs are complete and depth-test
    // correctly; stencil (packed or separate) is complete but ignored, and a
    // separate stencil renderbuffer also breaks depth. So depth only.
    if (aMinCaps.stencil) {
        aFailureId->AssignLiteral("FEATURE_FAILURE_MORPHOS_NO_STENCIL");
        return nullptr;
    }
    if (aMinCaps.depth && !Preferences::GetBool("morphos.webgl.depth", true)) {
        aFailureId->AssignLiteral("FEATURE_FAILURE_MORPHOS_NO_DEPTH");
        return nullptr;
    }

    RefPtr<GLContext> gl = CreateHeadless(aFlags, aFailureId);
    if (!gl) {
        return nullptr;
    }
    // RGB8 FBO completeness is unmeasured; WebGL fakes alpha:false on RGBA.
    SurfaceCaps caps = aMinCaps;
    caps.alpha = true;
    if (!gl->InitOffscreen(aSize, caps)) {
        Refuse(aFailureId, "FEATURE_FAILURE_MORPHOS_OFFSCREEN",
               "no complete backbuffer FBO");
        return nullptr;
    }
    return gl.forget();
}

already_AddRefed<GLContext>
GLContextProviderMorphOS::CreateForCompositorWidget(widget::CompositorWidget*, bool)
{
    return nullptr;
}

already_AddRefed<GLContext>
GLContextProviderMorphOS::CreateForWindow(nsIWidget*, bool)
{
    return nullptr;
}

already_AddRefed<GLContext>
GLContextProviderMorphOS::CreateWrappingExisting(void*, void*)
{
    return nullptr;
}

GLContext*
GLContextProviderMorphOS::GetGlobalContext()
{
    return nullptr;
}

bool
MorphOSWebGLBlitToBitMap(GLContext* aGL, SharedSurface* aFrontbuffer,
                         int32_t aMaxW, int32_t aMaxH,
                         struct BitMap** aOutBitMap,
                         int32_t* aOutW, int32_t* aOutH)
{
    if (!aGL || aGL->GetContextType() != GLContextType::MorphOS ||
        gMorphOSWebGLStalled || !aFrontbuffer ||
        aFrontbuffer->mAttachType != AttachmentType::GLTexture ||
        aFrontbuffer->ProdTextureTarget() != LOCAL_GL_TEXTURE_2D ||
        aFrontbuffer->ProdTexture() == 0 ||
        aMaxW <= 0 || aMaxH <= 0 ||
        !aOutBitMap || !aOutW || !aOutH) {
        return false;
    }
    if (!aGL->MakeCurrent()) {
        return false;
    }
    TinyGLShim* s = sShim;
    MorphOSTinyGL* tgl = sShimGL;
    if (!s || !tgl || s->blitFailed || gMorphOSWebGLStalled) {
        return false;
    }
    if (!sCreateProgram || !sBindAttribLocation || !sGetShaderiv) {
        s->blitFailed = true;
        return false;
    }
    struct BitMap* bm = MorphOSTinyGLBitMap(tgl);
    const int bmSide = MorphOSTinyGLBitMapSide(tgl);
    if (!bm || bmSide <= 0) {
        return false;
    }
    // TinyGL glCopyTexImage2D from GLA_EXTERNAL_READBUFFER_BITMAP shears
    // diagonally unless width is a multiple of 4 pixels. Fall back to CPU
    // readback for small odd-width canvases instead of cropping; larger
    // downscaled canvases round down.
    if (aFrontbuffer->mSize.width <= aMaxW &&
        aFrontbuffer->mSize.width <= bmSide &&
        (aFrontbuffer->mSize.width & 3) != 0) {
        return false;
    }
    int32_t copyW = std::min<int32_t>(aFrontbuffer->mSize.width,
                                      std::min<int32_t>(aMaxW, bmSide));
    const int32_t copyH = std::min<int32_t>(aFrontbuffer->mSize.height,
                                            std::min<int32_t>(aMaxH, bmSide));
    copyW &= ~int32_t(3);
    if (copyW <= 0 || copyH <= 0) {
        return false;
    }

    s->DeferPending("vram present");

    if (!s->blitProg || !s->blitVBO) {
        // Single varying stays within R500's 1-varying limit without TinyGLR500Fix.
        static const char kVertSrc[] =
            "attribute vec2 a_vertex;\n"
            "varying vec2 v_texCoord;\n"
            "void main() {\n"
            "  v_texCoord = a_vertex * 0.5 + 0.5;\n"
            "  gl_Position = vec4(a_vertex, 0.0, 1.0);\n"
            "}\n";
        static const char kFragSrc[] =
            "uniform sampler2D u_texture;\n"
            "varying vec2 v_texCoord;\n"
            "void main() {\n"
            "  gl_FragColor = texture2D(u_texture, v_texCoord);\n"
            "}\n";
        if (!s->blitProg) {
            GLuint vs = sCreateShader(LOCAL_GL_VERTEX_SHADER);
            GLuint fs = sCreateShader(LOCAL_GL_FRAGMENT_SHADER);
            GLuint prog = sCreateProgram();
            GLint vsOk = 0, fsOk = 0, linked = 0;
            if (vs && fs && prog) {
                const GLchar* vSrc = kVertSrc;
                const GLchar* fSrc = kFragSrc;
                sShaderSource(vs, 1, &vSrc, nullptr);
                sCompileShader(vs);
                sGetShaderiv(vs, LOCAL_GL_COMPILE_STATUS, &vsOk);
                sShaderSource(fs, 1, &fSrc, nullptr);
                sCompileShader(fs);
                sGetShaderiv(fs, LOCAL_GL_COMPILE_STATUS, &fsOk);
                if (vsOk && fsOk) {
                    sAttachShader(prog, vs);
                    sAttachShader(prog, fs);
                    sBindAttribLocation(prog, 0, "a_vertex");
                    sLinkProgram(prog);
                    sGetProgramiv(prog, LOCAL_GL_LINK_STATUS, &linked);
                }
            }
            if (vs) {
                sDeleteShader(vs);
            }
            if (fs) {
                sDeleteShader(fs);
            }
            if (!linked) {
                if (prog) {
                    sDeleteProgram(prog);
                }
                DrainErrors();
                s->blitFailed = true;
                MorphOSTraceFile(kLog, "webgl: vram-present blit program link failed "
                                 "(vs=%d fs=%d), falling back to readback",
                                 (int)vsOk, (int)fsOk);
                return false;
            }
            const GLint loc = sGetUniformLocation(prog, "u_texture");
            if (loc >= 0) {
                sUseProgram(prog);
                sUniform1i(loc, 0);
                DrainErrors();
                sUseProgram(s->program);
                if (s->program != 0 && sGetError() != LOCAL_GL_NO_ERROR) {
                    sUseProgram(0);
                    s->program = 0;
                    s->currentFragment = nullptr;
                    s->currentFragmentNoted = false;
                }
            }
            s->blitProg = prog;
            DrainErrors();
        }
        if (!s->blitVBO) {
            static const GLfloat kQuad[12] = {
                -1.0f, -1.0f,  1.0f, -1.0f, -1.0f,  1.0f,
                -1.0f,  1.0f,  1.0f, -1.0f,  1.0f,  1.0f
            };
            GLuint vbo = 0;
            sGenBuffers(1, &vbo);
            if (!vbo) {
                DrainErrors();
                s->blitFailed = true;
                MorphOSTraceFile(kLog, "webgl: vram-present VBO creation failed, "
                                 "falling back to readback");
                return false;
            }
            sBindBuffer(LOCAL_GL_ARRAY_BUFFER, vbo);
            sBufferData(LOCAL_GL_ARRAY_BUFFER, sizeof(kQuad), kQuad, LOCAL_GL_STATIC_DRAW);
            sBindBuffer(LOCAL_GL_ARRAY_BUFFER, s->arrayBuffer);
            if (sGetError() != LOCAL_GL_NO_ERROR) {
                sDeleteBuffers(1, &vbo);
                DrainErrors();
                s->blitFailed = true;
                MorphOSTraceFile(kLog, "webgl: vram-present VBO upload failed, "
                                 "falling back to readback");
                return false;
            }
            s->blitVBO = vbo;
        }
        DrainErrors();
    }

    const bool needsAcquire = !aFrontbuffer->IsProducerAcquired();
    if (needsAcquire) {
        aFrontbuffer->ProducerReadAcquire();
    }

    GLint prevViewport[4] = { s->viewport[0], s->viewport[1],
                              s->viewport[2], s->viewport[3] };
    sGetIntegerv(LOCAL_GL_VIEWPORT, prevViewport);
    realGLboolean prevColorMask[4] = { 1, 1, 1, 1 };
    sGetBooleanv(LOCAL_GL_COLOR_WRITEMASK, prevColorMask);
    const realGLboolean prevBlend = sIsEnabled(LOCAL_GL_BLEND);
    const realGLboolean prevDepth = sIsEnabled(LOCAL_GL_DEPTH_TEST);
    const realGLboolean prevCull = sIsEnabled(LOCAL_GL_CULL_FACE);
    sActiveTexture(LOCAL_GL_TEXTURE0);
    GLint prevTex0 = GLint(s->tex2D[0]);
    sGetIntegerv(LOCAL_GL_TEXTURE_BINDING_2D, &prevTex0);
    DrainErrors();

    sBindFramebuffer(LOCAL_GL_FRAMEBUFFER, 0);
    sViewport(0, 0, copyW, copyH);
    sDisable(LOCAL_GL_SCISSOR_TEST);
    sDisable(LOCAL_GL_BLEND);
    sDisable(LOCAL_GL_DEPTH_TEST);
    sDisable(LOCAL_GL_CULL_FACE);
    sColorMask(1, 1, 1, 1);
    sUseProgram(s->blitProg);
    sActiveTexture(LOCAL_GL_TEXTURE0);
    sBindTexture(LOCAL_GL_TEXTURE_2D, aFrontbuffer->ProdTexture());

    GLint prevMinFilter = 0;
    GLint prevMagFilter = 0;
    GLint prevWrapS = 0;
    GLint prevWrapT = 0;
    bool haveTexParams = false;
    if (sGetTexParameteriv) {
        DrainErrors();
        sGetTexParameteriv(LOCAL_GL_TEXTURE_2D, LOCAL_GL_TEXTURE_MIN_FILTER, &prevMinFilter);
        sGetTexParameteriv(LOCAL_GL_TEXTURE_2D, LOCAL_GL_TEXTURE_MAG_FILTER, &prevMagFilter);
        sGetTexParameteriv(LOCAL_GL_TEXTURE_2D, LOCAL_GL_TEXTURE_WRAP_S, &prevWrapS);
        sGetTexParameteriv(LOCAL_GL_TEXTURE_2D, LOCAL_GL_TEXTURE_WRAP_T, &prevWrapT);
        haveTexParams = (sGetError() == LOCAL_GL_NO_ERROR);
        DrainErrors();
    }
    const GLint filter = (copyW != aFrontbuffer->mSize.width ||
                          copyH != aFrontbuffer->mSize.height)
                         ? LOCAL_GL_LINEAR : LOCAL_GL_NEAREST;
    if (!haveTexParams || prevMinFilter != filter) {
        sTexParameteri(LOCAL_GL_TEXTURE_2D, LOCAL_GL_TEXTURE_MIN_FILTER, filter);
    }
    if (!haveTexParams || prevMagFilter != filter) {
        sTexParameteri(LOCAL_GL_TEXTURE_2D, LOCAL_GL_TEXTURE_MAG_FILTER, filter);
    }
    if (!haveTexParams || prevWrapS != LOCAL_GL_CLAMP_TO_EDGE) {
        sTexParameteri(LOCAL_GL_TEXTURE_2D, LOCAL_GL_TEXTURE_WRAP_S, LOCAL_GL_CLAMP_TO_EDGE);
    }
    if (!haveTexParams || prevWrapT != LOCAL_GL_CLAMP_TO_EDGE) {
        sTexParameteri(LOCAL_GL_TEXTURE_2D, LOCAL_GL_TEXTURE_WRAP_T, LOCAL_GL_CLAMP_TO_EDGE);
    }

    const uint16_t disabledAttribs = s->enabledMask & ~uint16_t(1u);
    for (GLuint i = 1; i < kMaxAttribs; ++i) {
        if (disabledAttribs & uint16_t(1u << i)) {
            sDisableVertexAttribArray(i);
        }
    }
    sBindBuffer(LOCAL_GL_ARRAY_BUFFER, s->blitVBO);
    sEnableVertexAttribArray(0);
    sVertexAttribPointer(0, 2, LOCAL_GL_FLOAT, 0, 0, nullptr);
    DrainErrors();
    sDrawArrays(LOCAL_GL_TRIANGLES, 0, 6);
    const GLenum drawErr = sGetError();
    Finish("vram present");
    s->drawsSinceRead = 0;

    if (!gMorphOSWebGLStalled) {
        for (GLuint i = 1; i < kMaxAttribs; ++i) {
            if (disabledAttribs & uint16_t(1u << i)) {
                sEnableVertexAttribArray(i);
            }
        }
        const Attrib& a0 = s->attribs[0];
        if (a0.buffer) {
            sBindBuffer(LOCAL_GL_ARRAY_BUFFER, a0.buffer);
            sVertexAttribPointer(0, a0.size ? a0.size : 4,
                                 a0.type ? a0.type : LOCAL_GL_FLOAT,
                                 a0.normalized, a0.stride,
                                 reinterpret_cast<const GLvoid*>(a0.offset));
        } else {
            sBindBuffer(LOCAL_GL_ARRAY_BUFFER, 0);
            sVertexAttribPointer(0, 4, LOCAL_GL_FLOAT, 0, 0, nullptr);
        }
        if (!a0.enabled) {
            sDisableVertexAttribArray(0);
        }
        sBindBuffer(LOCAL_GL_ARRAY_BUFFER, s->arrayBuffer);
        sActiveTexture(LOCAL_GL_TEXTURE0);
        if (haveTexParams) {
            if (prevMinFilter && prevMinFilter != filter) {
                sTexParameteri(LOCAL_GL_TEXTURE_2D, LOCAL_GL_TEXTURE_MIN_FILTER, prevMinFilter);
            }
            if (prevMagFilter && prevMagFilter != filter) {
                sTexParameteri(LOCAL_GL_TEXTURE_2D, LOCAL_GL_TEXTURE_MAG_FILTER, prevMagFilter);
            }
            if (prevWrapS && prevWrapS != LOCAL_GL_CLAMP_TO_EDGE) {
                sTexParameteri(LOCAL_GL_TEXTURE_2D, LOCAL_GL_TEXTURE_WRAP_S, prevWrapS);
            }
            if (prevWrapT && prevWrapT != LOCAL_GL_CLAMP_TO_EDGE) {
                sTexParameteri(LOCAL_GL_TEXTURE_2D, LOCAL_GL_TEXTURE_WRAP_T, prevWrapT);
            }
        }
        sBindTexture(LOCAL_GL_TEXTURE_2D, GLuint(prevTex0));
        if (s->activeUnit != 0) {
            sActiveTexture(LOCAL_GL_TEXTURE0 + s->activeUnit);
        }
        DrainErrors();
        sUseProgram(s->program);
        if (s->program != 0 && sGetError() != LOCAL_GL_NO_ERROR) {
            sUseProgram(0);
            s->program = 0;
            s->currentFragment = nullptr;
            s->currentFragmentNoted = false;
        }
        sColorMask(prevColorMask[0], prevColorMask[1], prevColorMask[2], prevColorMask[3]);
        if (prevBlend) {
            sEnable(LOCAL_GL_BLEND);
        }
        if (prevDepth) {
            sEnable(LOCAL_GL_DEPTH_TEST);
        }
        if (prevCull) {
            sEnable(LOCAL_GL_CULL_FACE);
        }
        sBindFramebuffer(LOCAL_GL_FRAMEBUFFER, s->drawFB);
        sViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
        if (s->scissorTest) {
            sEnable(LOCAL_GL_SCISSOR_TEST);
        } else {
            sDisable(LOCAL_GL_SCISSOR_TEST);
        }
        ApplyScissor(*s);
        DrainErrors();
    }

    if (needsAcquire) {
        aFrontbuffer->ProducerReadRelease();
    }

    if (drawErr != LOCAL_GL_NO_ERROR || gMorphOSWebGLStalled) {
        DrainErrors();
        s->blitFailed = true;
        static bool sLoggedVramFail = false;
        if (!sLoggedVramFail) {
            sLoggedVramFail = true;
            MorphOSTraceFile(kLog, "webgl: vram-present blit failed (err=%#x stalled=%d), "
                             "falling back to readback",
                             (unsigned)drawErr, gMorphOSWebGLStalled);
        }
        return false;
    }

    static bool sLoggedVramActive = false;
    if (!sLoggedVramActive) {
        sLoggedVramActive = true;
        MorphOSTraceFile(kLog, "webgl: vram-present active (%dx%d -> %dx%d via BitMap)",
                         (int)aFrontbuffer->mSize.width,
                         (int)aFrontbuffer->mSize.height,
                         (int)copyW, (int)copyH);
    }
    *aOutBitMap = bm;
    *aOutW = copyW;
    *aOutH = copyH;
    return true;
}

void
GLContextProviderMorphOS::Shutdown()
{
    // Nothing: live contexts may still be torn down after this; they are
    // released at exit (ReleaseAtExit).
}

} // namespace gl
} // namespace mozilla

// The present path's lines (widget/morphos/nsWindow.cpp,
// WindowSurfaceMorphOS.cpp; declared in WindowSurfaceMorphOS.h): into the
// WebGL call trace, so one file holds both sides in order. Nothing below
// trace level 2, and nothing before the first WebGL context read the level.
// They have a budget of their own, so an animated page cannot use up the
// WebGL lines with paints, and none is written while the window's refresh
// holds Intuition's layer lock (MorphOSGPUCallLinesHeld): file I/O and the
// level-3 pause there would stall every window.
static int sPresentLines;
static const int kPresentBudget = 3000;  // about 500 paints
static bool sPresentHeld;

extern "C" void
MorphOSGPUCallLinesHeld(int aHeld)
{
    sPresentHeld = aHeld != 0;
}

extern "C" void
MorphOSGPUCallLine(const char* aFormat, ...)
{
    if (mozilla::gl::sCallTrace < 2 || sPresentHeld || sPresentLines > kPresentBudget) {
        return;
    }
    if (++sPresentLines > kPresentBudget) {
        MorphOSTraceFile(mozilla::gl::kLog, "webgl-call: present lines: budget of %d used up",
                         kPresentBudget);
        return;
    }
    char line[160];
    va_list args;
    va_start(args, aFormat);
    vsnprintf(line, sizeof(line), aFormat, args);
    va_end(args);
    mozilla::gl::WriteCallLine(line);
}
