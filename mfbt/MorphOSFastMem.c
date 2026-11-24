/* -*- Mode: C; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* Keep SDK copies/moves; scalar fills use bounded words.
 * AltiVec builds retain the SDK pending mixed native VM benchmark results.
 * Per-file compiler flags prevent loop recognition from calling memset again.
 */

#if defined(XP_MORPHOS) && !defined(__ALTIVEC__)

#include <stddef.h>
#include <stdint.h>

typedef uint32_t AliasWord __attribute__((__may_alias__));

void*
memset(void* aDst, int aC, size_t aN)
{
  uint8_t* dst = (uint8_t*)aDst;
  const uint8_t byte = (uint8_t)aC;
  if (aN >= 4) {
    while (aN && ((uintptr_t)dst & 3)) {
      *dst++ = byte;
      aN--;
    }
    uint32_t pattern = (uint32_t)byte * 0x01010101u;
    AliasWord* dst4 = (AliasWord*)dst;
    while (aN >= 32) {
      dst4[0] = dst4[1] = dst4[2] = dst4[3] = pattern;
      dst4[4] = dst4[5] = dst4[6] = dst4[7] = pattern;
      dst4 += 8;
      aN -= 32;
    }
    while (aN >= 4) {
      *dst4++ = pattern;
      aN -= 4;
    }
    dst = (uint8_t*)dst4;
  }
  while (aN--) {
    *dst++ = byte;
  }
  return aDst;
}

#endif /* XP_MORPHOS && !__ALTIVEC__ */
