/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * Per-OS glue for MorphOS.  Modeled on the linux.c/freebsd.c files: with
 * _PR_PTHREADS the file/dir/io behavior lives in the shared unix and
 * pthreads sources; this file provides the few per-OS entry points.
 */

#include "primpl.h"

void _MD_EarlyInit(void)
{
}

PRWord *_MD_HomeGCRegisters(PRThread *t, int isCurrent, int *np)
{
    (void)t;
    (void)isCurrent;
    /* Only the pthreads build is supported on MorphOS. */
    *np = 0;
    return NULL;
}

#ifdef _PR_PTHREADS

void _MD_CleanupBeforeExit(void)
{
    /* The waitpid daemon only exists with _PR_SHARE_CLONES (Linux); there
     * is nothing to clean up on MorphOS. */
}

#endif /* _PR_PTHREADS */
