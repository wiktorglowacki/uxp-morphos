/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*-
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "mozilla/mozalloc_abort.h"
#include "mozilla/mozalloc_oom.h"
#include "mozilla/Assertions.h"

#ifdef __MORPHOS__
#  include <stdio.h>
#  include <proto/exec.h>
#  include <proto/intuition.h>
#  include <exec/memory.h>
#  include <intuition/intuition.h>
#endif

static mozalloc_oom_abort_handler gAbortHandler;

#define OOM_MSG_LEADER "out of memory: 0x"
#define OOM_MSG_DIGITS "0000000000000000" // large enough for 2^64
#define OOM_MSG_TRAILER " bytes requested"
#define OOM_MSG_FIRST_DIGIT_OFFSET sizeof(OOM_MSG_LEADER) - 1
#define OOM_MSG_LAST_DIGIT_OFFSET sizeof(OOM_MSG_LEADER) + \
                                  sizeof(OOM_MSG_DIGITS) - 3

static_assert(OOM_MSG_FIRST_DIGIT_OFFSET > 0,
              "Loop below will never terminate (i can't go below 0)");

static const char *hex = "0123456789ABCDEF";

// Insert size into the diagnostic message using only primitive operations.
// aOomMsg is the pre-initialised OOM_MSG_LEADER OOM_MSG_DIGITS OOM_MSG_TRAILER
// array; the loop below fills its hex digits in place.
static void
format_oom_msg(char* aOomMsg, size_t aSize)
{
    size_t i;
    for (i = OOM_MSG_LAST_DIGIT_OFFSET;
         aSize && i >= OOM_MSG_FIRST_DIGIT_OFFSET; i--) {
      aOomMsg[i] = hex[aSize % 16];
      aSize /= 16;
    }
}

#ifdef __MORPHOS__
// Intuition's system requester (EasyRequest): the same requester OWB uses when
// its MUI app is not up.  It allocates from exec's system memory pools
// (AllocVec), not the libnix heap mozalloc wraps, so it cannot recurse into
// mozalloc_handle_oom.  aRetryable chooses "_Retry|_Abort" (Retry == 1, left;
// Abort == 0, right) vs "_Abort" only.  Returns the selected gadget id.
static int
morphos_oom_requester(size_t size, const char* aOomMsg, bool aRetryable)
{
  char body[256];
  struct EasyStruct es;

  // The stderr line this change must keep (mozalloc_abort prints it too, but
  // the Retry path never reaches mozalloc_abort).
  fputs(aOomMsg, stderr);
  fputs("\n", stderr);
  fflush(stderr);

  snprintf(body, sizeof(body),
    "BlueFox is out of memory.\n\n"
    "Requested: %lu bytes\n"
    "Free:      %lu bytes (largest block %lu bytes)\n\n"
    "%s",
    (unsigned long)size,
    (unsigned long)AvailMem(MEMF_ANY),
    (unsigned long)AvailMem(MEMF_LARGEST | MEMF_ANY),
    aRetryable
      ? "Retry: free memory elsewhere, then retry.\n"
        "Abort: crash BlueFox (as it did before this change)."
      : "BlueFox will now crash (as it did before this change).");

  es.es_StructSize = sizeof(es);
  es.es_Flags = 0;
  es.es_Title = (UBYTE*)"BlueFox: out of memory";
  es.es_TextFormat = (UBYTE*)body;
  es.es_GadgetFormat = aRetryable ? (UBYTE*)"_Retry|_Abort" : (UBYTE*)"_Abort";

  return (int)EasyRequestArgs(NULL, &es, NULL, NULL);
}
#endif

void
mozalloc_handle_oom(size_t size)
{
    char oomMsg[] = OOM_MSG_LEADER OOM_MSG_DIGITS OOM_MSG_TRAILER;
    const size_t requested = size;

    // NB: this is handle_oom() stage 1, which simply aborts on OOM.
    // we might proceed to a stage 2 in which an attempt is made to
    // reclaim memory

    if (gAbortHandler)
        gAbortHandler(size);

    format_oom_msg(oomMsg, size);

#ifdef __MORPHOS__
    // The single native OOM choke point for retryable allocations.  Intuition
    // numbers request gadgets left-to-right 1..N with the last (rightmost) as
    // 0, so "_Retry|_Abort" yields Retry == 1 and Abort == 0.  Retry returns
    // into the moz_x* retry loop; Abort (and any other result) falls through
    // to mozalloc_abort and reproduces today's trap.
    if (morphos_oom_requester(requested, oomMsg, true) == 1) {
      return;  // Retry
    }
#endif

    mozalloc_abort(oomMsg);
}

#ifdef __MORPHOS__
void
mozalloc_handle_oom_abort(size_t size)
{
    char oomMsg[] = OOM_MSG_LEADER OOM_MSG_DIGITS OOM_MSG_TRAILER;
    const size_t requested = size;

    if (gAbortHandler)
        gAbortHandler(size);

    format_oom_msg(oomMsg, size);

    // Abort-only: no retry loop exists at the call sites (NS_ABORT_OOM), so
    // returning would leave the caller with an unallocated buffer.  Whatever
    // the "_Abort" requester reports, mozalloc_abort() follows and the function
    // never returns.
    morphos_oom_requester(requested, oomMsg, false);
    mozalloc_abort(oomMsg);
}
#endif

void
mozalloc_set_oom_abort_handler(mozalloc_oom_abort_handler handler)
{
    gAbortHandler = handler;
}
