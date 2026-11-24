/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * Weak C++ fallbacks for symbols that live in mozglue (which the programs
 * link) but are branched to from inside the intermediate libxul blob: this
 * toolchain's ld cannot encode a branch against an undefined symbol, so the
 * blob link needs a definition, and the ET_REL blob keeps its relocations so
 * the final program link binds mozglue's strong definition instead.  These
 * bodies therefore normally never run -- but they must still be correct, so
 * HashBytes() is the algorithm from mfbt/HashFunctions.cpp verbatim.
 */

#include <string.h>
#include <stdlib.h>

#include "mozilla/HashFunctions.h"

namespace mozilla {

__attribute__((weak)) size_t
HashBytes(const void* aBytes, size_t aLength)
{
  uint32_t hash = 0;
  const char* b = reinterpret_cast<const char*>(aBytes);

  /* Walk word by word. */
  size_t i = 0;
  for (; i < aLength - (aLength % sizeof(size_t)); i += sizeof(size_t)) {
    /* Do an explicitly unaligned load of the data. */
    size_t data;
    memcpy(&data, b + i, sizeof(data));

    hash = AddToHash(hash, data, sizeof(data));
  }

  /* Get the remaining bytes. */
  for (; i < aLength; i++) {
    hash = AddToHash(hash, b[i]);
  }

  return hash;
}

} // namespace mozilla

/* The C++ runtime is not linked on this port, so the vtable entry for a pure
 * virtual call has no definition; the G4 link rejects the Skia reference with
 * "relocation truncated to fit: R_PPC_REL24 against undefined symbol".
 * Defining it here (weak ICU references do not satisfy the link) gives the
 * standard abort-on-call behaviour. */
extern "C" void
__cxa_pure_virtual()
{
  abort();
}
