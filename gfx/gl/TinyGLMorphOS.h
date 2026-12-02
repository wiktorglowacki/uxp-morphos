/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef TINYGL_MORPHOS_H_
#define TINYGL_MORPHOS_H_

/*
 * The SDK side of GLContextProviderMorphOS. TinyGL's GLContext, GLenum and GL_
 * names clash with Gecko's, so only TinyGLMorphOS.c includes the SDK headers.
 *
 * One TinyGL context per handle, on its own displayable BitMap (as large as
 * the largest drawing buffer, see GLContextProviderMorphOS.cpp
 * MaxDrawingBufferSide), usable only by the creating task. Every entry point MorphOSTinyGLLookup returns
 * reads its context from one process-wide slot that MorphOSTinyGLMakeCurrent
 * sets; the Skia window lane (widget/morphos/WindowGPUMorphOS.cpp) has its own
 * slot, so neither changes the other's current context.
 */

#ifdef __cplusplus
extern "C" {
#endif

struct MorphOSTinyGL;
struct BitMap;

/* The smaller of the default public screen's width and height (the screen
 * browser windows open on, nsWindow.cpp), 0 without one. */
int MorphOSTinyGLScreenSide(void);
/* aSide: BitMap width and height, no larger than the screen. On failure
 * returns NULL and sets *aFailure to a static reason. Does not change the
 * current context. */
struct MorphOSTinyGL* MorphOSTinyGLCreate(int aSide, const char** aFailure);
/* Creating task only; from any other task the handle is leaked, not freed. */
void MorphOSTinyGLDestroy(struct MorphOSTinyGL* aGL);
/* 0 from a task other than the creating one. */
int MorphOSTinyGLMakeCurrent(struct MorphOSTinyGL* aGL);
int MorphOSTinyGLIsCurrent(const struct MorphOSTinyGL* aGL);
/* The handle's backing 32-bit displayable BitMap and its side in pixels. */
struct BitMap* MorphOSTinyGLBitMap(struct MorphOSTinyGL* aGL);
int MorphOSTinyGLBitMapSide(struct MorphOSTinyGL* aGL);
/* "glName" -> entry point or NULL; memoised, valid for every handle. */
void* MorphOSTinyGLLookup(const char* aName);
/* Releases every live handle of the calling task (contexts, then BitMaps),
 * then closes the library if no handle is left; refuses every later
 * MorphOSTinyGLCreate. Returns the number of handles released. A released
 * handle is never current again; MorphOSTinyGLDestroy then only frees it.
 * Safe to call twice. */
int MorphOSTinyGLShutdown(void);
int MorphOSTinyGLBoardID(unsigned long* aVendor, unsigned long* aProduct);
/* Dedicated VRAM in MiB from the default public screen's monitor object, or
 * 0 when unknown. */
unsigned long MorphOSTinyGLVramMiB(void);
/* 1 while the resident TinyGLR500Fix patch is in (its public port exists). */
int MorphOSTinyGLR500FixActive(void);

#ifdef __cplusplus
}
#endif

#endif /* TINYGL_MORPHOS_H_ */
