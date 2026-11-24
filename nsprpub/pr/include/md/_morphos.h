/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef nspr_morphos_defs_h___
#define nspr_morphos_defs_h___

#include "prthread.h"

#define PR_LINKER_ARCH  "morphos"
#define _PR_SI_SYSNAME  "MORPHOS"
#if defined(__powerpc__)
#define _PR_SI_ARCHITECTURE "powerpc"
#else
#error "Unknown CPU architecture"
#endif
/* MorphOS shared objects are .library files (opened by name). */
#define PR_DLL_SUFFIX          ".library"

/*
 * Stack size for a thread created with a zero (default) stack request; see
 * ptthread.c, which applies it on MorphOS.  libnix pthread_attr_init() copies
 * the creating task's TASKINFOTYPE_STACKSIZE into the new attributes instead
 * of using a small constant, and the browser runs its main task with 16 MiB
 * (basilisk/app/nsBrowserApp.cpp __stack).  Every nsThread/nsThreadPool passes
 * nsIThreadManager::DEFAULT_STACK_SIZE, which is 0, so the inherited 16 MiB
 * was requested per worker.  MorphOS has no guard page: an overflow is silent
 * corruption, not a fault, so the default is evidence-gated.  1 MiB matches
 * the Windows default and the existing StreamTrans cap
 * (netwerk/base/nsStreamTransportService.cpp) and is the floor until per-task
 * high-water data (TASKINFOTYPE_USEDSTACKSIZE) clears it.  Explicit caller
 * sizes are preserved.
 *
 * 2026-11-10: raised 1 MiB -> 2 MiB.  The 1 MiB default was never measured:
 * TASKINFOTYPE_USEDSTACKSIZE reports current usage, the r46-stack-highwater
 * probe is invalid, and the corrected VM probe overran a 1 MiB stack by
 * 66,128 B on a 2048-frame chain.  An in-browser painted-stack probe was
 * built and withdrawn after the X5000 left the network on its first launch.
 * Six default workers at 2 MiB cost 6 MiB total, which is not worth another
 * chance at silent corruption.  Do not go below 2 MiB without per-thread
 * high-water evidence from a guard-page-safe probe.
 */
#define _MD_DEFAULT_STACK_SIZE  2097152L
#define _MD_THREAD_STACK_SIZE(requested) \
    ((requested) ? (requested) : (PRUint32)_MD_DEFAULT_STACK_SIZE)
#define _MD_MMAP_FLAGS          MAP_PRIVATE

#undef  HAVE_STACK_GROWING_UP
#define HAVE_DLL
#define USE_DLFCN
#define _PR_HAVE_SOCKADDR_LEN
#define _PR_HAVE_LARGE_OFF_T
#define _PR_HAVE_CLOCK_MONOTONIC
#define _PR_STAT_HAS_ST_MTIMENSEC

#if defined(_PR_PTHREADS)

#else /* ! _PR_PTHREADS */

/*
 * The local (green) threads implementation is not ported.  MorphOS libnix
 * provides a full pthreads implementation, and the in-tree build always
 * uses it (see config/external/nspr/pr/moz.build).
 */
#error "The MorphOS NSPR port requires _PR_PTHREADS"

#endif /* ! _PR_PTHREADS */

extern void _MD_EarlyInit(void);

#define _MD_EARLY_INIT                  _MD_EarlyInit
#define _MD_FINAL_INIT                  _PR_UnixInit

/*
 * select() is used directly; there is no poll() in libnix.
 */
#define _MD_SELECT select

#ifndef INADDR_LOOPBACK
#define INADDR_LOOPBACK         (u_long)0x7F000001
#endif

/* For writev() */
#include <sys/uio.h>

#endif /* nspr_morphos_defs_h___ */
