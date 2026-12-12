// SPDX-License-Identifier: GPL-2.0-only
/*
 * ipi_lat.c - Rainier Phase 4 probe: how long does a synchronous IPI take
 * to be serviced by another CPU?  Used to test the hypothesis that a Krait
 * core in SAW2 retention (cpuidle state1) is not woken promptly by SGIs.
 * Read-only w.r.t. hardware: it only calls smp_call_function_single().
 *
 *   taskset -c 0 insmod ipi_lat.ko target=1 n=200 gap_ms=20
 */
#include <linux/module.h>
#include <linux/smp.h>
#include <linux/ktime.h>
#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/sort.h>

static int target = 1;
module_param(target, int, 0444);
static int n = 200;
module_param(n, int, 0444);
static int gap_ms = 20;
module_param(gap_ms, int, 0444);

static void ipi_nop(void *info) { }

static int cmp_s64(const void *a, const void *b)
{
	s64 x = *(const s64 *)a, y = *(const s64 *)b;

	return x < y ? -1 : x > y;
}

static int __init ipi_lat_init(void)
{
	s64 *d;
	int i, from;

	if (n < 1 || n > 10000 || !cpu_online(target))
		return -EINVAL;
	d = kcalloc(n, sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;
	from = raw_smp_processor_id();
	for (i = 0; i < n; i++) {
		ktime_t t0;

		msleep(gap_ms);		/* let the target go idle */
		t0 = ktime_get();
		smp_call_function_single(target, ipi_nop, NULL, 1);
		d[i] = ktime_us_delta(ktime_get(), t0);
	}
	sort(d, n, sizeof(*d), cmp_s64, NULL);
	pr_info("ipi_lat: cpu%d->cpu%d n=%d gap=%dms us: min %lld p50 %lld p90 %lld p99 %lld max %lld\n",
		from, target, n, gap_ms, d[0], d[n / 2], d[n * 9 / 10],
		d[n * 99 / 100], d[n - 1]);
	kfree(d);
	return -EAGAIN;	/* report and unload */
}

module_init(ipi_lat_init);
MODULE_DESCRIPTION("Rainier IPI service latency probe");
MODULE_LICENSE("GPL");
