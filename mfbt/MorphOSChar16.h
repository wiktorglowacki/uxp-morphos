/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * Word-at-a-time string equality for BlueFox.
 *
 * PodEqualChars16() and PodEqualChars8() are drop-ins for PodEqual<> over
 * char16_t and over bytes (latin1/char).  On MorphOS/PowerPC and above the
 * entry threshold the body is the 32-bit word loop in
 * mfbt/morphoscompat/Char16Asm.S and Char8Asm.S: one branch per sixteen bytes
 * instead of one per unit, and the difference is accumulated over a 16-byte
 * group and tested once per group, so a mismatch costs at most one group past
 * the first differing unit instead of the whole buffer.  The portable element
 * loop stays in charge below the thresholds -- see them below.
 */

#ifndef mozilla_MorphOSChar16_h
#define mozilla_MorphOSChar16_h

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "mozilla/Attributes.h"
#include "mozilla/PodOperations.h"

namespace mozilla {

/*
 * Compares aLen units for equality, word at a time.  Defined in Char16Asm.S and
 * Char8Asm.S; declared on every target because the only thing that decides
 * whether they are called is the pair of helpers below.
 *
 * Shape: char16_t is packed high half first on this big-endian target, so an
 * unsigned 32-bit compare of two words is exactly the equality test for the
 * two units they hold -- no byte swapping anywhere.  Both pointers must have
 * the same address modulo 4; a one-unit lead-in handles the both-2-mod-4
 * case, and differing parity falls back to the scalar loop inside the leaf.
 * The byte leaf has the same shape with a one-byte lead-in.
 * Neither leaf reads past aOne/aTwo + aLen.
 */
extern "C" bool morphos_eq16(const char16_t* aOne, const char16_t* aTwo, size_t aLen);
extern "C" bool morphos_eq8(const uint8_t* aOne, const uint8_t* aTwo, size_t aLen);

#if defined(XP_MORPHOS) && defined(__PPC__) && defined(__GNUC__)

/*
 * Below these lengths the call and the leaf's prologue cost more than the
 * element loop saves (crossover is ~4 units, so 8 keeps short strings inline).
 * There is no upper cut: libnix's memcmp is 5 instructions and 2 branches per
 * byte, whereas the assembly leaves are ~20 instructions per 16 bytes.
 */
enum { kMorphOSEq8MinUnits = 8,
       kMorphOSEq16MinUnits = 8 };

#endif

MOZ_ALWAYS_INLINE bool
PodEqualChars16(const char16_t* aOne, const char16_t* aTwo, size_t aLen)
{
#if defined(XP_MORPHOS) && defined(__PPC__) && defined(__GNUC__)
  if (aLen >= kMorphOSEq16MinUnits) {
    return morphos_eq16(aOne, aTwo, aLen);
  }
#endif
  return PodEqual(aOne, aTwo, aLen);
}

MOZ_ALWAYS_INLINE bool
PodEqualChars8(const uint8_t* aOne, const uint8_t* aTwo, size_t aLen)
{
#if defined(XP_MORPHOS) && defined(__PPC__) && defined(__GNUC__)
  /*
   * The word loop needs the two pointers at the same address modulo 4, and
   * differing parity can never be word compared on PPC32.  Those three pairs
   * in four keep PodEqual: measured, the leaf's byte loop costs more than both
   * memcmp and the element loop it replaces (benchmarks/asm-proto "ship-mixed"
   * vs "ref": 1.34x at 64 bytes, 1.27x at 1 KiB), so routing them to the leaf
   * would be a regression for no gain.
   */
  if (aLen >= kMorphOSEq8MinUnits &&
      (((uintptr_t)aOne ^ (uintptr_t)aTwo) & 3) == 0) {
    return morphos_eq8(aOne, aTwo, aLen);
  }
#endif
  return PodEqual(aOne, aTwo, aLen);
}

/*
 * Equality of aLen units of a character type that is chosen by the caller's
 * instantiation.  This exists because nsTSubstring.cpp is compiled twice, once
 * per character type: the char16_t and char overloads must reach a leaf, and
 * any other unit width must keep memcmp.
 */
template <typename T>
MOZ_ALWAYS_INLINE bool
PodEqualUnits(const T* aOne, const T* aTwo, size_t aLen)
{
  return !memcmp(aOne, aTwo, aLen * sizeof(T));
}

MOZ_ALWAYS_INLINE bool
PodEqualUnits(const char16_t* aOne, const char16_t* aTwo, size_t aLen)
{
  return PodEqualChars16(aOne, aTwo, aLen);
}

/* nsACString's unit.  Latin1Char is `unsigned char`, so jsstr.cpp's
 * latin1/latin1 branch passes its pointers to PodEqualChars8() directly. */
MOZ_ALWAYS_INLINE bool
PodEqualUnits(const char* aOne, const char* aTwo, size_t aLen)
{
  return PodEqualChars8(reinterpret_cast<const uint8_t*>(aOne),
                        reinterpret_cast<const uint8_t*>(aTwo), aLen);
}

} // namespace mozilla

#endif /* mozilla_MorphOSChar16_h */
