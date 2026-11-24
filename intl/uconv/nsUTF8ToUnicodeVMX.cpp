/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Keep AltiVec instructions out of the baseline decoder and CPU dispatch.
#include "nscore.h"
#include <algorithm>
#include <altivec.h>

namespace mozilla {
namespace VMX {

// Safe to use with aligned and unaligned addresses
#define LoadUnaligned(return, index, target, MSQ, LSQ, mask) \
{ \
  LSQ = vec_ldl(index + 15, target); \
  return = vec_perm(MSQ, LSQ, mask); \
}

// Based broadly on the SSE2 version -- Cameron Kaiser
// Unaligned version by Tobias Netzel

void
Convert_ascii_run(const char *&src, char16_t *&dst, int32_t len) {
	int32_t i = 0;
	int32_t alignLen =
		std::min(len, int32_t(((-NS_PTR_TO_UINT32(dst)) & 0xf) / sizeof(char16_t)));
	// Not worth doing if < 16 bytes.
	if (len - alignLen > 15) {
		// Align destination to a 16-byte boundary.
		for (; i < alignLen; i++) {
			if (src[i] & 0x80U) {
				src += i;
				dst += i;
				len -= i;
				return;
			}
			dst[i] = static_cast<unsigned char>(src[i]);
		}

		// Watch the offset. If we are at a point where our dst and
		// src are both 16-byte aligned, use aligned stores. Let
		// failure fall through to the bottom to catch byte-by-byte
		// moves. This is not as efficient as the SSE2 version because
		// unaligned stores are much more difficult on AltiVec.
		// However, OS X usually gives us allocations that are aligned.

		int32_t maxIndex = len - 17;

		register vector unsigned char in, out1, out2;
		register vector unsigned char zeroes = vec_splat_u8(0);
		register const vector unsigned char bit7 = vec_sl( vec_splat_u8( 1 ), vec_splat_u8( 7 ) );
		int32_t ourDstOffset = i * 2;
		if ((NS_PTR_TO_UINT32(&src[i]) & 15) == 0) {
			// Aligned version (typical path)
			for (; i < maxIndex; i += 16, ourDstOffset += 32) {
				in = vec_ldl(i, (unsigned char *)src);
				if (vec_any_ge(in, bit7)) break; // NOT RETURN!
				// Convert, essentially, char to short.
				out1 = vec_mergeh(zeroes, in);
				out2 = vec_mergel(zeroes, in);
				vec_st(out1, ourDstOffset, (unsigned char *)dst);
				vec_st(out2, ourDstOffset + 16, (unsigned char *)dst);
			}
		}
		else {
			// Unaligned version
			register vector unsigned char mask = vec_lvsl(i, (unsigned char *)src);
			register vector unsigned char vector1 = vec_ldl(i, (unsigned char *)src);
			register vector unsigned char vector2;
			for (; i < maxIndex; i += 16, ourDstOffset += 32) {
				LoadUnaligned(in, i, (unsigned char *)src, vector1, vector2, mask);
				if (vec_any_ge(in, bit7)) break; // NOT RETURN!
				// Convert, essentially, char to short.
				out1 = vec_mergeh(zeroes, in);
				out2 = vec_mergel(zeroes, in);
				vec_st(out1, ourDstOffset, (unsigned char *)dst);
				vec_st(out2, ourDstOffset + 16, (unsigned char *)dst);
				vector1 = vector2;
			}
		}
		// Don't bother with half moves.
	}

	// finish off byte by byte
	for (; i < len && (src[i] & 0x80U) == 0; i++) {
		dst[i] = static_cast<unsigned char>(src[i]);
	}
	src += i;
	dst += i;
	len -= i;
}

} // namespace VMX
} // namespace mozilla
