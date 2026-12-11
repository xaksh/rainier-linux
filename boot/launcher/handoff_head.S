/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Rainier bare-metal transfer stub (MSM8960 / BlackBerry Q5 R094).
 *
 * This is the last code that runs before the Linux zImage. The QNX-side root
 * loader (qnx_loader.c) has already:
 *   - placed the zImage at 0x92000000 and the ATAG list at 0x90000100,
 *   - cleaned the D-cache for those physical ranges (so they are in RAM),
 *   - parked the secondary CPU (CPU1) in WFI / powered it down,
 *   - and copied THIS stub to a page that is IDENTITY-mapped (VA == PA),
 * then jumped here with the MMU still on.
 *
 * IMPORTANT: everything between the MMU-disable and the branch must run from
 * that identity-mapped page, because once the MMU is off, PC fetches physical
 * addresses. The loader guarantees VA == PA for this stub's page; this code is
 * position-independent up to the two absolute target addresses it must use
 * (the ATAG list and the zImage), which are fixed physical addresses.
 *
 * On entry to the zImage the ARM boot contract must hold (Documentation/
 * arm/booting.rst): SVC mode, IRQ+FIQ masked, MMU off, D-cache off, r0 = 0,
 * r1 = machine id (ignored here because the zImage carries an appended DTB),
 * r2 = ATAG/DTB pointer.
 */
	.arch	armv7-a
	.text
	.align	2
	.global	rainier_handoff
	.type	rainier_handoff, %function
rainier_handoff:
	/* 1. Mask IRQ+FIQ and force ARM SVC mode. */
	cpsid	if, #0x13

	/* 2. Turn the MMU and caches off in SCTLR (CP15 c1,c0,0). */
	mrc	p15, 0, r4, c1, c0, 0
	bic	r4, r4, #(1 << 0)	@ M:  MMU off
	bic	r4, r4, #(1 << 2)	@ C:  D-cache off
	bic	r4, r4, #(1 << 12)	@ I:  I-cache off
	bic	r4, r4, #(1 << 11)	@ Z:  branch prediction off
	mcr	p15, 0, r4, c1, c0, 0
	isb

	/* 3. Invalidate I-cache, branch predictor and TLBs. */
	mov	r4, #0
	mcr	p15, 0, r4, c7, c5, 0	@ ICIALLU
	mcr	p15, 0, r4, c7, c5, 6	@ BPIALL
	mcr	p15, 0, r4, c8, c7, 0	@ TLBIALL
	dsb
	isb

	/* 4. ARM boot contract registers. */
	mov	r0, #0			@ r0 = 0
	mov	r1, #0			@ r1 = machine id (don't-care; appended DTB)
	movw	r2, #0x0100		@ r2 = 0x90000100 (ATAG list)
	movt	r2, #0x9000

	/* 5. Enter the zImage at 0x92000000. */
	movw	r3, #0x0000
	movt	r3, #0x9200
	bx	r3
	.size	rainier_handoff, . - rainier_handoff

	/* No literal pool, no data: the stub must be fully self-contained so it
	 * can be copied verbatim to the identity-mapped handoff page. */
