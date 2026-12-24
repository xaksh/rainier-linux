// SPDX-License-Identifier: GPL-2.0-only
/*
 * Rainier (BlackBerry Q5, MSM8960): scale the Krait L2 clock with the CPUs.
 *
 * krait-cc only re-applies the L2 rate BB10 left (1350 MHz) at probe and
 * nothing scales it afterwards, so the L2 HFPLL runs at 1.35 GHz even when
 * both cores sit at 384 MHz.  Follow the faster core: lowering the L2 clock
 * at an unchanged L2/memory voltage is always safe, and the highest level is
 * exactly the rate BB10 runs.  Raises happen before a CPU speeds up, drops
 * after it has slowed down.
 *
 *   /sys/module/rainier_l2_scale/parameters/l2_khz   current L2 rate
 *   /sys/module/rainier_l2_scale/parameters/pin_max  1 = hold L2 at max
 */
#include <linux/clk.h>
#include <linux/cpufreq.h>
#include <linux/cpumask.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_clk.h>
#include <linux/workqueue.h>

#define L2_MAX_HZ	1350000000UL

static const struct {
	unsigned int cpu_khz;	/* fastest core at or below this ... */
	unsigned long l2_hz;	/* ... runs L2 at this rate */
} l2_map[] = {
	{  486000,  384000000 },
	{  972000,  810000000 },
	{ UINT_MAX, L2_MAX_HZ },
};

static struct clk *l2_clk;
static DEFINE_MUTEX(l2_lock);
static unsigned int cpu_khz[NR_CPUS];
static unsigned long l2_cur_hz;
static unsigned int l2_khz;
module_param(l2_khz, uint, 0444);
static bool pin_max;
static unsigned int changes;
module_param(changes, uint, 0444);

static void l2_apply(void);

/* Writing pin_max applies at once, not at the next cpufreq transition. */
static int pin_max_set(const char *val, const struct kernel_param *kp)
{
	int ret = param_set_bool(val, kp);

	if (ret || !l2_clk)
		return ret;
	mutex_lock(&l2_lock);
	l2_apply();
	mutex_unlock(&l2_lock);
	return 0;
}

static const struct kernel_param_ops pin_max_ops = {
	.set = pin_max_set,
	.get = param_get_bool,
};
module_param_cb(pin_max, &pin_max_ops, &pin_max, 0644);

static void l2_apply(void)
{
	unsigned int fastest = 0, cpu;
	unsigned long want = L2_MAX_HZ;
	int i, ret;

	for_each_online_cpu(cpu)
		fastest = max(fastest, cpu_khz[cpu]);
	if (!READ_ONCE(pin_max)) {
		for (i = 0; i < ARRAY_SIZE(l2_map); i++) {
			if (fastest <= l2_map[i].cpu_khz) {
				want = l2_map[i].l2_hz;
				break;
			}
		}
	}
	if (want == l2_cur_hz)
		return;
	ret = clk_set_rate(l2_clk, want);
	if (ret) {
		pr_warn_ratelimited("rainier-l2: set %lu Hz failed: %d\n", want, ret);
		return;
	}
	l2_cur_hz = clk_get_rate(l2_clk);
	l2_khz = l2_cur_hz / 1000;
	changes++;
}

static int l2_cpufreq_notify(struct notifier_block *nb, unsigned long event,
			     void *data)
{
	struct cpufreq_freqs *freqs = data;
	bool up = freqs->new > freqs->old;
	unsigned int cpu;

	if ((event == CPUFREQ_PRECHANGE && !up) ||
	    (event == CPUFREQ_POSTCHANGE && up))
		return NOTIFY_OK;

	mutex_lock(&l2_lock);
	for_each_cpu(cpu, freqs->policy->cpus)
		cpu_khz[cpu] = freqs->new;
	l2_apply();
	mutex_unlock(&l2_lock);
	return NOTIFY_OK;
}

static struct notifier_block l2_nb = {
	.notifier_call = l2_cpufreq_notify,
};

static int rainier_l2_attach(void)
{
	struct of_phandle_args spec = { .args_count = 1, .args = { 4 /* l2_mux */ } };
	unsigned int cpu;
	struct clk *clk;
	int ret;

	spec.np = of_find_compatible_node(NULL, NULL, "qcom,krait-cc-v1");
	if (!spec.np)
		return -ENODEV;
	clk = of_clk_get_from_provider(&spec);
	of_node_put(spec.np);
	if (IS_ERR(clk))
		return PTR_ERR(clk);

	/* Until cpufreq reports a core, assume it runs at full speed. */
	for_each_possible_cpu(cpu)
		cpu_khz[cpu] = cpufreq_quick_get(cpu) ?: UINT_MAX;
	l2_cur_hz = clk_get_rate(clk);
	l2_khz = l2_cur_hz / 1000;
	l2_clk = clk;

	ret = cpufreq_register_notifier(&l2_nb, CPUFREQ_TRANSITION_NOTIFIER);
	if (ret) {
		clk_put(l2_clk);
		l2_clk = NULL;
		return ret;
	}
	pr_info("rainier-l2: Krait L2 scaling on, L2 @ %u kHz, levels 384/810/1350 MHz\n",
		l2_khz);
	return 0;
}

/* krait-cc can probe after the initcalls (deferred); retry for 60 s. */
static void rainier_l2_retry(struct work_struct *work);
static DECLARE_DELAYED_WORK(l2_work, rainier_l2_retry);
static unsigned int l2_tries;

static void rainier_l2_retry(struct work_struct *work)
{
	int ret = rainier_l2_attach();

	if (ret == -EPROBE_DEFER && ++l2_tries < 60) {
		schedule_delayed_work(&l2_work, HZ);
		return;
	}
	if (ret)
		pr_warn("rainier-l2: not enabled: %d\n", ret);
}

static int __init rainier_l2_init(void)
{
	schedule_delayed_work(&l2_work, 0);
	return 0;
}

static void __exit rainier_l2_exit(void)
{
	cancel_delayed_work_sync(&l2_work);
	if (!l2_clk)
		return;
	cpufreq_unregister_notifier(&l2_nb, CPUFREQ_TRANSITION_NOTIFIER);
	mutex_lock(&l2_lock);
	clk_set_rate(l2_clk, L2_MAX_HZ);
	mutex_unlock(&l2_lock);
	clk_put(l2_clk);
}

late_initcall_sync(rainier_l2_init);
module_exit(rainier_l2_exit);
MODULE_DESCRIPTION("Rainier Krait L2 clock scaling");
MODULE_LICENSE("GPL");
