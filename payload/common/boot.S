/*
 * AArch64 startup for the download-agent payload (SoC-selected).
 *
 * The BootROM enters the payload at _start. Per the stock loader sources the
 * entry EL is NOT guaranteed (could be EL3/EL2/EL1), so this code is
 * EL-agnostic: it reads CurrentEL and sets up the vector base, FP/SIMD trap
 * and the generic counter for whichever EL it landed in, then establishes its
 * own stack inside the iRAM window (never the stock DDR stack), clears BSS,
 * and calls main().
 */
	.section .text.boot, "ax"
	.global _start

_start:
	/* Mask interrupts; we poll everything. */
	msr	DAIFSet, #0xf

	/* Figure out the current EL (bits [3:2] of CurrentEL). */
	mrs	x0, CurrentEL
	lsr	x0, x0, #2
	and	x0, x0, #3

	cmp	x0, #3
	b.eq	el3_setup
	cmp	x0, #2
	b.eq	el2_setup
	b	el1_setup

el3_setup:
	/* Vector base + enable FP/SIMD (CPTR_EL3.TFP=0) + counter. */
	adr	x1, vectors
	msr	VBAR_EL3, x1
	msr	CPTR_EL3, xzr
	/* Make the physical counter run / be readable. */
	mrs	x1, CNTHCTL_EL2		/* harmless if trapped; EL3 can set CNTFRQ */
	mov	x1, #0
	msr	CNTVOFF_EL2, x1
	b	stack_setup

el2_setup:
	adr	x1, vectors
	msr	VBAR_EL2, x1
	/* CPTR_EL2.TFP = bit10; clear to allow FP/SIMD. */
	mrs	x1, CPTR_EL2
	bic	x1, x1, #(1 << 10)
	msr	CPTR_EL2, x1
	mov	x1, #0
	msr	CNTVOFF_EL2, x1
	b	stack_setup

el1_setup:
	adr	x1, vectors
	msr	VBAR_EL1, x1
	/* CPACR_EL1.FPEN = bits [21:20] = 0b11 to allow FP/SIMD at EL0/EL1. */
	mrs	x1, CPACR_EL1
	orr	x1, x1, #(3 << 20)
	msr	CPACR_EL1, x1

stack_setup:
	/* SP always in the iRAM window. Use SP_ELx (SPSel = 1). */
	msr	SPSel, #1
	ldr	x1, =__stack_top
	mov	sp, x1

	isb
	dsb	sy

	/* Clear BSS: [__bss_start, __bss_end) in 8-byte strides. */
	ldr	x0, =__bss_start
	ldr	x1, =__bss_end
1:	cmp	x0, x1
	b.hs	2f
	str	xzr, [x0], #8
	b	1b
2:
	dsb	sy
	isb

	bl	main

	/* main() must never return; if it does, sit in a safe spin. */
halt:
	wfe
	b	halt

/*
 * Minimal exception vectors. We never expect to take an exception; if one
 * occurs we land in a tight spin so the failure is observable (hung device
 * rather than silent corruption) and the host times out and recovers.
 */
	.balign 2048
vectors:
	.rept 16
	.balign 128
	b	.
	.endr
