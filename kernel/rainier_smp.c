// SPDX-License-Identifier: GPL-2.0-only
/*
 * BlackBerry Q5 (Rainier, MSM8960): release CPU1 from handoff-loader's
 * park stub without touching TrustZone, SAW2, or Krait ACC.
 *
 * Mainline Linux 7.3.8 port of bb2droid platsmp-q20.c.
 * Selected via DTS enable-method = "qcom,rainier-park-smp".
 */
#include <linux/cpu.h>
#include <linux/cpumask.h>
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/smp.h>
#include <linux/spinlock.h>
#include <linux/string.h>

#include <asm/cacheflush.h>
#include <asm/cp15.h>
#include <asm/cputype.h>
#include <asm/smp_plat.h>

#include "rainier_smp.h"

#define RAINIER_PARK_LO		0xBFEFB000UL
#define RAINIER_PARK_END	0xBFFF7000UL

extern void rainier_secondary_entry(void);
extern void rainier_secondary_repark(void);
/* arch/arm/kernel/reboot.c: caches and MMU off, then a physical address */
extern void _soft_restart(unsigned long addr, bool disable_l2);

/* The park stub's first instruction: mrc p15, 0, r0, c1, c0, 0 */
#define RAINIER_STUB_WORD0	0xee110f10

struct rainier_smp_boot_words {
	u32 trace_pa;
	u32 go;
};

struct rainier_smp_boot_words rainier_smp_boot __cacheline_aligned = { 0, 0 };
static volatile int rainier_pen_release = -1;

enum { RAINIER_SMP_OFF, RAINIER_SMP_BOOT };
static int rainier_smp_mode = RAINIER_SMP_BOOT;
static unsigned long rainier_smp_park_pa;
static bool rainier_smp_park_given;
static void __iomem *rainier_smp_park;
static void __iomem *rainier_gicd;
static void __iomem *rainier_gicc;
static const char *rainier_smp_why_not;

static bool rainier_smp_lost;
static bool rainier_smp_refused;
static unsigned int rainier_smp_attempts;
static u32 rainier_smp_looks_before, rainier_smp_looks_after;
static u32 rainier_smp_entry_pa;

static DEFINE_SPINLOCK(rainier_boot_lock);

static int __init rainier_smp_setup(char *p)
{
	if (!p)
		return -EINVAL;
	if (!strcmp(p, "off"))
		rainier_smp_mode = RAINIER_SMP_OFF;
	else if (!strcmp(p, "boot") || !strcmp(p, "on"))
		rainier_smp_mode = RAINIER_SMP_BOOT;
	else
		return -EINVAL;
	return 0;
}
early_param("rainier_smp", rainier_smp_setup);

static int __init rainier_smp_park_setup(char *p)
{
	if (!p || kstrtoul(p, 0, &rainier_smp_park_pa))
		return -EINVAL;
	rainier_smp_park_given = true;
	return 0;
}
early_param("q20_park", rainier_smp_park_setup);

static inline u32 rpark_rd(unsigned int off)
{
	return readl_relaxed(rainier_smp_park + off);
}

static inline u32 rtrace_rd(unsigned int off)
{
	return readl_relaxed(rainier_smp_park + Q20S_OFFSET + off);
}

static inline void rtrace_wr(unsigned int off, u32 v)
{
	writel_relaxed(v, rainier_smp_park + Q20S_OFFSET + off);
}

static void rainier_smp_stage(u32 stage)
{
	if (rainier_smp_park) {
		rtrace_wr(Q20S_STAGE, stage);
		mb();
	}
}

static void rainier_write_pen(int val)
{
	rainier_pen_release = val;
	smp_wmb();
	sync_cache_w(&rainier_pen_release);
}

static bool __init rainier_park_ok(unsigned long pa)
{
	return !(pa & ~PAGE_MASK) && pa >= RAINIER_PARK_LO &&
	       pa + PAGE_SIZE <= RAINIER_PARK_END &&
	       !pfn_valid(__phys_to_pfn(pa));
}

static void rainier_smp_log_park(const char *what)
{
	pr_info("rainier-smp: %s: park 0x%08lx magic 0x%08x state 0x%08x release 0x%08x looks %u sctlr 0x%08x mpidr 0x%08x\n",
		what, rainier_smp_park_pa, rpark_rd(Q20K_MAGIC),
		rpark_rd(Q20K_STATE), rpark_rd(Q20K_RELEASE),
		rpark_rd(Q20K_LOOKS), rpark_rd(Q20K_SCTLR),
		rpark_rd(Q20K_MPIDR));
}

static void rainier_smp_log_trace(const char *what)
{
	pr_info("rainier-smp: %s: stage 0x%02x cpsr 0x%08x sctlr 0x%08x mpidr 0x%08x pen_looks %u drained %u first 0x%x\n",
		what, rtrace_rd(Q20S_STAGE), rtrace_rd(Q20S_CPSR),
		rtrace_rd(Q20S_SCTLR), rtrace_rd(Q20S_MPIDR),
		rtrace_rd(Q20S_PEN_LOOKS), rtrace_rd(Q20S_DRAINED),
		rtrace_rd(Q20S_DRAIN_FIRST));
}

/* Runs on CPU1 with MMU on, IRQs masked, before GIC cpuhp init. */
static void rainier_smp_secondary_init(unsigned int cpu)
{
	u32 iar, n = 0, first = 0xffffffff;

	rainier_smp_stage(Q20S_ST_C);

	/* Clear stale QNX PPIs and drain any pending SGIs/PPIs from GICC. */
	if (rainier_gicd && rainier_gicc) {
		writel_relaxed(0xffff0000, rainier_gicd + 0x280);
		mb();
		if (readl_relaxed(rainier_gicc + 0x00) & 1) {
			while (n < 64) {
				iar = readl_relaxed(rainier_gicc + 0x0c);
				if ((iar & 0x3ff) >= 1020)
					break;
				if (!n)
					first = iar;
				writel_relaxed(iar, rainier_gicc + 0x10);
				mb();
				n++;
			}
		}
	}
	if (rainier_smp_park) {
		rtrace_wr(Q20S_DRAINED, n);
		rtrace_wr(Q20S_DRAIN_FIRST, first);
		mb();
	}
	rainier_smp_stage(Q20S_ST_DRAINED);

	rainier_write_pen(-1);

	spin_lock(&rainier_boot_lock);
	spin_unlock(&rainier_boot_lock);
	rainier_smp_stage(Q20S_ST_SYNCED);
}

static int rainier_smp_stub_alive(void)
{
	u32 magic = rpark_rd(Q20K_MAGIC);
	u32 state = rpark_rd(Q20K_STATE);
	u32 sctlr = rpark_rd(Q20K_SCTLR);
	u32 mpidr = rpark_rd(Q20K_MPIDR);
	u32 release = rpark_rd(Q20K_RELEASE);
	int i;

	if (magic != Q20K_MAGIC_VALUE || state != Q20K_PARKED) {
		pr_err("rainier-smp: park page does not show CPU1 parked\n");
		return -ENODEV;
	}
	if ((mpidr & 0xff) != 1 || (sctlr & (CR_M | CR_C))) {
		pr_err("rainier-smp: bad stub state mpidr=0x%08x sctlr=0x%08x\n",
		       mpidr, sctlr);
		return -ENODEV;
	}
	if (release && release != rainier_smp_entry_pa) {
		pr_err("rainier-smp: release word already 0x%08x\n", release);
		return -ENODEV;
	}
	if (rpark_rd(Q20K_CAP)) {
		pr_err("rainier-smp: rehearsal stub (cap != 0)\n");
		return -ENODEV;
	}

	rainier_smp_looks_before = rpark_rd(Q20K_LOOKS);
	for (i = 0; i < 100; i++) {
		dsb_sev();
		udelay(200);
		rainier_smp_looks_after = rpark_rd(Q20K_LOOKS);
		if (rainier_smp_looks_after != rainier_smp_looks_before)
			return 0;
	}
	pr_err("rainier-smp: CPU1 stub not incrementing looks (%u)\n",
	       rainier_smp_looks_before);
	return -ENODEV;
}

static int rainier_smp_wait_stage(u32 want, unsigned int ms)
{
	unsigned long timeout = jiffies + msecs_to_jiffies(ms) + 1;

	do {
		if (rtrace_rd(Q20S_STAGE) == want)
			return 0;
		dsb_sev();
		udelay(50);
	} while (time_before(jiffies, timeout));
	return rtrace_rd(Q20S_STAGE) == want ? 0 : -ETIMEDOUT;
}

static int rainier_smp_release(void)
{
	u32 entry = rainier_smp_entry_pa;
	u32 state, stage;
	int ret;

	ret = rainier_smp_stub_alive();
	if (ret) {
		rainier_smp_log_park("not released");
		return ret;
	}

	pr_info("rainier-smp: CPU1 alive in stub (looks %u -> %u), releasing to 0x%08x\n",
		rainier_smp_looks_before, rainier_smp_looks_after, entry);

	if (rpark_rd(Q20K_RELEASE) != entry) {
		memset_io(rainier_smp_park + Q20S_OFFSET, 0, Q20S_BYTES);
		rtrace_wr(Q20S_MAGIC, Q20S_MAGIC_VALUE);
		mb();
		rainier_smp_boot.trace_pa = rainier_smp_park_pa + Q20S_OFFSET;
		rainier_smp_boot.go = 0;
		smp_wmb();
		sync_cache_w(&rainier_smp_boot);

		writel_relaxed(entry, rainier_smp_park + Q20K_RELEASE);
		mb();
	}
	rtrace_wr(Q20S_ATTEMPT, rainier_smp_attempts);
	mb();
	dsb_sev();

	ret = rainier_smp_wait_stage(Q20S_ST_PEN, 500);
	if (!ret)
		return 0;

	state = rpark_rd(Q20K_STATE);
	stage = rtrace_rd(Q20S_STAGE);
	rainier_smp_log_park("no pen");
	rainier_smp_log_trace("no pen");
	if (state == Q20K_PARKED && stage == Q20S_ST_NONE)
		return -ETIMEDOUT;
	if (stage == Q20S_ST_WRONG_CORE) {
		rainier_smp_refused = true;
		return -ENODEV;
	}
	rainier_smp_lost = true;
	return -EIO;
}

static int rainier_smp_boot_secondary(unsigned int cpu, struct task_struct *idle)
{
	unsigned long timeout;
	u32 stage, cpsr, sctlr, mpidr;
	int ret;

	if (cpu != 1 || !rainier_smp_park)
		return -ENODEV;
	if (rainier_smp_lost || rainier_smp_refused)
		return -EIO;

	rainier_smp_attempts++;
	preset_lpj = loops_per_jiffy;

	stage = rtrace_rd(Q20S_MAGIC) == Q20S_MAGIC_VALUE ?
		rtrace_rd(Q20S_STAGE) : Q20S_ST_NONE;
	if (stage != Q20S_ST_PEN) {
		ret = rainier_smp_release();
		if (ret)
			return ret;
	}

	cpsr = rtrace_rd(Q20S_CPSR);
	sctlr = rtrace_rd(Q20S_SCTLR);
	mpidr = rtrace_rd(Q20S_MPIDR);
	rainier_smp_log_trace("in pen");
	if ((mpidr & 0xff) != 1 || (sctlr & (CR_M | CR_C)) ||
	    (cpsr & MODE_MASK) == USR_MODE) {
		pr_err("rainier-smp: unexpected CPU1 state in pen\n");
		rainier_smp_refused = true;
		return -EIO;
	}

	spin_lock(&rainier_boot_lock);
	rainier_write_pen(cpu_logical_map(cpu));
	rainier_smp_boot.go = Q20B_GO_WORD;
	smp_wmb();
	sync_cache_w(&rainier_smp_boot);
	dsb_sev();

	timeout = jiffies + HZ;
	while (time_before(jiffies, timeout)) {
		smp_rmb();
		if (rainier_pen_release == -1)
			break;
		dsb_sev();
		udelay(10);
	}
	spin_unlock(&rainier_boot_lock);

	if (rainier_pen_release != -1) {
		rainier_smp_lost = true;
		rainier_write_pen(-1);
		rainier_smp_log_trace("no answer");
		pr_crit("rainier-smp: CPU1 timed out after leaving pen (stage=0x%02x)\n",
			rtrace_rd(Q20S_STAGE));
		return -ENOSYS;
	}

	pr_info("rainier-smp: CPU1 released and synced cleanly!\n");
	return 0;
}

#ifdef CONFIG_HOTPLUG_CPU
/* The stub is code we do not own: go back into it only if it is still there. */
static bool rainier_smp_can_disable(unsigned int cpu)
{
	return cpu == 1 && rainier_smp_park && rainier_smp_boot.trace_pa &&
	       rpark_rd(0) == RAINIER_STUB_WORD0 &&
	       rpark_rd(Q20K_MAGIC) == Q20K_MAGIC_VALUE;
}

/*
 * On CPU1, IRQs off: back into the park stub, the state BB10's handoff left
 * CPU1 in. That is also what the next kernel (kexec) expects to find.
 */
static void rainier_smp_cpu_die(unsigned int cpu)
{
	writel_relaxed(0, rainier_smp_park + Q20K_RELEASE);
	writel_relaxed(0, rainier_smp_park + Q20K_STATE);
	writel_relaxed(0, rainier_smp_park + Q20K_LOOKS);
	rainier_smp_stage(Q20S_ST_DYING);
	_soft_restart(__pa_symbol(rainier_secondary_repark), false);
}

static int rainier_smp_cpu_kill(unsigned int cpu)
{
	int i;

	for (i = 0; i < 1000 && rpark_rd(Q20K_STATE) != Q20K_PARKED; i++)
		usleep_range(500, 1000);
	if (rainier_smp_stub_alive()) {
		rainier_smp_log_park("CPU1 did not come back to the stub");
		rainier_smp_lost = true;
		return 0;
	}
	pr_info("rainier-smp: CPU1 parked again (looks %u -> %u)\n",
		rainier_smp_looks_before, rainier_smp_looks_after);
	return 1;
}
#endif

static void __init rainier_smp_prepare_cpus(unsigned int max_cpus)
{
	if (rainier_smp_mode == RAINIER_SMP_OFF) {
		rainier_smp_why_not = "rainier_smp=off";
		goto disable_cpu1;
	}
	if (!rainier_smp_park_given) {
		rainier_smp_why_not = "no q20_park= on cmdline";
		goto disable_cpu1;
	}
	if (!rainier_park_ok(rainier_smp_park_pa)) {
		rainier_smp_why_not = "q20_park= outside preserved window";
		goto disable_cpu1;
	}

	rainier_smp_park = ioremap(rainier_smp_park_pa, PAGE_SIZE);
	if (!rainier_smp_park) {
		rainier_smp_why_not = "ioremap(park) failed";
		goto disable_cpu1;
	}

	rainier_gicd = ioremap(Q20_GICD_PHYS, 0x1000);
	rainier_gicc = ioremap(Q20_GICC_PHYS, 0x1000);
	rainier_smp_entry_pa = __pa_symbol(rainier_secondary_entry);
	rainier_smp_log_park("found");
	return;

disable_cpu1:
	pr_info("rainier-smp: CPU1 stays parked (%s)\n", rainier_smp_why_not);
	set_cpu_present(1, false);
}

static const struct smp_operations rainier_smp_ops __initconst = {
	.smp_prepare_cpus	= rainier_smp_prepare_cpus,
	.smp_secondary_init	= rainier_smp_secondary_init,
	.smp_boot_secondary	= rainier_smp_boot_secondary,
#ifdef CONFIG_HOTPLUG_CPU
	.cpu_die		= rainier_smp_cpu_die,
	.cpu_kill		= rainier_smp_cpu_kill,
	.cpu_can_disable	= rainier_smp_can_disable,
#endif
};
CPU_METHOD_OF_DECLARE(qcom_rainier_smp, "qcom,rainier-park-smp", &rainier_smp_ops);

static int rainier_smp_proc_show(struct seq_file *m, void *v)
{
	seq_printf(m, "cpu1 possible=%d present=%d online=%d\n",
		   cpu_possible(1), cpu_present(1), cpu_online(1));
	if (rainier_smp_why_not)
		seq_printf(m, "parked_reason=%s\n", rainier_smp_why_not);
	seq_printf(m, "attempts=%u lost=%d refused=%d entry_pa=0x%08x\n",
		   rainier_smp_attempts, rainier_smp_lost, rainier_smp_refused,
		   rainier_smp_entry_pa);
	if (rainier_smp_park) {
		seq_printf(m, "park=0x%08lx magic=0x%08x state=0x%08x looks=%u release=0x%08x\n",
			   rainier_smp_park_pa, rpark_rd(Q20K_MAGIC),
			   rpark_rd(Q20K_STATE), rpark_rd(Q20K_LOOKS),
			   rpark_rd(Q20K_RELEASE));
		seq_printf(m, "trace magic=0x%08x stage=0x%02x cpsr=0x%08x sctlr=0x%08x mpidr=0x%08x drained=%u first=0x%x\n",
			   rtrace_rd(Q20S_MAGIC), rtrace_rd(Q20S_STAGE),
			   rtrace_rd(Q20S_CPSR), rtrace_rd(Q20S_SCTLR),
			   rtrace_rd(Q20S_MPIDR), rtrace_rd(Q20S_DRAINED),
			   rtrace_rd(Q20S_DRAIN_FIRST));
	}
	return 0;
}

static int __init rainier_smp_proc_init(void)
{
	proc_create_single("rainier_smp", 0444, NULL, rainier_smp_proc_show);
	return 0;
}
late_initcall(rainier_smp_proc_init);
