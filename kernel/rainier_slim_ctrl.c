// SPDX-License-Identifier: GPL-2.0-only
/*
 * rainier_slim_ctrl - MSM8960 SLIMbus manager controller for the mainline
 * drivers/slimbus core (internal audio M1.2c-1).
 *
 * M1.2a/b (kernel/rainier_slimbus.c) proved the LPASS clocks and the manager
 * bring-up and watched the WCD9310 report present on the raw bus.  This is
 * the next step: register the MSM8960 SLIMbus manager as a
 * `struct slim_controller` with the mainline slimbus core, so the core owns
 * enumeration and device-model handling and a codec driver can later bind to
 * the enumerated WCD9310.
 *
 * Why this file lives in drivers/slimbus/ (unlike the other rainier drivers):
 * struct slim_controller, struct slim_framer and struct slim_msg_txn, and the
 * SLIM_MSG_MT_*, DEST_*, MC_ASSIGN_LOGICAL_ADDRESS and MC_REPORT_PRESENT
 * constants, are defined in the PRIVATE drivers/slimbus/slimbus.h - the public
 * include/linux/slimbus.h only forward-declares slim_controller.  A controller
 * driver therefore has to sit beside qcom-ngd-ctrl.c and #include
 * "slimbus.h".  (qcom-ngd-ctrl.c itself is the wrong controller for this SoC:
 * it is the NGD "satellite non-generic device" for the newer ADSP-master
 * architecture, QMI-bound; the MSM8960 manager here is the older msm_slim_ctrl
 * style where the AP is the bus master.)
 *
 * The controller ops replay bb2droid's device-verified Q20/MSM8960 sequence
 * (slim-msm-ctrl.c, patches 0065/0066/0082/0087), re-expressed against the
 * 7.3.8 core API:
 *   - xfer_msg(): build the message in the MSM8960 manager's register format
 *     (the 3.4-era SLIM_MSG_ASM_FIRST_WORD layout the MGR_TX_MSG window
 *     expects - NOT the 7.3.8 spec broadcast-header layout, which is the
 *     core's internal view, not what this hardware register takes), write it
 *     to MGR_TX_MSG, and poll MGR_INT_STAT for TX_MSG_SENT / TX_NACKED_2.
 *     bb2droid waited on a completion fired from its IRQ; this driver takes no
 *     interrupt and polls the same status bits (the manager's IRQ is not wired
 *     in the device tree, so nothing storms).
 *   - set_laddr(): the ASSIGN_LOGICAL_ADDRESS message bb2droid's
 *     msm_set_laddr() sends - the enumeration address split across the first
 *     word's address field and the second word, the logical address in the
 *     third.  The core calls this right after it allocates a logical address
 *     for a device that reported present.
 *   - wakeup(): FRM_WAKEUP = 1, what msm_clk_pause_wakeup() does.
 *
 * M1.2c-1 proves ENUMERATION, not audio: after the clocks, manager set-up,
 * framer wake and codec reset, the RX poll turns each REPORT_PRESENT into
 * slim_device_report_present(); the core then allocates a logical address and
 * calls set_laddr(), which puts ASSIGN_LOGICAL_ADDRESS on the bus.  The proof
 * point is the WCD9310 (e_addr manf 0x0217, product 0x0060, dev index 1)
 * coming up with a valid logical address in the log.
 *
 * M1.2c-2 adds the messaging transaction: a value read (slim_readb on the
 * enumerated WCD9310) goes out as a REQUEST_VALUE carrying the core's TID in
 * the first word's top byte, and the REPLY_VALUE the manager receives is
 * parsed - TID at byte 3, value bytes from byte 4 - and handed to the core
 * through slim_msg_response(), which completes the waiting transaction.  The
 * proof point is the WCD9310's chip ID and version coming back in the log,
 * the first bytes this board has ever read from the codec over SLIMbus.
 *
 * M1.2c-5d reworks the receive side and adds the audio DSP's satellite
 * protocol + the channel machinery (from bb2droid's slim-msm-ctrl.c patches
 * 0065/0073/0088 + the CAF slim core's channel code, both fetched under
 * artifacts/upstream/):
 *   - a receive pump (a kthread polling MGR_RX_MSG every 5 ms - the manager
 *     IRQ is not wired) now owns every received message: REPLY_VALUE /
 *     REPLY_INFORMATION go to the transaction waiting in rainier_xfer_msg()
 *     (which registers its TID and waits on a completion, replacing the old
 *     inline rx_reply_value() poll), REPORT_PRESENT goes to the core (or, for
 *     the DSP's satellite signature - manf 0x0217, dev index 3/4, not the SL
 *     chip - to the satellite handler), and user-type messages go to the
 *     satellite protocol;
 *   - the satellite protocol: the audio DSP is a SLIMbus satellite at the
 *     logical address BB10's manager gave it.  It never reports present
 *     again, it keeps its address and its state, and at stream start it sends
 *     its requests anyway (DEFINE_CHAN / CONNECT_SRC / RECONFIG_NOW ...).  The
 *     3.4 base driver kept satellite objects only for satellites that
 *     reported present, so it routed the DSP's messages as unknown and the
 *     DSP never got its GENERIC_ACK and failed the AFE port start.  Here, a
 *     satellite that reports present is answered (assigned + capability +
 *     requests served, bb2droid 0073), and the first satellite user-type
 *     message from an unassigned address adopts that address as the satellite
 *     (bb2droid 0088 - the Q20 case: one satellite, the DSP);
 *   - the channel machinery (the CAF slim core's slim_query_ch / define_ch /
 *     connect_sink / control_ch + the TDM scheduler + the reconfiguration
 *     message sequence), ported to this driver's polled transmit path and
 *     exported through include/linux/rainier-slim.h for the codec driver's
 *     RX port setup and used by the satellite handlers.  The reconfiguration
 *     is the standard SLIMbus broadcast sequence (BEGIN_RECONFIGURATION ..
 *     RECONFIGURE_NOW); the manager hardware needs no special channel
 *     programming - the schedule rides in the messages.
 *
 * The LPASS clock + manager bring-up below mirrors kernel/rainier_slimbus.c
 * (M1.2a/b), which is kept for raw-bus debugging; the two are mutually
 * exclusive through the rainier.slimbus= boot knob (this driver acts only on
 * "ctrl").  The bring-up is duplicated here rather than shared so this driver
 * stays self-contained and the proven M1.2a/b file is not refactored under a
 * running bring-up; factoring the common sequence into a header is future
 * work once the controller design settles.
 *
 * What this writes, and nothing else:
 *   - GCC 0x34C0 bit 4 (the PLL4 vote; taken back only on the start timeout);
 *   - LCC 0xC4 = 1, only if the mainline lcc probe's write is not found;
 *   - LCC NS 0xCC / MD 0xD0, only when the SLIMbus core clock is found off;
 *   - the manager set-up (the values BB10 left - Boot #45/#46) and
 *     MGR_INT_CLR (release a received message), MGR_TX_MSG 0x230 (transmits);
 *   - manager 0x41C = 1 (FRM_WAKEUP);
 *   - PM GPIO 34 (SSBI 0x171) bank-1 value writes (the codec reset pulse).
 * The clock and the vote are never taken back.
 */

#define pr_fmt(fmt) "rainier-slim-ctrl: " fmt

#include <linux/build_bug.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/printk.h>
#include <linux/ratelimit.h>
#include <linux/reboot.h>
#include <linux/sizes.h>
#include <linux/slab.h>
#include <linux/slimbus.h>
#include <linux/ssbi.h>
#include <linux/string.h>
#include <linux/rainier-slim.h>
#include "slimbus.h"

#include <asm/div64.h>

/* ---- physical blocks (the dtsi reg windows, as in rainier_slimbus.c) ------- */

#define GCC_PHYS	0x00900000
#define TLMM_PHYS	0x00800000
#define LCC_PHYS	0x28000000
#define MGR_PHYS	0x28080000
#define MAP_SZ		SZ_16K	/* GCC/TLMM windows */
#define MGR_MAP_SZ	SZ_8K	/* the manager (Q20_SLIM_SIZE) */

/* ---- GCC / LCC / manager / TLMM offsets (rainier_slimbus.c + slim-msm-ctrl) */

#define GCC_PLL_ENA_SC0	0x34C0
#define GCC_PLL4_VOTE	BIT(4)

#define LCC_PLL4_L	0x004
#define LCC_PLL4_M	0x008
#define LCC_PLL4_N	0x00C
#define LCC_PLL4_STATUS	0x018
#define LCC_PLL4_ACTIVE	BIT(16)
#define LCC_PLL_MUX	0x0C4
#define LCC_SLIM_NS	0x0CC
#define LCC_SLIM_MD	0x0D0
#define LCC_SLIM_STATUS	0x0D4
#define LCC_SLIM_RUNS	BIT(0)

#define SLIM_BAM_BRANCH BIT(12)
#define SLIM_BRANCH	BIT(10)
#define SLIM_ROOT	BIT(9)
#define SLIM_MND_EN	BIT(8)
#define SLIM_MND_RESET	BIT(7)
#define SLIM_NS_MASK	(0xFF000000 | 0x7F)
#define PLL4_L_491	0x12

#define MGR_COMP_CFG	0x000
#define MGR_COMP_TRUST_CFG 0x014
#define MGR_CFG		0x200
#define MGR_CFG_ENABLE	BIT(0)
#define MGR_STATUS	0x204
#define MGR_INT_EN	0x210
#define MGR_INT_STAT	0x214
#define MGR_INT_CLR	0x218
#define MGR_INT_RECFG_DONE BIT(24)
#define MGR_INT_TX_NACKED_2 BIT(25)
#define MGR_INT_RX_MSG_RCVD BIT(30)
#define MGR_INT_TX_MSG_SENT BIT(31)
#define MGR_TX_MSG	0x230	/* 10 transmit words */
#define MGR_RX_MSG	0x270	/* 10 received-message words */
#define FRM_CFG		0x400
#define FRM_STAT	0x404
#define FRM_INT_EN	0x410
#define FRM_INT_STAT	0x414
#define FRM_INT_CLR	0x418
#define FRM_CLKCTL_DONE	0x420
#define INTF_CFG	0x600
#define INTF_STAT	0x604
#define INTF_INT_EN	0x610
#define INTF_INT_STAT	0x614
#define INTF_INT_CLR	0x618
#define PGD_CFG		0x1000
#define PGD_OWN_EEn	0x1020
#define MGR_FRM_WAKEUP	0x41C

/* The set-up values BB10 left (Boot #45/#46) - see rainier_slimbus.c. */
#define FRM_CFG_VAL	((1 << 19) | (0xA << 15) | (0xA << 7) | (1 << 11) | (1 << 1) | 1)
#define MGR_INT_EN_VAL	(BIT(24) | BIT(25) | BIT(26) | BIT(30) | BIT(31))
#define COMP_TRUST_VAL	((1 << 10) | (2 << 6))

/* The MSM8960 manager's transmit-message register format: the 3.4-era
 * SLIM_MSG_ASM_FIRST_WORD layout bb2droid wrote to MGR_TX_MSG (rl | mt<<5 |
 * mc<<8 | dt<<15 | addr<<16).  This is what the hardware window takes; it is
 * not the 7.3.8 spec broadcast-header layout in slimbus.h. */
#define MSM_ASM_FIRST_WORD(l, mt, mc, dt, ad) \
	((l) | ((mt) << 5) | ((mc) << 8) | ((dt) << 15) | ((u32)(ad) << 16))

/* The WCD9310 (Tabla) chip identification, at the value elements bb2droid's
 * wcd9xxx core reads it from (WCD9XXX_REGISTER_START_OFFSET 0x800 + register):
 * ID bytes 0x04..0x07, version 0x08.  A Tabla answers ID bytes 2 0 0 1
 * (1 0 0 1 for the 1.x part); the version is masked with 0x1F. */
#define WCD9310_CHIP_ID_0	0x804
#define WCD9310_CHIP_ID_1	0x805
#define WCD9310_CHIP_ID_2	0x806
#define WCD9310_CHIP_ID_3	0x807
#define WCD9310_CHIP_VERSION	0x808

/* ---- the satellite protocol (bb2droid's slim-msm-ctrl.c) ------------------- */

/* The DSP's satellite signature (msm_is_sat_dev): manf 0x0217, dev_index 3
 * or 4 (QC_DEVID_SAT1/2), not the SL chip (prod low byte 0x10). */
#define QC_MFGID_LSB	0x2
#define QC_MFGID_MSB	0x17
#define QC_CHIPID_SL	0x10
#define QC_DEVID_SAT1	0x3
#define QC_DEVID_SAT2	0x4

#define SLIM_LA_MANAGER	0xFF

/* The satellite user-type message codes (slim-msm-ctrl.c lines 32-44). */
#define SLIM_USR_MC_MASTER_CAPABILITY	0x0
#define SLIM_USR_MC_REPORT_SATELLITE	0x1
#define SLIM_USR_MC_ADDR_QUERY		0xD
#define SLIM_USR_MC_ADDR_REPLY		0xE
#define SLIM_USR_MC_DEFINE_CHAN		0x20
#define SLIM_USR_MC_DEF_ACT_CHAN	0x21
#define SLIM_USR_MC_CHAN_CTRL		0x23
#define SLIM_USR_MC_RECONFIG_NOW	0x24
#define SLIM_USR_MC_GENERIC_ACK		0x25
#define SLIM_USR_MC_REQ_BW		0x28
#define SLIM_USR_MC_CONNECT_SRC		0x2C
#define SLIM_USR_MC_CONNECT_SINK	0x2D
#define SLIM_USR_MC_DISCONNECT_PORT	0x2E

/* The capability handshake (SAT_MAGIC + version + protocol) + the ack value. */
#define SAT_MAGIC_LSB	0xD9
#define SAT_MAGIC_MSB	0xC5
#define SAT_MSG_VER	0x1
#define SAT_MSG_PROT	0x1
#define SAT_SUCCSS	0x20	/* MSM_SAT_SUCCSS */

/* One satellite's channel records (bb2droid MSM_MAX_SATCH). */
#define RAINIER_MAX_SATCH	32

/* The reconfiguration-sequence codes the 7.3.8 private header lacks (CAF
 * slimbus.c uses them; values per the SLIMbus spec message tables). */
#ifndef SLIM_MSG_MC_NEXT_SUBFRAME_MODE
#define SLIM_MSG_MC_NEXT_SUBFRAME_MODE 0x45
#endif
#ifndef SLIM_MSG_MC_NEXT_CLOCK_GEAR
#define SLIM_MSG_MC_NEXT_CLOCK_GEAR 0x46
#endif

/* ---- the channel machinery (the CAF slim core's slimbus.c) ----------------- */

#define RAINIER_SLIM_NCHANS	64	/* the channel table (handles = slots) */

#define RAINIER_SLIM_CL_PER_SL			4
#define RAINIER_SLIM_SL_PER_SUPERFRAME		(SLIM_CL_PER_SUPERFRAME >> 2)
#define RAINIER_SLIM_FRM_SLOTS_PER_SUPERFRAME	16
#define RAINIER_SLIM_GDE_SLOTS_PER_SUPERFRAME	2
#define RAINIER_SLIM_MAX_INTR_COEFF_3		(RAINIER_SLIM_SL_PER_SUPERFRAME / 3)
#define RAINIER_SLIM_MAX_INTR_COEFF_1		RAINIER_SLIM_SL_PER_SUPERFRAME

#define RAINIER_SLIM_START_GRP	(1 << 8)
#define RAINIER_SLIM_END_GRP	(1 << 9)
#define RAINIER_SLIM_GRP_TO_NCHAN(h) ((u16)((h) >> 8) & 0xFF)
#define RAINIER_SLIM_HDL_TO_CHIDX(h) ((u16)(h) & 0xFF)
#define RAINIER_SLIM_HDL_TO_LA(h)	(((u32)(h) & 0xFF000000) >> 24)
#define RAINIER_SLIM_HDL_TO_FLOW(h)	(((u32)(h) & 0xFF0000) >> 16)
#define RAINIER_SLIM_HDL_TO_PORT(h)	((u32)(h) & 0xFF)

/* The channel states, in the CAF enum slim_ch_state order. */
enum rainier_ch_state {
	RAINIER_CH_FREE = 0,
	RAINIER_CH_ALLOCATED,
	RAINIER_CH_DEFINED,
	RAINIER_CH_PENDING_ACTIVE,
	RAINIER_CH_ACTIVE,
	RAINIER_CH_SUSPENDED,
	RAINIER_CH_PENDING_REMOVAL,
};

/* The channel coefficient families, in the CAF enum slim_ch_coeff order. */
enum rainier_ch_coeff {
	RAINIER_COEFF_1 = 0,
	RAINIER_COEFF_3,
};

/* ---- TLMM / PM8922 --------------------------------------------------------- */

#define TLMM_CFG(n)	(0x1000 + 0x10 * (n))
#define TLMM_FUNC(cfg)	(((cfg) >> 2) & 0xF)

#define PM_REG_MODEL	0x0E8
#define PM_MODEL_PM8922	0x0A
#define PM_GPIO(n)	(0x150 + (n) - 1)
#define PM_GPIO_AMP	18
#define PM_GPIO_RESET	34

/* SLIMbus root frequency, as qcom-ngd-ctrl.c defines it locally. */
#define SLIM_ROOT_FREQ_HZ 24576000

/* ---- state ------------------------------------------------------------------ */

static void __iomem *gcc, *tlmm, *lcc, *mgr;
static struct device *ssbi_dev;
static struct platform_device *ctrl_pdev;
static struct slim_controller ctrl;
static struct slim_framer framer;
static int slim_ctrl_mode;	/* 1 when rainier.slimbus=ctrl */

/*
 * The transaction waiting for its REPLY_VALUE (one at a time, as the polled
 * design always was: rainier_xfer_msg() blocks until the receive pump
 * delivers).  The pump matches the reply's TID against rx_waiter.tid and
 * completes rx_waiter.done through slim_msg_response().
 */
static struct {
	u8 tid;
	struct completion done;
	bool active;
} rx_waiter;
static DEFINE_MUTEX(rx_waiter_lock);
/* one read at a time: rx_waiter holds a single transaction */
static DEFINE_MUTEX(rainier_read_lock);

/* The internal channel record (the CAF struct slim_ich). */
struct rainier_slim_ich {
	struct rainier_slim_ch prop;
	enum rainier_ch_coeff coeff;
	enum rainier_ch_state state;
	u16	nextgrp;
	u32	prrate;
	u32	offset;
	u32	newoff;
	u32	interval;
	u32	newintr;
	u32	seglen;
	u8	rootexp;
	u32	srch;
	u32	*sinkh;
	int	nsink;
	u8	chan;
	int	ref;
	int	def;
};

/* The scheduler state (the CAF struct slim_sched). */
struct rainier_slim_sched {
	struct rainier_slim_ich **chc3;
	int	num_cc3;
	struct rainier_slim_ich **chc1;
	int	num_cc1;
	u32	subfrmcode;
	u32	usedslots;
	u32	msgsl;
	u32	pending_msgsl;
	struct mutex m_reconf;
};

/*
 * A channel client (the CAF per-slim_device scheduling state): the pending
 * define/removal/suspend marks + the message bandwidth the reconfiguration
 * commits.  Two clients: the DSP satellite and the codec driver.
 */
struct rainier_slim_client {
	struct list_head mark_define;
	struct list_head mark_removal;
	struct list_head mark_suspend;
	u32	pending_msgsl;
	u32	cur_msgsl;
	u8	laddr;		/* the client's device (for the removal cleanup) */
	struct mutex reconf_lock;
};

struct rainier_slim_pending_ch {
	u8	chan;
	struct list_head pending;
};

/* One satellite's channel record (bb2droid struct msm_sat_chan). */
struct rainier_sat_chan {
	u8	chan;
	u16	chanh;
	int	req_def;
	int	req_rem;
	bool	reconf;
};

/* The satellite (bb2droid struct msm_slim_sat, minus the 3.4 slim_device). */
struct rainier_sat {
	u8	laddr;
	bool	sent_capability;
	struct rainier_slim_client client;
	struct rainier_sat_chan satch[RAINIER_MAX_SATCH];
	int	nsatch;
};

static struct rainier_slim_ich rainier_chans[RAINIER_SLIM_NCHANS];
static struct rainier_slim_sched rainier_sched;
static struct rainier_slim_client rainier_codec_client;
static struct rainier_sat *rainier_sat;
static DEFINE_MUTEX(rainier_chans_lock);	/* the CAF ctrl->m_ctrl */
static DEFINE_MUTEX(rainier_tx_lock);	/* serialises MGR_TX_MSG writes */

/* The receive pump (M1.2c-5d). */
static struct task_struct *rx_pump_task;
static bool rx_pump_stop;

/*
 * Events and received messages, taken off the manager by one function,
 * mgr_service(): from the manager's interrupt, or from whoever polls.
 *
 * The manager holds ONE received message.  While it waits there, the bus
 * refuses the next one, and the DSP does not repeat its channel requests for
 * long: a request that meets a waiting register reply is lost, and the DSP's
 * AFE service then waits for the answer for ever.  So the message is copied
 * out in the interrupt, as bb2droid's msm_slim_interrupt() does.
 */
#define MGR_EVENTS	(~MGR_INT_RX_MSG_RCVD)	/* every other bit */
#define PGD_PORT_INT_EN_EE1 0x1040	/* 0x1030 + 16 * EE */
#define PGD_PORT_INT_ST_EE1 0x1044
#define MGR_IRQ_STORM	1000	/* runs in a row with nothing to do */
#define MGR_IRQ_SPI	33	/* SLIMBUS0_CORE_EE1_IRQ, irqs-8960.h */
#define RX_RING		32
static DEFINE_SPINLOCK(mgr_lock);
static DECLARE_WAIT_QUEUE_HEAD(rx_wait);
static u32 mgr_latched;
static u32 rx_ring[RX_RING][10];
static unsigned int rx_head, rx_tail;
static unsigned long rx_lost;
static int mgr_irq;
static bool mgr_irq_off;	/* switched off for good: a storm */

/* 0 = take messages by the 5 ms poll only, as before (for comparison) */
static bool use_irq = true;
static int use_irq_set(const char *val, const struct kernel_param *kp);
static const struct kernel_param_ops use_irq_ops = {
	.set = use_irq_set,
	.get = param_get_bool,
};
module_param_cb(use_irq, &use_irq_ops, &use_irq, 0644);
module_param(rx_lost, ulong, 0444);
module_param(mgr_irq_off, bool, 0444);
/* Set by the pump once the WCD9310's REPORT_PRESENT has become a logical
 * address; the init waits on it rather than creating the device itself. */
static DECLARE_COMPLETION(rainier_codec_present);

/* ---- PLL4 and the SLIMbus core clock (mirrors rainier_slimbus.c M1.2a) ----- */

static unsigned long pll4_plan_khz(void)
{
	return readl_relaxed(lcc + LCC_PLL4_L) == PLL4_L_491 ? 491520 : 393216;
}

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

static int pll4_on(void)
{
	u32 ena;
	unsigned long lmn;
	int n;

	if (readl_relaxed(lcc + LCC_PLL4_STATUS) & LCC_PLL4_ACTIVE) {
		ena = readl_relaxed(gcc + GCC_PLL_ENA_SC0);
		if (!(ena & GCC_PLL4_VOTE)) {
			writel_relaxed(ena | GCC_PLL4_VOTE, gcc + GCC_PLL_ENA_SC0);
			mb();
		}
		return 0;
	}

	lmn = pll4_lmn_khz();
	if (lmn < pll4_plan_khz() - 1000 || lmn > pll4_plan_khz() + 1000) {
		pr_err("pll4: stopped and not set up for its plan (%lu vs %lu kHz): stop\n",
		       lmn, pll4_plan_khz());
		return -ENODEV;
	}

	ena = readl_relaxed(gcc + GCC_PLL_ENA_SC0);
	if (!(ena & GCC_PLL4_VOTE)) {
		writel_relaxed(ena | GCC_PLL4_VOTE, gcc + GCC_PLL_ENA_SC0);
		mb();
	}
	for (n = 0; n < 1000; n++) {
		if (readl_relaxed(lcc + LCC_PLL4_STATUS) & LCC_PLL4_ACTIVE)
			return 0;
		udelay(1);
	}
	if (!(ena & GCC_PLL4_VOTE)) {
		writel_relaxed(ena, gcc + GCC_PLL_ENA_SC0);
		mb();
	}
	pr_err("pll4: did not start after the vote: stop\n");
	return -ETIMEDOUT;
}

static bool slim_clk_runs(void)
{
	return readl_relaxed(lcc + LCC_SLIM_STATUS) & LCC_SLIM_RUNS;
}

/* 24.576 MHz NS/MD, bb2droid q20_au_slim_want() (see rainier_slimbus.c). */
static void slim_want(u32 *ns, u32 *md)
{
	u32 n = pll4_plan_khz() == 491520 ? 5 : 4;

	*ns = (((~(n - 1)) << 24) & 0xFF000000) | BIT(6) | (3 << 3) | 2;
	*md = (1 << 8) | ((~n) & 0xFF);
}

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
	    (SLIM_ROOT | SLIM_BRANCH) && set)
		return 0;
	if (!set && (ns & (SLIM_ROOT | SLIM_BRANCH))) {
		pr_err("slimbus clock: on but not at 24.576 MHz: not changed\n");
		return -EBUSY;
	}

	if (set) {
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
		if (slim_clk_runs())
			return 0;
		udelay(1);
	}
	pr_err("slimbus clock: switched on but status does not show it running\n");
	return -ETIMEDOUT;
}

/* ---- PM8922 over SSBI (mirrors rainier_slimbus.c) --------------------------- */

static int pm_read(u16 addr, u8 *v)
{
	*v = 0;
	return ssbi_dev ? ssbi_read(ssbi_dev, addr, v, 1) : -ENODEV;
}

static int pm_bank_select(u16 addr, int bank)
{
	u8 v = bank << 4;

	if (addr != PM_GPIO(PM_GPIO_AMP) && addr != PM_GPIO(PM_GPIO_RESET))
		return -EPERM;
	return ssbi_dev ? ssbi_write(ssbi_dev, addr, &v, 1) : -ENODEV;
}

static int pm_reset_write(u8 v)
{
	if ((v & 0x80) == 0 || ((v >> 4) & 7) != 1)
		return -EPERM;
	return ssbi_dev ? ssbi_write(ssbi_dev, PM_GPIO(PM_GPIO_RESET), &v, 1) : -ENODEV;
}

/* The codec reset pulse (bb2droid 0066): PM GPIO 34 bank 1 low 20 ms then
 * high.  Skipped when the speaker amplifier is already driven high. */
static int codec_reset(void)
{
	u8 amp1 = 0, rst1 = 0, lo, v = 0;
	int rc;

	rc = pm_bank_select(PM_GPIO(PM_GPIO_AMP), 1);
	if (!rc)
		rc = pm_read(PM_GPIO(PM_GPIO_AMP), &amp1);
	if (!rc && ((amp1 >> 4) & 7) == 1 &&
	    (((amp1 >> 2) & 3) == 1 || ((amp1 >> 2) & 3) == 2) && (amp1 & 1)) {
		pr_info("codec reset: skipped, amplifier already driven high\n");
		return 0;
	}

	rc = pm_bank_select(PM_GPIO(PM_GPIO_RESET), 1);
	if (!rc)
		rc = pm_read(PM_GPIO(PM_GPIO_RESET), &rst1);
	if (rc)
		return rc;
	lo = 0x80 | (1 << 4) | (rst1 & 0x0E);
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
	pr_info("codec reset: PM GPIO %d %s\n", PM_GPIO_RESET, rc ? "FAILED" : "pulsed, verified");
	return rc;
}

/* ---- speaker amplifier (PM GPIO 18, active high; bb2droid 0076/0089) --------- */

#define PM_GPIO_OUT	0x01
#define PM_GPIO_WRITE	0x80

/* The pin as BB10 left it: must still be a GPIO output (mode 1 or 2 in bits
 * 3-2, as the M1.1 cold-state decode found).  *level is the output value now.
 * Mirrors bb2droid's q20_au_amp_check(). */
static int pm_amp_check(u8 *level)
{
	u8 b1 = 0;
	int rc;

	rc = pm_bank_select(PM_GPIO(PM_GPIO_AMP), 1);
	if (!rc)
		rc = pm_read(PM_GPIO(PM_GPIO_AMP), &b1);
	if (rc)
		return rc;
	if (((b1 >> 2) & 3) != 1 && ((b1 >> 2) & 3) != 2) {
		pr_err("amplifier: PM GPIO %d bank 1 0x%02x is not an output: not changed\n",
		       PM_GPIO_AMP, b1);
		return -EINVAL;
	}
	*level = !!(b1 & PM_GPIO_OUT);
	return 0;
}

/* The only write of the amplifier pin: its output value, nothing else
 * (bb2droid's q20_au_amp_drive(): 0x80 | bank 1 | the mode bits as found |
 * the new output value). */
static int pm_amp_drive(int on)
{
	u8 b1 = 0, v;
	int rc;

	rc = pm_bank_select(PM_GPIO(PM_GPIO_AMP), 1);
	if (!rc)
		rc = pm_read(PM_GPIO(PM_GPIO_AMP), &b1);
	if (rc)
		return rc;
	v = PM_GPIO_WRITE | (1 << 4) | (b1 & 0x0E) | (on ? PM_GPIO_OUT : 0);
	return ssbi_write(ssbi_dev, PM_GPIO(PM_GPIO_AMP), &v, 1);
}

static DEFINE_MUTEX(rainier_amp_lock);
static bool rainier_amp_on;
static bool rainier_amp_card;	/* held by the card: speaker path up + stream running */
static unsigned int rainier_amp_delay_ms = 50;
static DEFINE_RATELIMIT_STATE(rainier_amp_rs, 10 * HZ, 20);

/*
 * The card's hold on the amplifier (rainier_q20_classic.c): on = both speaker
 * widgets are powered and a stream runs through the SLIMBUS_0_RX back end;
 * settle = the widgets have just come up, so the LINEOUT PAs get amp_delay_ms
 * to settle first (bb2droid 0089; msm8960.c waits 50 ms before a
 * single-ended amplifier).  As in msm8960.c, 4 ms after the amplifier
 * switches.  Process context (it sleeps).  Nothing unless the pin is still a
 * GPIO output (pm_amp_check()); the write is pm_amp_drive()'s alone.
 */
int rainier_amp_dapm(bool on, bool settle)
{
	u8 level;
	int rc = 0;

	mutex_lock(&rainier_amp_lock);
	if (on == rainier_amp_card)
		goto out;
	if (on) {
		rc = pm_amp_check(&level);
		if (rc)
			goto out;
		if (settle && rainier_amp_delay_ms)
			msleep(rainier_amp_delay_ms);
	}
	rainier_amp_card = on;
	if (on != rainier_amp_on) {
		rc = pm_amp_drive(on);
		rainier_amp_on = on && !rc;
		if (__ratelimit(&rainier_amp_rs))
			pr_info("rainier: amplifier %s (%s): %d\n", on ? "on" : "off",
				on ? "speaker path up, stream running"
				   : "speaker path down or stream closed", rc);
	}
	usleep_range(4000, 5000);
out:
	mutex_unlock(&rainier_amp_lock);
	return rc;
}
EXPORT_SYMBOL_GPL(rainier_amp_dapm);

/* The amplifier pin's bank 1 as the PMIC holds it, or a negative error. */
int rainier_amp_readback(void)
{
	u8 b1 = 0;
	int rc;

	mutex_lock(&rainier_amp_lock);
	rc = pm_bank_select(PM_GPIO(PM_GPIO_AMP), 1);
	if (!rc)
		rc = pm_read(PM_GPIO(PM_GPIO_AMP), &b1);
	mutex_unlock(&rainier_amp_lock);
	return rc ? rc : b1;
}
EXPORT_SYMBOL_GPL(rainier_amp_readback);

/* A reboot or power-off switches the amplifier off (bb2droid 0089): BB10 comes
 * back through the same hardware and must not find it on. */
static int rainier_amp_reboot(struct notifier_block *nb, unsigned long code,
			      void *unused)
{
	mutex_lock(&rainier_amp_lock);
	if (rainier_amp_on)
		pr_info("rainier: amplifier off at reboot or power-off: %d\n",
			pm_amp_drive(false));
	rainier_amp_on = false;
	mutex_unlock(&rainier_amp_lock);
	return NOTIFY_DONE;
}

static struct notifier_block rainier_amp_reboot_nb = {
	.notifier_call = rainier_amp_reboot,
};

/* ---- manager set-up (mirrors rainier_slimbus.c M1.2b) ----------------------- */

static int mgr_setup(void)
{
	u32 ver = readl_relaxed(mgr + MGR_COMP_CFG) >> 16;

	if (ver) {
		pr_err("manager set-up: component version %u is not V1: stop\n", ver);
		return -EINVAL;
	}
	writel_relaxed(1, mgr + MGR_COMP_CFG);
	writel_relaxed(COMP_TRUST_VAL, mgr + MGR_COMP_TRUST_CFG);
	writel_relaxed(MGR_INT_EN_VAL, mgr + MGR_INT_EN);
	writel_relaxed(MGR_CFG_ENABLE, mgr + MGR_CFG);
	wmb();
	writel_relaxed(FRM_CFG_VAL, mgr + FRM_CFG);
	mb();
	writel_relaxed(MGR_CFG_ENABLE, mgr + MGR_CFG);
	mb();
	writel_relaxed(1, mgr + INTF_CFG);
	mb();
	writel_relaxed(1, mgr + PGD_CFG);
	writel_relaxed(0x3F << 17, mgr + PGD_OWN_EEn + 4);
	mb();
	writel_relaxed(1, mgr + MGR_COMP_CFG);
	mb();
	return 0;
}

/* ---- the manager's events ---------------------------------------------------- */

/* Latch the events, copy a received message out.  Returns the bits found. */
static u32 mgr_service(void)
{
	unsigned long flags;
	u32 st;
	int i;

	spin_lock_irqsave(&mgr_lock, flags);
	st = readl_relaxed(mgr + MGR_INT_STAT);
	if (st & MGR_EVENTS) {
		mgr_latched |= st & MGR_EVENTS;
		writel_relaxed(st & MGR_EVENTS, mgr + MGR_INT_CLR);
	}
	if (st & MGR_INT_RX_MSG_RCVD) {
		if (rx_head - rx_tail < RX_RING) {
			u32 *rx = rx_ring[rx_head % RX_RING];

			for (i = 0; i < 10; i++)
				rx[i] = readl_relaxed(mgr + MGR_RX_MSG + 4 * i);
			rx_head++;
		} else {
			rx_lost++;
		}
		writel_relaxed(MGR_INT_RX_MSG_RCVD, mgr + MGR_INT_CLR);
	}
	mb();	/* the clear reaches the manager before the interrupt ends */
	spin_unlock_irqrestore(&mgr_lock, flags);
	return st;
}

static irqreturn_t mgr_isr(int irq, void *data)
{
	static unsigned int idle;
	u32 st = mgr_service();

	if (st & MGR_INT_RX_MSG_RCVD)
		wake_up(&rx_wait);
	if (st) {
		idle = 0;
	} else if (++idle >= MGR_IRQ_STORM) {
		/*
		 * Something this driver does not service holds the line: go
		 * back to polling rather than hang the CPU (bb2droid 0083).
		 */
		disable_irq_nosync(irq);
		mgr_irq_off = true;
		pr_err("interrupt storm: off, messages are polled (framer en 0x%x stat 0x%x, interface en 0x%x stat 0x%x, ports en 0x%x stat 0x%x)\n",
		       readl_relaxed(mgr + FRM_INT_EN),
		       readl_relaxed(mgr + FRM_INT_STAT),
		       readl_relaxed(mgr + INTF_INT_EN),
		       readl_relaxed(mgr + INTF_INT_STAT),
		       readl_relaxed(mgr + PGD_PORT_INT_EN_EE1),
		       readl_relaxed(mgr + PGD_PORT_INT_ST_EE1));
		wake_up(&rx_wait);
	}
	return IRQ_HANDLED;
}

/* Which of these events came since they were last taken; takes them. */
static u32 mgr_take_events(u32 mask)
{
	unsigned long flags;
	u32 ev;

	/* polling callers must not take messages when that is the pump's job */
	spin_lock_irqsave(&mgr_lock, flags);
	ev = readl_relaxed(mgr + MGR_INT_STAT) & mask;
	if (ev)
		writel_relaxed(ev, mgr + MGR_INT_CLR);
	ev |= mgr_latched & mask;
	mgr_latched &= ~mask;
	mb();
	spin_unlock_irqrestore(&mgr_lock, flags);
	return ev;
}

static int use_irq_set(const char *val, const struct kernel_param *kp)
{
	bool was = use_irq;
	int rc = param_set_bool(val, kp);

	if (rc || !mgr_irq || mgr_irq_off || was == use_irq)
		return rc;
	if (use_irq)
		enable_irq(mgr_irq);
	else
		disable_irq(mgr_irq);
	return 0;
}

static void __init mgr_irq_setup(void)
{
	struct of_phandle_args args = {
		.args_count = 3,
		.args = { 0 /* SPI */, MGR_IRQ_SPI, IRQ_TYPE_LEVEL_HIGH },
	};
	int irq, rc;

	args.np = of_find_compatible_node(NULL, NULL, "qcom,msm-qgic2");
	irq = args.np ? irq_create_of_mapping(&args) : 0;
	of_node_put(args.np);
	if (!irq) {
		pr_err("cannot map the manager's interrupt: messages are polled\n");
		return;
	}
	/*
	 * BB10 leaves framer interrupts enabled (0x0b on the Classic) that
	 * nothing here services.  On this level-triggered line one of them
	 * runs the handler for ever: it hung the first boot with this
	 * interrupt, as it did bb2droid's (its patch 0084).
	 */
	pr_info("before the interrupt: framer en 0x%x stat 0x%x, interface en 0x%x stat 0x%x, ports en 0x%x stat 0x%x\n",
		readl_relaxed(mgr + FRM_INT_EN), readl_relaxed(mgr + FRM_INT_STAT),
		readl_relaxed(mgr + INTF_INT_EN), readl_relaxed(mgr + INTF_INT_STAT),
		readl_relaxed(mgr + PGD_PORT_INT_EN_EE1),
		readl_relaxed(mgr + PGD_PORT_INT_ST_EE1));
	writel_relaxed(0, mgr + FRM_INT_EN);
	writel_relaxed(0, mgr + INTF_INT_EN);
	writel_relaxed(0, mgr + PGD_PORT_INT_EN_EE1);
	writel_relaxed(~0u, mgr + FRM_INT_CLR);
	writel_relaxed(~0u, mgr + INTF_INT_CLR);
	mb();

	rc = request_irq(irq, mgr_isr, use_irq ? 0 : IRQF_NO_AUTOEN,
			 "rainier-slim", &mgr_lock);
	if (rc) {
		pr_err("cannot take the manager's interrupt (%d): messages are polled\n", rc);
		return;
	}
	mgr_irq = irq;
}

/* ---- the MSM8960 manager transmit path ------------------------------------- */

/* Write `nwords` message words to MGR_TX_MSG and wait for the manager to
 * report the send (TX_MSG_SENT) or a nack (TX_NACKED_2).  bb2droid waited on
 * an IRQ completion; this polls the events mgr_service() latches.  Returns 0 on TX_MSG_SENT, -ETIMEDOUT or
 * -EIO otherwise.  Held under rainier_tx_lock: the receive pump's satellite
 * handling transmits too (bb2droid's msm_xfer_msg likewise serialises on
 * dev->tx_lock), and two writers to the TX window would interleave. */
static int msm_send_and_wait(const u32 *buf, int nwords)
{
	int i, n;
	u32 st;

	mutex_lock(&rainier_tx_lock);
	mgr_take_events(MGR_INT_TX_MSG_SENT | MGR_INT_TX_NACKED_2);
	for (i = 0; i < nwords; i++)
		writel_relaxed(buf[i], mgr + MGR_TX_MSG + 4 * i);
	mb();

	for (n = 0; n < 1000; n++) {
		st = mgr_take_events(MGR_INT_TX_MSG_SENT | MGR_INT_TX_NACKED_2);
		if (st & MGR_INT_TX_MSG_SENT) {
			mutex_unlock(&rainier_tx_lock);
			return 0;
		}
		if (st & MGR_INT_TX_NACKED_2) {
			/*
			 * The framer refused the message.  Dump what the
			 * manager, framer and interface report about it (the
			 * words msm_slim_interrupt dumps on a NACK in
			 * slim-msm-ctrl.c) - read only, all inside the mapped
			 * manager window, all clocked (unicast messages were
			 * just going out).
			 */
			pr_err("TX NACK w0 0x%08x: MGR stat 0x%08x int_stat 0x%08x | FRM stat 0x%08x cfg 0x%08x int_stat 0x%08x clkctl 0x%08x | INTF stat 0x%08x int_stat 0x%08x | RX w0 0x%08x w1 0x%08x w2 0x%08x\n",
			       buf[0], readl_relaxed(mgr + MGR_STATUS), st,
			       readl_relaxed(mgr + FRM_STAT),
			       readl_relaxed(mgr + FRM_CFG),
			       readl_relaxed(mgr + FRM_INT_STAT),
			       readl_relaxed(mgr + FRM_CLKCTL_DONE),
			       readl_relaxed(mgr + INTF_STAT),
			       readl_relaxed(mgr + INTF_INT_STAT),
			       readl_relaxed(mgr + MGR_RX_MSG),
			       readl_relaxed(mgr + MGR_RX_MSG + 4),
			       readl_relaxed(mgr + MGR_RX_MSG + 8));
			mutex_unlock(&rainier_tx_lock);
			return -EIO;
		}
		udelay(1);
	}
	mutex_unlock(&rainier_tx_lock);
	return -ETIMEDOUT;
}

/*
 * RECFG_DONE (MGR_INT_STAT bit 24): the framer's report that the bus applied
 * the reconfiguration.  bb2droid/LineageOS's msm_xfer_msg waits for it after
 * every RECONFIGURE_NOW "to avoid HW synchronization issues" - the AFE port
 * start that follows a channel activation must not race the bus's own
 * application of the new schedule.  Poll for it; a stale bit is cleared before the wait.  A timeout is
 * logged by the caller, not fatal - the channels may still be up.
 */
static int mgr_wait_reconf_done(void)
{
	int n;

	if (!mgr)
		return -ENODEV;

	mgr_take_events(MGR_INT_RECFG_DONE);
	for (n = 0; n < 100; n++) {
		if (mgr_take_events(MGR_INT_RECFG_DONE)) {
			pr_info("RECFG_DONE reported - the bus applied the reconfiguration\n");
			return 0;
		}
		msleep(1);
	}
	return -ETIMEDOUT;
}

/*
 * Send one message through the manager without waiting for a reply (the path
 * the satellite handlers and the channel machinery use - bb2droid's
 * msm_xfer_msg with no completion).  The TX_MSG_SENT wait only proves the
 * manager put the message on the bus; these messages expect no device reply.
 *
 * The MSM8960 wire format (slim-msm-ctrl.c's msm_xfer_msg, VERIFIED on the
 * Q20 by bb2droid): the first word's rate-level field goes on the wire one
 * less than the caller's - every caller's rl is the message's exact byte
 * count plus one, and the framer frames the message by that count.  The
 * destination is a single bit: 0 for a logical address, 1 for anything else.
 * Passing SLIM_MSG_DEST_BROADCAST (3) to the old packing put 3 << 15 in the
 * word, which also set bit 16 - the address field's LSB, so the broadcast
 * went out addressed to logical address 1 and the framer NACKed it
 * (TX_NACKED_2, Boot #71's slim_control_ch -5).  A unicast message carries
 * its logical address in byte 2 and starts its payload at byte 3 (the tid
 * slot - these expect no reply, so it stays empty); a broadcast packs its
 * payload right after the 16-bit header.
 */
static int rainier_send_msg(u8 rl, u8 mt, u8 mc, u8 dt, u8 la,
			    const u8 *payload, int payload_len)
{
	u32 buf[10];
	u8 *p;
	int nwords;
	int rc;

	if (!mgr)
		return -ENODEV;

	if (dt == SLIM_MSG_DEST_LOGICALADDR) {
		buf[0] = MSM_ASM_FIRST_WORD(rl ? rl - 1 : 0, mt, mc, 0, la);
		p = (u8 *)buf + 3;
	} else {
		buf[0] = MSM_ASM_FIRST_WORD(rl ? rl - 1 : 0, mt, mc, 1, 0);
		p = (u8 *)buf + 2;
	}
	if (payload && payload_len) {
		if (p + payload_len > (u8 *)buf + (int)sizeof(buf))
			return -EINVAL;
		memcpy(p, payload, payload_len);
		p += payload_len;
	}
	nwords = ((u8 *)p - (u8 *)buf + 3) >> 2;
	if (nwords > 10)
		nwords = 10;

	rc = msm_send_and_wait(buf, nwords);
	if (rc == -EIO) {
		/*
		 * The framer refused the message.  Boot #73's dump showed a
		 * received message waiting (MGR_INT_STAT bit 30) when the
		 * first reconfiguration broadcast went out - the RX pump (a
		 * 5 ms kthread) may not have taken it off the bus yet, and
		 * msm_set_laddr retries refusals the same way (bb2droid's
		 * INIT_MX_RETRIES).  Sleep past one pump cycle and resend,
		 * up to 4 times; a NACK that survives all of them is a bus
		 * state, not a busy moment.
		 */
		int r;

		for (r = 1; r <= 4 && rc == -EIO; r++) {
			msleep(6);
			rc = msm_send_and_wait(buf, nwords);
			pr_info("send retry %d mc 0x%02x: %d\n", r, mc, rc);
		}
	}
	pr_info("send mc 0x%02x mt 0x%02x dt %u la 0x%02x %dB w0 0x%08x: %d\n",
		mc, mt, dt, la, payload_len, buf[0], rc);
	return rc;
}

/*
 * M1.2c-5d: the old inline rx_reply_value() poll is gone - the receive pump
 * (rx_pump_poll_once() below) owns every received message now: it matches a
 * REPLY_VALUE/REPLY_INFORMATION's TID against the transaction waiting in
 * rainier_xfer_msg() and hands the value bytes to the core through
 * slim_msg_response(), exactly as bb2droid's msm_slim_rxwq() does.
 */

/*
 * slim_controller .xfer_msg.  Builds the message in the MSM8960 register
 * format and transmits it; for a transaction with a TID (a value or
 * information read) it registers the TID as the one waiting a reply and lets
 * the receive pump deliver the REPLY_VALUE to the core through
 * slim_msg_response() (M1.2c-2's transaction, M1.2c-5d's pump).
 */
static int __rainier_xfer_msg(struct slim_controller *sc, struct slim_msg_txn *tx)
{
	u32 buf[10];
	u8 *p;
	int nwords = 1;
	int ret;
	u32 first;

	if (!mgr)
		return -ENODEV;

	/*
	 * The wire format (slim-msm-ctrl.c's msm_xfer_msg, VERIFIED on the
	 * Q20 by bb2droid): the rate-level field goes on the wire one less
	 * than the core's txn->rl - for an elemental access that is the
	 * message's exact byte count (read: hdr 2 + address 1 + tid 1 +
	 * element 2; write: hdr 2 + address 1 + element 2 + payload) - and
	 * the framer frames the message by that count.  The destination is
	 * a single bit (0 = logical address).  A read carries its tid in
	 * byte 3 and its element code in bytes 4-5; a write - slim_tid_txn()
	 * gives reads the only tids - starts its element code at byte 3,
	 * the empty tid slot.  The old packing started it at byte 4 there,
	 * so every value write went out with the element code one byte
	 * late (the device parsed the empty tid slot as the element's low
	 * byte): Boot #71's PGD writes never reached the PGD, however
	 * TX_MSG_SENT reported them.
	 */
	first = MSM_ASM_FIRST_WORD(tx->rl ? tx->rl - 1 : 0, tx->mt, tx->mc,
				   tx->dt == SLIM_MSG_DEST_LOGICALADDR ? 0 : 1,
				   tx->la);
	/* A transaction with a TID carries the transaction id in the first
	 * word's top byte, as bb2droid's msm_slim_txmsg() writes it; the device
	 * echoes the id back in the reply. */
	if (tx->tid) {
		mutex_lock(&rx_waiter_lock);
		if (rx_waiter.active) {
			mutex_unlock(&rx_waiter_lock);
			pr_err("xfer: a transaction is already waiting for its reply\n");
			return -EBUSY;
		}
		rx_waiter.tid = tx->tid;
		reinit_completion(&rx_waiter.done);
		rx_waiter.active = true;
		mutex_unlock(&rx_waiter_lock);
		first |= (u32)tx->tid << 24;
	}
	buf[0] = first;
	p = (u8 *)buf + (tx->tid ? 4 : 3);

	/* Elemental-access messages (REQUEST/REPORT_VALUE/INFORMATION) carry the
	 * 2-byte element code after the tid slot (reads) or right after the
	 * address (writes), then the write payload. */
	if (slim_ec_txn(tx->mt, tx->mc)) {
		*(p++) = tx->ec & 0xFF;
		*(p++) = (tx->ec >> 8) & 0xFF;
	}
	if (tx->msg && tx->msg->wbuf && tx->msg->num_bytes) {
		if ((u8 *)p + tx->msg->num_bytes > (u8 *)buf + sizeof(buf))
			return -EINVAL;
		memcpy(p, tx->msg->wbuf, tx->msg->num_bytes);
		p += tx->msg->num_bytes;
	}
	nwords = ((u8 *)p - (u8 *)buf + 3) >> 2;
	if (nwords > 10)
		nwords = 10;

	ret = msm_send_and_wait(buf, nwords);
	if (!tx->tid)
		return ret;	/* a write: another task's read may be waiting */
	if (ret) {
		mutex_lock(&rx_waiter_lock);
		rx_waiter.active = false;
		mutex_unlock(&rx_waiter_lock);
		return ret;
	}

	/* The pump delivers the REPLY_VALUE through slim_msg_response() and
	 * completes us; the core waits in slim_do_transfer(). */
	if (!wait_for_completion_timeout(&rx_waiter.done, 2 * HZ)) {
		pr_err("xfer: no REPLY_VALUE for tid %u within 2 s\n", tx->tid);
		ret = -ETIMEDOUT;
	}
	mutex_lock(&rx_waiter_lock);
	rx_waiter.active = false;
	mutex_unlock(&rx_waiter_lock);
	return ret;
}

/* Reads queue up behind each other; writes need no reply and do not wait. */
static int rainier_xfer_msg(struct slim_controller *sc, struct slim_msg_txn *tx)
{
	int ret;

	if (!tx->tid)
		return __rainier_xfer_msg(sc, tx);
	mutex_lock(&rainier_read_lock);
	ret = __rainier_xfer_msg(sc, tx);
	mutex_unlock(&rainier_read_lock);
	return ret;
}

/*
 * slim_controller .set_laddr - bb2droid's msm_set_laddr(): send
 * ASSIGN_LOGICAL_ADDRESS to the device.  The slim_eaddr is __packed, so its
 * bytes are the bb2droid e_addr[] order (instance, dev_index, prod lo/hi,
 * manf lo/hi); the enumeration address goes into the first word's address
 * field (manf bytes) and the second word (the rest), the logical address into
 * the third.  bb2droid retried a few times; one attempt here, the core's
 * enumeration is the retry boundary for M1.2c-1.
 */
static int rainier_set_laddr(struct slim_controller *sc, struct slim_eaddr *ea,
			     u8 laddr)
{
	const u8 *b = (const u8 *)ea;
	u32 buf[3];

	if (!mgr)
		return -ENODEV;

	buf[0] = MSM_ASM_FIRST_WORD(9, SLIM_MSG_MT_CORE,
				    SLIM_MSG_MC_ASSIGN_LOGICAL_ADDRESS,
				    SLIM_MSG_DEST_LOGICALADDR,
				    b[5] | (b[4] << 8));
	buf[1] = b[3] | (b[2] << 8) | (b[1] << 16) | ((u32)b[0] << 24);
	buf[2] = laddr;

	pr_info("set_laddr: ea {inst %d, dev %d, prod 0x%04x, manf 0x%04x} -> laddr 0x%02x\n",
		ea->instance, ea->dev_index, ea->prod_code, ea->manf_id, laddr);
	return msm_send_and_wait(buf, 3);
}

/* slim_controller .wakeup - FRM_WAKEUP = 1, out of clock pause. */
static int rainier_wakeup(struct slim_controller *sc)
{
	if (!mgr)
		return -ENODEV;
	writel_relaxed(1, mgr + MGR_FRM_WAKEUP);
	mb();
	msleep(5);
	return 0;
}

/* ---- the channel machinery (the CAF slim core's slimbus.c) ----------------- */

/* The client whose channel set a source port belongs to (for the reconfig
 * removal cleanup: a channel removed with no remaining definition frees its
 * source port when the port belongs to the removing client's device). */
static u8 rainier_client_laddr(struct rainier_slim_client *client)
{
	return client->laddr;
}

/* slim_query_ch (slimbus.c): the reference-counted handle for a channel
 * number - allocated (ref 1) when new, ref++ when already in the table. */
static int slim_query_ch(u8 chan, u16 *chanh)
{
	u16 i, j;
	int ret = 0;

	if (!chanh)
		return -EINVAL;

	mutex_lock(&rainier_chans_lock);
	/* start with modulo number */
	i = chan % RAINIER_SLIM_NCHANS;
	for (j = 0; j < RAINIER_SLIM_NCHANS; j++) {
		if (rainier_chans[i].chan == chan) {
			*chanh = i;
			rainier_chans[i].ref++;
			if (rainier_chans[i].state == RAINIER_CH_FREE)
				rainier_chans[i].state = RAINIER_CH_ALLOCATED;
			goto query_out;
		}
		i = (i + 1) % RAINIER_SLIM_NCHANS;
	}

	/* Channel not in table yet */
	ret = -ENOSPC;
	for (j = 0; j < RAINIER_SLIM_NCHANS; j++) {
		if (rainier_chans[i].state == RAINIER_CH_FREE) {
			rainier_chans[i].state = RAINIER_CH_ALLOCATED;
			*chanh = i;
			rainier_chans[i].ref++;
			rainier_chans[i].chan = chan;
			rainier_chans[i].nextgrp = 0;
			ret = 0;
			break;
		}
		i = (i + 1) % RAINIER_SLIM_NCHANS;
	}
query_out:
	mutex_unlock(&rainier_chans_lock);
	return ret;
}

/* slim_dealloc_ch (slimbus.c): drop the last reference. */
static void slim_dealloc_ch(u16 chanh)
{
	u8 chan = RAINIER_SLIM_HDL_TO_CHIDX(chanh);
	struct rainier_slim_ich *slc = &rainier_chans[chan];

	mutex_lock(&rainier_chans_lock);
	if (slc->state == RAINIER_CH_FREE)
		goto out;
	if (slc->ref > 1) {
		slc->ref--;
		goto out;
	}
	if (slc->state >= RAINIER_CH_PENDING_ACTIVE) {
		pr_err("channel:%d should be removed first\n", chan);
		goto out;
	}
	slc->ref--;
	slc->state = RAINIER_CH_FREE;
out:
	mutex_unlock(&rainier_chans_lock);
}

/* slim_calc_prrate (slimbus.c): the channel's presence-rate encoding. */
static u32 slim_calc_prrate(struct rainier_slim_ch *prop)
{
	u32 rate = 0, rate4k = 0, rate11k = 0;
	u32 exp = 0;
	u32 pr = 0;
	bool exact = true;
	bool done = false;
	u8 ratefam;

	if (prop->prot >= RAINIER_SLIM_PROT_PUSH)
		return 0;
	if (prop->baser == RAINIER_SLIM_RATE_1HZ) {
		rate = prop->ratem / 4000;
		rate4k = rate;
		if (rate * 4000 == prop->ratem)
			ratefam = RAINIER_SLIM_RATE_4000HZ;
		else {
			rate = prop->ratem / 11025;
			rate11k = rate;
			if (rate * 11025 == prop->ratem)
				ratefam = RAINIER_SLIM_RATE_11025HZ;
			else
				ratefam = RAINIER_SLIM_RATE_1HZ;
		}
	} else {
		ratefam = prop->baser;
		rate = prop->ratem;
	}
	if (ratefam == RAINIER_SLIM_RATE_1HZ) {
		exact = false;
		if ((rate4k + 1) * 4000 < (rate11k + 1) * 11025) {
			rate = rate4k + 1;
			ratefam = RAINIER_SLIM_RATE_4000HZ;
		} else {
			rate = rate11k + 1;
			ratefam = RAINIER_SLIM_RATE_11025HZ;
		}
	}
	/* convert rate to coeff-exp */
	while (!done) {
		while ((rate & 0x1) != 0x1) {
			rate >>= 1;
			exp++;
		}
		if (rate > 3) {
			/* roundup if not exact */
			rate++;
			exact = false;
		} else
			done = true;
	}
	if (ratefam == RAINIER_SLIM_RATE_4000HZ) {
		if (rate == 1)
			pr = 0x10;
		else {
			pr = 0;
			exp++;
		}
	} else {
		pr = 8;
		exp++;
	}
	if (exp <= 7) {
		pr |= exp;
		if (exact)
			pr |= 0x80;
	} else
		pr = 0;
	return pr;
}

/* slim_nextdefine_ch (slimbus.c): the channel's schedule geometry -
 * presence rate, root exponent, segment length, coefficient family. */
static int slim_nextdefine_ch(u8 chan)
{
	struct rainier_slim_ich *slc = &rainier_chans[chan];
	struct rainier_slim_ch *prop = &slc->prop;
	u32 chrate = 0;
	u32 exp = 0;
	u32 coeff = 0;
	bool exact = true;
	bool done = false;
	int ret = 0;

	slc->prrate = slim_calc_prrate(prop);
	if (prop->baser == RAINIER_SLIM_RATE_4000HZ)
		chrate = 4000 * prop->ratem;
	else if (prop->baser == RAINIER_SLIM_RATE_11025HZ)
		chrate = 11025 * prop->ratem;
	else
		chrate = prop->ratem;
	/* max allowed sample freq = 768 seg/frame */
	if (chrate > 3600000)
		return -EDQUOT;
	if (prop->baser == RAINIER_SLIM_RATE_4000HZ &&
	    framer.superfreq == 4000)
		coeff = prop->ratem;
	else if (prop->baser == RAINIER_SLIM_RATE_11025HZ &&
	    framer.superfreq == 3675)
		coeff = 3 * prop->ratem;
	else {
		u32 tempr = 0;

		tempr = chrate * SLIM_CL_PER_SUPERFRAME_DIV8;
		coeff = tempr / framer.rootfreq;
		if (coeff * (u32)framer.rootfreq != tempr) {
			coeff++;
			exact = false;
		}
	}

	/* convert coeff to coeff-exponent */
	while (!done) {
		while ((coeff & 0x1) != 0x1) {
			coeff >>= 1;
			exp++;
		}
		if (coeff > 3) {
			coeff++;
			exact = false;
		} else
			done = true;
	}
	if (prop->prot == RAINIER_SLIM_PROT_HARD_ISO && !exact)
		return -EPROTONOSUPPORT;
	else if (prop->prot == RAINIER_SLIM_PROT_AUTO_ISO) {
		if (exact)
			prop->prot = RAINIER_SLIM_PROT_HARD_ISO;
		else
			/* Push-Pull not supported for now */
			return -EPROTONOSUPPORT;
	}
	slc->rootexp = exp;
	slc->seglen = prop->sampleszbits / RAINIER_SLIM_CL_PER_SL;
	if (prop->prot != RAINIER_SLIM_PROT_HARD_ISO)
		slc->seglen++;
	if (prop->prot >= RAINIER_SLIM_PROT_EXT_SMPLX)
		slc->seglen++;
	/* convert coeff to enum */
	if (coeff == 1) {
		if (exp > 9)
			ret = -EIO;
		slc->coeff = RAINIER_COEFF_1;
	} else {
		if (exp > 8)
			ret = -EIO;
		slc->coeff = RAINIER_COEFF_3;
	}

	return ret;
}

/* slim_define_ch (slimbus.c): the channel's parameters, pure bookkeeping -
 * the schedule + the bus messages ride in the reconfiguration sequence. */
static int slim_define_ch(struct rainier_slim_ch *prop, u16 *chanh,
			  u8 nchan, bool grp, u16 *grph)
{
	struct rainier_slim_ich *slc;
	int i, ret = 0;

	if (!chanh || !prop || !nchan)
		return -EINVAL;

	mutex_lock(&rainier_chans_lock);
	for (i = 0; i < nchan; i++) {
		u8 chan = RAINIER_SLIM_HDL_TO_CHIDX(chanh[i]);

		slc = &rainier_chans[chan];
		if (slc->state < RAINIER_CH_ALLOCATED) {
			ret = -ENXIO;
			goto err_define_ch;
		}
		if (slc->state >= RAINIER_CH_DEFINED && slc->ref >= 2) {
			if (prop->ratem != slc->prop.ratem ||
			    prop->sampleszbits != slc->prop.sampleszbits ||
			    prop->baser != slc->prop.baser) {
				ret = -EISCONN;
				goto err_define_ch;
			}
		} else if (slc->state > RAINIER_CH_DEFINED) {
			ret = -EISCONN;
			goto err_define_ch;
		} else {
			rainier_chans[chan].prop = *prop;
			ret = slim_nextdefine_ch(chan);
			if (ret)
				goto err_define_ch;
		}
		if (i < (nchan - 1))
			rainier_chans[chan].nextgrp = chanh[i + 1];
		if (i == 0)
			rainier_chans[chan].nextgrp |= RAINIER_SLIM_START_GRP;
		if (i == (nchan - 1))
			rainier_chans[chan].nextgrp |= RAINIER_SLIM_END_GRP;
	}

	if (grp)
		*grph = ((nchan << 8) | RAINIER_SLIM_HDL_TO_CHIDX(chanh[0]));
	for (i = 0; i < nchan; i++) {
		u8 chan = RAINIER_SLIM_HDL_TO_CHIDX(chanh[i]);

		slc = &rainier_chans[chan];
		if (slc->state == RAINIER_CH_ALLOCATED)
			slc->state = RAINIER_CH_DEFINED;
	}
err_define_ch:
	mutex_unlock(&rainier_chans_lock);
	return ret;
}

/* getsubfrmcoding (slimbus.c): the subframe/control-word coding + the
 * message slots the chosen mode leaves. */
static u32 getsubfrmcoding(u32 *ctrlw, u32 *subfrml, u32 *msgsl)
{
	u32 code = 0;

	if (*ctrlw == *subfrml) {
		*ctrlw = 8;
		*subfrml = 8;
		*msgsl = RAINIER_SLIM_SL_PER_SUPERFRAME -
			 RAINIER_SLIM_FRM_SLOTS_PER_SUPERFRAME -
			 RAINIER_SLIM_GDE_SLOTS_PER_SUPERFRAME;
		return 0;
	}
	if (*subfrml == 6) {
		code = 0;
		*msgsl = 256;
	} else if (*subfrml == 8) {
		code = 1;
		*msgsl = 192;
	} else if (*subfrml == 24) {
		code = 2;
		*msgsl = 64;
	} else { /* 32 */
		code = 3;
		*msgsl = 48;
	}

	if (*ctrlw < 8) {
		if (*ctrlw >= 6) {
			*ctrlw = 6;
			code |= 0x14;
		} else {
			if (*ctrlw == 5)
				*ctrlw = 4;
			code |= (*ctrlw << 2);
		}
	} else {
		code -= 2;
		if (*ctrlw >= 24) {
			*ctrlw = 24;
			code |= 0x1e;
		} else if (*ctrlw >= 16) {
			*ctrlw = 16;
			code |= 0x1c;
		} else if (*ctrlw >= 12) {
			*ctrlw = 12;
			code |= 0x1a;
		} else {
			*ctrlw = 8;
			code |= 0x18;
		}
	}

	*msgsl = (*msgsl * *ctrlw) - RAINIER_SLIM_FRM_SLOTS_PER_SUPERFRAME -
		 RAINIER_SLIM_GDE_SLOTS_PER_SUPERFRAME;
	return code;
}

/* shiftsegoffsets (slimbus.c). */
static void shiftsegoffsets(struct rainier_slim_ich **ach, int sz, u32 shft)
{
	int i;
	struct rainier_slim_ich *slc;

	for (i = 0; i < sz; i++) {
		if (!ach[i])
			continue;
		slc = ach[i];
		if (slc->state == RAINIER_CH_PENDING_REMOVAL)
			continue;
		slc->newoff += shft;
		/* seg. offset must be <= interval */
		if (slc->newoff >= slc->newintr)
			slc->newoff -= slc->newintr;
	}
}

/* slim_add_ch (slimbus.c): park the channel in the coeff-1/3 schedule lists
 * (sorted by rootexp, then segment length) and account its slots. */
static void slim_add_ch(struct rainier_slim_ich *slc)
{
	struct rainier_slim_ich **arr;
	int i, j;
	int *len;
	u32 sl = slc->seglen << slc->rootexp;

	/* Channel is already active and other end is transmitting data */
	if (slc->state >= RAINIER_CH_ACTIVE)
		return;
	if (slc->coeff == RAINIER_COEFF_1) {
		arr = rainier_sched.chc1;
		len = &rainier_sched.num_cc1;
	} else {
		arr = rainier_sched.chc3;
		len = &rainier_sched.num_cc3;
		sl *= 3;
	}

	*len += 1;

	/* Insert the channel based on rootexp and seglen */
	for (i = 0; i < *len - 1; i++) {
		/*
		 * Primary key: exp low to high.
		 * Secondary key: seglen: high to low
		 */
		if ((slc->rootexp > arr[i]->rootexp) ||
		    ((slc->rootexp == arr[i]->rootexp) &&
		     (slc->seglen < arr[i]->seglen)))
			continue;
		else
			break;
	}
	for (j = *len - 1; j > i; j--)
		arr[j] = arr[j - 1];
	arr[i] = slc;
	rainier_sched.usedslots += sl;
}

/* slim_remove_ch (slimbus.c): unpark from the schedule lists and free the
 * channel's port bookkeeping. */
static int slim_remove_ch(struct rainier_slim_ich *slc)
{
	struct rainier_slim_ich **arr;
	int i;
	u32 la, ph;
	int *len;

	if (slc->coeff == RAINIER_COEFF_1) {
		arr = rainier_sched.chc1;
		len = &rainier_sched.num_cc1;
	} else {
		arr = rainier_sched.chc3;
		len = &rainier_sched.num_cc3;
	}

	for (i = 0; i < *len; i++) {
		if (arr[i] == slc)
			break;
	}
	if (i >= *len)
		return -ENOSPC;
	for (; i < *len - 1; i++)
		arr[i] = arr[i + 1];
	*len -= 1;
	arr[*len] = NULL;

	slc->state = RAINIER_CH_ALLOCATED;
	slc->newintr = 0;
	slc->newoff = 0;
	/*
	 * CAF clears the manager's ports[] state for ports belonging to the
	 * manager's ported device (la == SLIM_LA_MANAGER); this driver tracks
	 * no manager ports, so the sink/source handles are simply freed.
	 */
	(void)ph;
	(void)la;

	kfree(slc->sinkh);
	slc->sinkh = NULL;
	slc->srch = 0;
	slc->nsink = 0;
	return 0;
}

/* slim_sched_chans (slimbus.c): the TDM slot packing - the coeff-1 and
 * coeff-3 channel families, the open-slot records, the subframe-mode choice.
 * The 3.4 original, faithful in structure; clkgear shifts the channel root
 * exponents (the MSM8960 manager's gear search lives in slim_allocbw). */
static int slim_sched_chans(u32 clkgear, u32 *ctrlw, u32 *subfrml)
{
	int coeff1, coeff3;
	enum rainier_ch_coeff bias;
	int last1 = rainier_sched.num_cc1 - 1;
	int last3 = rainier_sched.num_cc3 - 1;

	/*
	 * Find first channels with coeff 1 & 3 as starting points for
	 * scheduling
	 */
	for (coeff3 = 0; coeff3 < rainier_sched.num_cc3; coeff3++) {
		struct rainier_slim_ich *slc = rainier_sched.chc3[coeff3];

		if (slc->state == RAINIER_CH_PENDING_REMOVAL)
			continue;
		else
			break;
	}
	for (coeff1 = 0; coeff1 < rainier_sched.num_cc1; coeff1++) {
		struct rainier_slim_ich *slc = rainier_sched.chc1[coeff1];

		if (slc->state == RAINIER_CH_PENDING_REMOVAL)
			continue;
		else
			break;
	}
	if (coeff3 == rainier_sched.num_cc3 && coeff1 == rainier_sched.num_cc1) {
		*ctrlw = 8;
		*subfrml = 8;
		return 0;
	} else if (coeff3 == rainier_sched.num_cc3)
		bias = RAINIER_COEFF_1;
	else
		bias = RAINIER_COEFF_3;

	/*
	 * Find last chan in coeff1, 3 list, we will use to know when we
	 * have done scheduling all coeff1 channels
	 */
	while (last1 >= 0) {
		if (rainier_sched.chc1[last1] != NULL &&
		    (rainier_sched.chc1[last1])->state !=
			RAINIER_CH_PENDING_REMOVAL)
			break;
		last1--;
	}
	while (last3 >= 0) {
		if (rainier_sched.chc3[last3] != NULL &&
		    (rainier_sched.chc3[last3])->state !=
			RAINIER_CH_PENDING_REMOVAL)
			break;
		last3--;
	}

	if (bias == RAINIER_COEFF_1) {
		struct rainier_slim_ich *slc1 = rainier_sched.chc1[coeff1];
		u32 expshft = SLIM_MAX_CLK_GEAR - clkgear;
		int curexp, finalexp;
		u32 curintr, curmaxsl;
		int opensl1[2];
		int maxctrlw1;

		finalexp = (rainier_sched.chc1[last1])->rootexp;
		curexp = (int)expshft - 1;

		curintr = (RAINIER_SLIM_MAX_INTR_COEFF_1 * 2) >> (curexp + 1);
		curmaxsl = curintr >> 1;
		opensl1[0] = opensl1[1] = curmaxsl;

		while ((coeff1 < rainier_sched.num_cc1) || (curintr > 24)) {
			curintr >>= 1;
			curmaxsl >>= 1;

			/* update 4K family open slot records */
			if (opensl1[1] < opensl1[0])
				opensl1[1] -= curmaxsl;
			else
				opensl1[1] = opensl1[0] - curmaxsl;
			opensl1[0] = curmaxsl;
			if (opensl1[1] < 0) {
				opensl1[0] += opensl1[1];
				opensl1[1] = 0;
			}
			if (opensl1[0] <= 0)
				return -ENOSPC;
			curexp++;
			/* schedule 4k family channels */

			while ((coeff1 < rainier_sched.num_cc1) && (curexp ==
					(int)(slc1->rootexp + expshft))) {
				if (slc1->state == RAINIER_CH_PENDING_REMOVAL) {
					coeff1++;
					slc1 = rainier_sched.chc1[coeff1];
					continue;
				}
				if (opensl1[1] >= opensl1[0] ||
				    (finalexp == (int)slc1->rootexp &&
				     curintr <= 24 &&
				     opensl1[0] == curmaxsl)) {
					opensl1[1] -= slc1->seglen;
					slc1->newoff = curmaxsl + opensl1[1];
					if (opensl1[1] < 0 &&
					    opensl1[0] == curmaxsl) {
						opensl1[0] += opensl1[1];
						opensl1[1] = 0;
						if (opensl1[0] < 0)
							return -ENOSPC;
					}
				} else {
					if (slc1->seglen > opensl1[0])
						return -ENOSPC;
					slc1->newoff = opensl1[0] -
							slc1->seglen;
					opensl1[0] = slc1->newoff;
				}
				slc1->newintr = curintr;
				coeff1++;
				slc1 = rainier_sched.chc1[coeff1];
			}
		}
		/* Leave some slots for messaging space */
		if (opensl1[1] <= 0 && opensl1[0] <= 0)
			return -ENOSPC;
		if (opensl1[1] > opensl1[0]) {
			int temp = opensl1[0];

			opensl1[0] = opensl1[1];
			opensl1[1] = temp;
			shiftsegoffsets(rainier_sched.chc1,
					rainier_sched.num_cc1, curmaxsl);
		}
		/* choose subframe mode to maximize bw */
		maxctrlw1 = opensl1[0];
		if (opensl1[0] == curmaxsl)
			maxctrlw1 += opensl1[1];
		if (curintr >= 24) {
			*subfrml = 24;
			*ctrlw = maxctrlw1;
		} else if (curintr == 12) {
			if (maxctrlw1 > opensl1[1] * 4) {
				*subfrml = 24;
				*ctrlw = maxctrlw1;
			} else {
				*subfrml = 6;
				*ctrlw = opensl1[1];
			}
		} else {
			*subfrml = 6;
			*ctrlw = maxctrlw1;
		}
	} else {
		struct rainier_slim_ich *slc1 = NULL;
		struct rainier_slim_ich *slc3 = rainier_sched.chc3[coeff3];
		u32 expshft = SLIM_MAX_CLK_GEAR - clkgear;
		int curexp, finalexp, exp1;
		u32 curintr, curmaxsl;
		int opensl3[2];
		int opensl1[6];
		bool opensl1valid = false;
		int maxctrlw1, maxctrlw3, i;

		finalexp = (rainier_sched.chc3[last3])->rootexp;
		if (last1 >= 0) {
			slc1 = rainier_sched.chc1[coeff1];
			exp1 = (rainier_sched.chc1[last1])->rootexp;
			if (exp1 > finalexp)
				finalexp = exp1;
		}
		curexp = (int)expshft - 1;

		curintr = (RAINIER_SLIM_MAX_INTR_COEFF_3 * 2) >> (curexp + 1);
		curmaxsl = curintr >> 1;
		opensl3[0] = opensl3[1] = curmaxsl;

		while (coeff1 < rainier_sched.num_cc1 ||
		       coeff3 < rainier_sched.num_cc3 ||
		       curintr > 32) {
			curintr >>= 1;
			curmaxsl >>= 1;

			/* update 12k family open slot records */
			if (opensl3[1] < opensl3[0])
				opensl3[1] -= curmaxsl;
			else
				opensl3[1] = opensl3[0] - curmaxsl;
			opensl3[0] = curmaxsl;
			if (opensl3[1] < 0) {
				opensl3[0] += opensl3[1];
				opensl3[1] = 0;
			}
			if (opensl3[0] <= 0)
				return -ENOSPC;
			curexp++;

			/* schedule 12k family channels */
			while (coeff3 < rainier_sched.num_cc3 &&
			       curexp == (int)slc3->rootexp + expshft) {
				if (slc3->state == RAINIER_CH_PENDING_REMOVAL) {
					coeff3++;
					slc3 = rainier_sched.chc3[coeff3];
					continue;
				}
				opensl1valid = false;
				if (opensl3[1] >= opensl3[0] ||
				    (finalexp == (int)slc3->rootexp &&
				     curintr <= 32 &&
				     opensl3[0] == curmaxsl &&
				     last1 < 0)) {
					opensl3[1] -= slc3->seglen;
					slc3->newoff = curmaxsl + opensl3[1];
					if (opensl3[1] < 0 &&
					    opensl3[0] == curmaxsl) {
						opensl3[0] += opensl3[1];
						opensl3[1] = 0;
					}
					if (opensl3[0] < 0)
						return -ENOSPC;
				} else {
					if (slc3->seglen > opensl3[0])
						return -ENOSPC;
					slc3->newoff = opensl3[0] -
							slc3->seglen;
					opensl3[0] = slc3->newoff;
				}
				slc3->newintr = curintr;
				coeff3++;
				slc3 = rainier_sched.chc3[coeff3];
			}
			/* update 4k openslot records */
			if (opensl1valid == false) {
				for (i = 0; i < 3; i++) {
					opensl1[i * 2] = opensl3[0];
					opensl1[(i * 2) + 1] = opensl3[1];
				}
			} else {
				int opensl1p[6];

				memcpy(opensl1p, opensl1, sizeof(opensl1));
				for (i = 0; i < 3; i++) {
					if (opensl1p[i] < opensl1p[i + 3])
						opensl1[(i * 2) + 1] =
							opensl1p[i];
					else
						opensl1[(i * 2) + 1] =
							opensl1p[i + 3];
				}
				for (i = 0; i < 3; i++) {
					opensl1[(i * 2) + 1] -= curmaxsl;
					opensl1[i * 2] = curmaxsl;
					if (opensl1[(i * 2) + 1] < 0) {
						opensl1[i * 2] +=
							opensl1[(i * 2) + 1];
						opensl1[(i * 2) + 1] = 0;
					}
					if (opensl1[i * 2] < 0)
						return -ENOSPC;
				}
			}
			/* schedule 4k family channels */
			while (coeff1 < rainier_sched.num_cc1 &&
			       curexp == (int)slc1->rootexp + expshft) {
				/* searchorder effective when opensl valid */
				static const int srcho[] = { 5, 2, 4, 1, 3, 0 };
				int maxopensl = 0;
				int maxi = 0;

				if (slc1->state == RAINIER_CH_PENDING_REMOVAL) {
					coeff1++;
					slc1 = rainier_sched.chc1[coeff1];
					continue;
				}
				opensl1valid = true;
				for (i = 0; i < 6; i++) {
					if (opensl1[srcho[i]] > maxopensl) {
						maxopensl = opensl1[srcho[i]];
						maxi = srcho[i];
					}
				}
				opensl1[maxi] -= slc1->seglen;
				slc1->newoff = (curmaxsl * maxi) +
						opensl1[maxi];
				if (opensl1[maxi] < 0) {
					if (((maxi & 1) == 1) &&
					    (opensl1[maxi - 1] == curmaxsl)) {
						opensl1[maxi - 1] +=
							opensl1[maxi];
						if (opensl3[0] >
						    opensl1[maxi - 1])
							opensl3[0] =
								opensl1[maxi - 1];
						opensl3[1] = 0;
						opensl1[maxi] = 0;
						if (opensl1[maxi - 1] < 0)
							return -ENOSPC;
					} else {
						return -ENOSPC;
					}
				} else {
					if (opensl3[maxi & 1] > opensl1[maxi])
						opensl3[maxi & 1] =
							opensl1[maxi];
				}
				slc1->newintr = curintr * 3;
				coeff1++;
				slc1 = rainier_sched.chc1[coeff1];
			}
		}
		/* Leave some slots for messaging space */
		if (opensl3[1] <= 0 && opensl3[0] <= 0)
			return -ENOSPC;
		/* swap 1st and 2nd bucket if 2nd bucket has more open slots */
		if (opensl3[1] > opensl3[0]) {
			int temp = opensl3[0];

			opensl3[0] = opensl3[1];
			opensl3[1] = temp;
			temp = opensl1[5];
			opensl1[5] = opensl1[4];
			opensl1[4] = opensl1[3];
			opensl1[3] = opensl1[2];
			opensl1[2] = opensl1[1];
			opensl1[1] = opensl1[0];
			opensl1[0] = temp;
			shiftsegoffsets(rainier_sched.chc1,
					rainier_sched.num_cc1, curmaxsl);
			shiftsegoffsets(rainier_sched.chc3,
					rainier_sched.num_cc3, curmaxsl);
		}
		/* subframe mode to maximize BW */
		maxctrlw3 = opensl3[0];
		maxctrlw1 = opensl1[0];
		if (opensl3[0] == curmaxsl)
			maxctrlw3 += opensl3[1];
		for (i = 0; i < 5 && opensl1[i] == curmaxsl; i++)
			maxctrlw1 += opensl1[i + 1];
		if (curintr >= 32) {
			*subfrml = 32;
			*ctrlw = maxctrlw3;
		} else if (curintr == 16) {
			if (maxctrlw3 > (opensl3[1] * 4)) {
				*subfrml = 32;
				*ctrlw = maxctrlw3;
			} else {
				*subfrml = 8;
				*ctrlw = opensl3[1];
			}
		} else {
			if ((maxctrlw1 * 8) >= (maxctrlw3 * 24)) {
				*subfrml = 24;
				*ctrlw = maxctrlw1;
			} else {
				*subfrml = 8;
				*ctrlw = maxctrlw3;
			}
		}
	}
	return 0;
}

/* slim_sort_chan_grp (slimbus.c): order the channels of a group by their
 * scheduled offsets so the group's segments stay contiguous. */
static void slim_sort_chan_grp(struct rainier_slim_ich *slc)
{
	u8	last = (u8)-1;
	u8	second = 0;

	for (; last > 0; last--) {
		struct rainier_slim_ich *slc1 = slc;
		struct rainier_slim_ich *slc2;
		u8 next = RAINIER_SLIM_HDL_TO_CHIDX(slc1->nextgrp);

		slc2 = &rainier_chans[next];
		for (second = 1; second <= last && slc2 &&
		     (slc2->state == RAINIER_CH_ACTIVE ||
		      slc2->state == RAINIER_CH_PENDING_ACTIVE); second++) {
			if (slc1->newoff > slc2->newoff) {
				u32 temp = slc2->newoff;

				slc2->newoff = slc1->newoff;
				slc1->newoff = temp;
			}
			if (slc2->nextgrp & RAINIER_SLIM_END_GRP) {
				last = second;
				break;
			}
			slc1 = slc2;
			next = RAINIER_SLIM_HDL_TO_CHIDX(slc1->nextgrp);
			slc2 = &rainier_chans[next];
		}
		if (!slc2)
			last = second - 1;
	}
}

/* slim_allocbw (slimbus.c): the clock-gear search + the schedule + the
 * subframe coding.  The MSM8960 manager runs the bus at the gear the search
 * lands on (the message-bandwidth check keeps the gear up when the pending
 * message slots do not fit). */
static int slim_allocbw(struct rainier_slim_client *client, int *subfrmc,
			int *clkgear)
{
	u32 msgsl = 0;
	u32 ctrlw = 0;
	u32 subfrml = 0;
	int ret = -EIO;
	u32 usedsl = rainier_sched.usedslots + rainier_sched.pending_msgsl;
	u32 availsl = RAINIER_SLIM_SL_PER_SUPERFRAME -
		      RAINIER_SLIM_FRM_SLOTS_PER_SUPERFRAME -
		      RAINIER_SLIM_GDE_SLOTS_PER_SUPERFRAME;
	int i;

	(void)client;
	*clkgear = SLIM_MAX_CLK_GEAR;

	/*
	 * If number of slots are 0, that means channels are inactive.  It is
	 * very likely that the manager will call clock pause very soon.  By
	 * making sure that bus is in MAX_GEAR, clk pause sequence will take
	 * minimum amount of time.
	 */
	if (rainier_sched.usedslots != 0) {
		while ((usedsl * 2 <= availsl) && (*clkgear > ctrl.min_cg)) {
			*clkgear -= 1;
			usedsl *= 2;
		}
	}

	/*
	 * Try scheduling data channels at current clock gear, if all channels
	 * can be scheduled, or reserved BW can't be satisfied, increase clock
	 * gear and try again
	 */
	for (; *clkgear <= ctrl.max_cg; (*clkgear)++) {
		ret = slim_sched_chans(*clkgear, &ctrlw, &subfrml);
		if (ret == 0) {
			*subfrmc = getsubfrmcoding(&ctrlw, &subfrml, &msgsl);
			if ((msgsl >> (SLIM_MAX_CLK_GEAR - *clkgear) <
			     rainier_sched.pending_msgsl) &&
			    (*clkgear < ctrl.max_cg))
				continue;
			else
				break;
		}
	}
	if (ret == 0) {
		/* Sort channel-groups */
		for (i = 0; i < rainier_sched.num_cc1; i++) {
			struct rainier_slim_ich *slc = rainier_sched.chc1[i];

			if (slc->state == RAINIER_CH_PENDING_REMOVAL)
				continue;
			if ((slc->nextgrp & RAINIER_SLIM_START_GRP) &&
			    !(slc->nextgrp & RAINIER_SLIM_END_GRP))
				slim_sort_chan_grp(slc);
		}
		for (i = 0; i < rainier_sched.num_cc3; i++) {
			struct rainier_slim_ich *slc = rainier_sched.chc3[i];

			if (slc->state == RAINIER_CH_PENDING_REMOVAL)
				continue;
			if ((slc->nextgrp & RAINIER_SLIM_START_GRP) &&
			    !(slc->nextgrp & RAINIER_SLIM_END_GRP))
				slim_sort_chan_grp(slc);
		}
		/* CAF's slim_verifychansched() is a no-op without DEBUG. */
	}

	return ret;
}

/* slim_change_existing_chans (slimbus.c): commit the new offsets/intervals
 * of the channels that were already active or suspended. */
static void slim_change_existing_chans(int coeff)
{
	struct rainier_slim_ich **arr;
	int len, i;

	if (coeff == RAINIER_COEFF_1) {
		arr = rainier_sched.chc1;
		len = rainier_sched.num_cc1;
	} else {
		arr = rainier_sched.chc3;
		len = rainier_sched.num_cc3;
	}
	for (i = 0; i < len; i++) {
		struct rainier_slim_ich *slc = arr[i];

		if (slc->state == RAINIER_CH_ACTIVE ||
		    slc->state == RAINIER_CH_SUSPENDED) {
			slc->offset = slc->newoff;
			slc->interval = slc->newintr;
		}
	}
}

/* slim_chan_changes (slimbus.c): commit or revert the marks after a
 * reconfiguration. */
static void slim_chan_changes(struct rainier_slim_client *client, bool revert)
{
	struct rainier_slim_pending_ch *pch;
	struct rainier_slim_ich *slc;
	u32 sl;

	while (!list_empty(&client->mark_define)) {
		pch = list_first_entry(&client->mark_define,
				       struct rainier_slim_pending_ch, pending);
		slc = &rainier_chans[pch->chan];
		if (revert) {
			if (slc->state == RAINIER_CH_PENDING_ACTIVE) {
				sl = slc->seglen << slc->rootexp;
				if (slc->coeff == RAINIER_COEFF_3)
					sl *= 3;
				rainier_sched.usedslots -= sl;
				slim_remove_ch(slc);
				slc->state = RAINIER_CH_DEFINED;
			}
		} else {
			slc->state = RAINIER_CH_ACTIVE;
			slc->def++;
		}
		list_del(&pch->pending);
		kfree(pch);
	}

	while (!list_empty(&client->mark_removal)) {
		pch = list_first_entry(&client->mark_removal,
				       struct rainier_slim_pending_ch, pending);
		slc = &rainier_chans[pch->chan];
		sl = slc->seglen << slc->rootexp;
		if (revert) {
			if (slc->coeff == RAINIER_COEFF_3)
				sl *= 3;
			rainier_sched.usedslots += sl;
			slc->def = 1;
			slc->state = RAINIER_CH_ACTIVE;
		} else
			slim_remove_ch(slc);
		list_del(&pch->pending);
		kfree(pch);
	}

	while (!list_empty(&client->mark_suspend)) {
		pch = list_first_entry(&client->mark_suspend,
				       struct rainier_slim_pending_ch, pending);
		slc = &rainier_chans[pch->chan];
		if (revert)
			slc->state = RAINIER_CH_ACTIVE;
		list_del(&pch->pending);
		kfree(pch);
	}

	/* Change already active channel if reconfig succeeded */
	if (!revert) {
		slim_change_existing_chans(RAINIER_COEFF_1);
		slim_change_existing_chans(RAINIER_COEFF_3);
	}
}

/* add_pending_ch (slimbus.c). */
static int add_pending_ch(struct list_head *listh, u8 chan)
{
	struct rainier_slim_pending_ch *pch;

	pch = kmalloc(sizeof(*pch), GFP_KERNEL);
	if (!pch)
		return -ENOMEM;
	pch->chan = chan;
	list_add_tail(&pch->pending, listh);
	return 0;
}

/*
 * connect_port_ch (slimbus.c): the CONNECT_SOURCE/CONNECT_SINK message that
 * wires a port to a channel.  The 3.4 sent it through slim_processtxn and
 * kept the manager's own ports[] bookkeeping; here it is this driver's proven
 * fire-and-forget transmit (the message expects no reply), and the manager's
 * port state is not tracked (the MSM8960 manager has no NGD-style ports).
 */
static int connect_port_ch(u8 chan, u32 ph, int flow)
{
	u8 buf[2];
	u16 mc;
	u32 la = RAINIER_SLIM_HDL_TO_LA(ph);
	u8 pn = (u8)RAINIER_SLIM_HDL_TO_PORT(ph);

	if (flow == RAINIER_SLIM_SRC)
		mc = SLIM_MSG_MC_CONNECT_SOURCE;
	else
		mc = SLIM_MSG_MC_CONNECT_SINK;
	buf[0] = pn;
	buf[1] = rainier_chans[chan].chan;

	return rainier_send_msg(6, SLIM_MSG_MT_CORE, mc,
				SLIM_MSG_DEST_LOGICALADDR, la, buf, 2);
}

/* disconnect_port_ch (slimbus.c). */
static int disconnect_port_ch(u32 ph)
{
	u8 pn = (u8)RAINIER_SLIM_HDL_TO_PORT(ph);

	return rainier_send_msg(5, SLIM_MSG_MT_CORE, SLIM_MSG_MC_DISCONNECT_PORT,
				SLIM_MSG_DEST_LOGICALADDR,
				RAINIER_SLIM_HDL_TO_LA(ph), &pn, 1);
}

/* slim_connect_src (slimbus.c). */
static int slim_connect_src(u32 srch, u16 chanh)
{
	int chan = RAINIER_SLIM_HDL_TO_CHIDX(chanh);
	struct rainier_slim_ich *slc = &rainier_chans[chan];
	int flow = RAINIER_SLIM_HDL_TO_FLOW(srch);
	int ret;

	if (flow != RAINIER_SLIM_SRC)
		return -EINVAL;

	mutex_lock(&rainier_chans_lock);
	if (slc->state == RAINIER_CH_FREE) {
		ret = -ENOTCONN;
		goto out;
	}
	/*
	 * Once a channel is removed, its ports can be considered disconnected,
	 * so they can be reassigned.  The source port is zeroed when the
	 * channel is deallocated.
	 */
	if (slc->srch) {
		ret = -EALREADY;
		goto out;
	}
	ret = connect_port_ch(chan, srch, RAINIER_SLIM_SRC);
	if (!ret)
		slc->srch = srch;
out:
	mutex_unlock(&rainier_chans_lock);
	return ret;
}

/* slim_connect_sink (slimbus.c). */
static int slim_connect_sink(u32 *sinkh, int nsink, u16 chanh)
{
	int chan = RAINIER_SLIM_HDL_TO_CHIDX(chanh);
	struct rainier_slim_ich *slc = &rainier_chans[chan];
	int j, ret = 0;

	if (!sinkh || !nsink)
		return -EINVAL;

	mutex_lock(&rainier_chans_lock);
	if (slc->state == RAINIER_CH_FREE) {
		ret = -ENOTCONN;
		goto out;
	}

	for (j = 0; j < nsink; j++) {
		if (RAINIER_SLIM_HDL_TO_FLOW(sinkh[j]) != RAINIER_SLIM_SINK)
			ret = -EINVAL;
		else
			ret = connect_port_ch(chan, sinkh[j], RAINIER_SLIM_SINK);
		if (ret) {
			while (--j >= 0)
				disconnect_port_ch(sinkh[j]);
			goto out;
		}
	}

	slc->sinkh = krealloc(slc->sinkh,
			      sizeof(u32) * (slc->nsink + nsink), GFP_KERNEL);
	if (!slc->sinkh) {
		ret = -ENOMEM;
		while (--j >= 0)
			disconnect_port_ch(sinkh[j]);
		goto out;
	}
	memcpy(slc->sinkh + slc->nsink, sinkh, sizeof(u32) * nsink);
	slc->nsink += nsink;
out:
	mutex_unlock(&rainier_chans_lock);
	return ret;
}

/* slim_disconnect_ports (slimbus.c). */
static int slim_disconnect_ports(u32 *ph, int nph)
{
	int i;

	mutex_lock(&rainier_chans_lock);
	for (i = 0; i < nph; i++)
		disconnect_port_ch(ph[i]);
	mutex_unlock(&rainier_chans_lock);
	return 0;
}

/*
 * slim_reconfigure_now (slimbus.c): the SLIMbus reconfiguration sequence -
 * the standard broadcast messages (BEGIN_RECONFIGURATION, the subframe/clock
 * gear, the channel defines/activates, RECONFIGURE_NOW) through this driver's
 * proven transmit path.  The manager hardware needs no special channel
 * programming; the schedule rides in the messages.
 */
static int slim_reconfigure_now(struct rainier_slim_client *client)
{
	u8 i;
	u8 wbuf[4];
	int clkgear;
	u32 subframe;
	u32 curexp;
	int ret;
	u32 expshft;
	u32 segdist;
	struct rainier_slim_pending_ch *pch;

	/*
	 * If there are no pending changes from this client, avoid sending
	 * the reconfiguration sequence
	 */
	if (client->pending_msgsl == client->cur_msgsl &&
	    list_empty(&client->mark_define) &&
	    list_empty(&client->mark_removal) &&
	    list_empty(&client->mark_suspend)) {
		pr_debug("skip reconfig sequence (nothing pending)\n");
		return 0;
	}

	mutex_lock(&rainier_sched.m_reconf);
	mutex_lock(&rainier_chans_lock);
	/*
	 * If there are no pending changes from this client, avoid sending
	 * the reconfiguration sequence
	 */
	if (client->pending_msgsl == client->cur_msgsl &&
	    list_empty(&client->mark_define) &&
	    list_empty(&client->mark_suspend)) {
		struct list_head *pos, *next;

		list_for_each_safe(pos, next, &client->mark_removal) {
			struct rainier_slim_pending_ch *pch2 =
				list_entry(pos, struct rainier_slim_pending_ch,
					   pending);
			struct rainier_slim_ich *slc;

			slc = &rainier_chans[pch2->chan];
			if (slc->def > 0)
				slc->def--;
			/* Disconnect source port to free it up */
			if (RAINIER_SLIM_HDL_TO_LA(slc->srch) ==
			    rainier_client_laddr(client))
				slc->srch = 0;
			if (slc->def != 0) {
				list_del(&pch2->pending);
				kfree(pch2);
			}
		}
		if (list_empty(&client->mark_removal)) {
			mutex_unlock(&rainier_chans_lock);
			mutex_unlock(&rainier_sched.m_reconf);
			pr_info("skip reconfig sequence (removals only)\n");
			return 0;
		}
	}

	rainier_sched.pending_msgsl += client->pending_msgsl - client->cur_msgsl;
	list_for_each_entry(pch, &client->mark_define, pending) {
		struct rainier_slim_ich *slc = &rainier_chans[pch->chan];

		slim_add_ch(slc);
		if (slc->state < RAINIER_CH_ACTIVE)
			slc->state = RAINIER_CH_PENDING_ACTIVE;
	}

	list_for_each_entry(pch, &client->mark_removal, pending) {
		struct rainier_slim_ich *slc = &rainier_chans[pch->chan];
		u32 sl = slc->seglen << slc->rootexp;

		if (slc->coeff == RAINIER_COEFF_3)
			sl *= 3;
		rainier_sched.usedslots -= sl;
		slc->state = RAINIER_CH_PENDING_REMOVAL;
	}
	list_for_each_entry(pch, &client->mark_suspend, pending) {
		struct rainier_slim_ich *slc = &rainier_chans[pch->chan];

		slc->state = RAINIER_CH_SUSPENDED;
	}

	ret = slim_allocbw(client, &subframe, &clkgear);

	if (!ret)
		ret = rainier_send_msg(3, SLIM_MSG_MT_CORE,
				       SLIM_MSG_MC_BEGIN_RECONFIGURATION,
				       SLIM_MSG_DEST_BROADCAST, 0, NULL, 0);

	if (!ret && subframe != rainier_sched.subfrmcode) {
		wbuf[0] = (u8)(subframe & 0xFF);
		ret = rainier_send_msg(4, SLIM_MSG_MT_CORE,
				       SLIM_MSG_MC_NEXT_SUBFRAME_MODE,
				       SLIM_MSG_DEST_BROADCAST, 0, wbuf, 1);
	}
	if (!ret && clkgear != ctrl.clkgear) {
		wbuf[0] = (u8)(clkgear & 0xFF);
		ret = rainier_send_msg(4, SLIM_MSG_MT_CORE,
				       SLIM_MSG_MC_NEXT_CLOCK_GEAR,
				       SLIM_MSG_DEST_BROADCAST, 0, wbuf, 1);
	}
	if (ret)
		goto revert_reconfig;

	expshft = SLIM_MAX_CLK_GEAR - clkgear;
	/* activate/remove channel */
	list_for_each_entry(pch, &client->mark_define, pending) {
		struct rainier_slim_ich *slc = &rainier_chans[pch->chan];

		/* Define content */
		wbuf[0] = slc->chan;
		wbuf[1] = (u8)slc->prrate;
		wbuf[2] = slc->prop.dataf | (slc->prop.auxf << 4);
		wbuf[3] = slc->prop.sampleszbits / RAINIER_SLIM_CL_PER_SL;
		/* Right now, channel link bit is not supported */
		ret = rainier_send_msg(7, SLIM_MSG_MT_CORE,
				       SLIM_MSG_MC_NEXT_DEFINE_CONTENT,
				       SLIM_MSG_DEST_BROADCAST, 0, wbuf, 4);
		if (ret)
			goto revert_reconfig;

		ret = rainier_send_msg(4, SLIM_MSG_MT_CORE,
				       SLIM_MSG_MC_NEXT_ACTIVATE_CHANNEL,
				       SLIM_MSG_DEST_BROADCAST, 0, wbuf, 1);
		if (ret)
			goto revert_reconfig;
	}

	list_for_each_entry(pch, &client->mark_removal, pending) {
		struct rainier_slim_ich *slc = &rainier_chans[pch->chan];

		wbuf[0] = slc->chan;
		ret = rainier_send_msg(4, SLIM_MSG_MT_CORE,
				       SLIM_MSG_MC_NEXT_REMOVE_CHANNEL,
				       SLIM_MSG_DEST_BROADCAST, 0, wbuf, 1);
		if (ret)
			goto revert_reconfig;
	}
	list_for_each_entry(pch, &client->mark_suspend, pending) {
		struct rainier_slim_ich *slc = &rainier_chans[pch->chan];

		wbuf[0] = slc->chan;
		ret = rainier_send_msg(4, SLIM_MSG_MT_CORE,
				       SLIM_MSG_MC_NEXT_DEACTIVATE_CHANNEL,
				       SLIM_MSG_DEST_BROADCAST, 0, wbuf, 1);
		if (ret)
			goto revert_reconfig;
	}

	/* Define CC1 channel */
	for (i = 0; i < rainier_sched.num_cc1; i++) {
		struct rainier_slim_ich *slc = rainier_sched.chc1[i];

		if (slc->state == RAINIER_CH_PENDING_REMOVAL)
			continue;
		curexp = slc->rootexp + expshft;
		segdist = (slc->newoff << curexp) & 0x1FF;
		expshft = SLIM_MAX_CLK_GEAR - clkgear;

		if (slc->state < RAINIER_CH_ACTIVE || slc->def < slc->ref ||
		    slc->newintr != slc->interval ||
		    slc->newoff != slc->offset) {
			segdist |= 0x200;
			segdist >>= curexp;
			segdist |= (slc->newoff << (curexp + 1)) & 0xC00;
			wbuf[0] = slc->chan;
			wbuf[1] = (u8)(segdist & 0xFF);
			wbuf[2] = (u8)((segdist & 0xF00) >> 8) |
					(slc->prop.prot << 4);
			wbuf[3] = slc->seglen;
			ret = rainier_send_msg(7, SLIM_MSG_MT_CORE,
					       SLIM_MSG_MC_NEXT_DEFINE_CHANNEL,
					       SLIM_MSG_DEST_BROADCAST, 0,
					       wbuf, 4);
			if (ret)
				goto revert_reconfig;
		}
	}

	/* Define CC3 channels */
	for (i = 0; i < rainier_sched.num_cc3; i++) {
		struct rainier_slim_ich *slc = rainier_sched.chc3[i];

		if (slc->state == RAINIER_CH_PENDING_REMOVAL)
			continue;
		curexp = slc->rootexp + expshft;
		segdist = (slc->newoff << curexp) & 0x1FF;
		expshft = SLIM_MAX_CLK_GEAR - clkgear;

		if (slc->state < RAINIER_CH_ACTIVE || slc->def < slc->ref ||
		    slc->newintr != slc->interval ||
		    slc->newoff != slc->offset) {
			segdist |= 0x200;
			segdist >>= curexp;
			segdist |= 0xC00;
			wbuf[0] = slc->chan;
			wbuf[1] = (u8)(segdist & 0xFF);
			wbuf[2] = (u8)((segdist & 0xF00) >> 8) |
					(slc->prop.prot << 4);
			wbuf[3] = (u8)(slc->seglen);
			ret = rainier_send_msg(7, SLIM_MSG_MT_CORE,
					       SLIM_MSG_MC_NEXT_DEFINE_CHANNEL,
					       SLIM_MSG_DEST_BROADCAST, 0,
					       wbuf, 4);
			if (ret)
				goto revert_reconfig;
		}
	}
	ret = rainier_send_msg(3, SLIM_MSG_MT_CORE, SLIM_MSG_MC_RECONFIGURE_NOW,
			       SLIM_MSG_DEST_BROADCAST, 0, NULL, 0);
	if (!ret) {
		/*
		 * Wait for the framer's RECFG_DONE before the schedule is
		 * committed (msm_xfer_msg does the same): the AFE port start
		 * that follows the channel activation must not race the bus's
		 * own application of the new subframe/channel layout.
		 */
		if (mgr_wait_reconf_done())
			pr_warn("RECONFIGURE_NOW sent, but RECFG_DONE did not report within 100 ms\n");
		rainier_sched.subfrmcode = subframe;
		ctrl.clkgear = clkgear;
		rainier_sched.msgsl = rainier_sched.pending_msgsl;
		client->cur_msgsl = client->pending_msgsl;
		slim_chan_changes(client, false);
		mutex_unlock(&rainier_chans_lock);
		mutex_unlock(&rainier_sched.m_reconf);
		return 0;
	}

revert_reconfig:
	/* Revert channel changes */
	slim_chan_changes(client, true);
	mutex_unlock(&rainier_chans_lock);
	mutex_unlock(&rainier_sched.m_reconf);
	return ret;
}

/*
 * slim_control_ch (slimbus.c): mark the channel(s) for activation/removal/
 * suspension; commit=true runs the reconfiguration sequence.  chanh is the
 * channel or group handle define_ch returned.
 */
static int slim_control_ch(struct rainier_slim_client *client, u16 chanh,
			   int chctrl, bool commit)
{
	/* Get rid of the group flag in MSB if any */
	u8 chan = RAINIER_SLIM_HDL_TO_CHIDX(chanh);
	struct rainier_slim_ich *slc = &rainier_chans[chan];
	u8 nchan = 0;
	int ret = 0;

	if (!(slc->nextgrp & RAINIER_SLIM_START_GRP))
		return -EINVAL;

	mutex_lock(&client->reconf_lock);
	mutex_lock(&rainier_chans_lock);
	do {
		bool add_mark_removal = true;

		slc = &rainier_chans[chan];
		if (slc->state < RAINIER_CH_DEFINED) {
			ret = -ENOTCONN;
			break;
		}
		if (chctrl == RAINIER_SLIM_CH_SUSPEND) {
			ret = add_pending_ch(&client->mark_suspend, chan);
			if (ret)
				break;
		} else if (chctrl == RAINIER_SLIM_CH_ACTIVATE) {
			if (slc->state > RAINIER_CH_ACTIVE) {
				ret = -EISCONN;
				break;
			}
			ret = add_pending_ch(&client->mark_define, chan);
			if (ret)
				break;
		} else {
			if (slc->state < RAINIER_CH_ACTIVE) {
				ret = -ENOTCONN;
				break;
			}
			/*
			 * If a channel removal request comes when pending in
			 * the mark_define, remove it from the define list
			 * instead of adding it to the removal list
			 */
			if (!list_empty(&client->mark_define)) {
				struct list_head *pos, *next;

				list_for_each_safe(pos, next,
						   &client->mark_define) {
					struct rainier_slim_pending_ch *pch =
						list_entry(pos,
							struct rainier_slim_pending_ch,
							pending);

					if (pch->chan == slc->chan) {
						list_del(&pch->pending);
						kfree(pch);
						add_mark_removal = false;
						break;
					}
				}
			}
			if (add_mark_removal) {
				ret = add_pending_ch(&client->mark_removal,
						     chan);
				if (ret)
					break;
			}
		}

		nchan++;
		if (nchan < RAINIER_SLIM_GRP_TO_NCHAN(chanh))
			chan = RAINIER_SLIM_HDL_TO_CHIDX(slc->nextgrp);
	} while (nchan < RAINIER_SLIM_GRP_TO_NCHAN(chanh));
	mutex_unlock(&rainier_chans_lock);
	if (!ret && commit)
		ret = slim_reconfigure_now(client);
	mutex_unlock(&client->reconf_lock);
	return ret;
}

/* ---- the exported channel API (include/linux/rainier-slim.h) --------------- */

int rainier_slim_query_ch(u8 chan, u16 *chanh)
{
	return slim_query_ch(chan, chanh);
}

void rainier_slim_dealloc_ch(u16 chanh)
{
	slim_dealloc_ch(chanh);
}

int rainier_slim_define_ch(struct rainier_slim_ch *prop, u16 *chanh,
			   u8 nchan, bool grp, u16 *grph)
{
	return slim_define_ch(prop, chanh, nchan, grp, grph);
}

int rainier_slim_connect_sink(u32 sph, u16 chanh)
{
	return slim_connect_sink(&sph, 1, chanh);
}

int rainier_slim_connect_src(u32 srch, u16 chanh)
{
	return slim_connect_src(srch, chanh);
}

int rainier_slim_disconnect_ports(u32 *ph, int nph)
{
	return slim_disconnect_ports(ph, nph);
}

int rainier_slim_control_ch(u16 chanh, int chctrl, bool commit)
{
	return slim_control_ch(&rainier_codec_client, chanh, chctrl, commit);
}

EXPORT_SYMBOL_GPL(rainier_slim_query_ch);
EXPORT_SYMBOL_GPL(rainier_slim_dealloc_ch);
EXPORT_SYMBOL_GPL(rainier_slim_define_ch);
EXPORT_SYMBOL_GPL(rainier_slim_connect_sink);
EXPORT_SYMBOL_GPL(rainier_slim_connect_src);
EXPORT_SYMBOL_GPL(rainier_slim_disconnect_ports);
EXPORT_SYMBOL_GPL(rainier_slim_control_ch);

/* ---- the satellite protocol (bb2droid's slim-msm-ctrl.c) ------------------- */

/* The DSP's satellite signature (msm_is_sat_dev): manf 0x0217, dev_index 3
 * or 4, not the SL chip (prod low byte 0x10). */
static bool rainier_is_sat_eaddr(const struct slim_eaddr *ea)
{
	return ea->manf_id == 0x0217 &&
	       (ea->prod_code & 0xFF) != QC_CHIPID_SL &&
	       (ea->dev_index == QC_DEVID_SAT1 || ea->dev_index == QC_DEVID_SAT2);
}

/* The satellite user-type message codes this driver serves (the 0088
 * adoption check: only these make an unassigned address a satellite). */
static bool rainier_is_sat_mc(u8 mc)
{
	switch (mc) {
	case SLIM_USR_MC_MASTER_CAPABILITY:
	case SLIM_USR_MC_REPORT_SATELLITE:
	case SLIM_USR_MC_ADDR_QUERY:
	case SLIM_USR_MC_DEFINE_CHAN:
	case SLIM_USR_MC_DEF_ACT_CHAN:
	case SLIM_USR_MC_CHAN_CTRL:
	case SLIM_USR_MC_RECONFIG_NOW:
	case SLIM_USR_MC_GENERIC_ACK:
	case SLIM_USR_MC_REQ_BW:
	case SLIM_USR_MC_CONNECT_SRC:
	case SLIM_USR_MC_CONNECT_SINK:
	case SLIM_USR_MC_DISCONNECT_PORT:
		return true;
	default:
		return false;
	}
}

/*
 * The satellite (bb2droid's msm_slim_alloc_sat + 0073/0088).  One satellite -
 * the audio DSP.  adopted=true is the 0088 case: BB10's manager already did
 * the capability handshake and gave the DSP its logical address, so the DSP
 * never reports present again and the first satellite message adopts that
 * address; the capability counts as done.
 */
static struct rainier_sat *rainier_sat_get_or_alloc(u8 laddr, bool adopted)
{
	if (rainier_sat) {
		if (rainier_sat->laddr == laddr)
			return rainier_sat;
		pr_err("a second satellite (0x%02x) while 0x%02x is served: ignored\n",
		       laddr, rainier_sat->laddr);
		return NULL;
	}

	rainier_sat = kzalloc(sizeof(*rainier_sat), GFP_KERNEL);
	if (!rainier_sat)
		return NULL;
	rainier_sat->laddr = laddr;
	rainier_sat->sent_capability = adopted;
	rainier_sat->client.laddr = laddr;
	INIT_LIST_HEAD(&rainier_sat->client.mark_define);
	INIT_LIST_HEAD(&rainier_sat->client.mark_removal);
	INIT_LIST_HEAD(&rainier_sat->client.mark_suspend);
	mutex_init(&rainier_sat->client.reconf_lock);
	if (adopted)
		pr_info("satellite: adopted the DSP at logical address 0x%02x (BB10's address; it never reports present again); capability counted as done\n",
			laddr);
	else
		pr_info("satellite: the DSP reported present at logical address 0x%02x\n",
			laddr);
	return rainier_sat;
}

/* The manager capability message to the satellite (the 0073 answer). */
static int rainier_sat_send_capability(struct rainier_sat *sat)
{
	u8 wbuf[4];

	wbuf[0] = SAT_MAGIC_LSB;
	wbuf[1] = SAT_MAGIC_MSB;
	wbuf[2] = SAT_MSG_VER;
	wbuf[3] = SAT_MSG_PROT;
	return rainier_send_msg(8, SLIM_MSG_MT_SRC_REFERRED_USER,
				SLIM_USR_MC_MASTER_CAPABILITY,
				SLIM_MSG_DEST_LOGICALADDR, sat->laddr,
				wbuf, 4);
}

/* The GENERIC_ACK to a satellite request (bb2droid: succss 0x20 or 0). */
static void rainier_sat_ack(struct rainier_sat *sat, u8 tid, int ret)
{
	u8 wbuf[2];

	wbuf[0] = tid;
	wbuf[1] = ret ? 0 : SAT_SUCCSS;
	rainier_send_msg(6, SLIM_MSG_MT_SRC_REFERRED_USER,
			 SLIM_USR_MC_GENERIC_ACK,
			 SLIM_MSG_DEST_LOGICALADDR, sat->laddr, wbuf, 2);
}

/*
 * msm_sat_define_ch (slim-msm-ctrl.c): DEFINE_CHAN / DEF_ACT_CHAN /
 * CHAN_CTRL.  The DSP's channel requests go into the shared channel table +
 * the satellite client's marks; the DSP's own RECONFIG_NOW (or the codec's
 * control_ch) commits them.
 */
static int rainier_sat_define_ch(struct rainier_sat *sat, u8 *buf, u8 len,
				 u8 mc)
{
	struct rainier_slim_client *client = &sat->client;
	struct rainier_slim_ch prop;
	u16 chh[RAINIER_MAX_SATCH];
	u16 chanh;
	u16 *grpp = NULL;
	u8 prrate = buf[6];
	int i, j, ret = 0;

	if (mc == SLIM_USR_MC_CHAN_CTRL) {
		for (i = 0; i < sat->nsatch; i++) {
			if (buf[5] == sat->satch[i].chan)
				break;
		}
		if (i >= sat->nsatch)
			return -ENOTCONN;
		/* part of grp: activating/removing 1 takes care of the rest */
		ret = slim_control_ch(client, sat->satch[i].chanh,
				      (buf[3] & 0xC0) >> 6, false);
		if (!ret) {
			for (i = 5; i < len; i++) {
				for (j = 0; j < sat->nsatch; j++) {
					if (buf[i] == sat->satch[j].chan) {
						if (((buf[3] & 0xC0) >> 6) ==
						    RAINIER_SLIM_CH_REMOVE)
							sat->satch[j].req_rem++;
						else
							sat->satch[j].req_def++;
						break;
					}
				}
			}
		}
		return ret;
	}

	if (len <= 8)
		return -EINVAL;

	for (i = 8; i < len; i++) {
		int found = -1;

		for (j = 0; j < sat->nsatch; j++) {
			if (sat->satch[j].chan == buf[i]) {
				found = j;
				break;
			}
		}
		if (found >= 0) {
			u16 dummy;

			chanh = sat->satch[found].chanh;
			chh[i - 8] = chanh;
			/* bump the reference the satellite holds */
			ret = slim_query_ch(buf[i], &dummy);
			if (ret)
				return ret;
			if (mc == SLIM_USR_MC_DEF_ACT_CHAN)
				sat->satch[found].req_def++;
			/* First channel in group from satellite */
			if (i == 8)
				grpp = &sat->satch[found].chanh;
			continue;
		}
		if (sat->nsatch >= RAINIER_MAX_SATCH)
			return -ENOSPC;
		ret = slim_query_ch(buf[i], &chanh);
		if (ret)
			return ret;
		sat->satch[sat->nsatch].chan = buf[i];
		sat->satch[sat->nsatch].chanh = chanh;
		chh[i - 8] = chanh;
		if (mc == SLIM_USR_MC_DEF_ACT_CHAN)
			sat->satch[sat->nsatch].req_def++;
		if (i == 8)
			grpp = &sat->satch[sat->nsatch].chanh;
		sat->nsatch++;
	}

	prop.dataf = (buf[3] & 0xE0) >> 5;
	prop.auxf = (buf[4] & 0xC0) >> 5;
	prop.baser = (prrate & 0x8) ? RAINIER_SLIM_RATE_11025HZ :
				      RAINIER_SLIM_RATE_4000HZ;
	prop.prot = buf[5] & 0x0F;
	prop.sampleszbits = (buf[4] & 0x1F) * RAINIER_SLIM_CL_PER_SL;
	{
		u32 exp = (u32)((buf[5] & 0xF0) >> 4);
		u8 coeff = (buf[4] & 0x20) >> 5;
		u8 cc = coeff ? 3 : 1;

		prop.ratem = cc * (1 << exp);
	}

	/*
	 * bb2droid passes &chh[0] as the group handle, so the first channel's
	 * record ends up holding the group handle - control_ch on a group handle
	 * drives the whole group (GRP_TO_NCHAN + the nextgrp chain).
	 */
	if (i > 9)
		ret = slim_define_ch(&prop, chh, len - 8, true, &chh[0]);
	else
		ret = slim_define_ch(&prop, chh, 1, true, &chh[0]);
	if (ret)
		return ret;
	if (grpp)
		*grpp = chh[0];

	/* part of group so activating 1 will take care of the rest */
	if (mc == SLIM_USR_MC_DEF_ACT_CHAN)
		ret = slim_control_ch(client, chh[0],
				      RAINIER_SLIM_CH_ACTIVATE, false);
	return ret;
}

/*
 * The satellite message handler (slim_sat_rxprocess): one received user-type
 * message from the DSP.  Runs in the receive pump's context; every transmit
 * it makes is fire-and-forget (no TID, no reply wait), so it cannot deadlock
 * against the pump.  buf[] is the raw message: buf[0] = first word's LSB,
 * buf[1] = the message code, as bb2droid's dequeue assembles it.
 */
static void rainier_sat_rxprocess(struct rainier_sat *sat, u8 *buf, u8 len)
{
	u8 mc = buf[1];
	u8 tid;
	u8 wbuf[8];
	int ret = 0;
	bool gen_ack = false;
	int i;

	pr_info("sat: user message mc 0x%02x len %u from laddr 0x%02x\n",
		mc, len, sat->laddr);

	switch (mc) {
	case SLIM_USR_MC_REPORT_SATELLITE:
		/* The DSP reports itself (the 0073 answer path): the core
		 * already assigned the laddr; send the capability. */
		if (!sat->sent_capability) {
			ret = rainier_sat_send_capability(sat);
			if (ret)
				pr_err("capability for:0x%x fail:%d\n",
				       sat->laddr, ret);
			else
				sat->sent_capability = true;
		}
		break;
	case SLIM_USR_MC_ADDR_QUERY:
		/* One satellite: answer with its own logical address. */
		memcpy(&wbuf[1], &buf[4], 6);
		wbuf[0] = buf[3];
		wbuf[7] = sat->laddr;
		rainier_send_msg(12, SLIM_MSG_MT_SRC_REFERRED_USER,
				 SLIM_USR_MC_ADDR_REPLY,
				 SLIM_MSG_DEST_LOGICALADDR, sat->laddr,
				 wbuf, 8);
		break;
	case SLIM_USR_MC_DEFINE_CHAN:
	case SLIM_USR_MC_DEF_ACT_CHAN:
	case SLIM_USR_MC_CHAN_CTRL:
		if (mc != SLIM_USR_MC_CHAN_CTRL)
			tid = buf[7];
		else
			tid = buf[4];
		gen_ack = true;
		ret = rainier_sat_define_ch(sat, buf, len, mc);
		if (ret)
			pr_err("SAT define_ch returned:%d\n", ret);
		break;
	case SLIM_USR_MC_RECONFIG_NOW:
		tid = buf[3];
		gen_ack = true;
		ret = slim_reconfigure_now(&sat->client);
		for (i = 0; i < sat->nsatch; i++) {
			struct rainier_sat_chan *sch = &sat->satch[i];

			if (sch->req_rem && sch->reconf) {
				if (!ret) {
					slim_dealloc_ch(sch->chanh);
					sch->reconf = false;
				}
				sch->req_rem--;
			} else if (sch->req_def) {
				if (ret)
					slim_dealloc_ch(sch->chanh);
				else
					sch->reconf = true;
				sch->req_def--;
			}
		}
		break;
	case SLIM_USR_MC_REQ_BW:
		/* what we get is in SLOTS */
		sat->client.pending_msgsl = (u32)buf[4] << 3 |
						((buf[3] & 0xE0) >> 5);
		tid = buf[5];
		gen_ack = true;
		break;
	case SLIM_USR_MC_CONNECT_SRC:
	case SLIM_USR_MC_CONNECT_SINK:
		/* Forward the port connection the DSP asks for (bb2droid: the
		 * manager re-sends it as a CORE message to the addressed
		 * logical address). */
		wbuf[0] = buf[4] & 0x1F;
		wbuf[1] = buf[5];
		tid = buf[6];
		gen_ack = true;
		ret = rainier_send_msg(6, SLIM_MSG_MT_CORE,
				       mc == SLIM_USR_MC_CONNECT_SRC ?
				       SLIM_MSG_MC_CONNECT_SOURCE :
				       SLIM_MSG_MC_CONNECT_SINK,
				       SLIM_MSG_DEST_LOGICALADDR, buf[3],
				       wbuf, 2);
		break;
	case SLIM_USR_MC_DISCONNECT_PORT:
		wbuf[0] = buf[4] & 0x1F;
		tid = buf[5];
		gen_ack = true;
		ret = rainier_send_msg(5, SLIM_MSG_MT_CORE,
				       SLIM_MSG_MC_DISCONNECT_PORT,
				       SLIM_MSG_DEST_LOGICALADDR, buf[3],
				       wbuf, 1);
		break;
	case SLIM_MSG_MC_REPORT_ABSENT:
		pr_info("satellite: REPORT_ABSENT\n");
		break;
	default:
		pr_info("satellite: unhandled user message mc 0x%02x (len %u)\n",
			mc, len);
		break;
	}

	if (gen_ack)
		rainier_sat_ack(sat, tid, ret);
}

/* ---- the receive pump: every received message, owned by one reader -------- */

/*
 * Read one received message and dispatch it (M1.2c-5d: the pump owns the
 * receive side - REPLY_VALUE/REPLY_INFORMATION to the waiting transaction,
 * REPORT_PRESENT to the core or the satellite handler, user-type messages to
 * the satellite protocol).  Returns 0 when a message was handled, -ENODATA
 * when none waits.  Runs in the pump kthread's context; the satellite
 * handlers' transmits are fire-and-forget, so no deadlock against
 * rainier_xfer_msg()'s waiter (which only the core's synchronous reads use,
 * in process context).
 */
static int rx_pump_poll_once(void)
{
	u32 rx[10];
	unsigned long flags;
	u8 buf[40];
	u8 len, mc, mt;
	int i;

	mgr_service();
	spin_lock_irqsave(&mgr_lock, flags);
	if (rx_head == rx_tail) {
		spin_unlock_irqrestore(&mgr_lock, flags);
		return -ENODATA;
	}
	memcpy(rx, rx_ring[rx_tail % RX_RING], sizeof(rx));
	rx_tail++;
	spin_unlock_irqrestore(&mgr_lock, flags);

	len = rx[0] & 0x1F;
	mt = (rx[0] >> 5) & 0x7;
	mc = (rx[0] >> 8) & 0xFF;
	if (len < 4) {
		pr_err("pump: short message (len %u) - dropped\n", len);
		return 0;
	}
	if (len > ARRAY_SIZE(buf))
		len = ARRAY_SIZE(buf);
	memcpy(buf, rx, len);

	if (mt == SLIM_MSG_MT_CORE) {
		switch (mc) {
		case SLIM_MSG_MC_REPORT_PRESENT: {
			struct slim_eaddr e_addr;
			u8 laddr = 0;

			/* msm_get_eaddr layout (verified on Boot #46) */
			e_addr.instance  = (rx[1] >> 24) & 0xFF;
			e_addr.dev_index = (rx[1] >> 16) & 0xFF;
			e_addr.prod_code = ((rx[1] & 0xFF) << 8) | ((rx[1] >> 8) & 0xFF);
			e_addr.manf_id   = (((rx[0] >> 16) & 0xFF) << 8) | ((rx[0] >> 24) & 0xFF);

			if (rainier_is_sat_eaddr(&e_addr)) {
				/*
				 * The DSP's satellite reported present (it
				 * normally does not - 0088): the core assigns
				 * the laddr, then the 0073 answer sends the
				 * capability.  The 3.4's SSR channel cleanup on
				 * a re-present is not carried (the Q5's DSP
				 * never re-reports present).
				 */
				struct rainier_sat *sat;

				i = slim_device_report_present(&ctrl, &e_addr, &laddr);
				pr_info("pump: satellite REPORT_PRESENT ea {inst %d, dev %d, prod 0x%04x, manf 0x%04x} -> %s (laddr 0x%02x)\n",
					e_addr.instance, e_addr.dev_index,
					e_addr.prod_code, e_addr.manf_id,
					i ? "report_present FAILED" : "assigned", laddr);
				if (i)
					break;
				sat = rainier_sat_get_or_alloc(laddr, false);
				if (sat && !sat->sent_capability) {
					if (!rainier_sat_send_capability(sat))
						sat->sent_capability = true;
				}
				break;
			}

			i = slim_device_report_present(&ctrl, &e_addr, &laddr);
			pr_info("pump: REPORT_PRESENT ea {inst %d, dev %d, prod 0x%04x, manf 0x%04x} -> %s (laddr 0x%02x)\n",
				e_addr.instance, e_addr.dev_index,
				e_addr.prod_code, e_addr.manf_id,
				i ? "report_present FAILED" : "enumerated", laddr);
			if (!i && e_addr.dev_index == 1 && e_addr.prod_code == 0x0060 &&
			    e_addr.manf_id == 0x0217)
				complete(&rainier_codec_present);
			break;
		}
		case SLIM_MSG_MC_REPLY_VALUE:
		case SLIM_MSG_MC_REPLY_INFORMATION: {
			u8 rtid = (rx[0] >> 24) & 0xFF;

			mutex_lock(&rx_waiter_lock);
			if (rx_waiter.active && rx_waiter.tid == rtid) {
				if (len >= 5)
					slim_msg_response(&ctrl, (u8 *)&rx[1],
							  rtid, len - 4);
				rx_waiter.active = false;
				complete(&rx_waiter.done);
				mutex_unlock(&rx_waiter_lock);
				pr_debug("pump: %s tid %u (%u bytes) delivered to the waiting transaction\n",
					mc == SLIM_MSG_MC_REPLY_VALUE ?
					"REPLY_VALUE" : "REPLY_INFORMATION",
					rtid, len >= 5 ? len - 4 : 0);
			} else {
				mutex_unlock(&rx_waiter_lock);
				pr_info("pump: %s tid %u with no transaction waiting - ignored\n",
					mc == SLIM_MSG_MC_REPLY_VALUE ?
					"REPLY_VALUE" : "REPLY_INFORMATION",
					rtid);
			}
			break;
		}
		case SLIM_MSG_MC_REPORT_ABSENT:
			pr_info("pump: REPORT_ABSENT\n");
			break;
		case SLIM_MSG_MC_REPORT_INFORMATION: {
			/*
			 * A device reports an information element (the DSP
			 * does this around stream events).  The layout is
			 * msm_slim_interrupt's: byte 2 the logical address,
			 * bytes 3-4 the element address (the low nibble of
			 * byte 3 the slice bits), byte 5 on the bitmask.
			 */
			u8 inf_la = (rx[0] >> 16) & 0xFF;
			u16 ele = (u16)((rx[1] & 0xFF) << 4) |
				  (u16)(((rx[0] >> 24) & 0xF0) >> 4);

			pr_info("pump: laddr 0x%02x reports information element 0x%04x (len %u): w1 0x%08x w2 0x%08x\n",
				inf_la, ele, len, rx[1], rx[2]);
			break;
		}
		default:
			pr_info("pump: CORE message mc 0x%02x (len %u) - unhandled\n",
				mc, len);
			break;
		}
	} else if (mt == SLIM_MSG_MT_SRC_REFERRED_USER ||
		   mt == SLIM_MSG_MT_DEST_REFERRED_USER) {
		u8 la = (rx[0] >> 16) & 0xFF;
		struct rainier_sat *sat = NULL;

		/*
		 * A satellite user-type message.  The DSP keeps BB10's logical
		 * address and never re-reports present (0088): the first
		 * satellite message from an unassigned address adopts it.
		 */
		if (!rainier_sat) {
			if (la != SLIM_LA_MANAGER && la != 0 &&
			    rainier_is_sat_mc(mc))
				sat = rainier_sat_get_or_alloc(la, true);
			else
				pr_info("pump: user message mt %d mc 0x%02x from laddr 0x%02x: not a satellite request - ignored\n",
					mt, mc, la);
		} else if (rainier_sat->laddr != la) {
			pr_info("pump: user message from laddr 0x%02x while the satellite is 0x%02x - ignored\n",
				la, rainier_sat->laddr);
		} else {
			sat = rainier_sat;
		}

		if (sat && len > 1)
			rainier_sat_rxprocess(sat, buf, len);
	} else {
		pr_info("pump: message mt %d mc 0x%02x (len %u) - ignored\n",
			mt, mc, len);
	}

	return 0;
}

static int rx_pump_thread(void *data)
{
	while (!rx_pump_stop) {
		int n;

		/* take everything that waits, not one message per 5 ms: the
		 * DSP's requests share this queue with the read replies */
		for (n = 0; n < 32 && !rx_pump_poll_once(); n++)
			;
		/* the interrupt wakes it; the long wait is only a safety net */
		if (mgr_irq && use_irq && !READ_ONCE(mgr_irq_off))
			wait_event_interruptible_timeout(rx_wait,
				READ_ONCE(rx_head) != READ_ONCE(rx_tail) ||
				rx_pump_stop, HZ / 2);
		else
			msleep_interruptible(5);
	}
	return 0;
}

/* ---- enable (rainier.slimbus=ctrl) ------------------------------------------ */

static int __init rainier_slim_ctrl_setup(char *p)
{
	if (!strcmp(p, "ctrl")) {
		slim_ctrl_mode = 1;
		return 1;
	}
	return 0;	/* clocks/probe/off belong to rainier_slimbus.c: return 0
			 * so the __setup iteration reaches its handler */
}
__setup("rainier.slimbus=", rainier_slim_ctrl_setup);

static int __init rainier_slim_ctrl_init(void)
{
	struct device_node *np;
	struct platform_device *pdev;
	u8 model = 0;
	int rc;

	if (!slim_ctrl_mode)
		return 0;

	BUILD_BUG_ON(GCC_PLL_ENA_SC0 + 4 > MAP_SZ);
	BUILD_BUG_ON(LCC_SLIM_STATUS + 4 > SZ_4K);
	BUILD_BUG_ON(TLMM_CFG(62) + 4 > MAP_SZ);
	BUILD_BUG_ON(MGR_TX_MSG + 40 > MGR_MAP_SZ);
	BUILD_BUG_ON(MGR_RX_MSG + 40 > MGR_MAP_SZ);
	BUILD_BUG_ON(MGR_FRM_WAKEUP + 4 > MGR_MAP_SZ);
	BUILD_BUG_ON(MGR_COMP_TRUST_CFG + 4 > MGR_MAP_SZ);
	BUILD_BUG_ON(PGD_OWN_EEn + 8 > MGR_MAP_SZ);

	gcc = ioremap(GCC_PHYS, MAP_SZ);
	tlmm = ioremap(TLMM_PHYS, MAP_SZ);
	lcc = ioremap(LCC_PHYS, SZ_4K);
	mgr = ioremap(MGR_PHYS, MGR_MAP_SZ);
	if (!gcc || !tlmm || !lcc || !mgr) {
		pr_err("cannot map the GCC/TLMM/LCC/manager registers\n");
		return 0;
	}

	/* Gates, as in rainier_slimbus.c: a PM8922 over SSBI and the SLIMbus
	 * pins in their function. */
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
		pr_err("gates: TLMM 60/61 not in the SLIMbus function: stop\n");
		return 0;
	}
	pr_info("gates: PM8922 over SSBI, TLMM 60/61 in the SLIMbus function: go\n");
	if (register_reboot_notifier(&rainier_amp_reboot_nb))
		pr_err("no reboot notifier: the amplifier is not switched off at reboot\n");

	if (pll4_on())
		return 0;
	if (readl_relaxed(lcc + LCC_PLL_MUX) != 0x1) {
		writel_relaxed(0x1, lcc + LCC_PLL_MUX);
		mb();
	}
	if (slimclk_on())
		return 0;
	if (!slim_clk_runs()) {
		pr_err("manager: the core clock does not run: stop\n");
		return 0;
	}

	/*
	 * Boot the framer's bus afresh (bb2droid 0082's rebootbus word,
	 * VERIFIED on the Q20): the component off, then mgr_setup() switches
	 * it on again, so the subframe/clock-gear/channel state BB10's audio
	 * stack left behind does not persist into our reconfiguration - Boot
	 * #72's BEGIN_RECONFIGURATION went out with the proven wire word
	 * (0xc002, byte-identical to msm_xfer_msg's) and the framer still
	 * NACKed it.  The codec and its PGD re-report present through the
	 * reset pulse + the pump's wait below, exactly as before; the audio
	 * DSP never reports present either way (bb2droid 0088: only the
	 * codec's two devices ever do).
	 */
	pr_info("manager: component off, then up again - the framer boots the bus afresh\n");
	writel_relaxed(0, mgr + MGR_COMP_CFG);
	udelay(100);
	if (mgr_setup())
		return 0;

	/* The slim_controller's struct device: a simple platform device the core
	 * parents the enumerated slim_devices to. */
	ctrl_pdev = platform_device_register_simple("rainier-slim-ctrl", -1, NULL, 0);
	if (IS_ERR(ctrl_pdev)) {
		pr_err("cannot create the controller platform device: %ld\n",
		       PTR_ERR(ctrl_pdev));
		return 0;
	}

	ctrl.dev = &ctrl_pdev->dev;
	strscpy(ctrl.name, "rainier-slim", sizeof(ctrl.name));
	ctrl.min_cg = SLIM_MIN_CLK_GEAR;
	ctrl.max_cg = SLIM_MAX_CLK_GEAR;
	ctrl.xfer_msg = rainier_xfer_msg;
	ctrl.set_laddr = rainier_set_laddr;
	ctrl.wakeup = rainier_wakeup;
	/* get_laddr left NULL: the core allocates logical addresses from its ida.
	 * enable_stream/disable_stream left NULL: M1.2c-1 is enumeration only. */

	framer.rootfreq = SLIM_ROOT_FREQ_HZ >> 3;
	framer.superfreq = framer.rootfreq / SLIM_CL_PER_SUPERFRAME_DIV8;
	ctrl.a_framer = &framer;

	/* The channel machinery's state (M1.2c-5d). */
	rainier_sched.chc1 = kcalloc(RAINIER_SLIM_NCHANS,
				     sizeof(*rainier_sched.chc1), GFP_KERNEL);
	rainier_sched.chc3 = kcalloc(RAINIER_SLIM_NCHANS,
				     sizeof(*rainier_sched.chc3), GFP_KERNEL);
	if (!rainier_sched.chc1 || !rainier_sched.chc3) {
		pr_err("cannot allocate the channel schedule lists\n");
		return 0;
	}
	mutex_init(&rainier_sched.m_reconf);
	INIT_LIST_HEAD(&rainier_codec_client.mark_define);
	INIT_LIST_HEAD(&rainier_codec_client.mark_removal);
	INIT_LIST_HEAD(&rainier_codec_client.mark_suspend);
	mutex_init(&rainier_codec_client.reconf_lock);

	rc = slim_register_controller(&ctrl);
	if (rc) {
		pr_err("slim_register_controller failed %d\n", rc);
		return 0;
	}
	pr_info("registered the MSM8960 SLIMbus manager with the slimbus core (rootfreq %d, superfreq %d)\n",
		framer.rootfreq, framer.superfreq);

	/* Wake the framer and reset the codec so it reports present. */
	rainier_wakeup(&ctrl);
	if (codec_reset())
		pr_err("codec reset failed: the codec may not report present\n");

	/*
	 * M1.2c-5d: the receive pump owns the received-message queue now (the
	 * old inline 3 s poll is gone).  Start it, then wait for the WCD9310's
	 * REPORT_PRESENT to reach the core - the pump turns it into
	 * slim_device_report_present(), which assigns the logical address.
	 */
	init_completion(&rx_waiter.done);
	rx_pump_task = kthread_run(rx_pump_thread, NULL, "rainier-slim-rx");
	if (IS_ERR(rx_pump_task)) {
		pr_err("cannot start the receive pump: %ld\n",
		       PTR_ERR(rx_pump_task));
		rx_pump_task = NULL;
		return 0;
	}
	mgr_irq_setup();

	{
		struct slim_eaddr wait_eaddr = {
			.instance = 0,
			.dev_index = 1,
			.prod_code = 0x0060,
			.manf_id = 0x0217,
		};
		struct slim_device *sdev;
		/*
		 * Wait for the pump's REPORT_PRESENT handling to enumerate the
		 * codec and assign its logical address.  The init must NOT poll
		 * slim_get_device() in a loop here: it is find-or-create, so it
		 * would race the pump's slim_device_report_present() and both
		 * would device_register() the same 217:60:1:0 - Boot #59's
		 * "cannot create duplicate filename", which left the codec
		 * unbound.  Once the completion fires the device exists, so this
		 * single slim_get_device() only ever finds it.
		 */
		if (wait_for_completion_timeout(&rainier_codec_present,
						msecs_to_jiffies(6000))) {
			sdev = slim_get_device(&ctrl, &wait_eaddr);
			if (!IS_ERR_OR_NULL(sdev)) {
				/* the codec client owns this address
				 * (the reconfig removal cleanup) */
				rainier_codec_client.laddr = sdev->laddr;
				pr_info("pump wait: the WCD9310 enumerated at logical address 0x%02x\n",
					sdev->laddr);
				put_device(&sdev->dev);
			}
		} else {
			pr_err("pump wait: the WCD9310 did not enumerate within 6 s\n");
		}
	}

	/*
	 * M1.2c-2: prove a full messaging transaction now that the core has
	 * enumerated the codec - read the WCD9310's chip ID and version over
	 * SLIMbus.  Each slim_readb() is a REQUEST_VALUE the manager puts on the
	 * bus and a REPLY_VALUE rx_reply_value() hands back to the core through
	 * slim_msg_response().
	 */
	{
		struct slim_eaddr id_eaddr = {
			.instance = 0,
			.dev_index = 1,
			.prod_code = 0x0060,
			.manf_id = 0x0217,
		};
		static const u32 id_elems[5] = {
			WCD9310_CHIP_ID_0, WCD9310_CHIP_ID_1, WCD9310_CHIP_ID_2,
			WCD9310_CHIP_ID_3, WCD9310_CHIP_VERSION,
		};
		struct slim_device *sdev;
		u8 val[5] = { 0 };
		int j, rc;

		sdev = slim_get_device(&ctrl, &id_eaddr);
		if (IS_ERR_OR_NULL(sdev)) {
			pr_err("test read: the WCD9310 (217:60:1:0) did not enumerate\n");
		} else if (!sdev->is_laddr_valid) {
			pr_err("test read: the WCD9310 has no logical address yet\n");
		} else {
			pr_info("test read: the WCD9310 is at logical address 0x%02x - reading its chip ID and version\n",
				sdev->laddr);
			for (j = 0; j < 5; j++) {
				int attempt;

				/* The first transaction after laddr assignment can
				 * time out (Boot #64: element 0x804 failed -110 while
				 * every later read was fine) - retry before judging
				 * the chip ID from a stale zero. */
				for (attempt = 0; attempt < 3; attempt++) {
					if (attempt)
						usleep_range(20000, 30000);
					rc = slim_readb(sdev, id_elems[j]);
					if (rc >= 0)
						break;
				}
				if (rc < 0) {
					pr_err("test read: element 0x%03x read failed %d\n",
					       id_elems[j], rc);
				} else {
					val[j] = (u8)rc;
					pr_info("test read: element 0x%03x = 0x%02x\n",
						id_elems[j], val[j]);
				}
			}
			pr_info("test read: WCD9310 ID bytes %02x %02x %02x %02x, version %u (%s)\n",
				val[0], val[1], val[2], val[3], val[4] & 0x1F,
				(val[0] == 0x02 && val[1] == 0x00 &&
				 val[2] == 0x00 && val[3] == 0x01) ? "Tabla signature" :
				(val[0] == 0x01 && val[1] == 0x00 &&
				 val[2] == 0x00 && val[3] == 0x01) ? "Tabla 1.x signature" :
				"not a known Tabla signature");
		}
		if (!IS_ERR_OR_NULL(sdev))
			put_device(&sdev->dev);
	}

	pr_info("done: M1.2c-5d - the manager is registered with the slimbus core, the receive pump owns the message queue, the codec enumerated, the channel machinery + the DSP satellite protocol are live, and a value read proved the REQUEST_VALUE/REPLY_VALUE path through the pump; see the lines above\n");
	return 0;
}
late_initcall(rainier_slim_ctrl_init);

static void __exit rainier_slim_ctrl_exit(void)
{
	if (mgr_irq)
		free_irq(mgr_irq, &mgr_lock);
	rx_pump_stop = true;
	if (rx_pump_task) {
		kthread_stop(rx_pump_task);
		rx_pump_task = NULL;
	}
	kfree(rainier_sat);
	rainier_sat = NULL;
	kfree(rainier_sched.chc1);
	rainier_sched.chc1 = NULL;
	kfree(rainier_sched.chc3);
	rainier_sched.chc3 = NULL;
	if (ctrl_pdev)
		platform_device_unregister(ctrl_pdev);
	if (mgr)
		iounmap(mgr);
	if (lcc)
		iounmap(lcc);
	if (tlmm)
		iounmap(tlmm);
	if (gcc)
		iounmap(gcc);
}
module_exit(rainier_slim_ctrl_exit);

MODULE_DESCRIPTION("Rainier MSM8960 SLIMbus manager controller for the mainline slimbus core (internal audio M1.2c)");
MODULE_AUTHOR("Project Rainier");
MODULE_LICENSE("GPL");