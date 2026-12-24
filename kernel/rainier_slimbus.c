// SPDX-License-Identifier: GPL-2.0-only
/*
 * rainier_slimbus - LPASS clock and SLIMbus framer bring-up (internal audio M1.2a).
 *
 * The Q5's internal audio path is a WCD9310 "Tabla" codec over SLIMbus with
 * the audio DSP as a satellite.  M1.1 (rainier_audio_state.c, rainier.audio=
 * state) measured the cold state after the BB10 handoff: PLL4 unvoted, the
 * SLIMbus framer clock-gated, TLMM 59-62 muxed to the audio functions, the
 * codec rail L25 on.  This driver is the next step: it brings the LPASS audio
 * clocks up and wakes the framer, then reads the SLIMbus manager - and stops
 * there.  Registering the SLIMbus manager controller with the mainline
 * drivers/slimbus core, resetting the codec and enumerating the bus are M1.2b.
 *
 * The sequence is bb2droid's, device-verified on the BlackBerry Classic
 * (Q20 - the same MSM8960 silicon and the same RAM-only handoff from BB10):
 * board-q20-audio.c from patches 0066/0082/0087 plus the msm_slim_ctrl
 * controller of patch 0065.  Its rules, kept here:
 *
 *   - PLL4 of the LPASS clock controller (LCC @ 0x28000000) feeds the SLIMbus
 *     core clock (NS source 2).  It is a vote clock: the applications vote is
 *     BB_PLL_ENA_SC0 (GCC 0x34C0) bit 4.  Vote only when PLL4 is configured
 *     for its plan (L, M, N within 1 MHz of 491.52/393.216 MHz from the 27 MHz
 *     PXO); take the vote back if it does not start within 1 ms.  Never take
 *     it back once running (bb2droid 0087: the audio DSP may run on its own
 *     vote and drop it when it idles - the SLIMbus branch status bit only
 *     mirrors its own enable, so a dropped vote kills the bus under a manager
 *     that knows nothing of it).
 *   - The SLIMbus core clock (audio_slimbus_clk, LCC NS 0xCC / MD 0xD0) is
 *     programmed only when found off, in the order of clock-local.c's
 *     set_rate_mnd()/__rcg_clk_enable_reg(), to 24.576 MHz (SLIM_ROOT_FREQ of
 *     slim-msm-ctrl.c).  A clock found on at another setting is left alone.
 *     Never disabled - BB10 leaves it running while its DSP runs.
 *   - The manager's words are read only while its core clock runs (an unclocked
 *     block stalls the bus - the rule that cost Boots #41/#42).
 *   - After the clock step, FRM_WAKEUP (manager 0x41C) = 1 and 5 ms: what
 *     msm_clk_pause_wakeup() does (20 superframes of 250 us at gear 10 for
 *     lost-sync reports).  BB10 leaves the framer in clock pause when quiet;
 *     without the wake the bus has no clock and nothing on it can report.
 *
 * Boot #44 (2026-12-16, kernel #48) measured the Q5 cold state this driver
 * acts on (evidence: artifacts/rainier-sysadmin/boot44-slimbus-clocks.txt):
 * PLL4 was configured for the 393.216 MHz plan (L 0xe, M 0x27a, N 0x465 -
 * not the 491.52 MHz L=0x12 plan) and stopped; the vote starts it within
 * 1 ms (BB_PLL_ENA_SC0 0x100 -> 0x110).  BB10 leaves the SLIMbus core clock
 * CONFIGURED for 24.576 MHz - root and M/N on, N=4, M=1, pre-div 4, source
 * PLL4, matching the want values below in every masked field - with the core
 * branch (b10) off and the BAM branch (b12, status 0xD4 b1) ON and running:
 * the audio DSP's path is alive.  bb2droid's Q20 BB10 left a different
 * state, so its conservative "on at another setting: not changed" rule met
 * this one as an abort; the fixed step below switches only the missing
 * branch on.  The codec is out of reset (PM GPIO 34 bank 1: output, CMOS,
 * driven high) and the speaker amplifier is enabled but muted (PM GPIO 18:
 * output low).  M1.1's cold baseline reproduced bit for bit.
 *
 * Register identity is verified three ways: the mainline lcc-msm8960.c driver
 * models the same LCC block (PLL4 L/M/N at 0x4/0x8/0xc, status bit 16 at
 * 0x18, slimbus_src NS 0xcc / MD 0xd0, the PLL mux write at 0xc4 it makes at
 * every probe - which is also why the LPASS block is known readable after the
 * handoff), gcc-msm8960.c votes PLL4 at 0x34c0/BIT(4), and bb2droid read the
 * manager layout on the Q20 (slim-msm-ctrl.c version 0, via patches 0066/
 * 0082).  The NS/MD target values are bb2droid's q20_au_slim_want():
 * NS(31, 24, n, 1, 5, 4, 3, 4, 2, 0, 2) / MD8(8, 1, 0, n) of the 3.4 tree's
 * clock-local.h (LineageOS msm8x60 @ e52cfea, bb2droid's pin), n = 5 for the
 * 491.52 MHz plan (PLL4 L = 0x12), n = 4 otherwise.
 *
 * Why direct registers and not the clk framework here: mainline models the
 * whole chain (lcc PLL4 -> gcc pll4 -> pll4_vote gate -> the SLIMbus RCGs),
 * but the clk_pll path has never run on MSM8960 hardware in mainline (no
 * msm8960 audio consumer exists), while bb2droid's register sequence is the
 * one proven on this silicon and this handoff.  M1.2b's controller will
 * consume the clocks through the framework (DT) and is cross-checked against
 * the values proven here.
 *
 * Two modes, both late_initcall, both after the M1.1 state probe when that is
 * also enabled:
 *   rainier.slimbus=clocks (M1.2a) - vote PLL4, bring the SLIMbus core clock
 *     up to 24.576 MHz, wake the framer, read the LCC tree and the manager.
 *   rainier.slimbus=probe (M1.2b) - the same, then the manager set-up, the
 *     codec reset pulse and a poll of the manager's received-message queue
 *     for the WCD9310 / DSP-satellite present reports.  This is the bb2droid
 *     q20_audio=probe equivalent without the slimbus core: the manager set-up
 *     is slim-msm-ctrl.c's, which writes the very values BB10 left (Boot #45
 *     measured them - COMP_TRUST_CFG 0x480, MGR_INT_EN 0xff000000, FRM_CFG
 *     0xd0d03, INTF_CFG 1, COMP_CFG 1), the codec reset is bb2droid's PM GPIO
 *     34 pulse, and the present reports are read from MGR_RX_MSG (0x270) when
 *     MGR_INT_STAT bit 30 says one waits, parsed with msm_get_eaddr's layout.
 *     Registering the controller with the mainline drivers/slimbus core and
 *     the WCD9310 codec port are M1.2c.
 *
 * What this writes, and nothing else:
 *   - GCC 0x34C0 bit 4 (the PLL4 vote; taken back only on the start timeout);
 *   - LCC 0xC4 = 1, only if the mainline lcc probe's write is not found (it
 *     writes it at every boot);
 *   - LCC NS 0xCC / MD 0xD0, only when the SLIMbus core clock is found off;
 *   - manager 0x41C = 1 (FRM_WAKEUP);
 *   - probe mode only: the manager set-up (COMP_CFG 0x000, COMP_TRUST_CFG
 *     0x014, MGR_INT_EN 0x210, MGR_CFG 0x200, FRM_CFG 0x400, INTF_CFG 0x600,
 *     PGD_CFG 0x1000, PGD_OWN_EEn 0x1024), MGR_INT_CLR 0x218 (release a
 *     received message), and PM GPIO 34 (SSBI 0x171) bank-1 value writes (the
 *     codec reset pulse);
 *   - PM8922 bank selects (bit 7 clear) of PM GPIO 18/34 only, for the bank
 *     dump.
 * The clock and the vote are never taken back.
 */

#define pr_fmt(fmt) "rainier-slimbus: " fmt

#include <linux/build_bug.h>
#include <linux/delay.h>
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

#include <asm/div64.h>

/* ---- physical blocks ------------------------------------------------------- */

/* GCC and TLMM: the dtsi reg windows, as in rainier_audio_state.c (Boot #42:
 * an ioremap shorter than the window it maps faulted in PID 1). */
#define GCC_PHYS	0x00900000	/* qcom,gcc-msm8960, reg size 0x4000 */
#define TLMM_PHYS	0x00800000	/* qcom,msm8960-pinctrl, reg size 0x4000 */
#define GCC_MAP_SZ	SZ_16K
#define TLMM_MAP_SZ	SZ_16K

/* The LCC: the dtsi reg window (qcom,lcc-msm8960 @ 0x28000000, size 0x1000).
 * Readable after the handoff - the mainline lcc-msm8960.c probe reads 0x4 and
 * writes 0xc4 here at every boot, on boots that all came up. */
#define LCC_PHYS	0x28000000
#define LCC_MAP_SZ	SZ_4K

/* The SLIMbus manager: no dtsi node yet (M1.2c's controller registration adds
 * one); the window is bb2droid's msm_slim_ctrl resource (Q20_SLIM_SIZE = 8 KiB). */
#define MGR_PHYS	0x28080000
#define MGR_MAP_SZ	SZ_8K

/* ---- global clock controller (offsets from GCC_PHYS) ----------------------- */

#define GCC_PLL_ENA_SC0	0x34C0	/* the applications PLL4 vote, bit 4 */
#define GCC_PLL4_VOTE	BIT(4)
#define GCC_SLIM_XO_SRC	0x2628	/* bb2droid 0066; read, never written */

/* ---- LPASS clock controller (offsets from LCC_PHYS) ------------------------ */

#define LCC_PLL4_MODE	0x000
#define LCC_PLL4_L	0x004
#define LCC_PLL4_M	0x008
#define LCC_PLL4_N	0x00C
#define LCC_PLL4_CFG	0x014
#define LCC_PLL4_STATUS	0x018
#define LCC_PLL4_ACTIVE	BIT(16)	/* pll4_clk.status_mask (clock-8960.c) */
#define LCC_PLL_MUX	0x0C4	/* the mainline lcc probe writes 1 here */
#define LCC_SLIM_NS	0x0CC	/* slimbus_src.ns_reg (lcc-msm8960.c) */
#define LCC_SLIM_MD	0x0D0	/* slimbus_src.md_reg */
#define LCC_SLIM_STATUS	0x0D4	/* halt_reg: b0 core runs, b1 BAM branch runs */
#define LCC_SLIM_RUNS	BIT(0)
#define LCC_SLIM_BAM_RUNS BIT(1)
#define LCC_AHBEX	0x0E4	/* bb2droid 0066; read, never written */

/* audio_slimbus_clk NS bits (bb2droid 0066 = clock-local.c layout).
 * Boot #44 measured the Q5 cold state: BB10 leaves the core clock CONFIGURED
 * for 24.576 MHz - root (b9) and M/N (b8) on, N=4, M=1, pre-div 4, source
 * PLL4 - with the core branch (b10) OFF and the BAM branch (b12, the audio
 * DSP's path, status 0xD4 b1) ON and running.  bb2droid's Q20 BB10 left a
 * different state, so its "on at another setting: not changed" rule never
 * met this one; the branch is the only thing missing here. */
#define SLIM_BAM_BRANCH BIT(12)
#define SLIM_BRANCH	BIT(10)
#define SLIM_ROOT	BIT(9)
#define SLIM_MND_EN	BIT(8)
#define SLIM_MND_RESET	BIT(7)
#define SLIM_NS_MASK	(0xFF000000 | 0x7F) /* BM(31,24) | BM(6,0): N and the mode/pre-div/src fields */

#define PLL4_L_491	0x12	/* clock-8960.c: L = 0x12 -> 491.52 MHz plan */

/* ---- SLIMbus manager (offsets from MGR_PHYS; slim-msm-ctrl.c v0, bb2droid
 *      0066/0082 - read here, only 0x41C written) ---------------------------- */

#define MGR_COMP_CFG	0x000	/* bits 31:16 = the component version (0 = V1) */
#define MGR_COMP_TRUST_CFG 0x014
#define MGR_CFG		0x200
#define MGR_CFG_ENABLE	BIT(0)
#define MGR_INT_EN	0x210
#define MGR_INT_STAT	0x214
#define MGR_INT_CLR	0x218
#define MGR_RX_RCVD	BIT(30)	/* MGR_INT_RX_MSG_RCVD */
#define MGR_RX_MSG	0x270	/* 10 words of the received message */
#define FRM_CFG		0x400
#define INTF_CFG	0x600
#define PGD_CFG		0x1000	/* the manager's ported generic device */
#define PGD_OWN_EEn	0x1020	/* + 4 * ee (ee = 1 here) */
#define MGR_FRM_WAKEUP	0x41C

/* The set-up values, all of them the ones BB10 left (Boot #45) and slim-msm-
 * ctrl.c's probe writes - the set-up is idempotent with the handed-over state.
 * FRM_CFG: (1<<INTR_WAKE 19) | (0xA<<REF_CLK_GEAR 15) | (0xA<<CLK_GEAR 7) |
 * (1<<ROOT_FREQ 11) | (1<<FRM_ACTIVE 1) | 1 = 0xd0d03.  MGR_INT_EN: RECFG_DONE
 * | TX_NACKED_2 | MSG_BUF_CONTE | RX_MSG_RCVD | TX_MSG_SENT = 0xff000000 (the
 * rxreg path).  COMP_TRUST_CFG: EE_MGR_RSC_GRP 1<<10 | EE_NGD_2 2<<6 = 0x480. */
#define FRM_CFG_VAL	((1 << 19) | (0xA << 15) | (0xA << 7) | (1 << 11) | (1 << 1) | 1)
#define MGR_INT_EN_VAL	(BIT(24) | BIT(25) | BIT(26) | BIT(30) | BIT(31))
#define COMP_TRUST_VAL	((1 << 10) | (2 << 6))

/* Received-message layout (slim-msm-ctrl.c): word 0 bits 4:0 = length, 7:5 =
 * message type, 15:8 = message code; a REPORT_PRESENT carries the 6-byte
 * enumeration address in words 0/1 (msm_get_eaddr). */
#define SLIM_MT_CORE	0
#define SLIM_MC_PRESENT	1
#define SLIM_MC_ABSENT	0xF
#define QC_MFGID_LSB	0x02
#define QC_MFGID_MSB	0x17
#define QC_CHIPID_SL	0x10
#define QC_DEVID_CODEC	1
#define QC_DEVID_SAT1	3
#define QC_DEVID_SAT2	4

static const struct {
	u16 off;
	const char *name;
} mgr_regs[] = {
	{ MGR_COMP_CFG,		"COMP_CFG" },
	{ 0x014,		"COMP_TRUST_CFG" },
	{ 0x200,		"MGR_CFG" },
	{ 0x204,		"MGR_STATUS" },
	{ 0x208,		"MGR_RX_MSGQ_CFG" },
	{ 0x210,		"MGR_INT_EN" },
	{ MGR_INT_STAT,		"MGR_INT_STAT" },
	{ 0x400,		"FRM_CFG" },
	{ 0x404,		"FRM_STAT" },
	{ 0x410,		"FRM_INT_EN" },
	{ 0x414,		"FRM_INT_STAT" },
	{ 0x420,		"FRM_CLKCTL_DONE" },
	{ 0x600,		"INTF_CFG" },
	{ 0x604,		"INTF_STAT" },
	{ 0x614,		"INTF_INT_STAT" },
};

/* ---- TLMM (offsets from TLMM_PHYS; pinctrl-msm8960.c layout) --------------- */

#define TLMM_CFG(n)	(0x1000 + 0x10 * (n))
#define TLMM_INOUT(n)	(0x1004 + 0x10 * (n))
#define TLMM_FUNC(cfg)	(((cfg) >> 2) & 0xF)
#define TLMM_SLIM_SLEW	0x207C	/* bb2droid 0066; read, never written */

/* ---- PM8922 over SSBI ------------------------------------------------------ */

#define PM_REG_MODEL	0x0E8
#define PM_MODEL_PM8922	0x0A
#define PM_GPIO(n)	(0x150 + (n) - 1)	/* PM GPIO n, counted from 1 */
#define PM_GPIO_AMP	18		/* [assumed] speaker amplifier enable */
#define PM_GPIO_RESET	34		/* [assumed] codec reset, active low */

/* ---- state ------------------------------------------------------------------ */

static void __iomem *gcc, *tlmm, *lcc, *mgr;
static struct device *ssbi_dev;

enum { SLIM_MODE_OFF, SLIM_MODE_CLOCKS, SLIM_MODE_PROBE };
static int slimbus_mode;

/* ---- PLL4 and the SLIMbus core clock ---------------------------------------- */

static unsigned long pll4_plan_khz(void)
{
	return readl_relaxed(lcc + LCC_PLL4_L) == PLL4_L_491 ? 491520 : 393216;
}

/* PLL4 rate from its L, M and N (27 MHz PXO x (L + M/N)), in kHz - the
 * formula of bb2droid's q20_au_pll4_lmn_khz(). */
static unsigned long pll4_lmn_khz(void)
{
	u32 l = readl_relaxed(lcc + LCC_PLL4_L) & 0x3FF;
	u32 m = readl_relaxed(lcc + LCC_PLL4_M) & 0x7FFFF;
	u32 n = readl_relaxed(lcc + LCC_PLL4_N) & 0x7FFFF;
	u64 frac = 27000ULL * m;

	if (!n || m >= n)
		return 0;
	do_div(frac, n);
	return 27000UL * l + (unsigned long)frac;
}

/* Rate of an LPA M/N/D clock from its NS and MD words, in kHz (bb2droid's
 * q20_au_rate_khz); 0 = source or mode not understood. */
static unsigned long slim_rate_khz(u32 ns, u32 md)
{
	unsigned long src, m, n;

	switch (ns & 7) {
	case 0:
		src = 27000;
		break;			/* PXO */
	case 1:
		src = 19200;
		break;			/* CXO */
	case 2:
		src = pll4_plan_khz();	/* PLL4 */
		break;
	default:
		return 0;
	}
	src /= ((ns >> 3) & 3) + 1;
	if (!((ns >> 5) & 3))
		return src;
	m = (md >> 8) & 0xFF;
	n = ((~ns >> 24) & 0xFF) + m;
	return n ? src * m / n : 0;
}

/*
 * audio_slimbus_clk at 24.576 MHz: bb2droid's q20_au_slim_want() -
 * NS(31, 24, n, 1, 5, 4, 3, 4, 2, 0, 2) and MD8(8, 1, 0, n) of clock-local.h,
 * n = 5 for the 491.52 MHz plan, n = 4 otherwise.  Expanded:
 *   NS: N field [31:24] = ~(n - M) with M = 1; mode [6:5] = 2 (dual edge);
 *       pre-div [4:3] = 3 (divide by 4); source [2:0] = 2 (PLL4).
 *   MD: M [15:8] = 1; N [7:0] = ~n.
 * 491.52/4 x 1/5 = 24.576 MHz; 393.216/4 x 1/4 = 24.576 MHz.
 */
static void slim_want(u32 *ns, u32 *md)
{
	u32 n = pll4_plan_khz() == 491520 ? 5 : 4;

	*ns = (((~(n - 1)) << 24) & 0xFF000000) | BIT(6) | (3 << 3) | 2;
	*md = (1 << 8) | ((~n) & 0xFF);
}

static bool slim_clk_runs(void)
{
	return readl_relaxed(lcc + LCC_SLIM_STATUS) & LCC_SLIM_RUNS;
}

/*
 * The applications vote for PLL4 (bb2droid's q20_au_pll4_on() plus the 0087
 * lesson): vote when PLL4 is configured for its plan and not running, wait up
 * to 1 ms, take the vote back if it does not start; when it runs on another
 * processor's vote, add the applications vote and never take it back - the
 * DSP may drop its own when it idles, and the SLIMbus branch status says
 * nothing of PLL4.  Returns 0 when PLL4 runs with the vote held.
 */
static int pll4_on(void)
{
	u32 ena, st;
	unsigned long lmn;
	int n;

	if (readl_relaxed(lcc + LCC_PLL4_STATUS) & LCC_PLL4_ACTIVE) {
		ena = readl_relaxed(gcc + GCC_PLL_ENA_SC0);
		if (ena & GCC_PLL4_VOTE) {
			pr_info("pll4: found running, the applications vote was cast already\n");
			return 0;
		}
		writel_relaxed(ena | GCC_PLL4_VOTE, gcc + GCC_PLL_ENA_SC0);
		mb();
		st = readl_relaxed(gcc + GCC_PLL_ENA_SC0) & GCC_PLL4_VOTE;
		pr_info("pll4: found running on another processor's vote: the applications vote %s\n",
			st ? "added" : "did not stay set - PLL4 may drop when that processor idles (bb2droid 0087)");
		return 0;
	}

	lmn = pll4_lmn_khz();
	if (lmn < pll4_plan_khz() - 1000 || lmn > pll4_plan_khz() + 1000) {
		pr_err("pll4: found stopped and not set up for its plan (%lu kHz vs %lu kHz): nothing written\n",
		       lmn, pll4_plan_khz());
		return -ENODEV;
	}

	ena = readl_relaxed(gcc + GCC_PLL_ENA_SC0);
	if (!(ena & GCC_PLL4_VOTE)) {
		writel_relaxed(ena | GCC_PLL4_VOTE, gcc + GCC_PLL_ENA_SC0);
		mb();
	}
	for (n = 0; n < 1000; n++) {
		if (readl_relaxed(lcc + LCC_PLL4_STATUS) & LCC_PLL4_ACTIVE) {
			pr_info("pll4: found stopped: started by the applications vote (BB_PLL_ENA_SC0 0x%08x)\n",
				readl_relaxed(gcc + GCC_PLL_ENA_SC0));
			return 0;
		}
		udelay(1);
	}
	if (!(ena & GCC_PLL4_VOTE)) {
		writel_relaxed(ena, gcc + GCC_PLL_ENA_SC0);
		mb();
	}
	pr_err("pll4: PLL4 did not start after the vote (vote %s): stop\n",
	       (ena & GCC_PLL4_VOTE) ? "held, it was cast already" : "taken back");
	return -ETIMEDOUT;
}

/*
 * The SLIMbus core clock (bb2droid's q20_au_slim_clk_enable(), writes always
 * allowed in this mode), polled up to 200 us after any write.  Never disabled:
 *   - found running at 24.576 MHz with the expected NS/MD: left alone;
 *   - found on at another setting: left alone (bb2droid's conservative rule);
 *   - found configured for 24.576 MHz but with the core branch off (the Q5's
 *     cold state, Boot #44: BB10 leaves root and M/N on, the core branch off
 *     and the BAM branch running): only the branch is switched on;
 *   - found off: programmed in the order of clock-local.c's
 *     set_rate_mnd()/__rcg_clk_enable_reg() and switched on.
 */
static int slimclk_on(void)
{
	u32 ns = readl_relaxed(lcc + LCC_SLIM_NS);
	u32 md = readl_relaxed(lcc + LCC_SLIM_MD);
	u32 want_ns, want_md;
	bool set;
	int n;

	slim_want(&want_ns, &want_md);
	set = (ns & SLIM_NS_MASK) == (want_ns & SLIM_NS_MASK) && md == want_md;

	if (slim_clk_runs() && (ns & (SLIM_ROOT | SLIM_BRANCH)) ==
	    (SLIM_ROOT | SLIM_BRANCH) && set) {
		pr_info("slimbus clock: found running at %lu kHz, not written\n",
			slim_rate_khz(ns, md));
		return 0;
	}
	if (!set && (ns & (SLIM_ROOT | SLIM_BRANCH))) {
		pr_err("slimbus clock: found switched on, but not running at 24.576 MHz as expected (%lu kHz): not changed\n",
		       slim_rate_khz(ns, md));
		return -EBUSY;
	}

	if (set) {
		/* BB10 configured it for 24.576 MHz; only the enables are
		 * missing (the Q5's cold state: root and M/N on, core branch
		 * off).  Write the bits that are missing, nothing else. */
		if (!(ns & SLIM_ROOT)) {
			ns |= SLIM_ROOT;
			writel_relaxed(ns, lcc + LCC_SLIM_NS);
			mb();
		}
		if (!(ns & SLIM_BRANCH)) {
			ns |= SLIM_BRANCH;
			writel_relaxed(ns, lcc + LCC_SLIM_NS);
			mb();
		}
	} else {
		writel_relaxed(ns | SLIM_MND_RESET, lcc + LCC_SLIM_NS);
		writel_relaxed(want_md, lcc + LCC_SLIM_MD);
		writel_relaxed(ns & ~SLIM_MND_RESET, lcc + LCC_SLIM_NS);
		ns = (ns & ~(SLIM_NS_MASK | SLIM_MND_RESET)) | (want_ns & SLIM_NS_MASK);
		writel_relaxed(ns, lcc + LCC_SLIM_NS);
		ns |= SLIM_MND_EN;
		writel_relaxed(ns, lcc + LCC_SLIM_NS);
		ns |= SLIM_ROOT;
		writel_relaxed(ns, lcc + LCC_SLIM_NS);
		ns |= SLIM_BRANCH;
		writel_relaxed(ns, lcc + LCC_SLIM_NS);
		mb();
	}

	for (n = 0; n < 200; n++) {
		if (slim_clk_runs()) {
			pr_info("slimbus clock: %s (NS 0x%08x MD 0x%08x, %lu kHz)\n",
				set ? "found configured for 24.576 MHz, core branch off: switched on"
				    : "found off: programmed and switched on",
				readl_relaxed(lcc + LCC_SLIM_NS),
				readl_relaxed(lcc + LCC_SLIM_MD),
				slim_rate_khz(ns, md));
			return 0;
		}
		udelay(1);
	}
	pr_err("slimbus clock: switched on, but its status does not show it running (NS 0x%08x)\n",
	       readl_relaxed(lcc + LCC_SLIM_NS));
	return -ETIMEDOUT;
}

/* ---- logging ---------------------------------------------------------------- */

static void log_clocks(const char *when)
{
	u32 l = readl_relaxed(lcc + LCC_PLL4_L);
	u32 m = readl_relaxed(lcc + LCC_PLL4_M);
	u32 n = readl_relaxed(lcc + LCC_PLL4_N);
	u32 st = readl_relaxed(lcc + LCC_PLL4_STATUS);
	u32 ena = readl_relaxed(gcc + GCC_PLL_ENA_SC0);
	u32 ns = readl_relaxed(lcc + LCC_SLIM_NS);
	u32 md = readl_relaxed(lcc + LCC_SLIM_MD);
	u32 s = readl_relaxed(lcc + LCC_SLIM_STATUS);

	pr_info("clocks %s: PLL4 mode 0x%08x L 0x%x M 0x%x N 0x%x status 0x%08x (active %d), plan %lu kHz, set up %lu kHz; apps vote BB_PLL_ENA_SC0 0x%08x (PLL4 b4 %d); PLL mux 0xC4 0x%08x; SLIMBUS_XO_SRC 0x%08x\n",
		when, readl_relaxed(lcc + LCC_PLL4_MODE), l, m, n, st,
		!!(st & LCC_PLL4_ACTIVE), pll4_plan_khz(), pll4_lmn_khz(),
		ena, !!(ena & GCC_PLL4_VOTE),
		readl_relaxed(lcc + LCC_PLL_MUX),
		readl_relaxed(gcc + GCC_SLIM_XO_SRC));
	pr_info("clocks %s: SLIMbus NS 0x%08x MD 0x%08x status 0x%08x: branch %d root %d mnd %d, BAM branch %d, core runs %d, BAM branch runs %d, %lu kHz if on; AHBEX 0x%08x\n",
		when, ns, md, s, !!(ns & SLIM_BRANCH), !!(ns & SLIM_ROOT),
		!!(ns & SLIM_MND_EN), !!(ns & SLIM_BAM_BRANCH),
		!!(s & LCC_SLIM_RUNS), !!(s & LCC_SLIM_BAM_RUNS),
		slim_rate_khz(ns, md), readl_relaxed(lcc + LCC_AHBEX));
}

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
		pr_info("pins: TLMM %d (%s) cfg 0x%03x: function %d, pull %d, %d mA, output enable %d; in %d out %d\n",
			g, what[g - 59], cfg, TLMM_FUNC(cfg), cfg & 3,
			(((cfg >> 6) & 7) + 1) * 2, !!(cfg & BIT(9)),
			!!(io & 1), !!(io & 2));
	}
	pr_info("pins: SLIMbus pad slew register 0x%08x\n",
		readl_relaxed(tlmm + TLMM_SLIM_SLEW));
}

/* ---- PM8922 over SSBI ------------------------------------------------------- */

static int pm_read(u16 addr, u8 *v)
{
	*v = 0;
	return ssbi_dev ? ssbi_read(ssbi_dev, addr, v, 1) : -ENODEV;
}

/*
 * PMIC writes, gated: bank selects (bit 7 clear) of the two GPIO registers of
 * the bank dump, and - probe mode only - the codec reset pulse, which is the
 * one value write (bb2droid 0066: bit 7 set = write the selected bank, bits
 * 6:4 = bank; only bank 1 of PM GPIO 34 is allowed).
 */
static int pm_bank_select(u16 addr, int bank)
{
	u8 v = bank << 4;

	if (addr != PM_GPIO(PM_GPIO_AMP) && addr != PM_GPIO(PM_GPIO_RESET)) {
		pr_err("pmic: write 0x%02x to 0x%03x refused (not a dumped GPIO)\n", v, addr);
		return -EPERM;
	}
	return ssbi_dev ? ssbi_write(ssbi_dev, addr, &v, 1) : -ENODEV;
}

static int pm_reset_write(u8 v)
{
	if ((v & 0x80) == 0 || ((v >> 4) & 7) != 1) {
		pr_err("pmic: codec reset write 0x%02x refused (not a bank-1 value write of PM GPIO %d)\n",
		       v, PM_GPIO_RESET);
		return -EPERM;
	}
	return ssbi_dev ? ssbi_write(ssbi_dev, PM_GPIO(PM_GPIO_RESET), &v, 1) : -ENODEV;
}

/*
 * One PM GPIO register bank by bank (the decode M1.1 deferred: the register
 * shows only the bank the last writer selected).  The bank found is selected
 * again afterwards.  The reset GPIO must be an enabled output driven high
 * with the normal function for the codec to be out of reset [assumed, as in
 * bb2droid 0066] - that check gates M1.2b's reset-and-enumerate step, not
 * this one.
 */
static void log_pm_gpio_banks(int gpio, const char *what)
{
	static const char * const mode[] = { "in", "in/out", "out", "off" };
	u8 b[6], found = 0;
	int i, rc;

	rc = pm_read(PM_GPIO(gpio), &found);
	for (i = 0; i < 6 && !rc; i++) {
		rc = pm_bank_select(PM_GPIO(gpio), i);
		if (!rc)
			rc = pm_read(PM_GPIO(gpio), &b[i]);
		if (!rc && ((b[i] >> 4) & 7) != i)
			rc = -EIO;
	}
	if (!rc && ((found >> 4) & 7) < 6)
		pm_bank_select(PM_GPIO(gpio), (found >> 4) & 7);
	if (rc) {
		pr_info("pmic: PM GPIO %d (%s) banks: read failed %d\n", gpio, what, rc);
		return;
	}
	pr_info("pmic: PM GPIO %d (%s) banks 0-5: %02x %02x %02x %02x %02x %02x\n",
		gpio, what, b[0], b[1], b[2], b[3], b[4], b[5]);
	/* bank 1: mode, buffer, output value; bank 3: strength, pin enabled;
	 * bank 4: function (0 normal, 1 paired) - pm8xxx-gpio.c. */
	pr_info("pmic: PM GPIO %d (%s): bank 1 mode %s%s output %d; bank 3 strength %s pin %s; bank 4 function %d%s\n",
		gpio, what, mode[(b[1] >> 2) & 3], b[1] & 2 ? " open drain" : " CMOS",
		b[1] & 1, (const char *[]){"none", "high", "med", "low"}[(b[3] >> 2) & 3],
		b[3] & 1 ? "disabled" : "enabled", (b[4] >> 1) & 7,
		((b[4] >> 1) & 7) ? " (paired)" : " (normal)");
	if (gpio == PM_GPIO_RESET)
		pr_info("pmic: codec reset PM GPIO %d: %s (M1.2b gates its reset pulse on this)\n",
			gpio,
			(((b[1] >> 2) & 3) == 1 || ((b[1] >> 2) & 3) == 2) && (b[1] & 1) &&
			!((b[4] >> 1) & 7) && !(b[3] & 1)
				? "an enabled output driven high, as assumed for the codec reset out of reset"
				: "NOT an enabled output driven high - the codec may be held in reset");
}

/* ---- SLIMbus manager -------------------------------------------------------- */

/* The manager's words, read only and only while its core clock runs (an
 * unclocked block stalls the bus - the rule that cost Boots #41/#42). */
static void log_manager(const char *when)
{
	char line[512];
	int i, len = 0;

	if (!slim_clk_runs()) {
		pr_info("manager %s: core clock not running, not read\n", when);
		return;
	}
	for (i = 0; i < ARRAY_SIZE(mgr_regs); i++)
		len += scnprintf(line + len, sizeof(line) - len, " %s 0x%08x",
				 mgr_regs[i].name, readl_relaxed(mgr + mgr_regs[i].off));
	pr_info("manager %s:%s\n", when, line);
}

/*
 * The received-message words, read only, when the manager says a message
 * waits (MGR_INT_STAT bit 30) - the codec or the DSP satellite reporting
 * present on the boot channel after the framer wake.  Reading does not
 * consume a message (the controller driver releases it by writing MGR_INT_CLR
 * - M1.2b).
 */
static void log_rx(const char *when)
{
	u32 st = readl_relaxed(mgr + MGR_INT_STAT);
	u32 w[10];
	int i;

	if (!(st & MGR_RX_RCVD)) {
		pr_info("manager %s: MGR_INT_STAT 0x%08x: no received message waiting\n", when, st);
		return;
	}
	for (i = 0; i < 10; i++)
		w[i] = readl_relaxed(mgr + MGR_RX_MSG + 4 * i);
	pr_info("manager %s: MGR_INT_STAT 0x%08x: a received message waits: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
		when, st, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9]);
}

/* FRM_WAKEUP = 1, the framer out of clock pause as msm_clk_pause_wakeup()
 * does; 5 ms for the lost-sync reports (20 superframes of 250 us at gear 10,
 * bb2droid 0082). */
static void framer_wake(void)
{
	writel_relaxed(1, mgr + MGR_FRM_WAKEUP);
	mb();
	msleep(5);
	pr_info("manager: framer wake-up: FRM_WAKEUP written\n");
}

/*
 * M1.2b manager set-up - the msm_slim_ctrl probe's initialisation (rxreg
 * path), which writes the very values BB10 left (Boot #45): component enable
 * and trust, manager interrupt enable (with RX_MSG_RCVD) and enable, framer
 * configuration, interface enable, the ported generic device enable and
 * ownership, then the component enable again.  The order matters - the framer
 * is configured before the devices that report on it - and the wmb/mb separate
 * the component/manager block from the framer/interface block as the driver
 * does.  Returns 0, or -EINVAL if the component version is not V1.
 */
static int mgr_setup(void)
{
	u32 ver = readl_relaxed(mgr + MGR_COMP_CFG) >> 16;

	if (ver) {
		pr_err("manager set-up: component version %u is not V1 (0): stop\n", ver);
		return -EINVAL;
	}
	pr_info("manager set-up: writing the values BB10 left (COMP_TRUST_CFG 0x%x, MGR_INT_EN 0x%x, FRM_CFG 0x%x, PGD_OWN_EEn 0x%x)\n",
		(u32)COMP_TRUST_VAL, (u32)MGR_INT_EN_VAL, (u32)FRM_CFG_VAL, (u32)(0x3F << 17));
	writel_relaxed(1, mgr + MGR_COMP_CFG);
	writel_relaxed(COMP_TRUST_VAL, mgr + MGR_COMP_TRUST_CFG);
	writel_relaxed(MGR_INT_EN_VAL, mgr + MGR_INT_EN);
	writel_relaxed(MGR_CFG_ENABLE, mgr + MGR_CFG);
	wmb();
	writel_relaxed(FRM_CFG_VAL, mgr + FRM_CFG);
	mb();
	/* The rxreg path enables the manager again here (the msgq path would
	 * add MGR_CFG_RX_MSGQ_EN); the mb orders it before the interface. */
	writel_relaxed(MGR_CFG_ENABLE, mgr + MGR_CFG);
	mb();
	writel_relaxed(1, mgr + INTF_CFG);
	mb();
	writel_relaxed(1, mgr + PGD_CFG);
	writel_relaxed(0x3F << 17, mgr + PGD_OWN_EEn + 4);	/* ee = 1 */
	mb();
	writel_relaxed(1, mgr + MGR_COMP_CFG);
	mb();
	return 0;
}

/*
 * M1.2b codec reset - bb2droid 0066's PM GPIO 34 pulse: read bank 1, drive the
 * output value low for 20 ms then high for 20 ms, verify.  Skipped when the
 * speaker amplifier (PM GPIO 18) reads as an enabled output driven high, so a
 * reset pop is not heard; on the Q5 the amplifier is muted (Boot #45), so the
 * pulse runs.  The codec is already out of reset (BB10 left PM GPIO 34 high);
 * the pulse makes it report present again.
 */
static int codec_reset(void)
{
	u8 amp1 = 0, rst1 = 0, lo, v = 0;
	int rc;

	rc = pm_bank_select(PM_GPIO(PM_GPIO_AMP), 1);
	if (!rc)
		rc = pm_read(PM_GPIO(PM_GPIO_AMP), &amp1);
	if (!rc && ((amp1 >> 4) & 7) == 1 &&
	    (((amp1 >> 2) & 3) == 1 || ((amp1 >> 2) & 3) == 2) && (amp1 & 1)) {
		pr_info("codec reset: skipped, PM GPIO %d (amplifier) reads as an output driven high (0x%02x)\n",
			PM_GPIO_AMP, amp1);
		return 0;
	}

	rc = pm_bank_select(PM_GPIO(PM_GPIO_RESET), 1);
	if (!rc)
		rc = pm_read(PM_GPIO(PM_GPIO_RESET), &rst1);
	if (rc) {
		pr_err("codec reset: PM GPIO %d bank 1 read failed %d\n", PM_GPIO_RESET, rc);
		return rc;
	}
	lo = 0x80 | (1 << 4) | (rst1 & 0x0E);	/* write, bank 1, mode kept, output 0 */
	pr_info("codec reset: PM GPIO %d low for 20 ms (bank 1 0x%02x -> 0x%02x -> 0x%02x)\n",
		PM_GPIO_RESET, rst1, lo, lo | 1);
	rc = pm_reset_write(lo);
	msleep(20);
	if (!rc)
		rc = pm_reset_write(lo | 0x01);
	msleep(20);
	if (!rc) {
		rc = pm_bank_select(PM_GPIO(PM_GPIO_RESET), 1);
		if (!rc)
			rc = pm_read(PM_GPIO(PM_GPIO_RESET), &v);
		if (!rc && v != ((lo & 0x7F) | 0x01))
			rc = -EIO;
	}
	if (rc)
		pr_err("codec reset: failed %d (bank 1 now 0x%02x)\n", rc, v);
	else
		pr_info("codec reset: driven low then high, verified\n");
	return rc;
}

/*
 * M1.2b enumeration poll - read the manager's received-message register while
 * MGR_INT_STAT bit 30 says a message waits, parse it (msm_get_eaddr layout)
 * and release it through MGR_INT_CLR.  No interrupt is taken; this polls, for
 * the given number of milliseconds.
 */
static void poll_rx(int ms)
{
	int i;

	for (i = 0; i <= ms / 10; i++) {
		u32 st = readl_relaxed(mgr + MGR_INT_STAT);
		u32 rx[10] = { 0 };
		u8 e[6];
		u32 len, mt, mc;
		int j;

		if (!(st & MGR_RX_RCVD)) {
			msleep(10);
			continue;
		}
		rx[0] = readl_relaxed(mgr + MGR_RX_MSG);
		len = rx[0] & 0x1F;
		for (j = 1; j < ((len + 3) >> 2) && j < 10; j++)
			rx[j] = readl_relaxed(mgr + MGR_RX_MSG + 4 * j);
		mt = (rx[0] >> 5) & 0x7;
		mc = (rx[0] >> 8) & 0xFF;
		if (mt == SLIM_MT_CORE && mc == SLIM_MC_PRESENT) {
			e[0] = (rx[1] >> 24) & 0xFF;
			e[1] = (rx[1] >> 16) & 0xFF;
			e[2] = (rx[1] >> 8) & 0xFF;
			e[3] = rx[1] & 0xFF;
			e[4] = (rx[0] >> 24) & 0xFF;
			e[5] = (rx[0] >> 16) & 0xFF;
			pr_info("rx: REPORT_PRESENT e_addr {%d, %d, 0x%02x, %d, 0x%02x, 0x%02x}: manufacturer 0x%02x%02x product 0x%02x%02x device index %d instance %d - %s\n",
				e[0], e[1], e[2], e[3], e[4], e[5],
				e[5], e[4], e[3], e[2], e[1], e[0],
				e[5] == QC_MFGID_LSB && e[4] == QC_MFGID_MSB
					? (e[1] == QC_DEVID_CODEC ? "WCD9310 codec (Tabla)"
					   : (e[1] == QC_DEVID_SAT1 || e[1] == QC_DEVID_SAT2) ? "audio DSP satellite"
					   : "other Qualcomm device")
					: "non-Qualcomm device");
		} else if (mc == SLIM_MC_ABSENT) {
			pr_info("rx: REPORT_ABSENT\n");
		} else {
			pr_info("rx: message mt %u mc 0x%02x len %u: %08x %08x %08x %08x %08x\n",
				mt, mc, len, rx[0], rx[1], rx[2], rx[3], rx[4]);
		}
		writel_relaxed(MGR_RX_RCVD, mgr + MGR_INT_CLR);
		mb();
		msleep(10);
	}
}

/* ---- enable (rainier.slimbus=clocks | probe) ------------------------------- */

static int __init rainier_slimbus_setup(char *p)
{
	if (!strcmp(p, "clocks")) {
		slimbus_mode = SLIM_MODE_CLOCKS;
		return 1;
	}
	if (!strcmp(p, "probe")) {
		slimbus_mode = SLIM_MODE_PROBE;
		return 1;
	}
	if (!strcmp(p, "off"))
		return 1;
	if (!strcmp(p, "ctrl"))
		return 0;	/* rainier_slim_ctrl.c owns "ctrl": return 0 so the
				 * __setup iteration (obsolete_checksetup stops at
				 * the first handler returning 1) reaches it */
	pr_warn("rainier-slimbus: rainier.slimbus=%s ignored (clocks, probe; off is the default)\n", p);
	return 1;
}
__setup("rainier.slimbus=", rainier_slimbus_setup);

static int __init rainier_slimbus_init(void)
{
	struct device_node *np;
	struct platform_device *pdev;
	u8 model = 0;
	int rc;

	if (!slimbus_mode)
		return 0;

	/* Boot #42: every offset read or written through these mappings must
	 * fit them - pin that at build time, not on the handset. */
	BUILD_BUG_ON(GCC_PLL_ENA_SC0 + 4 > GCC_MAP_SZ);
	BUILD_BUG_ON(GCC_SLIM_XO_SRC + 4 > GCC_MAP_SZ);
	BUILD_BUG_ON(TLMM_CFG(62) + 4 > TLMM_MAP_SZ);
	BUILD_BUG_ON(TLMM_INOUT(62) + 4 > TLMM_MAP_SZ);
	BUILD_BUG_ON(TLMM_SLIM_SLEW + 4 > TLMM_MAP_SZ);
	BUILD_BUG_ON(LCC_AHBEX + 4 > LCC_MAP_SZ);
	BUILD_BUG_ON(MGR_COMP_CFG + 4 > MGR_MAP_SZ);
	BUILD_BUG_ON(mgr_regs[ARRAY_SIZE(mgr_regs) - 1].off + 4 > MGR_MAP_SZ);
	BUILD_BUG_ON(MGR_RX_MSG + 40 > MGR_MAP_SZ);
	BUILD_BUG_ON(MGR_FRM_WAKEUP + 4 > MGR_MAP_SZ);
	BUILD_BUG_ON(MGR_COMP_TRUST_CFG + 4 > MGR_MAP_SZ);
	BUILD_BUG_ON(MGR_CFG + 4 > MGR_MAP_SZ);
	BUILD_BUG_ON(MGR_INT_EN + 4 > MGR_MAP_SZ);
	BUILD_BUG_ON(MGR_INT_CLR + 4 > MGR_MAP_SZ);
	BUILD_BUG_ON(FRM_CFG + 4 > MGR_MAP_SZ);
	BUILD_BUG_ON(INTF_CFG + 4 > MGR_MAP_SZ);
	BUILD_BUG_ON(PGD_CFG + 4 > MGR_MAP_SZ);
	BUILD_BUG_ON(PGD_OWN_EEn + 4 + 4 > MGR_MAP_SZ);

	gcc = ioremap(GCC_PHYS, GCC_MAP_SZ);
	tlmm = ioremap(TLMM_PHYS, TLMM_MAP_SZ);
	lcc = ioremap(LCC_PHYS, LCC_MAP_SZ);
	mgr = ioremap(MGR_PHYS, MGR_MAP_SZ);
	if (!gcc || !tlmm || !lcc || !mgr) {
		pr_err("cannot map the GCC/TLMM/LCC/manager registers\n");
		return 0;
	}

	/* Gates, as in bb2droid 0066: a PM8922 over SSBI, and the SLIMbus pins
	 * in their function.  The pins are read, never changed here. */
	np = of_find_compatible_node(NULL, NULL, "qcom,ssbi");
	if (np) {
		pdev = of_find_device_by_node(np);
		of_node_put(np);
		if (pdev && dev_get_drvdata(&pdev->dev))
			ssbi_dev = &pdev->dev;
	}
	if (pm_read(PM_REG_MODEL, &model) || model != PM_MODEL_PM8922) {
		pr_err("gates: no PM8922 over SSBI (model 0x%02x): stop\n", model);
		return 0;
	}
	if (TLMM_FUNC(readl_relaxed(tlmm + TLMM_CFG(60))) != 1 ||
	    TLMM_FUNC(readl_relaxed(tlmm + TLMM_CFG(61))) != 1) {
		pr_err("gates: TLMM 60/61 are not in the SLIMbus function: stop (pins are not changed here)\n");
		return 0;
	}
	pr_info("gates: PM8922 over SSBI, TLMM 60/61 in the SLIMbus function: go\n");

	log_clocks("as found");
	log_pins();
	log_pm_gpio_banks(PM_GPIO_RESET, "codec reset [assumed]");
	log_pm_gpio_banks(PM_GPIO_AMP, "speaker amplifier [assumed]");
	log_manager("as found");

	rc = pll4_on();
	if (rc)
		return 0;
	/* The mainline lcc probe writes the PLL mux at every boot; replay it if
	 * it is not found set (it is what makes PLL4 the LPASS PLL source). */
	if (readl_relaxed(lcc + LCC_PLL_MUX) != 0x1) {
		writel_relaxed(0x1, lcc + LCC_PLL_MUX);
		mb();
		pr_info("pll mux: 0xC4 was 0x%08x, written 1 (what the lcc-msm8960 probe writes at every boot)\n",
			readl_relaxed(lcc + LCC_PLL_MUX));
	}
	rc = slimclk_on();
	if (rc)
		return 0;
	log_clocks("after the clock step");
	log_manager("after the clock step");

	if (slimbus_mode == SLIM_MODE_PROBE) {
		if (mgr_setup())
			return 0;
		log_manager("after the manager set-up");
	}

	if (!slim_clk_runs()) {
		pr_err("manager: the core clock does not run: the framer is not woken and the manager is not read\n");
		return 0;
	}
	framer_wake();
	log_manager("after the framer wake-up");
	log_rx("after the framer wake-up");

	if (slimbus_mode == SLIM_MODE_PROBE) {
		rc = codec_reset();
		if (rc) {
			pr_err("probe: codec reset failed %d: stop\n", rc);
			return 0;
		}
		pr_info("probe: polling the received-message queue for 2 s\n");
		poll_rx(2000);
		log_manager("at the end");
		log_rx("at the end");
		pr_info("done: probe - PLL4 voted, the SLIMbus core clock is up, the manager is set up, the framer is awake and the codec was reset; the clock and the vote are left running, as BB10 leaves them\n");
		return 0;
	}

	pr_info("done: clocks - PLL4 voted, the SLIMbus core clock is up, the framer is awake; the manager set-up, the codec reset and the enumeration are M1.2b (rainier.slimbus=probe); the clock and the vote are left running, as BB10 leaves them\n");
	return 0;
}
late_initcall(rainier_slimbus_init);

static void __exit rainier_slimbus_exit(void)
{
	if (mgr)
		iounmap(mgr);
	if (lcc)
		iounmap(lcc);
	if (tlmm)
		iounmap(tlmm);
	if (gcc)
		iounmap(gcc);
}
module_exit(rainier_slimbus_exit);

MODULE_DESCRIPTION("Rainier LPASS clock, SLIMbus framer and manager bring-up (internal audio M1.2)");
MODULE_AUTHOR("Project Rainier");
MODULE_LICENSE("GPL");