/* Char8Asm.S -- word-at-a-time latin1/byte equality for BlueFox (PPC32, BE).
 *
 * bool morphos_eq8(const uint8_t* aOne, const uint8_t* aTwo, size_t aLen)
 *   r3 = aOne, r4 = aTwo, r5 = aLen.  Returns true when all aLen bytes match.
 *   Declared in mfbt/MorphOSChar16.h, called from PodEqualChars8().
 *
 * This is Char16Asm.S's structure with the unit width changed from 16 bits to
 * 8: same accumulate-then-test body, same 16-byte (four-word) unrolled group,
 * same one-unit-at-a-time lead-in.  It replaces PodEqual<Latin1Char> and the
 * libnix memcmp it falls back to above 128 bytes: memcmp is 5 instructions and
 * two branches per byte in the shipping binary, this is 23 instructions per
 * 16 bytes (1.4 per byte) with two branches per 16 bytes.
 *
 * Equality only: there is no ordering result, so the difference accumulator is
 * tested once per 16-byte group (a mismatch costs at most one group past the
 * first differing byte) and once at the end.  Every caller that needs the sign
 * of the first difference keeps memcmp.
 *
 * Alignment: word loads are only issued when both pointers have the same
 * address modulo 4.  Equal parity and not aligned takes a lead-in one byte at a
 * time (both move together, so equal parity is preserved); differing parity
 * cannot be word compared, so it takes the scalar loop -- which is the code
 * that ships today, i.e. no worse than the status quo.  A misaligned lwz is
 * slow (and can trap) on PPC32, so this file never issues one.
 *
 * No overread: the word loop consumes floor(aLen / 4) complete words, the
 * remaining aLen & 3 bytes are loaded with lbz.  The four-word group is only
 * entered with at least four words left.
 *
 * ABI: PPC32 SysV, arguments r3.., result r3.  Frameless leaf: no stack, no
 * callee-saved register (r14-r31) and no non-volatile FPR/VR is touched, r2
 * (the MorphOS EmulHandle) is never read or written, lr is the caller's.
 * Scratch use is r0, r6-r12, CR0 and the cr0 field only; CTR is untouched.
 */

	.text

	.align	4
	.globl	morphos_eq8
	.type	morphos_eq8,@function
morphos_eq8:
	cmpwi	cr0,%r5,0
	beq-	cr0,.Le8_true		/* empty range compares equal */
	andi.	%r6,%r3,3
	andi.	%r7,%r4,3
	cmpw	cr0,%r6,%r7
	bne-	cr0,.Le8_scalar		/* differing parity: scalar loop */
	cmpwi	cr0,%r6,0
	beq+	cr0,.Le8_words
	/* both k mod 4, k != 0: step bytes until both are word aligned */
.Le8_lead:
	lbz	%r6,0(%r3)
	lbz	%r7,0(%r4)
	cmpw	cr0,%r6,%r7
	bne-	cr0,.Le8_false
	addi	%r3,%r3,1
	addi	%r4,%r4,1
	addic.	%r5,%r5,-1
	beq-	cr0,.Le8_true
	andi.	%r6,%r3,3
	bne+	cr0,.Le8_lead

.Le8_words:
	srwi.	%r8,%r5,2		/* whole 32-bit words */
	beq-	cr0,.Le8_tail
	xor	%r11,%r11,%r11		/* difference accumulator */
	cmpwi	cr0,%r8,4
	blt-	cr0,.Le8_two
.Le8_four:
	lwz	%r6,0(%r3)
	lwz	%r7,0(%r4)
	lwz	%r9,4(%r3)
	lwz	%r10,4(%r4)
	xor	%r6,%r6,%r7
	xor	%r9,%r9,%r10
	or	%r11,%r11,%r6
	or	%r11,%r11,%r9
	lwz	%r6,8(%r3)
	lwz	%r7,8(%r4)
	lwz	%r9,12(%r3)
	lwz	%r10,12(%r4)
	xor	%r6,%r6,%r7
	xor	%r9,%r9,%r10
	or	%r11,%r11,%r6
	or.	%r11,%r11,%r9		/* early exit: a mismatch past this
					 * group costs nothing */
	bne-	cr0,.Le8_false
	addi	%r3,%r3,16
	addi	%r4,%r4,16
	addi	%r8,%r8,-4
	cmpwi	cr0,%r8,3
	bgt+	cr0,.Le8_four
.Le8_two:
	cmpwi	cr0,%r8,2
	blt-	cr0,.Le8_one
	lwz	%r6,0(%r3)
	lwz	%r7,0(%r4)
	lwz	%r9,4(%r3)
	lwz	%r10,4(%r4)
	xor	%r6,%r6,%r7
	xor	%r9,%r9,%r10
	or	%r11,%r11,%r6
	or	%r11,%r11,%r9
	addi	%r3,%r3,8
	addi	%r4,%r4,8
	addi	%r8,%r8,-2
.Le8_one:
	cmpwi	cr0,%r8,0		/* one word left over from an odd count */
	beq+	cr0,.Le8_wordtest
	lwz	%r6,0(%r3)
	lwz	%r7,0(%r4)
	xor	%r6,%r6,%r7
	or	%r11,%r11,%r6
	addi	%r3,%r3,4
	addi	%r4,%r4,4
.Le8_wordtest:
	cmpwi	cr0,%r11,0
	bne-	cr0,.Le8_false

.Le8_tail:
	andi.	%r8,%r5,3		/* up to three bytes past the last word */
	beq+	cr0,.Le8_true
.Le8_tailloop:
	lbz	%r6,0(%r3)
	lbz	%r7,0(%r4)
	cmpw	cr0,%r6,%r7
	bne-	cr0,.Le8_false
	addi	%r3,%r3,1
	addi	%r4,%r4,1
	addic.	%r8,%r8,-1
	bne+	cr0,.Le8_tailloop

.Le8_true:
	li	%r3,1
	blr
.Le8_false:
	li	%r3,0
	blr

.Le8_scalar:
	lbz	%r6,0(%r3)
	lbz	%r7,0(%r4)
	cmpw	cr0,%r6,%r7
	bne-	cr0,.Le8_false
	addi	%r3,%r3,1
	addi	%r4,%r4,1
	addic.	%r5,%r5,-1
	bne+	cr0,.Le8_scalar
	b	.Le8_true

	.size	morphos_eq8,.-morphos_eq8
