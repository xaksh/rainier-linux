// SPDX-License-Identifier: GPL-2.0-only
/*
 * rainier_audio_state - read-only audio hardware state probe (internal audio M1.1).
 *
 * The Q5's internal audio path - a WCD9310 "Tabla" codec over SLIMbus with the
 * Q6 audio DSP - is not yet brought up on mainline: the mainline SLIMbus stack
 * has no msm8960 bus-manager controller (its only Qualcomm controller,
 * qcom-ngd-ctrl.c, is a satellite proxy for msm8916+ where the ADSP is the
 * manager) and there is no WCD9310 driver.  Before the SLIMbus manager
 * controller is written (M1.2), this probe reads - and writes nothing - the
 * hardware that path will live on, so the Q5's ground truth is measured on the
 * handset instead of assumed from the BlackBerry Classic.  It is the equivalent
 * of bb2droid's board-q20-audio.c "q20_audio=state":
 *
 *   clocks:   the applications PLL4 vote and the SLIMbus XO source in the
 *             global clock controller (gcc-msm8960 @ 0x900000).  The LPASS
 *             clock controller itself (qcom,lcc-msm8960 @ 0x28000000 - PLL4,
 *             the SLIMbus core clock, the codec oversampling clocks) is NOT
 *             read here: BB10 leaves the SLIMbus framer clock-gated (its
 *             core clock off when quiet).  The LPASS block is reachable
 *             after the handoff - the mainline lcc-msm8960.c probe reads
 *             0x4 and writes the PLL mux at 0xc4 there at every boot, on
 *             boots that all came up - but the framer is not clocked, so
 *             rainier_slimbus (M1.2a, rainier.slimbus=clocks) brings the
 *             clocks up and wakes the framer before reading the tree.
 *   pins:     TLMM 59-62 (codec master clock, SLIMbus clock, SLIMbus data,
 *             codec interrupt) and the SLIMbus pad slew register.
 *   pmic:     the PM8922 over SSBI - the codec rails L25/S4 and PM GPIO 18
 *             (speaker amplifier, assumed) / 34 (codec reset, assumed).
 *   manager:  the SLIMbus manager @ 0x28080000 is NOT read - its core clock
 *             is gated after the handoff, and an unclocked block stalls the
 *             bus.  It is read in M1.2a, after the framer wake.
 *
 * Nothing is written in any mode.  Enable with the boot option
 * rainier.audio=state  and read the result from dmesg (the probe runs at
 * late_initcall).
 *
 * Register offsets are verified twice over: against the 7.3.8 tree that
 * builds this kernel (gcc-msm8960.c votes PLL4 at 0x34c0/BIT(4);
 * pinctrl-msm8960.c uses ctl_reg 0x1000+0x10n / io_reg 0x1004+0x10n) and
 * against bb2droid's device-verified Q20 audio bring-up (patch 0066:
 * BB_PLL_ENA_SC0, SLIMBUS_XO_SRC_CLK_CTL @ 0x2628, the SLIMbus pad slew
 * register @ 0x207C, pins 59-62) - the last two are not modelled by the
 * mainline drivers but are the same physical MSM8960 blocks.  Values that
 * rest on an assumption for the Q5 are marked [assumed].
 *
 * Post-mortem, Boots #41/#42 - CLOSED with decoded evidence: #42's pstore
 * oops record was recovered from the ramoops region and deflate-decoded
 * (artifacts/rainier-sysadmin/boot42-record-dmesg.txt): "Unable to handle
 * kernel paging request at virtual address efc6c4c0 when read", PC
 * rainier_audio_state_init+0x74, faulting word e5921000 (LDR r1,[r2]),
 * PID 1 (swapper/0), trace rainier_audio_state_init <- do_one_initcall <-
 * kernel_init_freeable <- kernel_init.  The fault VA is the GCC ioremap
 * base (0xefc69000, which the oops attributes to this function's first
 * ioremap) + 0x34C0 - the very first readl, 0x24C0 past the end of the
 * SZ_4K map.  An oops in PID 1 panics the kernel; the handset then sat
 * until the TZ watchdog (284 s left at the handoff; the PMIC WDT was
 * disarmed by rainier.tft=off) reset it to BB10.  v1 carried the identical
 * SZ_4K mapping and identical first read, so #41 died the same way - the
 * earlier "unclocked LPASS stalls the bus" theory for #41 is retired: the
 * GCC read faults long before any LPASS access could be reached.  The
 * mappings now cover the full dtsi reg windows and a BUILD_BUG_ON pins
 * every offset inside them.
 */

#define pr_fmt(fmt) "rainier-audio: " fmt

#include <linux/build_bug.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/printk.h>
#include <linux/sizes.h>
#include <linux/ssbi.h>
#include <linux/string.h>

/* ---- physical blocks (qcom-msm8960.dtsi) ---------------------------------- */
/* The LPASS blocks - the clock controller at 0x28000000 and the SLIMbus
 * manager at 0x28080000 - are deliberately absent: the SLIMbus framer is
 * clock-gated after the handoff and an unclocked block stalls the bus (see
 * the header); M1.2a (rainier_slimbus.c) reads them after the framer wake.
 *
 * BLOCK_MAP_SZ is each block's dtsi reg window (qcom-msm8960.dtsi: gcc reg
 * <0x900000 0x4000>, tlmm reg <0x800000 0x4000>).  Every offset read through
 * these mappings must stay inside it: Boot #42 mapped only SZ_4K and faulted
 * on the first readl (GCC 0x34c0, TLMM 0x13b0+ all sit past 0x1000) - an
 * unmapped-VA oops inside the late_initcall, i.e. in PID 1, which panics the
 * kernel; the handset watchdog then reset it back to BB10. */

#define GCC_PHYS	0x00900000	/* qcom,gcc-msm8960, reg size 0x4000 */
#define TLMM_PHYS	0x00800000	/* qcom,msm8960-pinctrl, reg size 0x4000 */
#define BLOCK_MAP_SZ	SZ_16K	/* the dtsi reg window - never shrink */

/* ---- global clock controller (offsets from GCC_PHYS) ---------------------- */

/* PLL vote register: gcc-msm8960.c's pll4_vote/pll8_vote/pll14_vote vote here
 * with BIT(4)/BIT(8)/BIT(14); bb2droid's Q20 audio probe (patch 0066) calls
 * it BB_PLL_ENA_SC0 and read it on real hardware. */
#define GCC_PLL_ENA_SC0	0x34C0
#define GCC_PLL4_VOTE	BIT(4)	/* the applications vote for PLL4 */
/* SLIMBUS_XO_SRC_CLK_CTL: bb2droid patch 0066 (MSM_CLK_CTL_BASE + 0x2628),
 * read on the Q20; mainline gcc-msm8960.c does not model it (SLIMBUS_H_RESET
 * sits at 0x2620) but it is the same physical block, and GCC is clocked in a
 * running kernel. */
#define GCC_SLIM_XO_SRC	0x2628

/* ---- TLMM (offsets from TLMM_PHYS; pinctrl-msm8960.c layout) -------------- */

/* ctl_reg/io_reg verified against pinctrl-msm8960.c: .ctl_reg = 0x1000 +
 * 0x10 * id, .io_reg = 0x1004 + 0x10 * id. */
#define TLMM_CFG(n)	(0x1000 + 0x10 * (n))
#define TLMM_INOUT(n)	(0x1004 + 0x10 * (n))
/* SLIMbus pad slew: bb2droid patch 0066 / devices-8960.c msm_slim_ctrl
 * (MSM_TLMM_BASE + 0x207C), read on the Q20; mainline's pinctrl-msm8960.c
 * does not model it, same physical block. */
#define TLMM_SLIM_SLEW	0x207C

/* ---- PM8922 over SSBI ----------------------------------------------------- */

#define PM_REG_MODEL	0x0E8
#define PM_MODEL_PM8922	0x0A
#define PM_REG_L25	0x0DE	/* [assumed] codec 1.2 V rail (NLDO1200) */
#define PM_REG_S4	0x1E8	/* [assumed] codec 1.8 V rail (SMPS) */
#define PM_GPIO(n)	(0x150 + (n) - 1)	/* PM GPIO n, counted from 1 [assumed] */
#define PM_GPIO_AMP	18		/* [assumed] speaker amplifier enable */
#define PM_GPIO_RESET	34		/* [assumed] codec reset, active low */

/* ---- state ---------------------------------------------------------------- */

static void __iomem *gcc, *tlmm;
static struct device *ssbi_dev;
static bool audio_state;

/* ---- clocks (GCC only; the LPASS/LCC is deliberately not read) ------------ */

static void log_clocks(void)
{
	u32 ena = readl_relaxed(gcc + GCC_PLL_ENA_SC0);

	pr_info("clocks: apps vote BB_PLL_ENA_SC0 0x%08x (PLL4 b4 %d); SLIMBUS_XO_SRC 0x%08x\n",
		ena, !!(ena & GCC_PLL4_VOTE),
		readl_relaxed(gcc + GCC_SLIM_XO_SRC));
	pr_info("clocks: the LPASS clock controller (LCC @0x28000000) is not read - the SLIMbus framer is clock-gated after the handoff; M1.2a (rainier.slimbus=clocks) brings the clocks up and reads the tree\n");
}

/* ---- pins (TLMM 59-62 + slew) --------------------------------------------- */

static void log_pins(void)
{
	static const char * const what[] = {
		"codec clock [assumed]", "SLIMbus clock [assumed]",
		"SLIMbus data [assumed]", "codec interrupt [assumed]",
	};
	u32 cfg, io;
	int g;

	for (g = 59; g <= 62; g++) {
		cfg = readl_relaxed(tlmm + TLMM_CFG(g));
		io = readl_relaxed(tlmm + TLMM_INOUT(g));
		/* GPIO_CFG b1:0 pull, b5:2 function, b8:6 drive, b9 output
		 * enable; GPIO_IN_OUT b0 in, b1 out. */
		pr_info("pins: TLMM %d (%s) cfg 0x%03x: function %d, pull %d, %d mA, output enable %d; in %d out %d\n",
			g, what[g - 59], cfg, (cfg >> 2) & 0xF, cfg & 3,
			(((cfg >> 6) & 7) + 1) * 2, !!(cfg & BIT(9)),
			!!(io & 1), !!(io & 2));
	}
	pr_info("pins: SLIMbus pad slew register 0x%08x\n",
		readl_relaxed(tlmm + TLMM_SLIM_SLEW));
}

/* ---- PM8922 over SSBI ----------------------------------------------------- */

static int pm_read(u16 addr, u8 *v)
{
	*v = 0;
	return ssbi_dev ? ssbi_read(ssbi_dev, addr, v, 1) : -ENODEV;
}

/* One PM GPIO register as found - the bank the last writer selected, since no
 * bank select is written here - decoded as pm8xxx-gpio.c would. */
static void log_pm_gpio(int gpio, const char *what)
{
	static const char * const mode[] = { "in", "in/out", "out", "off" };
	static const char * const pull[] = { "up 30uA", "up 1.5uA", "up 31.5uA",
		"up 1.5+30uA", "down", "none", "?", "?" };
	static const char * const drv[] = { "none", "high", "med", "low" };
	u8 v = 0;
	int rc = pm_read(PM_GPIO(gpio), &v);

	if (rc) {
		pr_info("pmic: PM GPIO %d (%s) 0x%03x: read failed %d\n",
			gpio, what, PM_GPIO(gpio), rc);
		return;
	}
	switch ((v >> 4) & 7) {
	case 0:
		pr_info("pmic: PM GPIO %d (%s) 0x%03x = 0x%02x: bank 0, VIN select %d, mode enable %d\n",
			gpio, what, PM_GPIO(gpio), v, (v >> 1) & 7, v & 1);
		break;
	case 1:
		pr_info("pmic: PM GPIO %d (%s) 0x%03x = 0x%02x: bank 1, mode %s, %s, output value %d\n",
			gpio, what, PM_GPIO(gpio), v, mode[(v >> 2) & 3],
			v & 2 ? "open drain" : "CMOS", v & 1);
		break;
	case 2:
		pr_info("pmic: PM GPIO %d (%s) 0x%03x = 0x%02x: bank 2, pull %s\n",
			gpio, what, PM_GPIO(gpio), v, pull[(v >> 1) & 7]);
		break;
	case 3:
		pr_info("pmic: PM GPIO %d (%s) 0x%03x = 0x%02x: bank 3, strength %s, pin %s\n",
			gpio, what, PM_GPIO(gpio), v, drv[(v >> 2) & 3],
			(v & 1) ? "disabled" : "enabled");
		break;
	case 4:
		pr_info("pmic: PM GPIO %d (%s) 0x%03x = 0x%02x: bank 4, function %d (0 normal, 1 paired)\n",
			gpio, what, PM_GPIO(gpio), v, (v >> 1) & 7);
		break;
	case 5:
		pr_info("pmic: PM GPIO %d (%s) 0x%03x = 0x%02x: bank 5, interrupt polarity not inverted %d\n",
			gpio, what, PM_GPIO(gpio), v, !!(v & 8));
		break;
	default:
		pr_info("pmic: PM GPIO %d (%s) 0x%03x = 0x%02x: bank %d (not defined by pm8xxx-gpio.c)\n",
			gpio, what, PM_GPIO(gpio), v, (v >> 4) & 7);
		break;
	}
}

static void log_pmic(void)
{
	u8 model = 0, l25 = 0, s4 = 0;
	int rc;

	if (!ssbi_dev) {
		pr_info("pmic: no SSBI device bound; the PMIC is not read\n");
		return;
	}
	rc = pm_read(PM_REG_MODEL, &model);
	if (!rc)
		rc = pm_read(PM_REG_L25, &l25);
	if (!rc)
		rc = pm_read(PM_REG_S4, &s4);
	if (rc) {
		pr_info("pmic: PMIC read failed %d\n", rc);
		return;
	}
	pr_info("pmic: PMIC model 0x%02x (%s)\n", model,
		model == PM_MODEL_PM8922 ? "PM8922" : "NOT PM8922?");
	/* NLDO1200 control: b7 enable, b6 range, b5:0 step (bb2droid heuristic) */
	pr_info("pmic: codec rail L25 0x%02x: enable %d, ~%lu uV (b6 %s) [assumed 1.2 V core]\n",
		l25, !!(l25 & 0x80),
		(l25 & 0x40) ? 375000UL + (l25 & 0x3F) * 6250
			     : 750000UL + (l25 & 0x3F) * 12500,
		(l25 & 0x40) ? "advanced" : "legacy");
	pr_info("pmic: codec rail S4 0x%02x (SMPS) [assumed 1.8 V]\n", s4);
	log_pm_gpio(PM_GPIO_AMP, "speaker amplifier [assumed]");
	log_pm_gpio(PM_GPIO_RESET, "codec reset [assumed]");
}

/* ---- enable (rainier.audio=state) ----------------------------------------- */

static int __init rainier_audio_setup(char *p)
{
	if (!strcmp(p, "state")) {
		audio_state = true;
		return 1;
	}
	/* Not this driver's value.  The kernel's obsolete_checksetup() stops at
	 * the first __setup handler that returns 1, so returning 1 here would
	 * starve every other rainier.audio= handler - rainier.audio=dsp belongs
	 * to rainier_audio_dsp.c (the M1.2c-3 DSP-adoption spike).  Return 0 so
	 * the iteration reaches it, and do not warn: a value another driver owns
	 * is not an error (Boot #47 / the shared-setup-prefix pitfall). */
	return 0;
}
__setup("rainier.audio=", rainier_audio_setup);

static int __init rainier_audio_state_init(void)
{
	struct device_node *np;
	struct platform_device *pdev;

	if (!audio_state)
		return 0;

	/* Boot #42: every offset read through these mappings must fit them -
	 * pin that at build time, not on the handset. */
	BUILD_BUG_ON(GCC_PLL_ENA_SC0 + 4 > BLOCK_MAP_SZ);
	BUILD_BUG_ON(GCC_SLIM_XO_SRC + 4 > BLOCK_MAP_SZ);
	BUILD_BUG_ON(TLMM_CFG(62) + 4 > BLOCK_MAP_SZ);
	BUILD_BUG_ON(TLMM_INOUT(62) + 4 > BLOCK_MAP_SZ);
	BUILD_BUG_ON(TLMM_SLIM_SLEW + 4 > BLOCK_MAP_SZ);

	gcc = ioremap(GCC_PHYS, BLOCK_MAP_SZ);
	tlmm = ioremap(TLMM_PHYS, BLOCK_MAP_SZ);
	if (!gcc || !tlmm) {
		pr_err("cannot map the GCC/TLMM registers\n");
		return 0;
	}

	log_clocks();
	log_pins();

	/* The PM8922 sits behind the mainline qcom,ssbi controller at 0x500000,
	 * found the way rainier_tft.c finds it. */
	np = of_find_compatible_node(NULL, NULL, "qcom,ssbi");
	if (np) {
		pdev = of_find_device_by_node(np);
		of_node_put(np);
		if (pdev && dev_get_drvdata(&pdev->dev))
			ssbi_dev = &pdev->dev;
		else
			pr_info("pmic: the qcom,ssbi device is not bound yet\n");
	}
	log_pmic();

	pr_info("manager: the SLIMbus manager @0x28080000 and the LCC clock tree are not read - the SLIMbus framer is clock-gated after the handoff; M1.2a (rainier.slimbus=clocks) wakes the framer and reads them\n");
	pr_info("state probe done: nothing was written\n");
	return 0;
}
late_initcall(rainier_audio_state_init);

static void __exit rainier_audio_state_exit(void)
{
	if (tlmm)
		iounmap(tlmm);
	if (gcc)
		iounmap(gcc);
}
module_exit(rainier_audio_state_exit);

MODULE_DESCRIPTION("Rainier read-only audio hardware state probe (SLIMbus/WCD9310 M1.1)");
MODULE_AUTHOR("Project Rainier");
MODULE_LICENSE("GPL");