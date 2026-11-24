/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * builtins/anchor.c
 *
 * This file "anchors" the actual cryptoki entry points in this module's
 * shared library, which is required for dynamic loading.  See the
 * comments in nssck.api for more information.
 */

#include "builtins.h"

#ifdef NSS_STATIC_CKBI
/* When the built-in roots module is linked into the binary (MorphOS), its
 * unprefixed C_GetFunctionList would collide with softoken's, which is linked
 * into the same binary.  pk11load.c resolves the renamed symbol. */
#define C_GetFunctionList NSSCKBI_GetFunctionList
#endif

#define MODULE_NAME builtins
#define INSTANCE_NAME (NSSCKMDInstance *)&nss_builtins_mdInstance
#include "nssck.api"
