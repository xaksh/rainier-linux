// SPDX-License-Identifier: GPL-2.0-only
/*
 * rainier_gpu - GFX3D (Adreno 225) hand-off power/reset/clock bring-up.
 *
 * BB10 hands the Q5 over with the GFX3D power domain OFF and clamped
 * (GFX3D_GFS_CTL 0x188 = 0x3f), the gfx3d_p interface and core resets
 * asserted (SW_RESET_AHB 0x20c b10, SW_RESET_CORE 0x210 b12), and the bus
 * and core clocks halted.  The mainline mmcc-msm8960 driver has no
 * footswitch (power-domain) model, so the msm DRM driver's register writes
 * vanish and gpu hw init fails with an adreno_idle ringbuffer timeout.
 *
 * This module replays the sequence proven by the bb2droid MSM8960 Adreno 225
 * bring-up (kernel/msm8960 patch 0034, itself derived from CAF clock-8960.c
 * and footswitch-8x60.c):
 *
 *   found -> bus -> pll8 -> core -> power -> reset -> id -> smmu
 *
 * bus:    gfx3d_p (AHB_EN b3) and imem_p (b6) on, wait for the VEC_F halts
 *         to clear; gmem_axi (MAXI_EN b24) on, wait for VEC_E b6 to clear.
 * pll8:   apps vote for PLL8 if missing (BB_PLL_ENA_SC0 b8), wait active.
 * core:   gfx3d_clk RCG at 128 MHz from PLL8 (M/N 1/3, dual edge), banked.
 * power:  if the domain is off or clamped: core to 27 MHz PXO, assert the
 *         gfx3d_p and core resets, footswitch enable, unclamp, release the
 *         resets, pulse the core reset a second time ("required for GFX3D"),
 *         back to 128 MHz, set RETAIN (b31).
 * reset:  release the gfx3d_p/imem_p resets; pulse the core reset while
 *         clocked if it is still asserted (msm8960_clock_post_init).
 * id:     verify the block answers (PERIPHID1/2, PATCH_RELEASE) - only
 *         after the ready() gate, so no external abort can hit the bus.
 * smmu:   the gfx3d SMMU (0x07c00000) contexts must have translation OFF:
 *         the a2xx driver uses the GPU's internal MMU and programs physical
 *         addresses; QNX's translation would mistranslate them.
 *
 * The mainline msm driver (separate_gpu_kms=1) then takes over through the
 * clk framework: the branches and the RCG are left in exactly the state the
 * framework expects for its 128 MHz OPP, so its enable/set_rate calls are
 * no-ops or consistent rewrites.  bootargs carry clk_ignore_unused, so the
 * framework never switches off what this module left running.
 *
 * Runs as a built-in device_initcall (before any userspace loads msm.ko) or
 * manually as a module.  Every step is conditional, so re-running it on a
 * healthy GPU writes nothing.
 */

#define pr_fmt(fmt) "rainier-gpu: " fmt

#include <linux/init.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/delay.h>
#include <linux/printk.h>

/* ---- physical addresses --------------------------------------------------- */

#define MMCC_PHYS	0x04000000
#define GCC_PHYS	0x00903000	/* 0x158 BB_PLL8_STATUS, 0x4C0 BB_PLL_ENA_SC0 */
#define GPU_PHYS	0x04300000
#define GPU_MAP		0x00002000	/* what the id step reads */
#define SMMU_PHYS	0x07C00000
#define SMMU_SIZE	0x00100000

/* ---- multimedia clock controller (clock-8960.c, footswitch-8x60.c) -------- */

#define MM_AHB_EN		0x008	/* b3 gfx3d_p, b6 imem_p, b15 smmu_p */
#define MM_MAXI_EN		0x018	/* b24 gmem_axi */
#define MM_AHB_EN2		0x038	/* hardware gating: b27 gfx3d_p, b12 imem_p */
#define MM_GFX3D_CC		0x080
#define MM_GFX3D_MD0		0x084
#define MM_GFX3D_MD1		0x088
#define MM_GFX3D_NS		0x08C
#define MM_GFX3D_GFS_CTL	0x188	/* b8 enable, b5 clamp, b9 retention */
#define MM_VEC_A		0x1C8	/* halt: b4 gfx3d */
#define MM_VEC_E		0x1D8	/* halt: b6 gmem_axi */
#define MM_VEC_F		0x1DC	/* halt: b4 gfx3d_p, b10 imem_p, b22 smmu_p */
#define MM_SW_RESET_AXI		0x208
#define MM_SW_RESET_AHB		0x20C	/* b10 gfx3d_p, b8 imem_p */
#define MM_SW_RESET_CORE	0x210	/* b12 gfx3d */

#define AHB_GFX3D		BIT(3)
#define AHB_IMEM		BIT(6)
#define AHB_SMMU		BIT(15)
#define MAXI_GMEM		BIT(24)
#define HALT_A_GFX3D		BIT(4)
#define HALT_E_GMEM_AXI		BIT(6)
#define HALT_F_GFX3D_P		BIT(4)
#define HALT_F_IMEM_P		BIT(10)
#define HALT_F_SMMU_P		BIT(22)
#define RST_AHB_GFX3D		BIT(10)
#define RST_AHB_IMEM		BIT(8)
#define RST_CORE_GFX3D		BIT(12)
#define GFS_ENABLE		BIT(8)
#define GFS_CLAMP		BIT(5)

/* gfx3d_clk: rcg_clk gfx3d_clk and bmnd_info_gfx3d of clock-8960.c */
#define CC_BRANCH		BIT(0)
#define CC_ROOT			BIT(2)
#define CC_BANK_SEL		BIT(11)
#define CC_RETAIN		BIT(31)
#define CC_MND_EN(bank)		((bank) ? BIT(5) : BIT(8))
#define CC_MODE_SHIFT(bank)	((bank) ? 6 : 9)
#define CC_MODE_MASK(bank)	(3u << CC_MODE_SHIFT(bank))
#define CC_MODE_DUAL_EDGE	2u
#define NS_RST(bank)		((bank) ? BIT(22) : BIT(23))
#define NS_N_SHIFT(bank)	((bank) ? 14 : 18)
#define NS_SRC_SHIFT(bank)	((bank) ? 0 : 3)
#define NS_MASK(bank)		((0xFu << NS_N_SHIFT(bank)) | (7u << NS_SRC_SHIFT(bank)))
#define MM_SRC_PXO		0u
#define MM_SRC_PLL2		1u
#define MM_SRC_PLL8		2u
/* F_GFX3D(128000000, pll8, 1, 3): MD4(4, 1, 0, 3), ~(n - m) in the NS */
#define MD_128			0x1Cu
#define NS_N_128		0xDu

#define GCC_BB_PLL8_STATUS	0x158
#define GCC_BB_PLL_ENA_SC0	0x4C0
#define GCC_PLL8_VOTE		BIT(8)
#define GCC_PLL8_ACTIVE		BIT(16)

/* ---- Adreno 2xx (a2xx_reg.h); word offsets << 2 --------------------------- */

#define A2_RBBM_PATCH_RELEASE	(0x0001 << 2)
#define A2_MH_MMU_CONFIG	(0x0040 << 2)
#define A2_RBBM_PERIPHID1	(0x03F9 << 2)
#define A2_RBBM_PERIPHID2	(0x03FA << 2)

/* ---- MSM SMMU v0 (msm_iommu_hw-8xxx.h) ------------------------------------ */

#define SMMU_CTX(n)		((n) << 12)
#define SMMU_SCTLR		0x000
#define SMMU_TTBR0		0x010
#define SMMU_TTBCR		0x018
#define SMMU_FSR		0x020
#define SMMU_CBACR(n)		(0xFF800 + 4 * (n))
#define SMMU_CR			0xFFF80
#define SMMU_ESR		0xFFF88
#define SMMU_REV		0xFFFF4
#define SMMU_IDR		0xFFFF8
#define SMMU_SCTLR_M		BIT(0)

/* ---- state ---------------------------------------------------------------- */

static void __iomem *mmcc, *gcc, *gpu_regs, *smmu_regs;
static bool domain_switched;	/* the power step ran the footswitch sequence */

#define MM(o)	(mmcc + (o))

static inline u32 mm_r(u32 o)
{
	return readl_relaxed(MM(o));
}

static void mm_w(u32 v, u32 o, const char *why)
{
	u32 before = mm_r(o);

	writel_relaxed(v, MM(o));
	mb();
	pr_debug("%s: 0x%03x 0x%08x -> 0x%08x\n", why, o, before, mm_r(o));
}

/* True when bit @bit of halt register @o goes to 0 (clock running) within @ms. */
static bool mm_runs(u32 o, u32 bit, int ms)
{
	int i;

	for (i = 0; i < ms * 10; i++) {
		if (!(mm_r(o) & bit))
			return true;
		udelay(100);
	}
	return false;
}

static const char *src_name(u32 src)
{
	switch (src) {
	case MM_SRC_PXO:  return "PXO";
	case MM_SRC_PLL2: return "PLL2";
	case MM_SRC_PLL8: return "PLL8";
	case 3:           return "PLL3/15";
	case 4:           return "gnd";
	default:          return "?";
	}
}

/* ---- step: found ---------------------------------------------------------- */

static int step_found(void)
{
	u32 ahb = mm_r(MM_AHB_EN), maxi = mm_r(MM_MAXI_EN);
	u32 cc = mm_r(MM_GFX3D_CC), ns = mm_r(MM_GFX3D_NS);
	u32 gfs = mm_r(MM_GFX3D_GFS_CTL);
	u32 va = mm_r(MM_VEC_A), ve = mm_r(MM_VEC_E), vf = mm_r(MM_VEC_F);
	u32 ra = mm_r(MM_SW_RESET_AHB), rc = mm_r(MM_SW_RESET_CORE);
	int bank = !!(cc & CC_BANK_SEL);

	pr_info("as found: domain %s, clamp %s (GFS_CTL 0x%x); "
		"gfx3d_p %s (halt %d, reset %d), imem_p %s (halt %d, reset %d), "
		"gmem_axi %s (halt %d), smmu_p %s (halt %d)\n",
		(gfs & GFS_ENABLE) ? "ON" : "off", (gfs & GFS_CLAMP) ? "ON" : "off",
		gfs,
		(ahb & AHB_GFX3D) ? "on" : "off", !!(vf & HALT_F_GFX3D_P),
		!!(ra & RST_AHB_GFX3D),
		(ahb & AHB_IMEM) ? "on" : "off", !!(vf & HALT_F_IMEM_P),
		!!(ra & RST_AHB_IMEM),
		(maxi & MAXI_GMEM) ? "on" : "off", !!(ve & HALT_E_GMEM_AXI),
		(ahb & AHB_SMMU) ? "on" : "off", !!(vf & HALT_F_SMMU_P));
	pr_info("as found: core branch %s, root %s (halt %d, reset %d), bank %d: "
		"source %s, mode %u, MND %s; AHB_EN 0x%08x MAXI_EN 0x%08x "
		"VEC_A 0x%08x VEC_E 0x%08x VEC_F 0x%08x SW_RESET_AHB 0x%08x "
		"SW_RESET_CORE 0x%08x GFX3D_CC 0x%08x NS 0x%08x\n",
		(cc & CC_BRANCH) ? "on" : "off", (cc & CC_ROOT) ? "on" : "off",
		!!(va & HALT_A_GFX3D), !!(rc & RST_CORE_GFX3D), bank,
		src_name((ns >> NS_SRC_SHIFT(bank)) & 7),
		(cc & CC_MODE_MASK(bank)) >> CC_MODE_SHIFT(bank),
		(cc & CC_MND_EN(bank)) ? "on" : "off",
		ahb, maxi, va, ve, vf, ra, rc, cc, ns);
	return 0;
}

/* ---- step: bus ------------------------------------------------------------ */

static int step_bus(void)
{
	u32 ahb0 = mm_r(MM_AHB_EN), maxi0 = mm_r(MM_MAXI_EN);
	u32 vf, ve;

	if ((ahb0 & (AHB_GFX3D | AHB_IMEM)) != (AHB_GFX3D | AHB_IMEM))
		mm_w(mm_r(MM_AHB_EN) | AHB_GFX3D | AHB_IMEM, MM_AHB_EN,
		     "bus: gfx3d_p (b3) and imem_p (b6) on");
	if (!mm_runs(MM_VEC_F, HALT_F_GFX3D_P | HALT_F_IMEM_P, 5)) {
		vf = mm_r(MM_VEC_F);
		pr_err("bus: an interface clock does not start: AHB_EN 0x%08x -> 0x%08x, VEC_F 0x%08x (halted: gfx3d_p %d, imem_p %d)\n",
		       ahb0, mm_r(MM_AHB_EN), vf, !!(vf & HALT_F_GFX3D_P),
		       !!(vf & HALT_F_IMEM_P));
		return -EIO;
	}
	vf = mm_r(MM_VEC_F);
	pr_info("bus: AHB_EN 0x%08x -> 0x%08x, VEC_F 0x%08x (halted: gfx3d_p %d, imem_p %d)\n",
		ahb0, mm_r(MM_AHB_EN), vf, !!(vf & HALT_F_GFX3D_P),
		!!(vf & HALT_F_IMEM_P));

	if (!(maxi0 & MAXI_GMEM))
		mm_w(mm_r(MM_MAXI_EN) | MAXI_GMEM, MM_MAXI_EN, "bus: gmem_axi (b24) on");
	if (!mm_runs(MM_VEC_E, HALT_E_GMEM_AXI, 10)) {
		ve = mm_r(MM_VEC_E);
		pr_err("bus: gmem_axi does not start: the multimedia AXI fabric is not clocked (RPM vote): MAXI_EN 0x%08x -> 0x%08x, VEC_E 0x%08x\n",
		       maxi0, mm_r(MM_MAXI_EN), ve);
		return -EIO;
	}
	ve = mm_r(MM_VEC_E);
	pr_info("bus: MAXI_EN 0x%08x -> 0x%08x, VEC_E 0x%08x (halted: gmem_axi %d)\n",
		maxi0, mm_r(MM_MAXI_EN), ve, !!(ve & HALT_E_GMEM_AXI));
	return 0;
}

/* ---- step: pll8 ----------------------------------------------------------- */

static int step_pll8(void)
{
	u32 ena = readl_relaxed(gcc + GCC_BB_PLL_ENA_SC0), st;
	int n;

	if (!(ena & GCC_PLL8_VOTE)) {
		writel_relaxed(ena | GCC_PLL8_VOTE, gcc + GCC_BB_PLL_ENA_SC0);
		mb();
		pr_info("pll8: PLL8 had no apps vote (BB_PLL_ENA_SC0 0x%x): voted\n",
			ena);
	}
	for (n = 0; n < 2000; n++) {
		st = readl_relaxed(gcc + GCC_BB_PLL8_STATUS);
		if (st & GCC_PLL8_ACTIVE)
			break;
		udelay(1);
	}
	st = readl_relaxed(gcc + GCC_BB_PLL8_STATUS);
	pr_info("pll8: vote 0x%x status 0x%x (%s)\n",
		readl_relaxed(gcc + GCC_BB_PLL_ENA_SC0), st,
		(st & GCC_PLL8_ACTIVE) ? "active" : "NOT active");
	return (st & GCC_PLL8_ACTIVE) ? 0 : -EIO;
}

/* ---- step: core ----------------------------------------------------------- */

static bool core_running(void)
{
	u32 cc = mm_r(MM_GFX3D_CC);

	return (cc & (CC_BRANCH | CC_ROOT)) == (CC_BRANCH | CC_ROOT) &&
	       !(mm_r(MM_VEC_A) & HALT_A_GFX3D);
}

/* Is the selected bank PLL8 with M/N 1/3, counter on? */
static bool core_is_128(void)
{
	u32 cc = mm_r(MM_GFX3D_CC), ns = mm_r(MM_GFX3D_NS);
	int bank = !!(cc & CC_BANK_SEL);

	return ((ns >> NS_SRC_SHIFT(bank)) & 7) == MM_SRC_PLL8 &&
	       ((ns >> NS_N_SHIFT(bank)) & 0xF) == NS_N_128 &&
	       !(ns & NS_RST(bank)) &&
	       mm_r(bank ? MM_GFX3D_MD1 : MM_GFX3D_MD0) == MD_128 &&
	       (cc & CC_MND_EN(bank)) &&
	       ((cc & CC_MODE_MASK(bank)) >> CC_MODE_SHIFT(bank)) == CC_MODE_DUAL_EDGE;
}

/*
 * Program one bank: PLL8 with M/N 1/3 (128 MHz), or PXO undivided (27 MHz,
 * the reset rate of gfx3d_fs_data).  With @counter the NS source and the MN
 * counter enable are written too (the clock is, or is about to be, running);
 * otherwise that is left to core_enable().
 */
static void core_program(int bank, bool pxo, bool counter)
{
	u32 ns, cc;

	ns = mm_r(MM_GFX3D_NS) | NS_RST(bank);
	mm_w(ns, MM_GFX3D_NS, "core: bank MND reset asserted");
	if (counter) {
		ns &= ~NS_MASK(bank);
		ns |= pxo ? (MM_SRC_PXO << NS_SRC_SHIFT(bank))
			  : (NS_N_128 << NS_N_SHIFT(bank)) | (MM_SRC_PLL8 << NS_SRC_SHIFT(bank));
		mm_w(ns, MM_GFX3D_NS, pxo ? "core: bank source PXO, no divider"
					  : "core: bank source PLL8, N-M for 1/3");
	}
	mm_w(pxo ? 0 : MD_128, bank ? MM_GFX3D_MD1 : MM_GFX3D_MD0,
	     pxo ? "core: MD 0" : "core: MD for M/N 1/3");
	cc = mm_r(MM_GFX3D_CC);
	cc &= ~(CC_MND_EN(bank) | CC_MODE_MASK(bank));
	if (!pxo) {
		cc |= CC_MODE_DUAL_EDGE << CC_MODE_SHIFT(bank);
		if (counter)
			cc |= CC_MND_EN(bank);
	}
	mm_w(cc, MM_GFX3D_CC, pxo ? "core: bank MN counter off, bypass"
				  : "core: bank mode dual edge");
	ns &= ~NS_RST(bank);
	mm_w(ns, MM_GFX3D_NS, "core: bank MND reset released");
}

/* __rcg_clk_enable_reg(): NS, MN counter, root, branch. */
static void core_enable(int bank, bool pxo)
{
	u32 ns, cc;

	ns = mm_r(MM_GFX3D_NS) & ~NS_MASK(bank);
	ns |= pxo ? (MM_SRC_PXO << NS_SRC_SHIFT(bank))
		  : (NS_N_128 << NS_N_SHIFT(bank)) | (MM_SRC_PLL8 << NS_SRC_SHIFT(bank));
	mm_w(ns, MM_GFX3D_NS, pxo ? "core: bank source PXO" : "core: bank source PLL8, N-M for 1/3");
	cc = mm_r(MM_GFX3D_CC);
	if (!pxo) {
		cc |= CC_MND_EN(bank);
		mm_w(cc, MM_GFX3D_CC, "core: MN counter on");
	}
	cc |= CC_ROOT;
	mm_w(cc, MM_GFX3D_CC, "core: root on (b2)");
	cc |= CC_BRANCH;
	mm_w(cc, MM_GFX3D_CC, "core: branch on (b0)");
}

/* __rcg_clk_disable_reg() without the low-power NS: branch, root. */
static void core_stop(void)
{
	u32 cc = mm_r(MM_GFX3D_CC);
	int i;

	if (cc & CC_BRANCH) {
		cc &= ~CC_BRANCH;
		mm_w(cc, MM_GFX3D_CC, "core: branch off");
		for (i = 0; i < 200 && !(mm_r(MM_VEC_A) & HALT_A_GFX3D); i++)
			udelay(1);
	}
	if (cc & CC_ROOT) {
		cc &= ~CC_ROOT;
		mm_w(cc, MM_GFX3D_CC, "core: root off");
	}
}

/* gfx3d_clk at 128 MHz from PLL8, or at 27 MHz from PXO. */
static int core_set(bool pxo)
{
	u32 cc = mm_r(MM_GFX3D_CC);
	int cur = !!(cc & CC_BANK_SEL), bank;

	if (core_running()) {
		/*
		 * set_rate_mnd_banked() for a running clock: the other
		 * bank, then the switch, then the old bank's counter off.
		 */
		bank = !cur;
		core_program(bank, pxo, true);
		cc = mm_r(MM_GFX3D_CC) ^ CC_BANK_SEL;
		mm_w(cc, MM_GFX3D_CC, "core: bank switched (clock running)");
		udelay(10);
		cc &= ~CC_MND_EN(cur);
		mm_w(cc, MM_GFX3D_CC, "core: old bank MN counter off");
	} else {
		core_stop();
		bank = cur;
		core_program(bank, pxo, false);
		core_enable(bank, pxo);
	}
	if (!mm_runs(MM_VEC_A, HALT_A_GFX3D, 20)) {
		pr_err("core: gfx3d_clk does not start on bank %d (%s): GFX3D_CC 0x%08x NS 0x%08x MD0 0x%x MD1 0x%x VEC_A 0x%08x\n",
		       bank, pxo ? "PXO" : "PLL8 1/3", mm_r(MM_GFX3D_CC),
		       mm_r(MM_GFX3D_NS), mm_r(MM_GFX3D_MD0), mm_r(MM_GFX3D_MD1),
		       mm_r(MM_VEC_A));
		return -EIO;
	}
	pr_info("core: gfx3d_clk runs on bank %d, %s: GFX3D_CC 0x%08x NS 0x%08x MD0 0x%x MD1 0x%x VEC_A 0x%08x\n",
		bank, pxo ? "PXO 27 MHz" : "PLL8 1/3 = 128 MHz", mm_r(MM_GFX3D_CC),
		mm_r(MM_GFX3D_NS), mm_r(MM_GFX3D_MD0), mm_r(MM_GFX3D_MD1),
		mm_r(MM_VEC_A));
	return 0;
}

static int step_core(void)
{
	int rc;

	if (mm_r(MM_VEC_E) & HALT_E_GMEM_AXI) {
		/* gfx3d_clk depends on gmem_axi_clk in clock-8960.c */
		pr_err("core: gmem_axi is not running (step bus first)\n");
		return -EIO;
	}
	rc = step_pll8();
	if (rc)
		return rc;
	if (core_running() && core_is_128()) {
		pr_info("core: gfx3d_clk already runs at 128 MHz from PLL8: GFX3D_CC 0x%08x NS 0x%08x\n",
			mm_r(MM_GFX3D_CC), mm_r(MM_GFX3D_NS));
	} else {
		rc = core_set(false);
		if (rc)
			return rc;
	}
	return 0;
}

/* ---- step: power ---------------------------------------------------------- */

static int step_power(void)
{
	u32 gfs = mm_r(MM_GFX3D_GFS_CTL), cc;
	int rc;

	domain_switched = false;
	if ((gfs & (GFS_ENABLE | GFS_CLAMP)) == GFS_ENABLE) {
		pr_info("power: the GPU power domain is on as BB10 left it (GFX3D_GFS_CTL 0x%x): nothing written\n",
			gfs);
		goto retain;
	}
	pr_info("power: the GPU power domain is OFF or clamped (GFX3D_GFS_CTL 0x%x): footswitch_enable() sequence\n",
		gfs);
	/* gfx3d_fs_data: core_clk at its reset rate (27 MHz), iface_clk. */
	rc = core_set(true);
	if (rc)
		return rc;
	mm_w(mm_r(MM_SW_RESET_AHB) | RST_AHB_GFX3D, MM_SW_RESET_AHB,
	     "power: gfx3d_p reset asserted (b10)");
	mm_w(mm_r(MM_SW_RESET_CORE) | RST_CORE_GFX3D, MM_SW_RESET_CORE,
	     "power: gfx3d core reset asserted (b12)");
	udelay(10);
	gfs |= GFS_ENABLE;
	mm_w(gfs, MM_GFX3D_GFS_CTL, "power: footswitch enable (b8)");
	udelay(20);
	gfs &= ~GFS_CLAMP;
	mm_w(gfs, MM_GFX3D_GFS_CTL, "power: clamp off (b5)");
	udelay(10);
	mm_w(mm_r(MM_SW_RESET_CORE) & ~RST_CORE_GFX3D, MM_SW_RESET_CORE,
	     "power: gfx3d core reset released");
	mm_w(mm_r(MM_SW_RESET_AHB) & ~RST_AHB_GFX3D, MM_SW_RESET_AHB,
	     "power: gfx3d_p reset released");
	/* "Toggle core reset again after first power-on (required for GFX3D)" */
	mm_w(mm_r(MM_SW_RESET_CORE) | RST_CORE_GFX3D, MM_SW_RESET_CORE,
	     "power: gfx3d core reset asserted again");
	udelay(10);
	mm_w(mm_r(MM_SW_RESET_CORE) & ~RST_CORE_GFX3D, MM_SW_RESET_CORE,
	     "power: gfx3d core reset released again");
	udelay(10);
	domain_switched = true;
	gfs = mm_r(MM_GFX3D_GFS_CTL);
	pr_info("power: GFX3D_GFS_CTL 0x%x, SW_RESET_CORE 0x%08x AHB 0x%08x, VEC_A 0x%08x VEC_F 0x%08x\n",
		gfs, mm_r(MM_SW_RESET_CORE), mm_r(MM_SW_RESET_AHB),
		mm_r(MM_VEC_A), mm_r(MM_VEC_F));
	if ((gfs & (GFS_ENABLE | GFS_CLAMP)) != GFS_ENABLE) {
		pr_err("power: the GPU power domain does not follow the write\n");
		return -EIO;
	}
	rc = core_set(false);
	if (rc)
		return rc;
retain:
	/* clk_set_flags(core_clk, CLKFLAG_RETAIN): memories keep state unclocked. */
	cc = mm_r(MM_GFX3D_CC);
	if (!(cc & CC_RETAIN))
		mm_w(cc | CC_RETAIN, MM_GFX3D_CC, "power: core memory retention (b31)");
	return 0;
}

/* ---- step: reset ---------------------------------------------------------- */

static int step_reset(void)
{
	u32 ra0 = mm_r(MM_SW_RESET_AHB), rc0 = mm_r(MM_SW_RESET_CORE);
	u32 gfs = mm_r(MM_GFX3D_GFS_CTL);

	if ((gfs & (GFS_ENABLE | GFS_CLAMP)) != GFS_ENABLE) {
		pr_err("reset: the power domain is not on (GFX3D_GFS_CTL 0x%x; step power first)\n",
		       gfs);
		return -EIO;
	}
	if (ra0 & (RST_AHB_GFX3D | RST_AHB_IMEM))
		mm_w(mm_r(MM_SW_RESET_AHB) & ~(RST_AHB_GFX3D | RST_AHB_IMEM),
		     MM_SW_RESET_AHB, "reset: gfx3d_p (b10) and imem_p (b8) resets released");
	if (domain_switched) {
		pr_info("reset: the core was reset when the domain came up\n");
	} else if (rc0 & RST_CORE_GFX3D) {
		if (!core_running()) {
			pr_err("reset: the core clock is not running (step core first)\n");
			return -EIO;
		}
		/* msm8960_clock_post_init(): reset the 3D core while clocked. */
		mm_w(mm_r(MM_SW_RESET_CORE) | RST_CORE_GFX3D, MM_SW_RESET_CORE,
		     "reset: gfx3d core reset asserted (b12)");
		udelay(10);
		mm_w(mm_r(MM_SW_RESET_CORE) & ~RST_CORE_GFX3D, MM_SW_RESET_CORE,
		     "reset: gfx3d core reset released");
		udelay(10);
	}
	pr_info("reset: SW_RESET_AHB 0x%08x -> 0x%08x, SW_RESET_CORE 0x%08x -> 0x%08x%s\n",
		ra0, mm_r(MM_SW_RESET_AHB), rc0, mm_r(MM_SW_RESET_CORE),
	(domain_switched || !(rc0 & RST_CORE_GFX3D)) ? "" : " (core reset pulsed)");
	if ((mm_r(MM_SW_RESET_AHB) & (RST_AHB_GFX3D | RST_AHB_IMEM)) ||
	    (mm_r(MM_SW_RESET_CORE) & RST_CORE_GFX3D)) {
		pr_err("reset: a reset does not follow the write\n");
		return -EIO;
	}
	if (!mm_runs(MM_VEC_A, HALT_A_GFX3D, 10) ||
	    (mm_r(MM_VEC_F) & (HALT_F_GFX3D_P | HALT_F_IMEM_P))) {
		pr_err("reset: a clock stopped: VEC_A 0x%08x VEC_F 0x%08x\n",
		       mm_r(MM_VEC_A), mm_r(MM_VEC_F));
		return -EIO;
	}
	return 0;
}

/* ---- ready gate ----------------------------------------------------------- */

/* Everything the GPU needs before its registers answer. */
static int gpu_ready(const char *who)
{
	u32 gfs = mm_r(MM_GFX3D_GFS_CTL), vf = mm_r(MM_VEC_F);
	u32 ra = mm_r(MM_SW_RESET_AHB), rc = mm_r(MM_SW_RESET_CORE);

	if ((gfs & (GFS_ENABLE | GFS_CLAMP)) != GFS_ENABLE ||
	    (vf & HALT_F_GFX3D_P) || !core_running() ||
	    (ra & RST_AHB_GFX3D) || (rc & RST_CORE_GFX3D)) {
		pr_err("%s: the GPU is not powered, clocked and out of reset (GFS_CTL 0x%x VEC_F 0x%08x GFX3D_CC 0x%08x VEC_A 0x%08x SW_RESET_AHB 0x%08x CORE 0x%08x): its registers are not read\n",
		       who, gfs, vf, mm_r(MM_GFX3D_CC), mm_r(MM_VEC_A), ra, rc);
		return -EIO;
	}
	return 0;
}

/* ---- step: id ------------------------------------------------------------- */

static int step_id(void)
{
	u32 periphid1, periphid2, patch_release, mh_mmu_config;
	u32 core, major;
	int rc;

	rc = gpu_ready("id");
	if (rc)
		return rc;

	periphid1 = readl_relaxed(gpu_regs + A2_RBBM_PERIPHID1);
	periphid2 = readl_relaxed(gpu_regs + A2_RBBM_PERIPHID2);
	patch_release = readl_relaxed(gpu_regs + A2_RBBM_PATCH_RELEASE);
	mh_mmu_config = readl_relaxed(gpu_regs + A2_MH_MMU_CONFIG);

	/* a2xx_getchipid() of adreno.c for an MSM8960 */
	core = periphid1 & 0xF;
	major = (periphid2 >> 4) & 0xF;
	pr_info("id: PERIPHID1 0x%08x PERIPHID2 0x%08x PATCH_RELEASE 0x%08x MH_MMU_CONFIG 0x%08x (GPU MMU %s)\n",
		periphid1, periphid2, patch_release, mh_mmu_config,
		(mh_mmu_config & 1) ? "ON" : "off");
	pr_info("id: chip id 0x%08x = core %u major %u patch %u\n",
		(core << 24) | (major << 16) |
		((patch_release & 0xFF) << 8) | ((patch_release >> 16) & 0xFF),
		core, major, patch_release & 0xFF);
	if (core != 2 || major != 2) {
		pr_err("id: FAIL: not an Adreno 225 (core 2, major 2). %s\n",
		       (!periphid1 && !periphid2 && !patch_release) ?
		       "Everything reads 0: the block is not clocked or is held in reset" :
		       "The registers answer with something else");
		return -ENODEV;
	}
	pr_info("id: PASS: Adreno 225 answers on the bus\n");
	return 0;
}

/* ---- step: smmu ----------------------------------------------------------- */

static int step_smmu(void)
{
	u32 ahb = mm_r(MM_AHB_EN), idr;
	int c, on = 0, rc;

	/* msm_iommu.9: iface_clk smmu_p_clk, core_clk gfx3d_clk. */
	rc = gpu_ready("smmu");
	if (rc)
		return rc;
	if (!(ahb & AHB_SMMU))
		mm_w(ahb | AHB_SMMU, MM_AHB_EN, "smmu: smmu_p on (b15)");
	if (!mm_runs(MM_VEC_F, HALT_F_SMMU_P, 5)) {
		pr_err("smmu: smmu_p does not start: AHB_EN 0x%08x VEC_F 0x%08x; SMMU not read\n",
		       mm_r(MM_AHB_EN), mm_r(MM_VEC_F));
		return -EIO;
	}
	pr_info("smmu: smmu_p runs (AHB_EN 0x%08x -> 0x%08x)\n",
		ahb, mm_r(MM_AHB_EN));

	idr = readl_relaxed(smmu_regs + SMMU_IDR);
	pr_info("smmu: gfx3d IDR 0x%08x REV 0x%08x CR 0x%08x ESR 0x%08x\n",
		idr, readl_relaxed(smmu_regs + SMMU_REV),
		readl_relaxed(smmu_regs + SMMU_CR),
		readl_relaxed(smmu_regs + SMMU_ESR));
	for (c = 0; c < 2; c++) {
		u32 sctlr = readl_relaxed(smmu_regs + SMMU_CTX(c) + SMMU_SCTLR);
		u32 after;

		pr_info("smmu: gfx3d ctx %d SCTLR 0x%08x TTBR0 0x%08x TTBCR 0x%08x FSR 0x%08x CBACR 0x%08x%s\n",
			c, sctlr,
			readl_relaxed(smmu_regs + SMMU_CTX(c) + SMMU_TTBR0),
			readl_relaxed(smmu_regs + SMMU_CTX(c) + SMMU_TTBCR),
			readl_relaxed(smmu_regs + SMMU_CTX(c) + SMMU_FSR),
			readl_relaxed(smmu_regs + SMMU_CBACR(c)),
			(sctlr & SMMU_SCTLR_M) ? " TRANSLATION ON" : "");
		if (!(sctlr & SMMU_SCTLR_M))
			continue;
		on++;
		writel_relaxed(sctlr & ~SMMU_SCTLR_M,
			       smmu_regs + SMMU_CTX(c) + SMMU_SCTLR);
		mb();
		after = readl_relaxed(smmu_regs + SMMU_CTX(c) + SMMU_SCTLR);
		pr_info("smmu: gfx3d ctx %d translation switched off: SCTLR 0x%08x -> 0x%08x\n",
			c, sctlr, after);
		if (after & SMMU_SCTLR_M) {
			pr_err("smmu: gfx3d ctx %d keeps translation on\n", c);
			return -EIO;
		}
	}
	pr_info("smmu: %d context(s) had translation on%s\n", on,
		on ? ", now off" : ": the GPU's bus addresses are physical addresses");
	return 0;
}

/* ---- init ----------------------------------------------------------------- */

static int __init rainier_gpu_init(void)
{
	int rc = 0;

	mmcc = ioremap(MMCC_PHYS, 0x1000);
	gcc = ioremap(GCC_PHYS, 0x1000);
	gpu_regs = ioremap(GPU_PHYS, GPU_MAP);
	smmu_regs = ioremap(SMMU_PHYS, SMMU_SIZE);
	if (!mmcc || !gcc || !gpu_regs || !smmu_regs) {
		pr_err("cannot map MMCC/GCC/GPU/SMMU registers\n");
		rc = -ENOMEM;
		goto out;
	}

	step_found();
	if ((rc = step_bus()))
		goto out;
	if ((rc = step_core()))
		goto out;
	if ((rc = step_power()))
		goto out;
	if ((rc = step_reset()))
		goto out;
	if ((rc = step_id()))
		goto out;
	if ((rc = step_smmu()))
		goto out;

out:
	if (rc)
		pr_err("chain stopped at rc %d; the boot goes on\n", rc);
	else
		pr_info("chain done: GFX3D powered, clocked at 128 MHz, out of reset\n");
	return 0;
}

module_init(rainier_gpu_init);

static void __exit rainier_gpu_exit(void)
{
	/*
	 * The GPU is left powered and clocked: msm.ko may be using it, and
	 * switching the domain back off would need the whole reverse dance.
	 */
	iounmap(smmu_regs);
	iounmap(gpu_regs);
	iounmap(gcc);
	iounmap(mmcc);
}

module_exit(rainier_gpu_exit);

MODULE_DESCRIPTION("Rainier GFX3D (Adreno 225) hand-off power/reset bring-up");
MODULE_AUTHOR("Project Rainier");
MODULE_LICENSE("GPL");