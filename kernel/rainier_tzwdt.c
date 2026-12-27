// SPDX-License-Identifier: GPL-2.0-only
/*
 * BlackBerry Q5 (Rainier): TrustZone watchdog pet in place of BB10's bide.
 * Ported from bb2droid board-q20-tzwdt.c to mainline Linux 7.3.8.
 */
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/kexec.h>
#include <linux/module.h>
#include <linux/reboot.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/timer.h>
#include <linux/jiffies.h>
#include <linux/suspend.h>
#include <linux/timekeeping.h>
#include <linux/smp.h>
#include <linux/string.h>
#include <linux/slab.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/mm.h>
#include <crypto/hash.h>
#include <asm/memory.h>

#include "rainier_tz_proto.h"

asmlinkage u32 rainier_tz_smc(u32 cmd_pa, u32 most, u32 *used);

#define Q20_TZ_PERIOD_S		240
#define Q20_TZ_PERIOD_MIN_S	10
#define Q20_TZ_PERIOD_MAX_S	480
#define Q20_TZ_LATEST_S		540
#define Q20_TZ_RETRY_S		10
#define Q20_TZ_SMC_MOST		4096

#define Q20_TZ_PARK_LO		0xBFEFB000
#define Q20_TZ_PARK_END		0xBFFF7000

static const struct {
	u32 lo, last;
} q20_tz_buf_windows[] = {
	{ 0x81CC5000, 0x86432FFF },
	{ 0x8EC00000, 0x8F6FFFFF },
	{ 0x8F800000, 0x8FAFFFFF },
};

enum {
	Q20_TZ_OFF,
	Q20_TZ_NO_PARK,
	Q20_TZ_NO_BLOCK,
	Q20_TZ_BAD_BUF,
	Q20_TZ_NO_SHA,
	Q20_TZ_READY,
	Q20_TZ_PETTING,
};

static const char * const q20_tz_state_names[] = {
	"off", "no-park", "no-block", "bad-buffer", "no-sha256", "ready",
	"petting",
};

static int q20_tz_state = Q20_TZ_NO_PARK;
static bool q20_tz_enabled = true;
static unsigned long q20_tz_park_pa;
static bool q20_tz_park_given;
static unsigned int q20_tz_period_s = Q20_TZ_PERIOD_S;

static struct q20z_block q20_tz_blk;
static u32 q20_tz_counter;
static void __iomem *q20_tz_buf;
static struct shash_desc *q20_tz_desc;
static struct timer_list q20_tz_timer;

static unsigned long q20_tz_pets;
static unsigned long q20_tz_ok;
static unsigned long q20_tz_failed;
static unsigned long q20_tz_skipped;
static unsigned long q20_tz_last_ok;
static unsigned long q20_tz_next;
static u32 q20_tz_last_r0, q20_tz_last_status, q20_tz_last_value;
static u32 q20_tz_last_hdr[3], q20_tz_last_tries;

static int __init q20_tz_setup(char *p)
{
	if (!p)
		return -EINVAL;
	if (!strcmp(p, "off"))
		q20_tz_enabled = false;
	else if (!strcmp(p, "pet"))
		q20_tz_enabled = true;
	else
		return -EINVAL;
	return 0;
}
early_param("q20_tz", q20_tz_setup);

static int __init q20_tz_park_setup(char *p)
{
	if (!p || kstrtoul(p, 0, &q20_tz_park_pa))
		return -EINVAL;
	q20_tz_park_given = true;
	return 0;
}
early_param("q20_park", q20_tz_park_setup);

static int __init q20_tz_period_setup(char *p)
{
	unsigned int s;

	if (!p || kstrtouint(p, 0, &s) || s < Q20_TZ_PERIOD_MIN_S ||
	    s > Q20_TZ_PERIOD_MAX_S)
		return -EINVAL;
	q20_tz_period_s = s;
	return 0;
}
early_param("q20_tz_period", q20_tz_period_setup);

static bool q20_tz_outside_ram(unsigned long pa)
{
	return !(pa & ~PAGE_MASK) && !pfn_valid(__phys_to_pfn(pa));
}

static bool q20_tz_buf_ok(u32 pa)
{
	int i;

	if (!q20_tz_outside_ram(pa))
		return false;
	for (i = 0; i < ARRAY_SIZE(q20_tz_buf_windows); i++)
		if (pa >= q20_tz_buf_windows[i].lo &&
		    pa + PAGE_SIZE - 1 <= q20_tz_buf_windows[i].last)
			return true;
	return false;
}

static noinline void q20_tz_wipe(void *p, size_t n)
{
	memset(p, 0, n);
	asm volatile("" : : "r" (p) : "memory");
}

static int q20_tz_sha256(const u8 *data, unsigned int len, u8 *out)
{
	return crypto_shash_digest(q20_tz_desc, data, len, out);
}

static void q20_tz_pet(void)
{
	u8 in[Q20_TZ_TOKEN_IN_BYTES], token[Q20_TZ_TOKEN_BYTES];
	u32 pa = q20_tz_blk.tzbuf_pa, counter = q20_tz_counter + 1;
	u32 off, val, r0, used = 0, status, bad = 0;
	unsigned int i;
	int ret;
	bool ok;

	q20_tz_token_input(in, counter, q20_tz_blk.h);
	ret = q20_tz_sha256(in, sizeof(in), token);
	q20_tz_wipe(in, sizeof(in));
	if (ret) {
		q20_tz_skipped++;
		pr_err("rainier-tz: SHA-256 failed (%d): no pet sent, counter stays 0x%08x\n",
		       ret, q20_tz_counter);
		return;
	}

	for (i = 0; q20_tz_cmd_step(i, pa, token, &off, &val); i++)
		writel_relaxed(val, q20_tz_buf + off);
	for (i = 0; q20_tz_cmd_step(i, pa, token, &off, &val); i++)
		bad |= readl_relaxed(q20_tz_buf + off) ^ val;
	q20_tz_wipe(token, sizeof(token));
	if (bad) {
		q20_tz_skipped++;
		pr_err("rainier-tz: command did not read back from 0x%08x\n", pa);
		return;
	}

	q20_tz_counter = counter;
	q20_tz_pets++;
	mb();
	r0 = rainier_tz_smc(pa, Q20_TZ_SMC_MOST, &used);

	for (i = 0; i < 3; i++)
		q20_tz_last_hdr[i] = readl_relaxed(q20_tz_buf + 4 * i);
	status = readl_relaxed(q20_tz_buf + Q20_TZ_BUF_STATUS);
	q20_tz_last_value = readl_relaxed(q20_tz_buf + Q20_TZ_BUF_VALUE);
	q20_tz_last_r0 = r0;
	q20_tz_last_status = status;
	q20_tz_last_tries = used;

	ok = !r0 && !status && q20_tz_last_hdr[0] == Q20_TZ_RESP_W0 &&
	     q20_tz_last_hdr[1] == Q20_TZ_RESP_W1 &&
	     q20_tz_last_hdr[2] == Q20_TZ_RESP_W2;
	if (ok) {
		q20_tz_ok++;
		q20_tz_last_ok = jiffies;
		pr_info("rainier-tz: pet %lu counter=0x%08x r0=%d status=%d hdr=%x/%x/%x smc=%u OK\n",
			q20_tz_pets, counter, (int)r0, (int)status,
			q20_tz_last_hdr[0], q20_tz_last_hdr[1],
			q20_tz_last_hdr[2], used);
	} else {
		q20_tz_failed++;
		pr_emerg("rainier-tz: pet %lu counter=0x%08x r0=%d status=%d hdr=%x/%x/%x smc=%u NOT ACCEPTED\n",
			 q20_tz_pets, counter, (int)r0, (int)status,
			 q20_tz_last_hdr[0], q20_tz_last_hdr[1],
			 q20_tz_last_hdr[2], used);
	}
}

static void q20_tz_timer_fn(struct timer_list *t)
{
	unsigned long now, next, latest;

	if (WARN_ON_ONCE(smp_processor_id() != 0)) {
		q20_tz_timer.expires = jiffies + 1;
		add_timer_on(&q20_tz_timer, 0);
		return;
	}

	q20_tz_pet();

	now = jiffies;
	next = now + q20_tz_period_s * HZ;
	latest = q20_tz_last_ok + Q20_TZ_LATEST_S * HZ;
	if (time_after(next, latest)) {
		next = now + Q20_TZ_RETRY_S * HZ;
		if (time_after(latest, next))
			next = latest;
	}
	q20_tz_next = next;
	mod_timer(&q20_tz_timer, next);
}

static ssize_t stats_show(struct device *dev,
			  struct device_attribute *attr, char *buf)
{
	unsigned long now = jiffies;
	ssize_t n;

	n = scnprintf(buf, PAGE_SIZE, "state=%s period_s=%u",
		      q20_tz_state_names[q20_tz_state], q20_tz_period_s);
	if (q20_tz_state < Q20_TZ_READY)
		goto out;
	n += scnprintf(buf + n, PAGE_SIZE - n,
		       " pets=%lu ok=%lu failed=%lu skipped=%lu counter=0x%08x since_ok_s=%lu",
		       q20_tz_pets, q20_tz_ok, q20_tz_failed, q20_tz_skipped,
		       q20_tz_counter, (now - q20_tz_last_ok) / HZ);
	if (q20_tz_state == Q20_TZ_PETTING)
		n += scnprintf(buf + n, PAGE_SIZE - n, " next_s=%ld",
			       (long)(q20_tz_next - now) / HZ);
	if (q20_tz_pets)
		n += scnprintf(buf + n, PAGE_SIZE - n,
			       " last: r0=%d status=%d hdr=%x/%x/%x value=0x%08x smc=%u",
			       (int)q20_tz_last_r0, (int)q20_tz_last_status,
			       q20_tz_last_hdr[0], q20_tz_last_hdr[1],
			       q20_tz_last_hdr[2], q20_tz_last_value,
			       q20_tz_last_tries);
	n += scnprintf(buf + n, PAGE_SIZE - n, " tzbuf=0x%08x park=0x%08lx",
		       q20_tz_blk.tzbuf_pa, q20_tz_park_pa);
out:
	n += scnprintf(buf + n, PAGE_SIZE - n, "\n");
	return n;
}
static DEVICE_ATTR_RO(stats);

static int __init q20_tz_block_init(void)
{
	void __iomem *park;
	u8 raw[Q20Z_BYTES];
	u32 stock_age_ms, w[5];
	int err, i, left = 0;

	if (!of_machine_is_compatible("blackberry,rainier"))
		return 0;
	if (!q20_tz_enabled)
		q20_tz_state = Q20_TZ_OFF;
	if (!q20_tz_park_given) {
		pr_warn("rainier-tz: no q20_park= on cmdline; TZ WDT not petted\n");
		return 0;
	}
	if (q20_tz_park_pa < Q20_TZ_PARK_LO ||
	    q20_tz_park_pa + PAGE_SIZE > Q20_TZ_PARK_END ||
	    !q20_tz_outside_ram(q20_tz_park_pa)) {
		pr_err("rainier-tz: bad q20_park=0x%08lx\n", q20_tz_park_pa);
		return 0;
	}

	park = ioremap(q20_tz_park_pa, PAGE_SIZE);
	if (!park) {
		pr_err("rainier-tz: cannot map park page 0x%08lx\n", q20_tz_park_pa);
		return 0;
	}
	if (!q20_tz_enabled) {
		if (readl(park + Q20Z_OFFSET + Q20Z_O_MAGIC) == Q20Z_MAGIC) {
			memset_io(park + Q20Z_OFFSET + Q20Z_O_H, 0, Q20Z_H_BYTES);
			mb();
		}
		iounmap(park);
		pr_info("rainier-tz: disabled on cmdline\n");
		return 0;
	}

	memcpy_fromio(raw, park + Q20Z_OFFSET, sizeof(raw));
	err = q20z_parse(raw, &q20_tz_blk);
	if (q20z_get32(raw + Q20Z_O_MAGIC) == Q20Z_MAGIC) {
		memset_io(park + Q20Z_OFFSET + Q20Z_O_H, 0, Q20Z_H_BYTES);
		mb();
		for (i = 0; i < Q20Z_H_BYTES; i++)
			left |= readb(park + Q20Z_OFFSET + Q20Z_O_H + i);
	}
	q20_tz_wipe(raw, sizeof(raw));
	iounmap(park);

	q20_tz_state = Q20_TZ_NO_BLOCK;
	if (err != Q20Z_OK) {
		pr_warn("rainier-tz: no usable Q20Z block at 0x%08lx (err=%d)\n",
			q20_tz_park_pa + Q20Z_OFFSET, err);
		return 0;
	}

	q20_tz_counter = q20_tz_blk.counter;
	stock_age_ms = Q20_TZ_PERIOD_MAX_S * 1000;
	if (q20_tz_blk.period_ms &&
	    q20_tz_blk.period_ms <= Q20_TZ_PERIOD_MAX_S * 1000 &&
	    q20_tz_blk.left_ms <= q20_tz_blk.period_ms)
		stock_age_ms = q20_tz_blk.period_ms - q20_tz_blk.left_ms;
	q20_tz_last_ok = jiffies - msecs_to_jiffies(stock_age_ms);
	pr_info("rainier-tz: Q20Z block OK: counter=0x%08x tzbuf=0x%08x period=%u ms left=%u ms pid=%u (wiped=%d)\n",
		q20_tz_blk.counter, q20_tz_blk.tzbuf_pa, q20_tz_blk.period_ms,
		q20_tz_blk.left_ms, q20_tz_blk.pid, !left);

	q20_tz_state = Q20_TZ_BAD_BUF;
	if (!q20_tz_buf_ok(q20_tz_blk.tzbuf_pa)) {
		pr_err("rainier-tz: tzbuf 0x%08x outside allowed QNX RAM\n",
		       q20_tz_blk.tzbuf_pa);
		goto forget;
	}
	q20_tz_buf = ioremap(q20_tz_blk.tzbuf_pa, PAGE_SIZE);
	if (!q20_tz_buf) {
		pr_err("rainier-tz: cannot map tzbuf 0x%08x\n", q20_tz_blk.tzbuf_pa);
		goto forget;
	}
	for (i = 0; i < 4; i++)
		w[i] = readl_relaxed(q20_tz_buf + 4 * i);
	w[4] = readl_relaxed(q20_tz_buf + Q20_TZ_BUF_STATUS);
	pr_info("rainier-tz: stock buf hdr=%x/%x/%x id=%#x status=%#x\n",
		w[0], w[1], w[2], w[3], w[4]);
	q20_tz_state = Q20_TZ_READY;
	return 0;

forget:
	memset(&q20_tz_blk.h, 0, sizeof(q20_tz_blk.h));
	return 0;
}
arch_initcall(q20_tz_block_init);

/*
 * The timer stands still in suspend, TrustZone's clock does not.  Pet right
 * before a suspend and right after it, so that one sleep may last almost the
 * whole 577 s; userspace sets the alarm.
 */
#define Q20_TZ_PM_MIN_S	30
static time64_t q20_tz_pm_pet;

static int q20_tz_pm(struct notifier_block *nb, unsigned long event, void *cmd)
{
	time64_t now = ktime_get_boottime_seconds();

	if (event != PM_SUSPEND_PREPARE && event != PM_POST_SUSPEND)
		return NOTIFY_DONE;
	if (q20_tz_state != Q20_TZ_PETTING ||
	    (q20_tz_pm_pet && now - q20_tz_pm_pet < Q20_TZ_PM_MIN_S))
		return NOTIFY_DONE;
	q20_tz_pm_pet = now;
	timer_delete_sync(&q20_tz_timer);
	q20_tz_timer.expires = jiffies + 1;
	add_timer_on(&q20_tz_timer, 0);
	return NOTIFY_DONE;
}

static struct notifier_block q20_tz_pm_nb = {
	.notifier_call = q20_tz_pm,
};

static void q20_tz_pet_on_cpu0(void *unused)
{
	q20_tz_pet();
}

/*
 * kexec: one last pet, then the block goes back into the park page as the
 * handoff-loader wrote it, with the counter of now. The next kernel takes it
 * from there and wipes the secret again. No pet can follow this one, so a
 * restart that hangs is reset by TrustZone within one stock period (480 s).
 * An ordinary reboot leaves no secret behind.
 */
static int q20_tz_reboot(struct notifier_block *nb, unsigned long code, void *cmd)
{
	u32 period = Q20_TZ_PERIOD_MAX_S * 1000, age;
	struct q20z_block chk;
	void __iomem *park;
	u8 raw[Q20Z_BYTES];

	if (!kexec_in_progress || q20_tz_state != Q20_TZ_PETTING)
		return NOTIFY_DONE;
	timer_shutdown_sync(&q20_tz_timer);
	smp_call_function_single(0, q20_tz_pet_on_cpu0, NULL, true);

	if (q20_tz_blk.period_ms && q20_tz_blk.period_ms < period)
		period = q20_tz_blk.period_ms;
	age = jiffies_to_msecs(jiffies - q20_tz_last_ok);
	q20_tz_blk.counter = q20_tz_counter;
	q20_tz_blk.period_ms = period;
	q20_tz_blk.left_ms = age < period ? period - age : 0;

	park = ioremap(q20_tz_park_pa, PAGE_SIZE);
	if (!park) {
		pr_emerg("rainier-tz: kexec: cannot map the park page; the next kernel cannot pet\n");
		return NOTIFY_DONE;
	}
	q20z_build(raw, &q20_tz_blk);
	memcpy_toio(park + Q20Z_OFFSET, raw, sizeof(raw));
	mb();
	memcpy_fromio(raw, park + Q20Z_OFFSET, sizeof(raw));
	iounmap(park);
	if (q20z_parse(raw, &chk) == Q20Z_OK && chk.counter == q20_tz_counter)
		pr_info("rainier-tz: kexec: counter 0x%08x left to the next kernel, %u ms on the clock\n",
			q20_tz_counter, q20_tz_blk.left_ms);
	else
		pr_emerg("rainier-tz: kexec: the Q20Z block did not read back\n");
	q20_tz_wipe(raw, sizeof(raw));
	q20_tz_wipe(&chk, sizeof(chk));
	q20_tz_wipe(q20_tz_blk.h, sizeof(q20_tz_blk.h));
	q20_tz_state = Q20_TZ_OFF;
	return NOTIFY_DONE;
}

static struct notifier_block q20_tz_reboot_nb = {
	.notifier_call = q20_tz_reboot,
};

static const u8 q20_tz_abc[32] __initconst = {
	0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
	0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
	0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
	0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad,
};

static int __init q20_tz_start(void)
{
	static const char * const names[] = { "sha256-generic", "sha256" };
	struct crypto_shash *tfm = ERR_PTR(-ENOENT);
	struct platform_device *pdev;
	u8 digest[32];
	int i, ret;

	if (!of_machine_is_compatible("blackberry,rainier"))
		return 0;

	pdev = platform_device_register_simple("rainier-tz-wdt", -1, NULL, 0);
	if (!IS_ERR(pdev))
		WARN_ON(device_create_file(&pdev->dev, &dev_attr_stats));

	if (q20_tz_state != Q20_TZ_READY)
		return 0;

	q20_tz_state = Q20_TZ_NO_SHA;
	for (i = 0; i < ARRAY_SIZE(names) && IS_ERR(tfm); i++)
		tfm = crypto_alloc_shash(names[i], 0, 0);
	if (IS_ERR(tfm)) {
		pr_emerg("rainier-tz: no SHA-256 (%ld)\n", PTR_ERR(tfm));
		goto forget;
	}
	q20_tz_desc = kzalloc(sizeof(*q20_tz_desc) + crypto_shash_descsize(tfm),
			      GFP_KERNEL);
	if (!q20_tz_desc || crypto_shash_digestsize(tfm) != sizeof(digest)) {
		pr_emerg("rainier-tz: SHA-256 setup failed\n");
		goto forget;
	}
	q20_tz_desc->tfm = tfm;
	ret = q20_tz_sha256("abc", 3, digest);
	if (ret || memcmp(digest, q20_tz_abc, sizeof(digest))) {
		pr_emerg("rainier-tz: SHA-256 test vector failed (%d)\n", ret);
		goto forget;
	}

	q20_tz_state = Q20_TZ_PETTING;
	pr_info("rainier-tz: petting on CPU0 every %u s (first pet now)\n",
		q20_tz_period_s);
	timer_setup(&q20_tz_timer, q20_tz_timer_fn, TIMER_PINNED);
	q20_tz_timer.expires = jiffies;
	q20_tz_next = jiffies;
	add_timer_on(&q20_tz_timer, 0);
	register_reboot_notifier(&q20_tz_reboot_nb);
	register_pm_notifier(&q20_tz_pm_nb);
	return 0;

forget:
	memset(&q20_tz_blk.h, 0, sizeof(q20_tz_blk.h));
	return 0;
}
device_initcall_sync(q20_tz_start);
