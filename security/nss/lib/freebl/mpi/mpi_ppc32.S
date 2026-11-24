/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* 32-bit PowerPC multiply-accumulate for the MP_NO_MP_WORD build.
 *
 * mpi.c's own versions of s_mpv_mul_d, s_mpv_mul_d_add and
 * s_mpv_mul_d_add_prop (mpi.c:4222-4320) run the MP_MUL_DxD half-digit
 * expansion, because mpi.h:84 selects mp_digit = unsigned long long on this
 * target and mpi.h:89 then forces MP_NO_MP_WORD.  On a 32-bit core that is
 * four mullw/mulhwu pairs plus a chain of compares and increments per 64-bit
 * digit; the loop body GCC 15 produces for it is 54 instructions
 * (obj-e5500-o3nv/.../mpi.o, and the same 54 on the g4 lane).
 *
 * These leaves do the same arithmetic with addc/adde/addze carry chains: no
 * data-dependent branches at all (mpi.c's fallback branches inside the digit
 * loop, which costs more than the instruction count suggests), 33
 * instructions per digit for s_mpv_mul_d_add_prop and mul_d_add, 28 for
 * mul_d.
 *
 * Digit layout: mp_digit is 64 bits, so a[i] is a big-endian pair of 32-bit
 * words -- word 0 is the high half, word 1 the low half.  b arrives as the
 * two halves of the argument (see the ABI note below).
 *
 * ABI (PowerPC32 SysV, which is what ppc-morphos-gcc implements here --
 * checked against a call site emitted by GCC, not against a document): a
 * 64-bit argument occupies two consecutive GPRs, high word first, with no
 * even-pair alignment requirement.
 *   r3 = a, r4 = a_len, r5 = b >> 32, r6 = b & 0xFFFFFFFF, r7 = c
 * No result.  r14-r19 are callee-saved and are the only registers touched
 * beyond r0 and r3-r12; r1/r2/r13 are left alone and nothing is called, so LR
 * is not saved.  Baseline PPC32 only (mullw/mulhwu/addc/adde/addze/lwzu/stwu
 * exist on both the 7450 and the e5500), so there is no per-lane variant.
 *
 * Carry-out convention, identical to mpi.c's C bodies: the 128-bit sum
 * (product + carry + c) is computed exactly and anything above bit 127 is
 * dropped, which is what the reference gets from its 64-bit mp_digit adds and
 * their "if (a0b0 < carry) ++a1b1" fixups.  The assembly is therefore
 * bit-exact with the C for arbitrary digit values, not only for valid mp_int
 * data -- 0xFF-filled limbs included.
 */

#if defined(__ppc__) || defined(__powerpc__)
#if !defined(__powerpc64__) && !defined(_ARCH_PPC64)

	.text

/* Register roles, shared by all three entry points.  The product words are
 * loaded directly into the registers that the carry chain consumes, which is
 * why several of them are named for their last use and not their first. */
/* Every register operand below is a macro: this assembler takes "%rN" or a
 * bare register number, and a macro that expands to a number is the only form
 * that survives the preprocessor intact here.
 *
 * r0 is used as a zero register and is loaded with `li` in the prologue.
 * `addze rD,0` and `addic rD,0,imm` do NOT read the literal zero on this
 * target -- only `addi`/`addis` do -- so a chain step that needs "0 + CA"
 * must name a register that holds 0.  Verified on the machine: with r0 =
 * 0x12345678 and CA = 1, `addze rD,0` returns 0x12345679, not 1 -- measured
 * on the target, because the offline emulator had it the other way round.
 * `addic r0,r0,0` likewise leaves r0 alone, so keeping r0 at 0 is all that is
 * needed and the CA clears stay one instruction. */
#define r0	0		/* a real register: kept at 0 for the whole call	*/
#define rSP	1		/* stack pointer				*/
#define r14	14		/* the six callee-saved registers, saved as	*/
#define r15	15		/* a block; each also has a role name below	*/
#define r16	16
#define r17	17
#define r18	18
#define r19	19
#define rA	3		/* a - 8, walked with lwzu 8(rA)	*/
#define rN	4		/* a_len, copied into CTR		*/
#define rBHI	5		/* b >> 32				*/
#define rBLO	6		/* b & 0xFFFFFFFF			*/
#define rC	7		/* c - 8, walked with stwu 8(rC)	*/
#define rCLL	8		/* running carry, bits 0..31		*/
#define rCLH	9		/* running carry, bits 32..63		*/
#define rA0	10		/* p0 then "A" = carry + c partial sum	*/
#define rA1	11		/* p0's high half, then A bits 32..63	*/
#define rQL	12		/* p1 then the low half of q = p1 + p2	*/
#define rQH	14		/* p1's high half, then q bits 32..63	*/
#define rP3L	15		/* alo at load time, then p3 low	*/
#define rQX	16		/* p2's high half, then q bit 64	*/
#define rP3H	17		/* p3 high				*/
#define rCLO	18		/* p2 low at load time, then c's words	*/
#define rA2	19		/* ahi at load time, then A bit 64	*/

/* p0..p3 = the four 32x32 partial products of a[i] * b.  a[i] arrives as a
 * big-endian word pair: word 0 is the high half, word 1 the low half. */
#define MPV_MULTS						\
	lwzu	rA2,8(rA)		/* a word 0 = high half		*/ ;\
	lwz	rP3L,4(rA)		/* a word 1, rA was just bumped	*/ ;\
	mullw	rA0,rP3L,rBLO		/* p0 = alo * blo		*/ ;\
	mulhwu	rA1,rP3L,rBLO					   ;\
	mullw	rQL,rP3L,rBHI		/* p1 = alo * bhi		*/ ;\
	mulhwu	rQH,rP3L,rBHI					   ;\
	mullw	rCLO,rA2,rBLO		/* p2 = ahi * blo		*/ ;\
	mulhwu	rQX,rA2,rBLO					   ;\
	mullw	rP3L,rA2,rBHI		/* p3 = ahi * bhi		*/ ;\
	mulhwu	rP3H,rA2,rBHI		/* ahi is dead after this pair	*/

/* q = p1 + p2, a 65-bit value: rQX:rQH:rQL.  This is the term that is
 * shifted left by 32 bits, so neither the carry nor c[i] may be folded in
 * here -- they belong with p0, below. */
#define MPV_Q							\
	addic	r0,r0,0			/* CA = 0 (r0 stays 0)		*/ ;\
	addc	rQL,rQL,rCLO					   ;\
	adde	rQH,rQH,rQX					   ;\
	addze	rQX,r0			/* qx = CA			*/

/* A = p0 + carry, as a 65-bit value: rA2:rA1:rA0 */
#define MPV_ACARRY						\
	addic	r0,r0,0						   ;\
	addc	rA0,rA0,rCLL					   ;\
	adde	rA1,rA1,rCLH					   ;\
	addze	rA2,r0

/* A += c[i].  Loads do not touch CA, so the two words are loaded between the
 * chain steps rather than kept in registers across the whole digit. */
#define MPV_ACC							\
	lwz	rCLO,12(rC)		/* c word 1 = low half		*/ ;\
	addc	rA0,rA0,rCLO					   ;\
	lwz	rCLO,8(rC)		/* c word 0 = high half		*/ ;\
	adde	rA1,rA1,rCLO					   ;\
	addze	rA2,rA2

/* Assemble the 128-bit result: (p3 << 64) + (q << 32) + A, dropping anything
 * above bit 127 exactly as mpi.c's 64-bit mp_digit arithmetic does. */
#define MPV_ASSEMBLE						\
	addc	rA1,rA1,rQL		/* Plo bits 32..63		*/ ;\
	adde	rQH,rQH,rA2		/* Phi bits 0..31		*/ ;\
	addze	rQX,rQX						   ;\
	addc	rP3L,rP3L,rQH					   ;\
	adde	rP3H,rP3H,rQX		/* Phi bits 32..63		*/

/* store the result digit and carry it into the next iteration */
#define MPV_STORE						\
	stwu	rA1,8(rC)					   ;\
	stw	rA0,4(rC)		/* rC was bumped by the stwu	*/ ;\
	mr	rCLL,rP3L					   ;\
	mr	rCLH,rP3H

#define MPV_PROLOG						\
	stwu	rSP,-48(rSP)					   ;\
	stw	r14,8(rSP)					   ;\
	stw	r15,12(rSP)					   ;\
	stw	r16,16(rSP)					   ;\
	stw	r17,20(rSP)					   ;\
	stw	r18,24(rSP)					   ;\
	stw	r19,28(rSP)					   ;\
	li	r0,0						/* r0 = 0, stays 0	*/ ;\
	li	rCLL,0						   ;\
	li	rCLH,0						   ;\
	mtctr	rN						   ;\
	addi	rA,rA,-8					   ;\
	addi	rC,rC,-8

#define MPV_EPILOG						\
	lwz	r14,8(rSP)					   ;\
	lwz	r15,12(rSP)					   ;\
	lwz	r16,16(rSP)					   ;\
	lwz	r17,20(rSP)					   ;\
	lwz	r18,24(rSP)					   ;\
	lwz	r19,28(rSP)					   ;\
	addi	rSP,rSP,48					   ;\
	blr

/* void s_mpv_mul_d(const mp_digit *a, mp_size a_len, mp_digit b, mp_digit *c)
 *   c[0..a_len-1] = a[0..a_len-1] * b ; c[a_len] = carry */
	.align	4
	.globl	s_mpv_mul_d
	.type	s_mpv_mul_d,@function
s_mpv_mul_d:
	MPV_PROLOG
	cmpwi	rN,0
	beq-	2f
	.align	4
1:	MPV_MULTS
	MPV_Q
	MPV_ACARRY
	MPV_ASSEMBLE
	MPV_STORE
	bdnz	1b
2:	addi	rC,rC,8		/* also c when a_len == 0	*/
	stw	rCLH,0(rC)
	stw	rCLL,4(rC)
	MPV_EPILOG
	.size	s_mpv_mul_d,.-s_mpv_mul_d

/* void s_mpv_mul_d_add(const mp_digit *a, mp_size a_len, mp_digit b,
 *                      mp_digit *c)
 *   c[0..a_len-1] += a[0..a_len-1] * b ; c[a_len] = carry */
	.align	4
	.globl	s_mpv_mul_d_add
	.type	s_mpv_mul_d_add,@function
s_mpv_mul_d_add:
	MPV_PROLOG
	cmpwi	rN,0
	beq-	2f
	.align	4
1:	MPV_MULTS
	MPV_Q
	MPV_ACARRY
	MPV_ACC
	MPV_ASSEMBLE
	MPV_STORE
	bdnz	1b
2:	addi	rC,rC,8
	stw	rCLH,0(rC)
	stw	rCLL,4(rC)
	MPV_EPILOG
	.size	s_mpv_mul_d_add,.-s_mpv_mul_d_add

/* void s_mpv_mul_d_add_prop(const mp_digit *a, mp_size a_len, mp_digit b,
 *                           mp_digit *c)
 *   c[0..a_len-1] += a[0..a_len-1] * b, then the residual carry is
 *   propagated as far as it goes -- as in mpi.c, not to a fixed length. */
	.align	4
	.globl	s_mpv_mul_d_add_prop
	.type	s_mpv_mul_d_add_prop,@function
s_mpv_mul_d_add_prop:
	MPV_PROLOG
	cmpwi	rN,0
	beq-	3f
	.align	4
1:	MPV_MULTS
	MPV_Q
	MPV_ACARRY
	MPV_ACC
	MPV_ASSEMBLE
	MPV_STORE
	bdnz	1b
3:	addi	rC,rC,8
	or.	rA0,rCLL,rCLH
	beq-	5f
	.align	4
4:	/* carry += c[i] is a 64-bit add whose wrap becomes the next carry, so
	 * after the first step the carry is always 0 or 1 -- same as mpi.c. */
	lwz	rQH,0(rC)
	lwz	rQL,4(rC)
	addic	r0,r0,0
	addc	rQL,rQL,rCLL
	adde	rQH,rQH,rCLH
	addze	rCLL,r0
	li	rCLH,0
	stw	rQH,0(rC)
	stw	rQL,4(rC)
	addi	rC,rC,8
	or.	rA0,rCLL,rCLH
	bne-	4b
5:	MPV_EPILOG
	.size	s_mpv_mul_d_add_prop,.-s_mpv_mul_d_add_prop

#endif /* !__powerpc64__ */
#endif /* __ppc__ || __powerpc__ */
