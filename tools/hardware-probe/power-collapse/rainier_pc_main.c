// SPDX-License-Identifier: GPL-2.0-only
/*
 * BlackBerry Q5 (Rainier, MSM8960): standalone power collapse, one core, once.
 *
 * Test module. Loading it does nothing. Commands go to
 * /sys/kernel/debug/rainier_pc/cmd, the answer is read from the same file:
 *
 *   diag             TrustZone's own collapse and warm-boot counters (read-only)
 *   setaddr          give TrustZone cpu_resume_arm as warm-boot address (both CPUs)
 *   wfi <cpu> <ms>   the same path as pc, but a plain WFI instead of the SMC
 *   pc <cpu> <ms>    switch the core off; a timer wakes it after <ms>
 *
 * The SMC is the one BB10 uses (read from its code in RAM at 0x810a53d4,
 * 2026-12-27): r0 = 0x00402000 (service 1, command 2), r2 = 1 if the L2 goes
 * down too, else 0. The SAW2 sequence at index 2 is the same in BB10 and in
 * mainline's spm_reg_8064_cpu. Order follows CAF msm-3.4 pm-8x60.c.
 */
#include <linux/completion.h>
#include <linux/cpu_pm.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/hrtimer.h>
#include <linux/io.h>
#include <linux/kprobes.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/smp.h>
#include <linux/uaccess.h>

#define TZ_DIAG_PHYS	0x2A03D000	/* pointed to by IMEM + 0x720 */
#define TZ_DIAG_MAGIC	0x747a6461
#define SAW_PHYS(cpu)	(0x02089000 + 0x10000 * (cpu))
#define SAW_SPM_CTL	0x20
#define SPM_IDX_STBY	0
#define SPM_IDX_SPC	2
#define MPM_PHYS	0x00200000
#define MPM_SCLK	0x24

int rainier_pc_smc(unsigned long l2_off);

static int (*p_cpu_suspend)(unsigned long, int (*)(unsigned long));
static u32 (*p_tz_smc)(u32, u32, u32 *);
static unsigned long p_resume;

/* kprobes cannot find cpu_suspend: pass its address from /proc/kallsyms */
static unsigned long cpu_suspend_addr;
module_param(cpu_suspend_addr, ulong, 0400);

static struct platform_device *pdev;
static struct dentry *dir;
static void __iomem *diag, *saw[2], *mpm;
static DEFINE_MUTEX(lock);
static char out[1536];
static int len;
static bool addr_set;

#define say(fmt, ...) do {						\
	pr_emerg("rainier-pc: " fmt "\n", ##__VA_ARGS__);		\
	len += scnprintf(out + len, sizeof(out) - len, fmt "\n",	\
			 ##__VA_ARGS__);				\
} while (0)

struct job {
	int cpu, ms, ret;
	bool really;
	u32 sclk0, sclk1;
	u64 kt0, kt1;
	struct completion done;
};
static struct job job;
static struct hrtimer waker;

static unsigned long lookup(const char *name)
{
	struct kprobe kp = { .symbol_name = name };
	unsigned long a;

	if (register_kprobe(&kp))
		return 0;
	a = (unsigned long)kp.addr;
	unregister_kprobe(&kp);
	return a;
}

static void show_diag(const char *when)
{
	u32 off = readl(diag + 0x10), i, c;

	if (readl(diag) != TZ_DIAG_MAGIC || off > 0x400) {
		say("%s: no TrustZone diag block", when);
		return;
	}
	for (c = 0; c < 2; c++) {
		u32 w[5];

		for (i = 0; i < 5; i++)
			w[i] = readl(diag + off + 24 * c + 4 * i);
		say("%s: cpu%u warmboot in %u out %u, collapse in %u out %u, jump 0x%08x",
		    when, c, w[0], w[1], w[2], w[3], w[4]);
	}
}

struct addr_call { u32 pa, r0, used; };

static void addr_smc(void *p)
{
	struct addr_call *c = p;

	c->r0 = p_tz_smc(c->pa, 4096, &c->used);
}

static void set_addr(void)
{
	struct addr_call c = {};
	dma_addr_t pa;
	u32 *b = dma_alloc_coherent(&pdev->dev, PAGE_SIZE, &pa, GFP_KERNEL);

	if (!b) {
		say("no buffer");
		return;
	}
	/* legacy SCM: header, {flags, address}, response header */
	b[0] = 0x24;
	b[1] = 0x10;
	b[2] = 0x18;
	b[3] = (1 << 10) | 1;			/* SCM_SVC_BOOT, SCM_BOOT_ADDR */
	b[4] = 0x02 | 0x04;			/* warm boot, CPU1 and CPU0 */
	b[5] = __pa_symbol((void *)p_resume);
	mb();
	c.pa = pa;
	smp_call_function_single(0, addr_smc, &c, true);
	say("set warm-boot address 0x%08x: r0 %d, %u smc, response %x/%x/%x",
	    b[5], (int)c.r0, c.used, b[6], b[7], b[8]);
	addr_set = !c.r0 && b[8] == 1;
	dma_free_coherent(&pdev->dev, PAGE_SIZE, b, pa);
}

static void spm_index(int cpu, u32 idx)
{
	u32 v = readl_relaxed(saw[cpu] + SAW_SPM_CTL);

	v = (v & ~(0x7f << 4)) | idx << 4 | 1;
	writel_relaxed(v, saw[cpu] + SAW_SPM_CTL);
	while (readl_relaxed(saw[cpu] + SAW_SPM_CTL) != v)
		cpu_relax();
	mb();
}

static enum hrtimer_restart wake_fn(struct hrtimer *t)
{
	return HRTIMER_NORESTART;
}

static int finisher(unsigned long l2_off)
{
	return rainier_pc_smc(l2_off);
}

static void plain_wfi(void)
{
	u32 c;

	asm volatile("mrc p15, 7, %0, c15, c0, 5" : "=r" (c));
	asm volatile("mcr p15, 7, %0, c15, c0, 5\n isb\n dsb\n wfi\n"
		     "mcr p15, 7, %1, c15, c0, 5\n isb"
		     : : "r" (c & ~BIT(17)), "r" (c) : "memory");
}

static int job_fn(void *p)
{
	struct job *j = p;
	unsigned long flags;
	u32 avs, v;

	hrtimer_start(&waker, ms_to_ktime(j->ms), HRTIMER_MODE_REL_PINNED);
	local_irq_save(flags);
	j->kt0 = ktime_get_ns();
	j->sclk0 = readl(mpm + MPM_SCLK);
	if (!j->really) {
		plain_wfi();
		j->ret = 0;
	} else {
		j->ret = cpu_pm_enter();
		if (!j->ret) {
			asm volatile("mrc p15, 7, %0, c15, c1, 7" : "=r" (avs));
			asm volatile("mcr p15, 7, %0, c15, c1, 7\n isb" : : "r" (0));
			spm_index(j->cpu, SPM_IDX_SPC);
			j->ret = p_cpu_suspend(0, finisher);
			if (!j->ret) {
				/* CAF msm_pm_collapse_exit for 0x51xx04xx; BB10 too */
				asm volatile("mrc p15, 7, %0, c15, c0, 2" : "=r" (v));
				asm volatile("mcr p15, 7, %0, c15, c0, 2\n isb"
					     : : "r" (v & ~0x400));
			}
			spm_index(j->cpu, SPM_IDX_STBY);
			asm volatile("mcr p15, 7, %0, c15, c1, 7\n isb" : : "r" (avs));
			cpu_pm_exit();
		}
	}
	j->sclk1 = readl(mpm + MPM_SCLK);
	j->kt1 = ktime_get_ns();
	local_irq_restore(flags);
	hrtimer_cancel(&waker);
	complete(&j->done);
	return 0;
}

static void nothing(void *p) { }

static void run(int cpu, int ms, bool really)
{
	static call_single_data_t csd = CSD_INIT(nothing, NULL);
	struct task_struct *t;

	if (cpu < 0 || cpu > 1 || !cpu_online(cpu) || ms < 5 || ms > 10000) {
		say("cpu 0-1, 5-10000 ms");
		return;
	}
	if (really && !addr_set) {
		say("setaddr first");
		return;
	}
	job = (struct job){ .cpu = cpu, .ms = ms, .really = really };
	init_completion(&job.done);
	hrtimer_setup(&waker, wake_fn, CLOCK_MONOTONIC, HRTIMER_MODE_REL_PINNED);
	show_diag("before");
	t = kthread_create(job_fn, &job, "rainier_pc");
	if (IS_ERR(t)) {
		say("no thread");
		return;
	}
	kthread_bind(t, cpu);
	wake_up_process(t);
	if (!wait_for_completion_timeout(&job.done, msecs_to_jiffies(ms + 2000))) {
		say("cpu%d is NOT back after %d ms; sending an interrupt", cpu, ms + 2000);
		show_diag("late");
		smp_call_function_single_async(cpu, &csd);
		if (!wait_for_completion_timeout(&job.done, HZ)) {
			say("cpu%d is LOST", cpu);
			show_diag("lost");
			return;
		}
		say("the interrupt woke it");
	}
	say("cpu%d %s: ret %d (0 = %s), kernel clock %llu us, sleep clock %u us",
	    cpu, really ? "pc" : "wfi", job.ret, really ? "was off" : "woke",
	    div_u64(job.kt1 - job.kt0, 1000),
	    (u32)div_u64((u64)(job.sclk1 - job.sclk0) * 1000000, 32765));
	show_diag("after");
}

static ssize_t cmd_write(struct file *f, const char __user *u, size_t n, loff_t *o)
{
	char b[32];
	int cpu, ms;
	ssize_t r = n;

	if (n >= sizeof(b) || copy_from_user(b, u, n))
		return -EINVAL;
	b[n] = 0;
	mutex_lock(&lock);
	len = 0;
	if (sysfs_streq(b, "diag"))
		show_diag("now");
	else if (sysfs_streq(b, "setaddr"))
		set_addr();
	else if (sscanf(b, "wfi %d %d", &cpu, &ms) == 2)
		run(cpu, ms, false);
	else if (sscanf(b, "pc %d %d", &cpu, &ms) == 2)
		run(cpu, ms, true);
	else
		r = -EINVAL;
	mutex_unlock(&lock);
	return r;
}

static ssize_t cmd_read(struct file *f, char __user *u, size_t n, loff_t *o)
{
	return simple_read_from_buffer(u, n, o, out, len);
}

static const struct file_operations cmd_fops = {
	.owner = THIS_MODULE, .write = cmd_write, .read = cmd_read,
};

static int __init pc_init(void)
{
	if (!of_machine_is_compatible("blackberry,rainier"))
		return -ENODEV;
	p_cpu_suspend = (void *)cpu_suspend_addr;
	p_tz_smc = (void *)lookup("rainier_tz_smc");
	p_resume = lookup("cpu_resume_arm");
	if (!p_cpu_suspend || !p_tz_smc || !p_resume) {
		pr_err("rainier-pc: symbols: %d %d %d\n", !!p_cpu_suspend, !!p_tz_smc, !!p_resume);
		return -ENOENT;
	}
	pdev = platform_device_register_simple("rainier-pc", -1, NULL, 0);
	if (IS_ERR(pdev))
		return PTR_ERR(pdev);
	diag = ioremap(TZ_DIAG_PHYS, 0x1000);
	saw[0] = ioremap(SAW_PHYS(0), 0x1000);
	saw[1] = ioremap(SAW_PHYS(1), 0x1000);
	mpm = ioremap(MPM_PHYS, 0x1000);
	if (!diag || !saw[0] || !saw[1] || !mpm ||
	    dma_coerce_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32))) {
		platform_device_unregister(pdev);
		return -ENOMEM;
	}
	dir = debugfs_create_dir("rainier_pc", NULL);
	debugfs_create_file("cmd", 0600, dir, NULL, &cmd_fops);
	pr_info("rainier-pc: ready, resume entry 0x%08lx\n",
		(unsigned long)__pa_symbol((void *)p_resume));
	return 0;
}
module_init(pc_init);

static void __exit pc_exit(void)
{
	debugfs_remove(dir);
	iounmap(diag);
	iounmap(saw[0]);
	iounmap(saw[1]);
	iounmap(mpm);
	platform_device_unregister(pdev);
}
module_exit(pc_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("BlackBerry Q5: single-core power collapse test");
