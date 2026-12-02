/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "TinyGLMorphOS.h"

#include <stdlib.h>
#include <string.h>

/* SDK headers last: exec/types.h defines NULL/TRUE/FALSE. TinyGL is called
 * through its PPC-native table with our own base, as in WindowGPUMorphOS.cpp. */
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/cybergraphics.h>
#include <cybergraphx/cybergraphics.h>
#include <graphics/gfx.h>
#include <intuition/screens.h>
#include <intuition/monitorclass.h>
#include <tgl/gl.h>
#include <tgl/gla.h>

static struct Library* sTinyGLBase;
#define TINYGL_BASE_NAME sTinyGLBase
#include <ppcinline/tinygl.h>

struct MorphOSTinyGL {
    GLContext* context;
    struct BitMap* bitmap;
    struct Task* task;
    int side;
    int initialized;
    struct MorphOSTinyGL* next;  /* on sLive while it holds driver resources */
};

/* Every handle whose context or BitMap is still alive, for
 * MorphOSTinyGLShutdown. The Skia lane (WindowGPUMorphOS.cpp) has its own
 * contexts, BitMaps, slot and library open, none of them on this list. */
static struct MorphOSTinyGL* sLive;
static int sShutDown;

/* The WebGL slot. NULL when no WebGL context is current. */
static GLContext* sSlot;

typedef const GLubyte* (*GetStringProc)(GLenum);
typedef void (*FinishProc)(void);

/* TGLGetProcAddress may build a thunk per call and each context creation asks
 * for about 600 names, so answers are kept. They are valid for every handle:
 * all read sSlot, and the provider admits only the R300 driver. */
#define MAX_PROCS 1024
static struct { char* name; void* proc; } sProcs[MAX_PROCS];
static int sProcCount;

void*
MorphOSTinyGLLookup(const char* aName)
{
    void* proc;
    int i;
    for (i = 0; i < sProcCount; ++i) {
        if (!strcmp(sProcs[i].name, aName)) {
            return sProcs[i].proc;
        }
    }
    if (!sTinyGLBase || !sSlot) {
        return NULL;
    }
    proc = TGLGetProcAddress(&sSlot, aName);
    if (sProcCount < MAX_PROCS && (sProcs[sProcCount].name = strdup(aName))) {
        sProcs[sProcCount++].proc = proc;
    }
    return proc;
}

int
MorphOSTinyGLMakeCurrent(struct MorphOSTinyGL* aGL)
{
    if (!aGL || !aGL->context || aGL->task != FindTask(NULL)) {
        return 0;
    }
    sSlot = aGL->context;
    return 1;
}

int
MorphOSTinyGLIsCurrent(const struct MorphOSTinyGL* aGL)
{
    return aGL && aGL->context && sSlot == aGL->context && aGL->task == FindTask(NULL);
}

struct BitMap*
MorphOSTinyGLBitMap(struct MorphOSTinyGL* aGL)
{
    return aGL ? aGL->bitmap : NULL;
}

int
MorphOSTinyGLBitMapSide(struct MorphOSTinyGL* aGL)
{
    return aGL && aGL->bitmap ? aGL->side : 0;
}

static void
ReleaseContext(struct MorphOSTinyGL* aGL)
{
    GLContext* ctx = aGL->context;
    GLContext* prev = sSlot;
    if (aGL->initialized) {
        FinishProc finish;
        sSlot = ctx;
        finish = (FinishProc)MorphOSTinyGLLookup("glFinish");
        if (finish) {
            finish();
        }
        GLADestroyContext(ctx);
        aGL->initialized = 0;
    }
    if (ctx) {
        GLClose(ctx);
        aGL->context = NULL;
    }
    /* Never leave the slot on a dead context; restore any other live context. */
    sSlot = (prev == ctx) ? NULL : prev;
}

static void
ReleaseBitMap(struct MorphOSTinyGL* aGL)
{
    if (aGL->bitmap) {
        WaitBlit();
        FreeBitMap(aGL->bitmap);
        aGL->bitmap = NULL;
        aGL->side = 0;
    }
}

void
MorphOSTinyGLDestroy(struct MorphOSTinyGL* aGL)
{
    struct MorphOSTinyGL** link;
    if (!aGL || aGL->task != FindTask(NULL)) {
        return;
    }
    for (link = &sLive; *link; link = &(*link)->next) {
        if (*link == aGL) {
            *link = aGL->next;
            break;
        }
    }
    ReleaseContext(aGL);
    ReleaseBitMap(aGL);
    free(aGL);
}

int
MorphOSTinyGLShutdown(void)
{
    struct Task* self = FindTask(NULL);
    struct MorphOSTinyGL** link;
    struct MorphOSTinyGL* gl;
    int released = 0;
    int i;

    sShutDown = 1;
    /* Contexts first, then the BitMaps they drew into, then the library.
     * The handles stay allocated: their owners may still call
     * MorphOSTinyGLDestroy, which then frees only the struct. A context
     * belongs to its task, so another task's handles are left alone, and
     * the library stays open for them. */
    for (gl = sLive; gl; gl = gl->next) {
        if (gl->task == self) {
            ReleaseContext(gl);
            ++released;
        }
    }
    for (link = &sLive; (gl = *link) != NULL;) {
        if (gl->task == self) {
            ReleaseBitMap(gl);
            *link = gl->next;
            gl->next = NULL;
        } else {
            link = &gl->next;
        }
    }
    if (!sLive && sTinyGLBase) {
        /* The memoised entry points came from this open. */
        CloseLibrary(sTinyGLBase);
        sTinyGLBase = NULL;
        for (i = 0; i < sProcCount; ++i) {
            free(sProcs[i].name);
        }
        sProcCount = 0;
    }
    return released;
}

int
MorphOSTinyGLScreenSide(void)
{
    struct Screen* screen = LockPubScreen(NULL);
    int side = 0;
    if (screen) {
        side = screen->Width < screen->Height ? screen->Width : screen->Height;
        UnlockPubScreen(NULL, screen);
    }
    return side;
}

/* The PCI vendor and device of the board behind the default public screen,
 * as its monitor object answers them (X5000, 2026-10-29: 4098 = 0x1002 ATI,
 * 29312 = 0x7280 RV570). 0 for what is not answered; no GL call. */
int
MorphOSTinyGLBoardID(unsigned long* aVendor, unsigned long* aProduct)
{
    struct Screen* screen = LockPubScreen(NULL);
    ULONG monitor = 0, vendor = 0, product = 0;
    if (screen) {
        if (GetAttr(SA_MonitorObject, (Object*)screen, &monitor) && monitor) {
            GetAttr(MA_ManufacturerID, (Object*)monitor, &vendor);
            GetAttr(MA_ProductID, (Object*)monitor, &product);
        }
        UnlockPubScreen(NULL, screen);
    }
    *aVendor = vendor;
    *aProduct = product;
    return vendor && product;
}

unsigned long
MorphOSTinyGLVramMiB(void)
{
    struct Screen* screen = LockPubScreen(NULL);
    ULONG monitor = 0, vram = 0;
    if (screen) {
        if (GetAttr(SA_MonitorObject, (Object*)screen, &monitor) && monitor) {
            GetAttr(MA_MemorySize, (Object*)monitor, &vram);
        }
        UnlockPubScreen(NULL, screen);
    }
    return vram ? ((vram >> 20) ? (vram >> 20) : 1UL) : 0UL;
}

/* The fix adds its port before it patches TinyGL and removes it after STOP
 * restores the hooks, so the port's presence is the answer; it is never kept
 * nor written to. */
int
MorphOSTinyGLR500FixActive(void)
{
    struct MsgPort* port;
    Forbid();
    port = FindPort((CONST_STRPTR)"TinyGLR500Fix");
    Permit();
    return port != NULL;
}

struct MorphOSTinyGL*
MorphOSTinyGLCreate(int aSide, const char** aFailure)
{
    struct MorphOSTinyGL* gl;
    struct Screen* screen;
    struct TagItem tags[3];
    GetStringProc getString;
    const char* renderer;
    GLContext* prevSlot;

    if (sShutDown) {
        *aFailure = "shut down";
        return NULL;
    }
    if (!sTinyGLBase) {
        struct Library* base = OpenLibrary((CONST_STRPTR)"tinygl.library", 53);
        /* 53.11: tag-based GLAInitializeContext and context version 3. */
        if (base && base->lib_Version == 53 && base->lib_Revision < 11) {
            CloseLibrary(base);
            base = NULL;
        }
        if (!base) {
            *aFailure = "tinygl.library 53.11 not available";
            return NULL;
        }
        /* Stays open until MorphOSTinyGLShutdown: the remembered entry
         * points live in the library. */
        sTinyGLBase = base;
    }

    gl = (struct MorphOSTinyGL*)calloc(1, sizeof(*gl));
    if (!gl) {
        *aFailure = "out of memory";
        return NULL;
    }
    gl->task = FindTask(NULL);
    gl->next = sLive;
    sLive = gl;

    /* TinyGL needs a drawable to make a context. WebGL never draws into it
     * (everything goes to FBOs), but TinyGL appears to limit the scissor box to
     * it, so the caller makes it as large as any drawing buffer or texture.
     * A 32-bit friend of the default public screen, the one browser windows
     * open on, with the flags the Skia lane uses, and like the Skia lane's
     * drawables no larger than that screen (the screen may have shrunk since
     * the caller chose the side). */
    screen = LockPubScreen(NULL);
    if (screen) {
        if (aSide > screen->Width || aSide > screen->Height) {
            UnlockPubScreen(NULL, screen);
            *aFailure = "drawing-buffer side larger than the screen";
            goto fail;
        }
        gl->bitmap = AllocBitMap(aSide, aSide, 32,
                                 BMF_DISPLAYABLE | BMF_MINPLANES | BMF_CLEAR,
                                 screen->RastPort.BitMap);
        UnlockPubScreen(NULL, screen);
    }
    if (!gl->bitmap || !GetCyberMapAttr(gl->bitmap, CYBRMATTR_ISCYBERGFX) ||
        GetCyberMapAttr(gl->bitmap, CYBRMATTR_BPPIX) != 4) {
        *aFailure = "no 32-bit displayable bitmap";
        goto fail;
    }
    gl->side = aSide;

    gl->context = GLInit();
    if (!gl->context) {
        *aFailure = "GLInit failed";
        goto fail;
    }
    TGLSetContextVersion(gl->context, TGL_CONTEXT_VERSION_53_11);
    tags[0].ti_Tag = TGL_CONTEXT_BITMAP;
    tags[0].ti_Data = (IPTR)gl->bitmap;
    /* WebGL renders into its own FBOs and never uses the dummy default depth buffer. */
    tags[1].ti_Tag = TGL_CONTEXT_NODEPTH;
    tags[1].ti_Data = 1;
    tags[2].ti_Tag = TAG_DONE;
    tags[2].ti_Data = 0;
    gl->initialized = GLAInitializeContext(gl->context, tags) != 0;
    if (!gl->initialized) {
        *aFailure = "no TinyGL context for the bitmap";
        goto fail;
    }

    prevSlot = sSlot;
    sSlot = gl->context;
    /* Any other renderer is software TinyGL, which WebGL does not use. */
    getString = (GetStringProc)MorphOSTinyGLLookup("glGetString");
    renderer = getString ? (const char*)getString(GL_RENDERER) : NULL;
    sSlot = prevSlot;
    if (!renderer || !strstr(renderer, "R300")) {
        *aFailure = "renderer is not the R300 driver";
        goto fail;
    }
    return gl;

fail:
    MorphOSTinyGLDestroy(gl);
    return NULL;
}
