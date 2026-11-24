/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_MorphOSDiskSpace_h
#define mozilla_MorphOSDiskSpace_h

#if defined(XP_MORPHOS)
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Existing native file or directory; returns 0, or -1 with errno on failure. */
int MorphOSGetDiskSpaceAvailable(const char* path, int64_t* bytesAvailable);

#ifdef __cplusplus
}
#endif
#endif
#endif
