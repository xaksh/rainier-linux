// SPDX-License-Identifier: GPL-2.0-only
/*
 * rainier_apr_tal.c - the APR transport to the audio DSP over the one
 * shared-memory channel BB10 left open (M1.2c-5a-ii).
 *
 * It takes the place of the 3.4 apr_tal.c, which goes through smd.c; on this
 * board smd.c is compiled but never set up, because setting it up writes the
 * applications processor's SMSM state word (which the modem watches) and
 * allocates every channel of every edge, the modem's included.
 *
 * PROVENANCE - this is bb2droid's Q20-verified apr_tal_q20.c (patch 0074,
 * 545 lines, artifacts/upstream/bb2droid/kernel/msm8960/patches/) for this
 * board, carrying the Q5-verified mechanics of the M1.2c-3 spike
 * (rainier_audio_dsp.c; Boot #51 channel proof, Boot #54 kick-safe + fHEAD
 * diagnosis, Boot #55 the DSP answering):
 *
 *   - the channel is found and adopted through this driver's own SMEM heap
 *     reader at 0x80000000 (the spike's smem_item()), NOT 3.4's
 *     smem_get_entry() at QCT's 0xFA300000 - on the Q5 that whole 0xFAxxxxxx
 *     block is plain DDR inside the second RAM bank, which ioremap() refuses;
 *   - the A2Q6 SMD kick is BIT(15) -> ioremap(0x02011000) + 0x8 (the spike's
 *     resolved APCS GCC base), not the 3.4 static MSM_APCS_GCC_BASE mapping;
 *   - the byte/word half-channel variant is decided at run time from the
 *     allocated size of the SMEM item (40 vs 88 bytes), as in the spike -
 *     cid 17 on the Q5 is the byte variant (Boot #51/#55);
 *   - flag access uses the spike's readl/writeb-on-ioremap helpers, not 3.4's
 *     __raw_* on the static mapping;
 *   - bb2droid ran the receive drain from LPASS_SCSS_GP_HIGH_IRQ (SPI 90,
 *     INT_ADSP_A11, the LPASS-to-applications SMD interrupt).  The Q5
 *     mainline DTS does not wire that interrupt yet, so a 10 ms kthread poll
 *     stands in - the cadence the spike proved (Boot #55: the DSP answered
 *     within one poll).  M1.2c-5c MUST replace this with the GIC IRQ:
 *     audio-rate write-done events cannot wait 10 ms.
 *
 * What it touches.  Nothing at all until rainier_audio_apr.c calls
 * rainier_apr_attach() (rainier.audio=apr).  Then:
 *   read   SMEM item 13 (channel table), the two half-channel headers of the
 *          channel named "apr_audio_svc" on the applications-LPASS edge
 *          (item 14 + cid) and its FIFO item (338 + cid);
 *   write  in those two headers and that FIFO only:
 *            our half (ch0):     head (after a packet is written), fHEAD and
 *                                fTAIL (set when we wrote or read),
 *            the DSP's half (ch1): tail (after we read), and fHEAD, fTAIL,
 *                                fSTATE cleared when we have seen them,
 *          exactly the fields smd.c writes for a channel in the OPENED state
 *          (ch_write_done, ch_read_done, handle_smd_irq).  The state words
 *          are never written: the channel stays OPENED on both sides, as BB10
 *          left it ("adopted"), with the indices as they are;
 *          the FIFO of our half, between head and the DSP's tail;
 *   write  bit 15 of the APCS GCC IPC register (physical 0x02011000 + 0x8),
 *          the applications-to-LPASS SMD interrupt of devices-8960.c, after a
 *          write or a read.
 * Not touched: SMSM (no state word, no SMSM interrupt), any other channel or
 * edge, the modem, the SMEM allocator, the SFPB hardware mutexes, PIL, the
 * DSP image.
 *
 * Only packets for the DSP's audio services go out: the APR header must name
 * the ADSP domain and one of the services CORE, AFE, ASM or ADM.  Voice
 * services (MVM, CVS, CVP, VSM, VPM), the test client and the modem are
 * refused here, whatever a caller asks; apr_tal_open() refuses the voice
 * client and the modem destination.
 *
 * Packets the DSP wrote for QNX and nobody read are read and dropped when
 * attaching (before any APR service exists), and counted in the log.
 *
 * If the channel is not found, is not OPENED on both sides, or a received
 * header makes no sense (length 0 or larger than a FIFO half), nothing more
 * is read or written until the next boot.
 */
#define pr_fmt(fmt) "rainier-apr-tal: " fmt

#include <linux/build_bug.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/err.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kexec.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/printk.h>
#include <linux/ratelimit.h>
#include <linux/reboot.h>
#include <linux/sizes.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/wait.h>

#include "rainier_apr.h"
#include "rainier_apr_tal.h"

/* ---- physical blocks (the spike's, device-verified) ----------------------- */

/* Q5's SMEM is at 0x80000000-0x801FFFFF (2 MiB), NOT the 0xFA300000 in QCT's
 * msm_iomap.h: that block is plain DDR inside the second RAM bank on this
 * board, which ioremap() refuses with device attributes.  Device-verified by
 * QNX asinfo (docs/q5-root-findings.md). */
#define SMEM_PHYS	0x80000000
#define SMEM_MAP_SZ	SZ_2M

/* A2Q6 SMD kick: BIT(15) -> APCS GCC + 0x8.  RESOLVED 2026-12-18 (Boot #55):
 * smd.c notify_dsp_smd() writes out_bit_pos to out_base + out_offset;
 * devices-8960.c smd_config_list sets those for SMD_Q6 to MSM_APCS_GCC_BASE /
 * 0x8 / BIT(15); the physical base is MSM8960_APCS_GCC_PHYS = 0x02011000
 * (msm_iomap-8960.h), the same address as the mainline l2cc node. */
#define APCS_GCC_PHYS	0x02011000
#define APCS_GCC_IPC_OFF	0x8
#define APCS_A2Q6_SMD_BIT	BIT(15)

/* ---- SMEM item ids + heap layout (smd_private.h, mach/msm_smsm.h) --------- */

#define SMEM_CHANNEL_ALLOC_TBL	13	/* smd_alloc_elm[64] channel table */
#define SMEM_SMD_BASE_ID	14	/* half-channels: item 14 + cid */
#define SMEM_SMD_FIFO_BASE_ID	338	/* FIFO buffers: item 338 + cid */
#define SMEM_HEAP_TOC_ENTRIES	512	/* SMD_HEAP_SIZE - TOC bound */

/* smem_shared layout: proc_comm[4] (64 B) + version[32] (128 B) + heap_info
 * (16 B) => heap_toc begins at offset 208; each smem_heap_entry is 16 B. */
#define SMEM_HEAP_TOC_OFF	208
#define SMEM_HEAP_ENT_SZ	16
#define BASE_ADDR_MASK		0xfffffffc	/* smem_heap_entry.reserved aux-base mask */

/* ---- SMEM / SMD structures (smd_private.h, smd.c) ------------------------ */

#define SMD_MAX_CH_NAME_LEN	20
#define SMD_APPS_QDSP		1	/* mach/msm_smd.h: SMD_APPS_MODEM = 0, SMD_APPS_QDSP */
#define SMD_CHANNELS		64
#define SMD_HEADER_SIZE		20
#define SMD_SS_OPENED		0x00000002
#define SMD_SS_FLUSHING		0x00000003

/* 'type' field of smd_alloc_elm: bits 0-7 channel type, bits 8-11 xfer type */
#define SMD_CHANNEL_TYPE(x)	((x) & 0x000000FF)
#define SMD_XFER_TYPE(x)	(((x) & 0x00000F00) >> 8)

struct smem_heap_entry {
	u32 allocated;
	u32 offset;
	u32 size;
	u32 reserved;		/* bits 31:2 = aux smem base addr (BASE_ADDR_MASK) */
};

struct smd_alloc_elm {
	char name[SMD_MAX_CH_NAME_LEN];
	u32 cid;
	u32 type;
	u32 ref_count;
};

/* Byte-access half-channel (20 B): state@0, 8 flag bytes @4..11, tail@12,
 * head@16.  Word-access variant (44 B): the flags are u32, so tail@36,
 * head@40.  Which one a channel uses is decided at run time from the
 * allocated size of its SMEM item (40 vs 88 bytes) - see rainier_apr_adopt(). */
struct smd_half_channel {
	u32 state;
	u8 fDSR, fCTS, fCD, fRI, fHEAD, fTAIL, fSTATE, fBLOCKREADINTR;
	u32 tail;
	u32 head;
};

struct smd_half_channel_word_access {
	u32 state;
	u32 fDSR, fCTS, fCD, fRI, fHEAD, fTAIL, fSTATE, fBLOCKREADINTR;
	u32 tail;
	u32 head;
};

#define SMD_CH_TAIL_OFF		12	/* smd_half_channel.tail */
#define SMD_CH_HEAD_OFF		16	/* smd_half_channel.head */
#define SMD_CH_W_TAIL_OFF	36	/* smd_half_channel_word_access.tail */
#define SMD_CH_W_HEAD_OFF	40	/* smd_half_channel_word_access.head */

/* Flag offsets within a half-channel.  Byte layout: fDSR@4 fCTS@5 fCD@6 fRI@7
 * fHEAD@8 fTAIL@9 fSTATE@10 fBLOCKREADINTR@11.  Word layout: one u32 each,
 * fHEAD@20 fTAIL@24 fSTATE@28 fBLOCKREADINTR@32.  smd.c's ch_write_done()
 * sets fHEAD on the send half after every packet write and the reader checks
 * and clears fHEAD on the recv half - the DSP-side handler is the mirror
 * image, so a packet written without fHEAD is invisible to it even after a
 * kick (Boot #54: packet sent, kick raised, no reply). */
#define SMD_CH_FHEAD_OFF	8
#define SMD_CH_FTAIL_OFF	9
#define SMD_CH_FSTATE_OFF	10
#define SMD_CH_FBRI_OFF		11
#define SMD_CH_W_FHEAD_OFF	20
#define SMD_CH_W_FTAIL_OFF	24
#define SMD_CH_W_FSTATE_OFF	28
#define SMD_CH_W_FBRI_OFF	32

/* smd_shared_v2 = { ch0 (send/tx), ch1 (recv/rx) }; ch0 at +0, ch1 at +20
 * (byte) or +44 (word). */
#define SMD_SHARED_V2_SZ	40	/* sizeof(smd_shared_v2) */
#define SMD_SHARED_V2_W_SZ	88	/* sizeof(smd_shared_v2_word_access) */
#define SMD_CH1_OFF		20	/* byte variant: ch1 (recv) offset */
#define SMD_CH1_W_OFF		44	/* word variant: ch1 (recv) offset */

#define RAINIER_APR_NAME	"apr_audio_svc"
#define RAINIER_APR_HDR_WORDS	5	/* SMD_HEADER_SIZE / 4 */

/* ---- build-time layout checks (Boot #42 lesson: pin it at build time) ---- */

static_assert(sizeof(struct smd_half_channel) == 20,
	      "smd_half_channel must stay 20 bytes (smd_private.h)");
static_assert(sizeof(struct smd_half_channel_word_access) == 44,
	      "smd_half_channel_word_access must stay 44 bytes (smd_private.h)");
static_assert(sizeof(struct smd_alloc_elm) == 32,
	      "smd_alloc_elm must stay 32 bytes (smd_private.h)");
static_assert(sizeof(struct smem_heap_entry) == 16,
	      "smem_heap_entry must stay 16 bytes (smd_private.h)");

/* ---- the adopted channel's run-time layout (the spike's) ------------------ */

/* send half-channel (ch0) is at hc+0; recv half-channel (ch1) at hc+recv_off.
 * tail/head offsets depend on the byte/word variant captured at adoption. */
struct rainier_apr_ch {
	void __iomem *hc;	/* half-channel shared struct (SMEM item 14 + cid) */
	void __iomem *send_data;	/* TX FIFO (first half of the FIFO item) */
	void __iomem *recv_data;	/* RX FIFO (second half) */
	unsigned recv_off;	/* ch1 offset within hc: 20 (byte) / 44 (word) */
	unsigned tail_off;	/* 12 (byte) / 36 (word) */
	unsigned head_off;	/* 16 (byte) / 40 (word) */
	unsigned fhead_off;	/* 8 (byte) / 20 (word) */
	unsigned ftail_off;	/* 9 (byte) / 24 (word) */
	unsigned fstate_off;	/* 10 (byte) / 28 (word) */
	unsigned fbri_off;	/* 11 (byte) / 32 (word) */
	unsigned word_access;	/* 1 when the flags are u32, not u8 */
	unsigned fifo_size;	/* per-half FIFO size */
	unsigned fifo_mask;
	u32 cid;
	u32 type;
};

/*
 * Two locks, as apr_tal.c has (lock for reading, w_lock for writing) and as
 * bb2droid's apr_tal_q20.c has (rx_lock/tx_lock): an APR callback, called
 * while a packet is being read, may send a packet itself (msm-pcm-q6.c
 * queues the next buffer from its write-done event).  Service callbacks run
 * under rx_lock (bb2droid ran them under the IRQ handler's rx_lock too) -
 * they must not sleep.
 */
static struct {
	spinlock_t rx_lock;		/* reading: rx_*, the DSP's tail, the flags we clear */
	spinlock_t tx_lock;		/* writing: our head and fHEAD */
	bool attached;			/* the channel was found and adopted */
	bool broken;			/* stop: nothing is read or written any more */
	bool draining;			/* attaching: received packets are dropped */
	unsigned cid;
	struct rainier_apr_ch ch;
	void __iomem *smem;
	void __iomem *apcs_gcc;
	struct task_struct *pump;	/* the RX poll thread (bb2droid: the IRQ) */
	u32 rx_left;			/* bytes of the current received packet not yet read */
	u32 rx_len;			/* its length */
	unsigned long tx_pkts, rx_pkts, rx_dropped, refused;
} aprtal = {
	.rx_lock = __SPIN_LOCK_UNLOCKED(aprtal.rx_lock),
	.tx_lock = __SPIN_LOCK_UNLOCKED(aprtal.tx_lock),
};

static struct apr_svc_ch_dev rainier_apr_ch_dev;	/* the one channel: SMD link, ADSP, audio client */

/* ---- the only writes: half-channel fields, FIFO bytes, the IPC bit -------- */

/* The A2Q6 SMD kick - smd.c's notify_dsp_smd().  bb2droid raises it after
 * every write and after every read (unless the DSP set fBLOCKREADINTR). */
static void apr_kick(void)
{
	if (aprtal.apcs_gcc) {
		mb();
		writel(APCS_A2Q6_SMD_BIT, aprtal.apcs_gcc + APCS_GCC_IPC_OFF);
		mb();
	}
}

/* One flag of one half-channel; @recv picks ch1 (the DSP's half), and the
 * byte/word width follows the variant captured at adoption. */
static u32 ch_getflag(const struct rainier_apr_ch *ch, unsigned recv,
		      unsigned off)
{
	void __iomem *p = ch->hc + (recv ? ch->recv_off : 0) + off;

	return ch->word_access ? readl(p) : readb(p);
}

static void ch_setflag(struct rainier_apr_ch *ch, unsigned recv, unsigned off,
		       u32 v)
{
	void __iomem *p = ch->hc + (recv ? ch->recv_off : 0) + off;

	if (ch->word_access)
		writel(v, p);
	else
		writeb(v, p);
}

/* Copy n bytes into/out of a FIFO half at offset off, wrapping. */
static void ring_read(const void __iomem *buf, unsigned size, unsigned off,
		      void *dest, unsigned len)
{
	unsigned first = min(len, size - off);

	memcpy_fromio(dest, buf + off, first);
	if (len > first)
		memcpy_fromio((char *)dest + first, buf, len - first);
}

static void ring_write(void __iomem *buf, unsigned size, unsigned off,
		       const void *src, unsigned len)
{
	unsigned first = min(len, size - off);

	memcpy_toio(buf + off, src, first);
	if (len > first)
		memcpy_toio(buf, (const char *)src + first, len - first);
}

/* ---- SMEM heap reader (smd.c smem_get_entry, adapted to ioremap) --------- */

/* Returns true and fills *va and *size when item @id is allocated in the main
 * SMEM region.  Items living in an aux smem base (reserved bits 31:2 set) are
 * refused - not expected for these channels on the Q5. */
static bool smem_item(unsigned id, void __iomem **va, unsigned *size)
{
	u32 allocated, offset, sz, reserved;
	unsigned long toc;

	if (id >= SMEM_HEAP_TOC_ENTRIES)
		return false;
	toc = SMEM_HEAP_TOC_OFF + id * SMEM_HEAP_ENT_SZ;
	allocated = readl(aprtal.smem + toc);
	offset = readl(aprtal.smem + toc + 4);
	sz = readl(aprtal.smem + toc + 8);
	reserved = readl(aprtal.smem + toc + 12);
	if (!allocated)
		return false;
	if (reserved & BASE_ADDR_MASK)
		return false;	/* aux smem base - not handled here */
	*va = aprtal.smem + offset;
	*size = sz;
	return true;
}

/* ---- state ---------------------------------------------------------------- */

/* ch_is_open() in smd.c: send OPENED, recv OPENED or FLUSHING. */
static bool rainier_apr_open(void)
{
	const struct rainier_apr_ch *ch = &aprtal.ch;
	u32 state_send = readl(ch->hc);
	u32 state_recv = readl(ch->hc + ch->recv_off);

	return state_send == SMD_SS_OPENED &&
	       (state_recv == SMD_SS_OPENED || state_recv == SMD_SS_FLUSHING);
}

/* Full channel state + packet counters in one line - /dev/mem cannot reach
 * SMEM on this kernel (0x80000000 is outside the RAM banks, STRICT_DEVMEM
 * refuses it), so the diagnostics have to live in dmesg. */
static void rainier_apr_log(const char *when)
{
	const struct rainier_apr_ch *ch = &aprtal.ch;

	pr_info("%s: cid %u, FIFO %u bytes each way; ours state %u head %u tail %u flags HEAD %u TAIL %u STATE %u BLOCKREADINTR %u; DSP's state %u head %u tail %u flags HEAD %u TAIL %u STATE %u BLOCKREADINTR %u; packets out %lu in %lu dropped %lu refused %lu\n",
		when, aprtal.cid, ch->fifo_size,
		readl(ch->hc),
		readl(ch->hc + ch->head_off),
		readl(ch->hc + ch->tail_off),
		ch_getflag(ch, 0, ch->fhead_off),
		ch_getflag(ch, 0, ch->ftail_off),
		ch_getflag(ch, 0, ch->fstate_off),
		ch_getflag(ch, 0, ch->fbri_off),
		readl(ch->hc + ch->recv_off),
		readl(ch->hc + ch->recv_off + ch->head_off),
		readl(ch->hc + ch->recv_off + ch->tail_off),
		ch_getflag(ch, 1, ch->fhead_off),
		ch_getflag(ch, 1, ch->ftail_off),
		ch_getflag(ch, 1, ch->fstate_off),
		ch_getflag(ch, 1, ch->fbri_off),
		aprtal.tx_pkts, aprtal.rx_pkts, aprtal.rx_dropped,
		aprtal.refused);
}

static void rainier_apr_stop(const char *why)
{
	aprtal.broken = true;
	pr_err("%s: the channel is no longer read or written until the next boot\n", why);
}

/* ---- receiving (rx_lock held; bb2droid: IRQ context, here: the pump) ----- */

static u32 rainier_apr_rx_avail(void)
{
	const struct rainier_apr_ch *ch = &aprtal.ch;

	return (readl(ch->hc + ch->recv_off + ch->head_off) -
		readl(ch->hc + ch->recv_off + ch->tail_off)) & ch->fifo_mask;
}

/* Read n available bytes (dst NULL: discard) and advance the DSP's tail. */
static void rainier_apr_rx_take(void *dst, u32 n)
{
	struct rainier_apr_ch *ch = &aprtal.ch;
	u32 tail = readl(ch->hc + ch->recv_off + ch->tail_off);

	if (dst)
		ring_read(ch->recv_data, ch->fifo_size, tail, dst, n);
	rmb();
	writel((tail + n) & ch->fifo_mask,
	       ch->hc + ch->recv_off + ch->tail_off);
	wmb();
	ch_setflag(ch, 0, ch->ftail_off, 1);
}

/* Read every complete packet; return the number read. */
static int rainier_apr_rx(void)
{
	struct apr_svc_ch_dev *ch = &rainier_apr_ch_dev;
	u32 hdr[RAINIER_APR_HDR_WORDS];
	int n = 0;

	if (aprtal.broken)
		return 0;
	if (!rainier_apr_open()) {
		rainier_apr_log("channel no longer OPENED on both sides");
		rainier_apr_stop("closed by the DSP");
		return 0;
	}
	/* What handle_smd_irq does with the DSP's flags of an open channel. */
	if (ch_getflag(&aprtal.ch, 1, aprtal.ch.fhead_off))
		ch_setflag(&aprtal.ch, 1, aprtal.ch.fhead_off, 0);
	if (ch_getflag(&aprtal.ch, 1, aprtal.ch.ftail_off))
		ch_setflag(&aprtal.ch, 1, aprtal.ch.ftail_off, 0);
	if (ch_getflag(&aprtal.ch, 1, aprtal.ch.fstate_off))
		ch_setflag(&aprtal.ch, 1, aprtal.ch.fstate_off, 0);

	for (;;) {
		if (!aprtal.rx_left) {
			if (rainier_apr_rx_avail() < sizeof(hdr))
				break;
			rainier_apr_rx_take(hdr, sizeof(hdr));
			if (!hdr[0] || hdr[0] > APR_MAX_BUF ||
			    hdr[0] >= aprtal.ch.fifo_size) {
				pr_err("received a packet header with length %u\n", hdr[0]);
				rainier_apr_stop("framing lost");
				break;
			}
			aprtal.rx_left = aprtal.rx_len = hdr[0];
		}
		/* APR packets are read whole, as apr_tal.c does (smd_read_avail
		 * = the whole packet). */
		if (rainier_apr_rx_avail() < aprtal.rx_left)
			break;
		rainier_apr_rx_take(aprtal.draining ? NULL : ch->data,
				    aprtal.rx_left);
		aprtal.rx_left = 0;
		n++;
		if (aprtal.draining) {
			aprtal.rx_dropped++;
			continue;
		}
		aprtal.rx_pkts++;
		if (ch->func)
			ch->func(ch->data, aprtal.rx_len, ch->priv);
	}
	if (n && !ch_getflag(&aprtal.ch, 1, aprtal.ch.fbri_off))
		apr_kick();
	return n;
}

/*
 * The RX pump: bb2droid ran rainier_apr_rx() from LPASS_SCSS_GP_HIGH_IRQ
 * (SPI 90, INT_ADSP_A11 - the LPASS-to-applications SMD interrupt, rising
 * edge as in devices-8960.c).  The Q5 mainline DTS does not wire that
 * interrupt yet, so a 10 ms poll stands in - the cadence the M1.2c-3 spike
 * proved (Boot #55: the DSP answered within one poll of the send).  Service
 * callbacks run here under rx_lock; they must not sleep (bb2droid ran them
 * under the IRQ handler's rx_lock too).
 */
static int rainier_apr_pump(void *data)
{
	while (!kthread_should_stop()) {
		unsigned long flags;

		msleep(10);
		spin_lock_irqsave(&aprtal.rx_lock, flags);
		if (aprtal.attached && !aprtal.broken)
			rainier_apr_rx();
		spin_unlock_irqrestore(&aprtal.rx_lock, flags);
	}
	return 0;
}

/* ---- sending ---------------------------------------------------------------- */

static bool rainier_apr_allowed(const struct apr_hdr *h)
{
	if (h->dest_domain != APR_DOMAIN_ADSP)
		return false;
	switch (h->dest_svc) {
	case APR_SVC_ADSP_CORE:
	case APR_SVC_AFE:
	case APR_SVC_ASM:
	case APR_SVC_ADM:
		return true;
	default:
		return false;
	}
}

static int rainier_apr_tx(const void *data, int len)
{
	u32 hdr[RAINIER_APR_HDR_WORDS] = { len, 0, 0, 0, 0 };
	struct rainier_apr_ch *ch = &aprtal.ch;
	u32 head, tail, used;
	unsigned long flags;
	int rc = len;

	spin_lock_irqsave(&aprtal.tx_lock, flags);
	if (!aprtal.attached || aprtal.broken) {
		rc = -ENETRESET;
		goto out;
	}
	if (!rainier_apr_open()) {
		rainier_apr_log("channel no longer OPENED on both sides");
		rainier_apr_stop("closed by the DSP");
		rc = -ENETRESET;
		goto out;
	}
	head = readl(ch->hc + ch->head_off);
	tail = readl(ch->hc + ch->tail_off);
	if (head >= ch->fifo_size || tail >= ch->fifo_size) {
		rainier_apr_log("index outside the FIFO");
		rainier_apr_stop("indices damaged");
		rc = -ENETRESET;
		goto out;
	}
	used = (head - tail) & ch->fifo_mask;
	if (ch->fifo_size - 1 - used < sizeof(hdr) + len) {
		rc = -EAGAIN;
		goto out;
	}
	ring_write(ch->send_data, ch->fifo_size, head, hdr, sizeof(hdr));
	ring_write(ch->send_data, ch->fifo_size,
		   (head + sizeof(hdr)) & ch->fifo_mask, data, len);
	wmb();
	/* One head update for header and data: the DSP sees whole packets only. */
	writel((head + sizeof(hdr) + len) & ch->fifo_mask,
	       ch->hc + ch->head_off);
	wmb();
	/* fHEAD on the send half, exactly as smd.c's ch_write_done() does it:
	 * the reader side checks and clears fHEAD before reading, so without
	 * this flag the DSP-side handler skips the FIFO even after a kick -
	 * Boot #54 sent the packet and raised the kick and heard nothing. */
	ch_setflag(ch, 0, ch->fhead_off, 1);
	aprtal.tx_pkts++;
	apr_kick();
out:
	spin_unlock_irqrestore(&aprtal.tx_lock, flags);
	return rc;
}

int apr_tal_write(struct apr_svc_ch_dev *apr_ch, void *data, int len)
{
	const struct apr_hdr *h = data;
	int rc, tries = 0;

	if (apr_ch != &rainier_apr_ch_dev || !data ||
	    len < (int)sizeof(*h) || len > APR_MAX_BUF)
		return -EINVAL;
	if (!rainier_apr_allowed(h)) {
		aprtal.refused++;
		pr_err_ratelimited("refused a packet for domain %u service %u opcode 0x%08x: only the DSP's CORE, AFE, ASM and ADM services\n",
				   h->dest_domain, h->dest_svc, h->opcode);
		return -EPERM;
	}
	do {
		rc = rainier_apr_tx(data, len);
		if (rc == -EAGAIN)
			udelay(50);
	} while (rc == -EAGAIN && tries++ < 300);
	if (rc == -EAGAIN)
		pr_err("no room in the FIFO for %d bytes after 15 ms\n", len);
	return rc;
}

struct apr_svc_ch_dev *apr_tal_open(uint32_t svc, uint32_t dest,
				    uint32_t dl, apr_svc_cb_fn func, void *priv)
{
	struct apr_svc_ch_dev *ch = &rainier_apr_ch_dev;
	unsigned long flags;

	if (svc != APR_CLIENT_AUDIO || dest != APR_DEST_QDSP6 ||
	    dl != APR_DL_SMD) {
		pr_err("refused to open client %u destination %u: only the audio client of the DSP\n",
		       svc, dest);
		return NULL;
	}
	if (!aprtal.attached || aprtal.broken) {
		pr_err("not attached to the DSP's channel (rainier.audio=apr)\n");
		return NULL;
	}
	mutex_lock(&ch->m_lock);
	spin_lock_irqsave(&aprtal.rx_lock, flags);
	ch->func = func;
	ch->priv = priv;
	ch->ch = &aprtal;	/* not an smd.c channel: only marks it open */
	spin_unlock_irqrestore(&aprtal.rx_lock, flags);
	mutex_unlock(&ch->m_lock);
	pr_info("audio client opened on the adopted channel\n");
	return ch;
}

/* Closing forgets the callback; the shared channel itself stays OPENED for
 * the DSP. */
int apr_tal_close(struct apr_svc_ch_dev *apr_ch)
{
	unsigned long flags;

	if (apr_ch != &rainier_apr_ch_dev || !apr_ch->ch)
		return -EINVAL;
	mutex_lock(&apr_ch->m_lock);
	spin_lock_irqsave(&aprtal.rx_lock, flags);
	apr_ch->func = NULL;
	apr_ch->priv = NULL;
	apr_ch->ch = NULL;
	spin_unlock_irqrestore(&aprtal.rx_lock, flags);
	mutex_unlock(&apr_ch->m_lock);
	return 0;
}

/* ---- finding + adopting the channel (the spike's, bb2droid's checks) ------ */

static int rainier_apr_find(u32 *type)
{
	void __iomem *tbl;
	struct smd_alloc_elm e;
	unsigned size = 0, i, n;

	if (!smem_item(SMEM_CHANNEL_ALLOC_TBL, &tbl, &size)) {
		pr_err("no channel table in shared memory (item %d)\n",
		       SMEM_CHANNEL_ALLOC_TBL);
		return -ENODEV;
	}
	n = min_t(unsigned, size / sizeof(e), SMD_CHANNELS);
	for (i = 0; i < n; i++) {
		memcpy_fromio(&e, tbl + i * sizeof(struct smd_alloc_elm),
			      sizeof(e));
		if (!e.ref_count ||
		    strncmp(e.name, RAINIER_APR_NAME, SMD_MAX_CH_NAME_LEN) ||
		    SMD_CHANNEL_TYPE(e.type) != SMD_APPS_QDSP)
			continue;
		pr_info("channel %s found: entry %u, cid %u, type 0x%08x (edge %u, transfer type %u), ref_count %u\n",
			RAINIER_APR_NAME, i, e.cid, e.type,
			SMD_CHANNEL_TYPE(e.type), SMD_XFER_TYPE(e.type),
			e.ref_count);
		/* smd_is_packet(): transfer type 2 is packet; type 0 is packet
		 * for cid 1 or > 4. */
		if (SMD_XFER_TYPE(e.type) == 1 ||
		    (SMD_XFER_TYPE(e.type) == 0 &&
		     !(e.cid > 4 || e.cid == 1))) {
			pr_err("it is a stream channel, not a packet channel\n");
			return -EPROTO;
		}
		if (e.cid >= SMD_CHANNELS)
			return -EINVAL;
		aprtal.cid = e.cid;
		*type = e.type;
		return 0;
	}
	pr_err("no channel %s on the applications-LPASS edge in the table (%u entries)\n",
	       RAINIER_APR_NAME, n);
	return -ENODEV;
}

/* Locate the half-channels + FIFO halves for cid @cid and verify the channel
 * is OPENED.  The byte/word variant is chosen from the allocated size of the
 * half-channel SMEM item (40 vs 88 bytes) rather than trusting a guess. */
static int rainier_apr_adopt(u32 cid, u32 type)
{
	struct rainier_apr_ch *ch = &aprtal.ch;
	void __iomem *hc, *fifo;
	unsigned size, fifo_size;

	if (!smem_item(SMEM_SMD_BASE_ID + cid, &hc, &size)) {
		pr_err("half-channel item %u: absent\n", SMEM_SMD_BASE_ID + cid);
		return -ENODEV;
	}
	if (size == SMD_SHARED_V2_SZ) {
		ch->recv_off = SMD_CH1_OFF;
		ch->tail_off = SMD_CH_TAIL_OFF;
		ch->head_off = SMD_CH_HEAD_OFF;
		ch->fhead_off = SMD_CH_FHEAD_OFF;
		ch->ftail_off = SMD_CH_FTAIL_OFF;
		ch->fstate_off = SMD_CH_FSTATE_OFF;
		ch->fbri_off = SMD_CH_FBRI_OFF;
		ch->word_access = 0;
	} else if (size == SMD_SHARED_V2_W_SZ) {
		ch->recv_off = SMD_CH1_W_OFF;
		ch->tail_off = SMD_CH_W_TAIL_OFF;
		ch->head_off = SMD_CH_W_HEAD_OFF;
		ch->fhead_off = SMD_CH_W_FHEAD_OFF;
		ch->ftail_off = SMD_CH_W_FTAIL_OFF;
		ch->fstate_off = SMD_CH_W_FSTATE_OFF;
		ch->fbri_off = SMD_CH_W_FBRI_OFF;
		ch->word_access = 1;
	} else {
		pr_err("half-channel item %u: %u bytes - neither %u (byte) nor %u (word)\n",
		       SMEM_SMD_BASE_ID + cid, size, SMD_SHARED_V2_SZ,
		       SMD_SHARED_V2_W_SZ);
		return -EINVAL;
	}
	ch->cid = cid;
	ch->type = type;

	if (!smem_item(SMEM_SMD_FIFO_BASE_ID + cid, &fifo, &fifo_size)) {
		pr_err("FIFO item %u: absent\n", SMEM_SMD_FIFO_BASE_ID + cid);
		return -ENODEV;
	}
	if (fifo_size < 64 || (fifo_size & (fifo_size - 1))) {
		pr_err("FIFO item %u: %u bytes - size not a power of two (or too small)\n",
		       SMEM_SMD_FIFO_BASE_ID + cid, fifo_size);
		return -EINVAL;
	}
	fifo_size /= 2;
	ch->hc = hc;
	ch->send_data = fifo;
	ch->recv_data = fifo + fifo_size;
	ch->fifo_size = fifo_size;
	ch->fifo_mask = fifo_size - 1;

	/* bb2droid's attach-time sanity: every index inside its FIFO. */
	if (readl(hc + ch->head_off) >= fifo_size ||
	    readl(hc + ch->tail_off) >= fifo_size ||
	    readl(hc + ch->recv_off + ch->head_off) >= fifo_size ||
	    readl(hc + ch->recv_off + ch->tail_off) >= fifo_size) {
		pr_err("an index lies outside the FIFO: not adopted, nothing written\n");
		return -EINVAL;
	}
	return 0;
}

/*
 * kexec: the next kernel adopts the channel as this one did from BB10, so it
 * must be left between two packets. Send nothing more, finish the packet that
 * is being read, then stop.
 */
static int rainier_apr_reboot(struct notifier_block *nb, unsigned long code,
			      void *cmd)
{
	unsigned long flags;
	bool attached;
	u32 left = 0;
	int i;

	if (!kexec_in_progress)
		return NOTIFY_DONE;
	for (i = 0; i < 50; i++) {
		spin_lock_irqsave(&aprtal.rx_lock, flags);
		attached = aprtal.attached && !aprtal.broken;
		if (attached)
			rainier_apr_rx();
		left = aprtal.rx_left;
		if (!left) {
			spin_lock(&aprtal.tx_lock);
			aprtal.attached = false;
			spin_unlock(&aprtal.tx_lock);
		}
		spin_unlock_irqrestore(&aprtal.rx_lock, flags);
		if (!left || !attached)
			break;
		msleep(10);
	}
	if (left)
		pr_err("kexec: %u bytes of a packet never came; the next kernel may lose the DSP\n",
		       left);
	else
		rainier_apr_log("left for the next kernel");
	return NOTIFY_DONE;
}

static struct notifier_block rainier_apr_reboot_nb = {
	.notifier_call = rainier_apr_reboot,
	.priority = -10,	/* after everyone who may still talk to the DSP */
};

/* ---- attaching ----------------------------------------------------------------- */

/*
 * Called by rainier_audio_apr.c (rainier.audio=apr), once.  Adopts the
 * channel as BB10 left it, drops what the DSP wrote for QNX, starts the RX
 * pump, and tells APR the DSP is loaded (it was, by BB10: nothing is loaded
 * here).
 */
int __init rainier_apr_attach(void)
{
	struct apr_svc_ch_dev *ch = &rainier_apr_ch_dev;
	unsigned long flags;
	u32 type;
	int rc, dropped;

	mutex_init(&ch->m_lock);
	spin_lock_init(&ch->lock);
	spin_lock_init(&ch->w_lock);
	init_waitqueue_head(&ch->wait);
	init_waitqueue_head(&ch->dest);

	aprtal.smem = ioremap(SMEM_PHYS, SMEM_MAP_SZ);
	if (!aprtal.smem) {
		pr_err("cannot map SMEM (0x%08x, %u B) - aborting\n",
		       SMEM_PHYS, SMEM_MAP_SZ);
		return -ENODEV;
	}
	aprtal.apcs_gcc = ioremap(APCS_GCC_PHYS, SZ_4K);
	if (!aprtal.apcs_gcc) {
		pr_err("cannot map the APCS GCC (0x%08x) - nothing to kick, aborting\n",
		       APCS_GCC_PHYS);
		rc = -ENODEV;
		goto out_unmap;
	}

	rc = rainier_apr_find(&type);
	if (rc)
		goto out_unmap;
	rc = rainier_apr_adopt(aprtal.cid, type);
	if (rc)
		goto out_unmap;
	rainier_apr_log("as found");
	if (!rainier_apr_open()) {
		pr_err("the channel is not OPENED on both sides: not adopted, nothing written\n");
		aprtal.broken = true;
		rc = -ENOTCONN;
		goto out_unmap;
	}

	spin_lock_irqsave(&aprtal.rx_lock, flags);
	aprtal.attached = true;
	aprtal.draining = true;
	dropped = rainier_apr_rx();
	aprtal.draining = false;
	spin_unlock_irqrestore(&aprtal.rx_lock, flags);
	if (aprtal.rx_left)
		pr_info("a packet of %u bytes from the DSP is incomplete; it will be delivered when complete\n",
			aprtal.rx_len);
	if (aprtal.broken) {
		pr_err("the channel broke while draining; not adopted\n");
		aprtal.attached = false;
		rc = -EPROTO;
		goto out_unmap;
	}

	aprtal.pump = kthread_run(rainier_apr_pump, NULL, "rainier-apr-rx");
	if (IS_ERR(aprtal.pump)) {
		rc = PTR_ERR(aprtal.pump);
		pr_err("cannot start the RX pump thread: %d\n", rc);
		aprtal.attached = false;
		aprtal.broken = true;
		goto out_unmap;
	}
	register_reboot_notifier(&rainier_apr_reboot_nb);
	apr_set_q6_state(APR_SUBSYS_LOADED);
	rainier_apr_log("adopted");
	pr_info("adopted: %d stale packet(s) from the DSP dropped; APR may now talk to the DSP's CORE, AFE, ASM and ADM services\n",
		dropped);
	return 0;

out_unmap:
	/* rainier_apr_status() keys on ch.hc - clear it so a failed attach can
	 * never leave it pointing into unmapped SMEM. */
	aprtal.ch.hc = NULL;
	if (aprtal.apcs_gcc) {
		iounmap(aprtal.apcs_gcc);
		aprtal.apcs_gcc = NULL;
	}
	if (aprtal.smem) {
		iounmap(aprtal.smem);
		aprtal.smem = NULL;
	}
	return rc;
}

void rainier_apr_status(const char *when)
{
	unsigned long flags;

	if (!aprtal.ch.hc)
		return;
	spin_lock_irqsave(&aprtal.rx_lock, flags);
	rainier_apr_log(when);
	spin_unlock_irqrestore(&aprtal.rx_lock, flags);
}

MODULE_DESCRIPTION("Rainier Q5 APR transport over the BB10-left-open apr_audio_svc channel (M1.2c-5a-ii)");
MODULE_AUTHOR("Project Rainier");
MODULE_LICENSE("GPL");