/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * BlackBerry Q5 (Rainier, MSM8960): words shared by rainier_smp.c and
 * rainier_headsmp.S. Plain defines only: included from assembly.
 *
 * Adapted from bb2droid platsmp-q20.h for mainline Linux 7.3.8.
 */
#ifndef __MACH_QCOM_RAINIER_SMP_H
#define __MACH_QCOM_RAINIER_SMP_H

/* Park page layout written by handoff-loader (Q20K block at +0x200). */
#define Q20K_MAGIC		0x200
#define Q20K_VERSION		0x204
#define Q20K_RELEASE		0x208	/* 0 = stay; else stub branches here */
#define Q20K_STATE		0x20C
#define Q20K_LOOKS		0x210
#define Q20K_TAKEN		0x214
#define Q20K_SCTLR		0x218
#define Q20K_MPIDR		0x21C
#define Q20K_MODE		0x220	/* 0 wfe, 1 poll */
#define Q20K_CAP		0x228
#define Q20K_MAGIC_VALUE	0x4B303251	/* "Q20K" */
#define Q20K_PARKED		0x4B500001
#define Q20K_RELEASED		0x4B500002

/* Trace block at park page + 0x800 (0x40 bytes, survives reset). */
#define Q20S_OFFSET		0x800
#define Q20S_BYTES		0x40
#define Q20S_MAGIC		0x00
#define Q20S_STAGE		0x04
#define Q20S_CPSR		0x08
#define Q20S_SCTLR		0x0C
#define Q20S_MPIDR		0x10
#define Q20S_R7			0x14
#define Q20S_R0			0x18
#define Q20S_ACTLR		0x1C
#define Q20S_TTBCR		0x20
#define Q20S_GICC_CTLR		0x24
#define Q20S_GICC_PMR		0x28
#define Q20S_PEN_LOOKS		0x2C
#define Q20S_ATTEMPT		0x30
#define Q20S_DRAINED		0x34
#define Q20S_DRAIN_FIRST	0x38
#define Q20S_MAGIC_VALUE	0x53303251	/* "Q20S" */

/* Q20S_STAGE */
#define Q20S_ST_NONE		0x00
#define Q20S_ST_ENTERED		0x01
#define Q20S_ST_PEN		0x02
#define Q20S_ST_GO		0x03
#define Q20S_ST_C		0x10
#define Q20S_ST_DRAINED		0x12
#define Q20S_ST_SYNCED		0x13
#define Q20S_ST_DYING		0x20	/* cpu_die: on its way back to the stub */
#define Q20S_ST_WRONG_CORE	0xE1

/* struct rainier_smp_boot_words */
#define Q20B_TRACE_PA		0x00
#define Q20B_GO			0x04
#define Q20B_GO_WORD		0x51474F31	/* "1OGQ" */

#define Q20_GICD_PHYS		0x02000000
#define Q20_GICC_PHYS		0x02002000

#endif /* __MACH_QCOM_RAINIER_SMP_H */
