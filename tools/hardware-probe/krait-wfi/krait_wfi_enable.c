// SPDX-License-Identifier: GPL-2.0-only
/*
 * krait_wfi_enable.c - Boot #32 live diagnostic (RECONSTRUCTED).
 *
 * The original source lived in WSL /tmp/krait_wfi_enable_mod (DW_AT_comp_dir
 * of the shipped .ko) and was lost when WSL restarted.  This file was
 * reconstructed on 2026-12-12 from the disassembly and strings of
 * krait_wfi_enable.ko (kept alongside); it produces the same instruction
 * sequence.  The permanent replacement is kernel/patches/0006 v2, which
 * clears bit 17 only around each WFI instead of globally.
 *
 * insmod: clear bit 17 (WFI-as-NOP) of Krait CPMR p15,7,c15,c0,5 on every
 *         online CPU.  Bit 16 (WFE erratum workaround) is left untouched.
 * rmmod:  set bit 17 again.
 */
#include <linux/module.h>
#include <linux/smp.h>
#include <linux/bits.h>

static void clr_bit17(void *unused)
{
	u32 old, rb;

	asm volatile("mrc p15, 7, %0, c15, c0, 5" : "=r"(old));
	asm volatile("mcr p15, 7, %0, c15, c0, 5\n\tisb" : : "r"(old & ~BIT(17)));
	asm volatile("mrc p15, 7, %0, c15, c0, 5" : "=r"(rb));
	pr_info("krait_wfi_enable: cpu%d c15_7_5 0x%08x -> 0x%08x\n",
		smp_processor_id(), old, rb);
}

static void set_bit17(void *unused)
{
	u32 old, rb;

	asm volatile("mrc p15, 7, %0, c15, c0, 5" : "=r"(old));
	asm volatile("mcr p15, 7, %0, c15, c0, 5\n\tisb" : : "r"(old | BIT(17)));
	asm volatile("mrc p15, 7, %0, c15, c0, 5" : "=r"(rb));
	pr_info("krait_wfi_enable: cpu%d restored c15_7_5 0x%08x -> 0x%08x\n",
		smp_processor_id(), old, rb);
}

static int __init krait_wfi_enable_init(void)
{
	on_each_cpu(clr_bit17, NULL, 1);
	return 0;
}

static void __exit krait_wfi_enable_exit(void)
{
	on_each_cpu(set_bit17, NULL, 1);
}

module_init(krait_wfi_enable_init);
module_exit(krait_wfi_enable_exit);
MODULE_DESCRIPTION("Clear Krait c15,c0,5 bit 17 to enable real WFI and SAW2 Retention");
MODULE_LICENSE("GPL");
