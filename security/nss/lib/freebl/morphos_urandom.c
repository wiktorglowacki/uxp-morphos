/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include <limits.h>
#include <exec/libraries.h>
#include <proto/exec.h>

/* Use a local library base: callers on different tasks must not share a
 * mutable auto-opened base. The SDK inline works with _NO_PPCINLINE builds. */
#define RANDOM_BASE_NAME randomBase
#include <ppcinline/random.h>

#include "secerr.h"
#include "secrng.h"

void
RNG_SystemInfoForRNG(void)
{
    PRUint8 bytes[SYSTEM_RNG_SEED_COUNT];
    size_t numBytes = RNG_SystemRNG(bytes, sizeof(bytes));
    if (!numBytes) {
        return;
    }
    RNG_RandomUpdate(bytes, numBytes);
    PORT_Memset(bytes, 0, sizeof(bytes));
}

size_t
RNG_SystemRNG(void *dest, size_t maxLen)
{
    struct Library *randomBase;

    if (maxLen == 0) {
        return 0;
    }
    if (maxLen > LONG_MAX) {
        PORT_SetError(SEC_ERROR_NEED_RANDOM);
        return 0;
    }

    /* Use the OS random service, as Odyssey does. Clocks, addresses and
     * counters must never substitute for an unavailable entropy source. */
    randomBase = OpenLibrary("random.library", 2);
    if (!randomBase) {
        PORT_SetError(SEC_ERROR_NEED_RANDOM);
        return 0;
    }
    RandomBytes(dest, (LONG)maxLen);
    CloseLibrary(randomBase);
    return maxLen;
}
