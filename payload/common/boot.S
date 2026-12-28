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

	/*
	 * Enable the instruction cache. With the MMU disabled, SCTLR.I=1 still
	 * makes instruction fetches cacheable, so the hot per-byte loops (CRC,
	 * memcpy, poll loops) stop refetching from ~10-cycle iRAM every pass.
	 * Invalidate first to drop any stale lines from before the payload load.
	 * EL-agnostic. D-cache is left off (needs the MMU). Clobbers x9/x10.
	 */
	ic	iallu
	dsb	sy
	isb
	mrs	x9, CurrentEL
	lsr	x9, x9, #2
	and	x9, x9, #3
	cmp	x9, #3
	b.eq	3f
	cmp	x9, #2
	b.eq	4f
	mrs	x10, SCTLR_EL1
	orr	x10, x10, #(1 << 12)
	msr	SCTLR_EL1, x10
	b	5f
3:	mrs	x10, SCTLR_EL3
	orr	x10, x10, #(1 << 12)
	msr	SCTLR_EL3, x10
	b	5f
4:	mrs	x10, SCTLR_EL2
	orr	x10, x10, #(1 << 12)
	msr	SCTLR_EL2, x10
5:	isb

	bl	main

	/* main() must never return; if it does, sit in a safe spin. */
halt:
	wfe
	b	halt

/*
 * Exception vectors. A synchronous exception taken at the current EL on SP_ELx
 * (vector index 4, e.g. a data abort from probing an unmapped/secure address
 * via read-reg) is RECOVERABLE: the handler advances ELR past the faulting
 * instruction and returns, so a bad MMIO read yields a sentinel instead of
 * wedging the device (which would force a power-cycle). All other exceptions
 * still spin so genuine faults stay observable.
 */
	.balign 2048
vectors:
	.balign 128		/* 0x000 CurEL SP0  Sync  */
	b	.
	.balign 128		/* 0x080 CurEL SP0  IRQ   */
	b	.
	.balign 128		/* 0x100 CurEL SP0  FIQ   */
	b	.
	.balign 128		/* 0x180 CurEL SP0  SError*/
	b	.
	.balign 128		/* 0x200 CurEL SPx  Sync  */
	b	sync_spx_recover
	.balign 128		/* 0x280 CurEL SPx  IRQ   */
	b	.
	.balign 128		/* 0x300 CurEL SPx  FIQ   */
	b	.
	.balign 128		/* 0x380 CurEL SPx  SError*/
	b	.
	.balign 128		/* 0x400 LowerEL A64 Sync */
	b	.
	.balign 128		/* 0x480 LowerEL A64 IRQ  */
	b	.
	.balign 128		/* 0x500 LowerEL A64 FIQ  */
	b	.
	.balign 128		/* 0x580 LowerEL A64 SError*/
	b	.
	.balign 128		/* 0x600 LowerEL A32 Sync */
	b	.
	.balign 128		/* 0x680 LowerEL A32 IRQ  */
	b	.
	.balign 128		/* 0x700 LowerEL A32 FIQ  */
	b	.
	.balign 128		/* 0x780 LowerEL A32 SError*/
	b	.

/*
 * Skip the faulting (always 4-byte) instruction and return. EL-agnostic:
 * selects the right ELR_ELx by reading CurrentEL. Clobbers x9/x10, saved on
 * SP_ELx (valid here).
 */
sync_spx_recover:
	stp	x9, x10, [sp, #-16]!
	mrs	x9, CurrentEL
	lsr	x9, x9, #2
	and	x9, x9, #3
	cmp	x9, #3
	b.eq	1f
	cmp	x9, #2
	b.eq	2f
	mrs	x10, ELR_EL1
	add	x10, x10, #4
	msr	ELR_EL1, x10
	b	3f
1:	mrs	x10, ELR_EL3
	add	x10, x10, #4
	msr	ELR_EL3, x10
	b	3f
2:	mrs	x10, ELR_EL2
	add	x10, x10, #4
	msr	ELR_EL2, x10
3:	ldp	x9, x10, [sp], #16
	eret
