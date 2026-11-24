/* Char16Asm.S -- word-at-a-time char16_t equality for BlueFox (PPC32, BE).
 *
 * bool morphos_eq16(const char16_t* aOne, const char16_t* aTwo, size_t aLen)
 *   r3 = aOne, r4 = aTwo, r5 = aLen.  Returns true when all aLen units match.
 *   Declared in mfbt/MorphOSChar16.h, called from PodEqualChars16().
 *
 * Why this beats the C loop: PodEqual<char16_t>'s element loop is
 * branch-per-unit (lhz, addi, lhzu, cmplw, cmpw, beq, and the loop-carried
 * bound test -- 8 instructions per unit on the shipping flags).  Equality
 * needs no ordering and no first-difference index, so the difference is
 * accumulated across a 16-byte group and tested once per group: the four-word
 * body is 23 instructions per 8 units (2.9 per unit) with two branches per 8
 * units, and a mismatch costs at most one group past the first differing unit.
 * The shape was prototyped and measured in benchmarks/asm-proto (ap_eq16,
 * two-word body, 13 per 4 units).
 *
 * Big-endian: char16_t units are packed high half first, so an unsigned
 * 32-bit compare of two words is exactly the equality test for the two units
 * they hold.  Nothing here needs a byte swap or a halfword extract.
 *
 * Alignment: word loads are only issued when both pointers have the same
 * address modulo 4.  Both 4-aligned goes straight to the word loop; both
 * 2 mod 4 takes a one-unit lead-in, after which both are word aligned.
 * Differing parity cannot be word compared without shifts, so it takes the
 * scalar loop -- the code that ships today, i.e. no worse than the status quo.
 * Word loads stay aligned for speed: a misaligned lwz is slow (and can trap)
 * on PPC32, so this file never issues one.
 *
 * No overread: the word loop consumes floor(aLen / 2) complete words and the
 * odd unit, if any, is loaded with lhz afterwards.  The 4-word unrolled body
 * is only entered with at least four words left.
 *
 * ABI: PPC32 SysV, arguments r3.., result r3.  Frameless leaf: no stack, no
 * callee-saved register (r14-r31) and no non-volatile FPR/VR is touched, r2
 * (the MorphOS EmulHandle) is never read or written, lr is the caller's.
 * Scratch use is r0, r6-r12, CR0 and the cr0 field only; CTR is untouched.
 */

	.text

	.align	4
	.globl	morphos_eq16
	.type	morphos_eq16,@function
morphos_eq16:
	cmpwi	cr0,%r5,0
	beq-	cr0,.Leq_true		/* empty range compares equal */
	andi.	%r6,%r3,3
	andi.	%r7,%r4,3
	cmpw	cr0,%r6,%r7
	bne-	cr0,.Leq_scalar		/* differing parity: scalar loop */
	cmpwi	cr0,%r6,0
	beq+	cr0,.Leq_words
	/* both 2 mod 4: one unit in, then both are word aligned */
	lhz	%r6,0(%r3)
	lhz	%r7,0(%r4)
	cmpw	cr0,%r6,%r7
	bne-	cr0,.Leq_false
	addi	%r3,%r3,2
	addi	%r4,%r4,2
	addi	%r5,%r5,-1
	cmpwi	cr0,%r5,0
	beq+	cr0,.Leq_true

.Leq_words:
	srwi.	%r8,%r5,1		/* whole 32-bit words */
	beq-	cr0,.Leq_tail
	xor	%r11,%r11,%r11		/* difference accumulator */
	cmpwi	cr0,%r8,4
	blt-	cr0,.Leq_two
.Leq_four:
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
	bne-	cr0,.Leq_false
	addi	%r3,%r3,16
	addi	%r4,%r4,16
	addi	%r8,%r8,-4
	cmpwi	cr0,%r8,3
	bgt+	cr0,.Leq_four
.Leq_two:
	cmpwi	cr0,%r8,2
	blt-	cr0,.Leq_one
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
.Leq_one:
	cmpwi	cr0,%r8,0		/* one word left over from an odd count */
	beq+	cr0,.Leq_wordtest
	lwz	%r6,0(%r3)
	lwz	%r7,0(%r4)
	xor	%r6,%r6,%r7
	or	%r11,%r11,%r6
	addi	%r3,%r3,4
	addi	%r4,%r4,4
.Leq_wordtest:
	cmpwi	cr0,%r11,0
	bne-	cr0,.Leq_false

.Leq_tail:
	andi.	%r8,%r5,1		/* odd unit length */
	beq+	cr0,.Leq_true
	lhz	%r6,0(%r3)
	lhz	%r7,0(%r4)
	cmpw	cr0,%r6,%r7
	bne-	cr0,.Leq_false

.Leq_true:
	li	%r3,1
	blr
.Leq_false:
	li	%r3,0
	blr

.Leq_scalar:
	lhz	%r6,0(%r3)
	lhz	%r7,0(%r4)
	cmpw	cr0,%r6,%r7
	bne-	cr0,.Leq_false
	addi	%r3,%r3,2
	addi	%r4,%r4,2
	addic.	%r5,%r5,-1
	bne+	cr0,.Leq_scalar
	b	.Leq_true

	.size	morphos_eq16,.-morphos_eq16
