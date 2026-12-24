// SPDX-License-Identifier: GPL-2.0-only
/*
 * Rainier AP (Krait/APCS) watchdog takeover for the BlackBerry Q5 (R094).
 *
 * The Rainier first-boot kernel is entered from a running BB10/QNX by a
 * bare-metal launcher (see docs/rainier-handoff-kernel.md and
 * docs/rainier-watchdog-takeover.md); it is NOT a cold boot. QNX can leave
 * the Krait APCS watchdog armed. Once the launcher stops QNX, nothing
 * services it and it bites after its bark/bite interval, resetting the SoC
 * before any boot output can be read.
 *
 * Addressing follows mainline drivers/watchdog/qcom-wdt.c exactly (verified
 * against the pinned linux-7.3.8 tree on 2026-12-08):
 *
 *   - The qcom-msm8960.dtsi timer@200a000 node carries cpu-offset = <0x80000>
 *     ("We use CPU0's DGT for the watchdog"); qcom-wdt.c adds it to the reg
 *     base before mapping, so the watchdog registers live at 0x0208a000,
 *     NOT at the node's raw 0x0200a000 base. The raw window is a per-CPU
 *     alias that must never be accessed: a read-only probe of it hung the
 *     handset until a watchdog reset (E32, 2026-12-08). This hook maps only
 *     the offset-adjusted base.
 *   - The node matches "qcom,kpss-timer", which qcom-wdt.c maps to the APCS
 *     register layout (reg_offset_data_apcs_tmr):
 *       WDT_RST +0x38   WDT_EN +0x40   WDT_STS +0x44
 *       WDT_BARK_TIME +0x4C   WDT_BITE_TIME +0x5C
 *     The counter runs at the 32768 Hz "sleep" clock rate (the node's 27 MHz
 *     clock-frequency belongs to the GPT/DGT timer, not the WDT).
 *     Device-verified entry values on R094: BARK 0x18ff38 = 50.0 s,
 *     BITE 0x1b7f24 = 55.0 s, EN 0 while idle.
 *   - "qcom,kpss-wdt" (no -msm8960 suffix) is a DIFFERENT layout used by
 *     newer SoCs; this board's node resolves to the APCS layout through its
 *     second compatible, so the hook uses APCS offsets and refuses to run on
 *     a node without a usable reg resource.
 *
 * The upstream qcom_wdt driver cannot run in this kernel: its probe calls
 * devm_clk_get_enabled() for the "sleep" clock, and this kernel deliberately
 * omits COMMON_CLK_QCOM (inherit-state -- it reprograms no clock tree). So
 * we touch the watchdog directly from an early initcall, with no clock at
 * all, early enough (sub-second) to beat any armed interval.
 *
 * Scope: this handles only the AP watchdog. The PM8921/PM8922 PMIC watchdog
 * (needs SSBI) and the TrustZone secure watchdog (needs an SMC) are out of
 * scope here; see docs/rainier-watchdog-takeover.md. Whether BB10 arms them
 * on R094 is confirmed by first-boot behaviour, with the EN/STS entry state
 * this hook prints as the first evidence.
 */
#include <linux/init.h>
#include <linux/io.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/kexec.h>
#include <linux/moduleparam.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/string.h>
#include <linux/syscore_ops.h>

/* APCS layout: what mainline qcom-wdt.c uses for "qcom,kpss-timer"
 * (the msm8960 node's second compatible) -- reg_offset_data_apcs_tmr.
 */
#define RAINIER_WDT_RST		0x38
#define RAINIER_WDT_EN		0x40
#define RAINIER_WDT_STS		0x44
#define RAINIER_WDT_BARK	0x4c
#define RAINIER_WDT_BITE	0x5c

enum { RWDT_DISABLE, RWDT_PET, RWDT_IGNORE };

static int rainier_wdt_mode __initdata = RWDT_DISABLE;

static int __init rainier_wdt_setup(char *s)
{
	if (!strcmp(s, "pet"))
		rainier_wdt_mode = RWDT_PET;
	else if (!strcmp(s, "ignore"))
		rainier_wdt_mode = RWDT_IGNORE;
	else
		rainier_wdt_mode = RWDT_DISABLE; /* "off"/"disable"/default */
	return 1;
}
__setup("rainier.wdt=", rainier_wdt_setup);

/*
 * kexec: the AP watchdog guards the jump. It is armed after the devices are
 * shut down and the next kernel's takeover (an early initcall) disarms it, so
 * a jump that hangs ends in a reset to BB10 after kexec_bite_s and not in a
 * dead phone. 55 s is the bite time BB10 itself uses.
 */
static unsigned int kexec_bite_s = 55;
module_param(kexec_bite_s, uint, 0644);
MODULE_PARM_DESC(kexec_bite_s, "AP watchdog bite time across a kexec, seconds, at most 55 (0: not armed)");

static void __iomem *rainier_wdt_base;

static void rainier_wdt_kexec_arm(void *unused)
{
	u32 ticks = min(kexec_bite_s, 55U) * 32768;

	if (!kexec_in_progress || !ticks)
		return;
	writel_relaxed(0, rainier_wdt_base + RAINIER_WDT_EN);
	writel_relaxed(1, rainier_wdt_base + RAINIER_WDT_RST);
	writel_relaxed(ticks, rainier_wdt_base + RAINIER_WDT_BARK);
	writel_relaxed(ticks, rainier_wdt_base + RAINIER_WDT_BITE);
	writel_relaxed(1, rainier_wdt_base + RAINIER_WDT_EN);
	wmb();
	pr_info("rainier-wdt: kexec: AP watchdog armed, bite in %u s\n",
		ticks / 32768);
}

static const struct syscore_ops rainier_wdt_syscore_ops = {
	.shutdown = rainier_wdt_kexec_arm,
};

static struct syscore rainier_wdt_syscore = {
	.ops = &rainier_wdt_syscore_ops,
};

static int __init rainier_wdt_takeover(void)
{
	struct device_node *np;
	struct resource res;
	u32 cpu_offset;
	void __iomem *base;
	u32 en, sts, bark, bite;

	if (rainier_wdt_mode == RWDT_IGNORE) {
		pr_info("rainier-wdt: ignore requested; leaving AP watchdog as-is\n");
		return 0;
	}

	np = of_find_compatible_node(NULL, NULL, "qcom,kpss-wdt-msm8960");
	if (!np)
		np = of_find_compatible_node(NULL, NULL, "qcom,kpss-timer");
	if (!np) {
		pr_info("rainier-wdt: no AP (kpss) watchdog node in DT; nothing to do\n");
		return 0;
	}

	if (of_property_read_u32(np, "cpu-offset", &cpu_offset))
		cpu_offset = 0;
	if (of_address_to_resource(np, 0, &res)) {
		pr_warn("rainier-wdt: AP watchdog node has no usable reg resource\n");
		of_node_put(np);
		return 0;
	}
	of_node_put(np);

	pr_info("rainier-wdt: AP watchdog node raw base %pa, cpu-offset 0x%x\n",
		&res.start, cpu_offset);
	res.start += cpu_offset;
	res.end += cpu_offset;

	base = ioremap(res.start, resource_size(&res));
	if (!base) {
		pr_warn("rainier-wdt: could not map the AP watchdog at %pa\n",
			&res.start);
		return 0;
	}

	en = readl_relaxed(base + RAINIER_WDT_EN);
	sts = readl_relaxed(base + RAINIER_WDT_STS);
	bark = readl_relaxed(base + RAINIER_WDT_BARK);
	bite = readl_relaxed(base + RAINIER_WDT_BITE);
	pr_info("rainier-wdt: AP watchdog at %pa: EN=0x%x STS=0x%x BARK=0x%x BITE=0x%x (ticks @ 32768 Hz)\n",
		&res.start, en, sts, bark, bite);

	if (rainier_wdt_mode == RWDT_PET) {
		writel_relaxed(1, base + RAINIER_WDT_RST);
		wmb();
		pr_info("rainier-wdt: pet the AP watchdog, left enabled\n");
	} else {
		writel_relaxed(0, base + RAINIER_WDT_EN);
		writel_relaxed(1, base + RAINIER_WDT_RST);
		wmb();
		pr_info("rainier-wdt: AP watchdog disabled for bring-up\n");
	}

	rainier_wdt_base = base;	/* kept for the next kexec */
	register_syscore(&rainier_wdt_syscore);
	return 0;
}
early_initcall(rainier_wdt_takeover);