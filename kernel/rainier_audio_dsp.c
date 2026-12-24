// SPDX-License-Identifier: GPL-2.0-only
/*
 * rainier_audio_dsp - M1.2c-3 DSP-adoption spike (internal audio).
 *
 * Goal (docs/AUDIO-ROADMAP.md §4, M1.2c-3): prove the Q5's BB10 left the Q6
 * audio DSP reachable after the RAM-only handoff, and that the 3.4->7.3.8
 * backport is tractable, before any codec-driver investment.  The spike
 * adopts the shared-memory SMD channel "apr_audio_svc" that BB10's audio
 * stack left OPENED on both sides, asks the DSP's CORE service for its
 * version, and prints the answer - nothing else.
 *
 * "Adopt, don't load" (the bb2droid Q20 insight): BB10 loads the Q6 audio DSP
 * and leaves it running through the handoff with the apr_audio_svc channel
 * open.  This driver therefore never loads/restarts/stops the DSP image,
 * never writes the applications-processor SMSM state word (which the modem
 * watches), and never touches the modem.  It only:
 *   - reads the SMEM heap (shared RAM at 0x80000000) to find the channel,
 *   - moves APR packets over the channel's SMD FIFO halves (the version query
 *     is re-sent and re-kicked across a retry window - Boot #54),
 *   - kicks the LPASS via the APCS GCC IPC register (bit 15 at physical
 *     0x02011008), the same trigger the MSM SMD driver uses for its A2Q6
 *     SMD interrupt,
 *   - polls the RX FIFO for the reply (no IRQ is taken, so the spike does not
 *     depend on resolving INT_ADSP_A11 / SPI 90 on the mainline GIC).
 *
 * PROVENANCE / EVIDENCE - read this before trusting any offset:
 *   The bb2droid checkout that carried the proven transport (patch 0074,
 *   apr_tal_q20.c, 545 lines) was LOST (the artifacts/upstream/bb2droid
 *   working copy was deleted; the surviving WSL snapshot predates the audio
 *   patch series - its docs/status.md reads "Speaker, earpiece, microphone:
 *   not working ... No codec driver").  This driver is therefore a
 *   RECONSTRUCTION, agreed with the operator 2026-12-16, not a port.  The
 *   protocol layer is taken from verified msm8x60 sources restored under
 *   artifacts/upstream/lineage-base/ (gitignored): apr.h, smd_private.h,
 *   smd.c, q6core.h, mach/msm_iomap.h, mach/msm_smsm.h.  Struct layouts,
 *   SMEM item ids, the heap-TOC offset, the APCS kick and the APR version
 *   query were each read out of those files.  The channel-name string
 *   "apr_audio_svc" and the "BB10 leaves it OPENED" behaviour rest on the
 *   (lost) bb2droid analysis and are tagged HYPOTHESIS - the first boot of
 *   this spike is what verifies them on the Q5.
 *
 * The whole channel-allocation table is dumped on every run, so a wrong
 * channel name or an unexpected layout is visible in dmesg rather than
 * silently failing.  On any framing doubt the driver stops permanently
 * (safety invariant carried from bb2droid).  The half-channel byte/word
 * variant is decided at run time from the allocated size of the SMEM item
 * (40 vs 88 bytes), not from a guess.  Enable with the boot option
 * rainier.audio=dsp and read the result from dmesg (probe runs at
 * late_initcall).
 *
 * Register/struct sources:
 *   SMEM at 0x80000000 (2 MiB)               - device-verified on this handset
 *                                              (docs/q5-root-findings.md RAM map:
 *                                              "smem (modem shared)
 *                                              0x80000000-0x801FFFFF").  NOT QCT's
 *                                              0xFA300000 from msm_iomap.h: that whole
 *                                              0xFAxxxxxx block is plain DDR inside the
 *                                              second RAM bank on this board, so ioremap()
 *                                              refuses it with device attributes.
 *   APCS GCC + 0x8 A2Q6 SMD kick             - RESOLVED 2026-12-18.  The Q6 SMD kick is
 *                                              BIT(15) -> MSM_APCS_GCC_BASE + 0x8: smd.c's
 *                                              notify_dsp_smd() writes out_bit_pos to
 *                                              out_base + out_offset, and devices-8960.c's
 *                                              smd_config_list sets SMD_Q6's to
 *                                              MSM_APCS_GCC_BASE / 0x8 / BIT(15) - the
 *                                              generic CONFIG_ARCH_MSM8X60 MSM_GCC_BASE
 *                                              macro is a fallback never taken on 8960.
 *                                              Physical base MSM8960_APCS_GCC_PHYS =
 *                                              0x02011000 (msm_iomap-8960.h) = the mainline
 *                                              l2cc (qcom,kpss-gcc-msm8960) node; bb2droid's
 *                                              Q20-verified apr_tal_q20.c kicks the same
 *                                              bit.  Boot #50's "0xFA006000 wrong" was the
 *                                              downstream virtual IOMEM address, not physical.
 *   Struct/protocol sources below are all VERIFIED against the restored lineage-base:
 *   SMEM items: CHANNEL_ALLOC_TBL 13, SMD_BASE_ID 14, SMD_FIFO_BASE_ID 338
 *                                             - mach/msm_smsm.h enum (counted)
 *   heap TOC at SMEM offset 208, 512 entries  - smd_private.h smem_shared
 *   smd_alloc_elm / smd_half_channel[_word_access] / smem_heap_entry
 *                                             - smd_private.h, smd.c
 *   apr_hdr / APR_HDR_FIELD / service ids     - qdsp6v2/apr.h
 *   ADSP_GET_VERSION[_RSP] / adsp_get_version - qdsp6v2/q6core.h
 *   SMD packet: 20-byte header, hdr[0]=payload len
 *                                             - smd.c smd_packet_write
 */

#define pr_fmt(fmt) "rainier-audio-dsp: " fmt

#include <linux/build_bug.h>
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/printk.h>
#include <linux/sizes.h>
#include <linux/string.h>

/* ---- physical blocks ----------------------------------------------------- */

/* Q5's SMEM is at 0x80000000-0x801FFFFF (2 MiB), NOT the 0xFA300000 in QCT's
 * msm_iomap.h.  0x80000000 is device-verified for this handset by
 * docs/q5-root-findings.md (QNX asinfo, 2026-12-08: "smem (modem shared)
 * 0x80000000-0x801FFFFF 2 MiB reserved", matching bb2droid's Q20 map) and sits
 * BELOW the 0x90000000 RAM bank, so ioremap() accepts it.  QCT's 0xFA300000 is
 * inside Q5's second RAM bank (0xC0000000-0xFFFFFFFF, real DDR per the same
 * asinfo); ioremap() refuses RAM-region addresses with device attributes (WARN
 * at arch/arm/mm/ioremap.c:285) - exactly what killed Boot #50's first run. */
#define SMEM_PHYS	0x80000000
#define SMEM_MAP_SZ	SZ_2M

/* A2Q6 SMD kick: BIT(15) -> APCS GCC + 0x8.  RESOLVED 2026-12-18 - see the
 * physical-block note above.  smd.c notify_dsp_smd() writes out_bit_pos to
 * out_base + out_offset; devices-8960.c smd_config_list sets those for SMD_Q6
 * to MSM_APCS_GCC_BASE / 0x8 / BIT(15) (the generic CONFIG_ARCH_MSM8X60
 * MSM_GCC_BASE macro is a fallback never taken on 8960).  The physical base is
 * MSM8960_APCS_GCC_PHYS = 0x02011000 (msm_iomap-8960.h) - the same address as
 * the mainline l2cc (qcom,kpss-gcc-msm8960) node - and bb2droid's Q20-verified
 * apr_tal_q20.c (patch 0074) kicks the same register. */
#define APCS_GCC_PHYS	0x02011000
#define APCS_GCC_IPC_OFF	0x8
#define APCS_A2Q6_SMD_BIT	BIT(15)

/* ---- SMEM item ids (mach/msm_smsm.h positional enum, counted) ------------ */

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
#define SMD_CHANNELS		64
#define SMD_HEADER_SIZE		20
#define SMD_SS_OPENED		0x00000002
#define SMD_SS_FLUSHING		0x00000003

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
 * allocated size of its SMEM item (40 vs 88 bytes) - see adopt_channel(). */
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
 * and clears fHEAD on the recv half (smd.c:1195, :1300) - the DSP-side handler
 * is the mirror image, so a packet written without fHEAD is invisible to it
 * even after a kick (Boot #54: packet sent, kick raised, no reply). */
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

/* ---- APR / q6core structures (qdsp6v2/apr.h, qdsp6v2/q6core.h) ----------- */

struct apr_hdr {
	u16 hdr_field;
	u16 pkt_size;
	u8 src_svc;
	u8 src_domain;
	u16 src_port;
	u8 dest_svc;
	u8 dest_domain;
	u16 dest_port;
	u32 token;
	u32 opcode;
};

#define APR_HDR_SIZE		20
#define APR_HDR_LEN(h)		((h) / 4)
#define APR_PKT_SIZE(h, p)	((h) + (p))
#define APR_HDR_FIELD(msg_type, hdr_len, ver) \
	(((msg_type) & 0x3) << 8 | ((hdr_len) & 0xF) << 4 | ((ver) & 0xF))
#define APR_PKT_VER		0x0
#define APR_MSG_TYPE_EVENT	0x0
#define APR_DOMAIN_ADSP		0x4
#define APR_DOMAIN_APPS		0x5
#define APR_SVC_ADSP_CORE	0x3

#define ADSP_GET_VERSION	0x00011152
#define ADSP_GET_VERSION_RSP	0x00011153
#define ADSP_SVC_INFO_MAX	64	/* sanity bound on the reported svc_cnt */

/* Boot #54: one send + one kick at 0.589 s drew no reply, and the LPASS
 * clocks only came up at 4.72 s (rainier-slim-ctrl probes later).  The query
 * is re-sent and re-kicked across a window that spans that bring-up. */
#define RAINIER_APR_VERSION_TRIES	20
#define RAINIER_APR_VERSION_WAIT_MS	500

struct adsp_get_version {
	u32 build_id;
	u32 svc_cnt;
};

struct adsp_service_info {
	u32 svc_id;
	u32 svc_ver;
};

/* ---- build-time layout checks (Boot #42 lesson: pin it at build time) ----
 * static_assert (not BUILD_BUG_ON) because these sit at file scope; note the
 * inverted polarity - it fails when the expression is FALSE. */

static_assert(sizeof(struct apr_hdr) == 20,
	      "apr_hdr must stay 20 bytes (qdsp6v2/apr.h)");
static_assert(sizeof(struct smd_half_channel) == 20,
	      "smd_half_channel must stay 20 bytes (smd_private.h)");
static_assert(sizeof(struct smd_half_channel_word_access) == 44,
	      "smd_half_channel_word_access must stay 44 bytes (smd_private.h)");
static_assert(sizeof(struct smd_alloc_elm) == 32,
	      "smd_alloc_elm must stay 32 bytes (smd_private.h)");
static_assert(sizeof(struct smem_heap_entry) == 16,
	      "smem_heap_entry must stay 16 bytes (smd_private.h)");
static_assert(sizeof(struct adsp_get_version) == 8,
	      "adsp_get_version must stay 8 bytes (qdsp6v2/q6core.h)");
static_assert(sizeof(struct adsp_service_info) == 8,
	      "adsp_service_info must stay 8 bytes (qdsp6v2/q6core.h)");

/* ---- module state -------------------------------------------------------- */

static bool audio_dsp;
static void __iomem *smem;
static void __iomem *apcs_gcc;

/* The adopted channel's run-time layout.  send half-channel (ch0) is at
 * hc+0; recv half-channel (ch1) at hc+recv_off.  tail/head offsets depend on
 * the byte/word variant captured at adoption time. */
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
	allocated = readl(smem + toc);
	offset = readl(smem + toc + 4);
	sz = readl(smem + toc + 8);
	reserved = readl(smem + toc + 12);
	if (!allocated)
		return false;
	if (reserved & BASE_ADDR_MASK)
		return false;	/* aux smem base - not handled by the spike */
	*va = smem + offset;
	*size = sz;
	return true;
}

/* ---- FIFO ring helpers (head/tail are byte indices masked by fifo_mask) --- */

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

/* ---- half-channel flags and the kick (bb2droid apr_tal_q20.c fidelity) ---- */

/* The A2Q6 SMD kick - smd.c's notify_dsp_smd().  bb2droid raises it after
 * every write and after every read (unless the DSP set fBLOCKREADINTR). */
static void apr_kick(void)
{
	if (apcs_gcc) {
		mb();
		writel(APCS_A2Q6_SMD_BIT, apcs_gcc + APCS_GCC_IPC_OFF);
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

/* Full channel state in one line - /dev/mem cannot reach SMEM on this kernel
 * (0x80000000 is outside the RAM banks, STRICT_DEVMEM refuses it), so the
 * diagnostics have to live in dmesg. */
static void log_ch_state(const struct rainier_apr_ch *ch, const char *when)
{
	pr_info("%s: ch0 st %u hd %u tl %u fHEAD %u fTAIL %u fSTATE %u fBRI %u | ch1 st %u hd %u tl %u fHEAD %u fTAIL %u fSTATE %u fBRI %u\n",
		when,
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
		ch_getflag(ch, 1, ch->fbri_off));
}

/* ---- channel scan -------------------------------------------------------- */

/* Dump every allocated channel so a wrong name or layout is diagnosable. */
static void log_channel_table(void)
{
	void __iomem *tbl;
	unsigned size;
	int n;

	if (!smem_item(SMEM_CHANNEL_ALLOC_TBL, &tbl, &size)) {
		pr_info("scan: the channel-allocation table (SMEM item %d) is not allocated\n",
			SMEM_CHANNEL_ALLOC_TBL);
		return;
	}
	pr_info("scan: channel table at SMEM item %d, %u bytes (%u entries)\n",
		SMEM_CHANNEL_ALLOC_TBL, size, size / sizeof(struct smd_alloc_elm));
	for (n = 0; n < SMD_CHANNELS; n++) {
		struct smd_alloc_elm e;

		if ((unsigned)n * sizeof(struct smd_alloc_elm) >= size)
			break;
		memcpy_fromio(&e, tbl + n * sizeof(struct smd_alloc_elm),
			      sizeof(struct smd_alloc_elm));
		e.name[SMD_MAX_CH_NAME_LEN - 1] = 0;
		if (!e.name[0])
			continue;
		pr_info("scan: ch[%d] cid=%u type=0x%03x ref=%u name='%s'\n",
			n, e.cid, e.type, e.ref_count, e.name);
	}
}

/* Find the apr_audio_svc channel; returns its allocation-table slot or
 * -ENOENT.  The name is matched exactly - the table dump shows every channel,
 * so a near-miss is still diagnosable. */
static int find_apr_channel(void)
{
	void __iomem *tbl;
	unsigned size;
	int n;

	if (!smem_item(SMEM_CHANNEL_ALLOC_TBL, &tbl, &size))
		return -ENOENT;
	for (n = 0; n < SMD_CHANNELS; n++) {
		char name[SMD_MAX_CH_NAME_LEN];

		if ((unsigned)n * sizeof(struct smd_alloc_elm) >= size)
			break;
		memcpy_fromio(name, tbl + n * sizeof(struct smd_alloc_elm),
			      SMD_MAX_CH_NAME_LEN);
		name[SMD_MAX_CH_NAME_LEN - 1] = 0;
		if (!strcmp(name, "apr_audio_svc"))
			return n;
	}
	return -ENOENT;
}

/* ---- channel adoption ---------------------------------------------------- */

/* Locate the half-channels + FIFO halves for allocation-table slot @slot and
 * verify the channel is OPENED.  The byte/word variant is chosen from the
 * allocated size of the half-channel SMEM item (40 vs 88 bytes) rather than
 * trusting an is_word_access_ch() guess. */
static int adopt_channel(int slot, struct rainier_apr_ch *ch)
{
	struct smd_alloc_elm e;
	void __iomem *tbl, *hc, *fifo;
	unsigned size, fifo_size;
	u32 state_send, state_recv;

	if (!smem_item(SMEM_CHANNEL_ALLOC_TBL, &tbl, &size))
		return -ENOENT;
	memcpy_fromio(&e, tbl + slot * sizeof(struct smd_alloc_elm),
		      sizeof(struct smd_alloc_elm));
	ch->cid = e.cid;
	ch->type = e.type;

	if (!smem_item(SMEM_SMD_BASE_ID + ch->cid, &hc, &size)) {
		pr_err("adopt: the half-channel item (SMEM %d) for cid %u is not allocated\n",
		       SMEM_SMD_BASE_ID + ch->cid, ch->cid);
		return -ENOENT;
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
		pr_err("adopt: half-channel item is %u bytes - neither %u (byte) nor %u (word); stopping\n",
		       size, SMD_SHARED_V2_SZ, SMD_SHARED_V2_W_SZ);
		return -EINVAL;
	}

	/* ch_is_open() in smd.c: send OPENED, recv OPENED or FLUSHING. */
	state_send = readl(hc);		/* ch0.state @ +0 */
	state_recv = readl(hc + ch->recv_off);	/* ch1.state @ +recv_off */
	pr_info("adopt: cid %u type 0x%03x, half-channel item %u B (%s access), send.state=%u recv.state=%u (OPENED=%u FLUSHING=%u)\n",
		ch->cid, ch->type, size,
		ch->tail_off == SMD_CH_W_TAIL_OFF ? "word" : "byte",
		state_send, state_recv, SMD_SS_OPENED, SMD_SS_FLUSHING);
	if (state_send != SMD_SS_OPENED ||
	    (state_recv != SMD_SS_OPENED && state_recv != SMD_SS_FLUSHING)) {
		pr_err("adopt: the channel is not OPENED on both sides - BB10 may not have left it open; stopping\n");
		return -EINVAL;
	}

	if (!smem_item(SMEM_SMD_FIFO_BASE_ID + ch->cid, &fifo, &fifo_size)) {
		pr_err("adopt: the FIFO item (SMEM %d) for cid %u is not allocated\n",
		       SMEM_SMD_FIFO_BASE_ID + ch->cid, ch->cid);
		return -ENOENT;
	}
	if (fifo_size & (fifo_size - 1)) {
		pr_err("adopt: FIFO size %u is not a power of two; stopping\n", fifo_size);
		return -EINVAL;
	}
	fifo_size /= 2;
	ch->hc = hc;
	ch->send_data = fifo;
	ch->recv_data = fifo + fifo_size;
	ch->fifo_size = fifo_size;
	ch->fifo_mask = fifo_size - 1;

	pr_info("adopt: cid %u adopted - TX FIFO %u B at smem+0x%lx, RX FIFO %u B at smem+0x%lx\n",
		ch->cid, fifo_size, (unsigned long)(fifo - smem),
		fifo_size, (unsigned long)(ch->recv_data - smem));
	return 0;
}

/* ---- RX: drop stale packets, then poll for one APR packet ---------------- */

/* Drop packets BB10/QNX left in the RX FIFO so the version reply is not
 * confused with stale data.  Stops on framing doubt (safety invariant). */
static int discard_stale(struct rainier_apr_ch *ch)
{
	unsigned dropped = 0;

	for (;;) {
		u32 head = readl(ch->hc + ch->recv_off + ch->head_off);
		u32 tail = readl(ch->hc + ch->recv_off + ch->tail_off);
		u32 hdr[5];
		u32 payload;
		unsigned unread = (head - tail) & ch->fifo_mask;

		if (unread < SMD_HEADER_SIZE)
			break;
		ring_read(ch->recv_data, ch->fifo_size, tail, hdr,
			  SMD_HEADER_SIZE);
		payload = hdr[0];
		if (payload > ch->fifo_size) {
			pr_err("stale: SMD payload %u exceeds the FIFO (%u) - framing doubt, stopping the discard\n",
			       payload, ch->fifo_size);
			return -EIO;
		}
		if (unread < SMD_HEADER_SIZE + payload)
			break;	/* a partial packet at the tail - leave it */
		wmb();
		writel((tail + SMD_HEADER_SIZE + payload) & ch->fifo_mask,
		       ch->hc + ch->recv_off + ch->tail_off);
		dropped++;
	}
	if (dropped)
		pr_info("stale: dropped %u packet(s) BB10 left in the RX FIFO\n",
			dropped);
	else
		pr_info("stale: the RX FIFO was empty\n");
	return 0;
}

/* Send one APR packet: wrap it in an SMD packet (20-byte header, hdr[0] =
 * payload length), write it to the TX FIFO, advance the send head, then kick
 * the LPASS with the A2Q6 SMD trigger. */
static int apr_send(struct rainier_apr_ch *ch, const void *pkt, unsigned len)
{
	u32 hdr[5];
	u32 head, tail, free;

	head = readl(ch->hc + ch->head_off);	/* send (ch0) head */
	tail = readl(ch->hc + ch->tail_off);	/* send (ch0) tail */
	if (head >= ch->fifo_size || tail >= ch->fifo_size) {
		pr_err("tx: head %u or tail %u lies outside the %u B FIFO - indices damaged, stopping\n",
		       head, tail, ch->fifo_size);
		return -EINVAL;
	}
	free = ch->fifo_mask - ((head - tail) & ch->fifo_mask);
	if (free < len + SMD_HEADER_SIZE) {
		pr_err("tx: the TX FIFO has %u B free, need %u; stopping\n",
		       free, len + SMD_HEADER_SIZE);
		return -ENOSPC;
	}

	hdr[0] = len;
	hdr[1] = hdr[2] = hdr[3] = hdr[4] = 0;
	ring_write(ch->send_data, ch->fifo_size, head, hdr, SMD_HEADER_SIZE);
	ring_write(ch->send_data, ch->fifo_size,
		   (head + SMD_HEADER_SIZE) & ch->fifo_mask, pkt, len);
	wmb();
	/* One head update for header and data: the DSP sees whole packets only. */
	writel((head + SMD_HEADER_SIZE + len) & ch->fifo_mask,
	       ch->hc + ch->head_off);
	wmb();
	/* fHEAD on the send half, exactly as smd.c's ch_write_done() does it:
	 * the reader side checks and clears fHEAD before reading, so without
	 * this flag the DSP-side handler skips the FIFO even after a kick -
	 * Boot #54 sent the packet and raised the kick and heard nothing. */
	ch_setflag(ch, 0, ch->fhead_off, 1);
	/* Kick the LPASS so the DSP notices the TX FIFO moved - the same
	 * A2Q6 SMD trigger the MSM SMD driver raises (smd.c notify_dsp_smd). */
	apr_kick();
	return 0;
}

/* Poll up to timeout_ms for one complete SMD packet on the RX FIFO and copy
 * its payload (the APR packet) into buf.  Returns the payload length,
 * -EAGAIN on timeout, -EIO on framing doubt. */
static int apr_recv_poll(struct rainier_apr_ch *ch, void *buf, unsigned buf_sz,
			 unsigned timeout_ms)
{
	unsigned elapsed = 0;

	while (elapsed <= timeout_ms) {
		u32 head = readl(ch->hc + ch->recv_off + ch->head_off);
		u32 tail = readl(ch->hc + ch->recv_off + ch->tail_off);
		u32 hdr[5];
		u32 payload;
		unsigned unread = (head - tail) & ch->fifo_mask;

		if (unread >= SMD_HEADER_SIZE) {
			/* What handle_smd_irq() does with the DSP half's flags
			 * of an open channel before reading it. */
			if (ch_getflag(ch, 1, ch->fhead_off))
				ch_setflag(ch, 1, ch->fhead_off, 0);
			if (ch_getflag(ch, 1, ch->ftail_off))
				ch_setflag(ch, 1, ch->ftail_off, 0);
			if (ch_getflag(ch, 1, ch->fstate_off))
				ch_setflag(ch, 1, ch->fstate_off, 0);
			ring_read(ch->recv_data, ch->fifo_size, tail, hdr,
				  SMD_HEADER_SIZE);
			payload = hdr[0];
			if (payload > buf_sz) {
				pr_err("rx: SMD payload %u exceeds the buffer (%u) - framing doubt, stopping\n",
				       payload, buf_sz);
				return -EIO;
			}
			if (unread >= SMD_HEADER_SIZE + payload) {
				ring_read(ch->recv_data, ch->fifo_size,
					  (tail + SMD_HEADER_SIZE) & ch->fifo_mask,
					  buf, payload);
				rmb();
				writel((tail + SMD_HEADER_SIZE + payload) &
				       ch->fifo_mask,
				       ch->hc + ch->recv_off + ch->tail_off);
				wmb();
				/* Tell the DSP its data was consumed, then kick
				 * unless it asked for blocking-read-interrupt
				 * mode - bb2droid's q20_apr_rx_take() and
				 * q20_apr_rx() write exactly these fields. */
				ch_setflag(ch, 0, ch->ftail_off, 1);
				if (!ch_getflag(ch, 1, ch->fbri_off))
					apr_kick();
				return payload;
			}
		}
		msleep(10);
		elapsed += 10;
	}
	return -EAGAIN;
}

/* ---- the version query --------------------------------------------------- */

static int dsp_get_version(struct rainier_apr_ch *ch)
{
	struct apr_hdr req;		/* stack-allocated => properly aligned */
	u32 rsp_buf[512 / 4];		/* 4-byte aligned for the APR/q6 parses */
	u8 *rsp = (u8 *)rsp_buf;
	struct apr_hdr *h;
	struct adsp_get_version *v;
	struct adsp_service_info *si;
	u32 build_id, svc_cnt;
	unsigned i;
	int rsp_len = -EAGAIN, rc, attempt;

	memset(&req, 0, sizeof(req));
	req.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_EVENT,
				      APR_HDR_LEN(APR_HDR_SIZE), APR_PKT_VER);
	req.pkt_size = APR_PKT_SIZE(APR_HDR_SIZE, 0);
	req.src_svc = APR_SVC_ADSP_CORE;
	req.src_domain = APR_DOMAIN_APPS;
	req.src_port = 0;
	req.dest_svc = APR_SVC_ADSP_CORE;
	req.dest_domain = APR_DOMAIN_ADSP;
	req.dest_port = 0;
	req.token = 0;
	req.opcode = ADSP_GET_VERSION;

	for (attempt = 1; attempt <= RAINIER_APR_VERSION_TRIES; attempt++) {
		if (attempt == 1)
			log_ch_state(ch, "version: state before the first send");
		pr_info("version: send %u/%u: ADSP_GET_VERSION (0x%05x) to the CORE service (svc %d) over cid %u\n",
			attempt, RAINIER_APR_VERSION_TRIES, ADSP_GET_VERSION,
			APR_SVC_ADSP_CORE, ch->cid);
		rc = apr_send(ch, &req, sizeof(req));
		if (rc)
			return rc;
		rsp_len = apr_recv_poll(ch, rsp, sizeof(rsp_buf),
					RAINIER_APR_VERSION_WAIT_MS);
		if (rsp_len > 0)
			break;
		if (rsp_len < 0)
			return rsp_len;	/* framing doubt - stop */
	}
	if (rsp_len <= 0) {
		log_ch_state(ch, "version: state after the last attempt");
		pr_err("version: no reply in %u attempts x %u ms - the DSP did not answer (is it really running?)\n",
		       RAINIER_APR_VERSION_TRIES, RAINIER_APR_VERSION_WAIT_MS);
		return -ETIMEDOUT;
	}
	if (rsp_len < APR_HDR_SIZE + (int)sizeof(struct adsp_get_version)) {
		pr_err("version: reply is %d bytes - too short for an APR header + adsp_get_version; stopping\n",
		       rsp_len);
		return -EIO;
	}

	h = (struct apr_hdr *)rsp;
	if (h->pkt_size != rsp_len) {
		pr_err("version: APR pkt_size %u != received %d - framing doubt, stopping\n",
		       h->pkt_size, rsp_len);
		return -EIO;
	}
	if (h->opcode != ADSP_GET_VERSION_RSP) {
		pr_info("version: the CORE service answered opcode 0x%08x, not ADSP_GET_VERSION_RSP (0x%05x)\n",
			h->opcode, ADSP_GET_VERSION_RSP);
		return -EINVAL;
	}

	v = (struct adsp_get_version *)(rsp + APR_HDR_SIZE);
	build_id = v->build_id;
	svc_cnt = v->svc_cnt;
	pr_info("version: DSP build_id 0x%08x, %u service(s)\n",
		build_id, svc_cnt);
	if (svc_cnt > ADSP_SVC_INFO_MAX ||
	    rsp_len < APR_HDR_SIZE + (int)sizeof(struct adsp_get_version) +
		      (int)svc_cnt * (int)sizeof(struct adsp_service_info)) {
		pr_info("version: svc_cnt %u is implausible for a %d-byte reply - not dumping the service table\n",
			svc_cnt, rsp_len);
		return 0;
	}
	si = (struct adsp_service_info *)(rsp + APR_HDR_SIZE +
					  sizeof(struct adsp_get_version));
	for (i = 0; i < svc_cnt; i++)
		pr_info("version:   svc[%u] id=%u ver=%u.%u\n", i,
			si[i].svc_id, (si[i].svc_ver >> 16) & 0xffff,
			si[i].svc_ver & 0xffff);
	return 0;
}

/* ---- probe orchestration ------------------------------------------------- */

static int __init rainier_audio_dsp_probe(void)
{
	struct rainier_apr_ch ch;
	int slot, rc;

	memset(&ch, 0, sizeof(ch));

	log_channel_table();

	slot = find_apr_channel();
	if (slot < 0) {
		pr_err("find: no 'apr_audio_svc' channel in the allocation table - BB10 did not leave the audio DSP channel open (see the table dump above); internal audio is blocked\n");
		return 0;
	}
	pr_info("find: 'apr_audio_svc' is allocation-table slot %d\n", slot);

	rc = adopt_channel(slot, &ch);
	if (rc) {
		pr_err("adopt: failed %d - stopping (the spike never writes SMSM and never touches the DSP image)\n", rc);
		return 0;
	}

	/* Reaching here means the apr_audio_svc channel was found in SMEM,
	 * adopted, and verified OPENED on both sides - the core M1.2c-3
	 * hypothesis (that BB10 left the Q6 audio DSP channel reachable from
	 * mainline) is proven, regardless of the version query. */
	if (!apcs_gcc) {
		pr_info("M1.2c-3 spike: the apr_audio_svc channel is OPENED and reachable from mainline - the Q6 audio DSP channel BB10 left open is adoptable.  The APCS GCC could not be mapped, so there is nothing to kick and the APR version query stays gated.\n");
		return 0;
	}

	rc = discard_stale(&ch);
	if (rc) {
		pr_err("stale: %d - stopping before the version query\n", rc);
		return 0;
	}

	rc = dsp_get_version(&ch);
	if (rc) {
		pr_err("version: query failed %d\n", rc);
		return 0;
	}

	pr_info("M1.2c-3 spike: the Q6 audio DSP answered over the adopted apr_audio_svc channel - the BB10-left-open DSP is reachable from mainline\n");
	return 0;
}

static int __init rainier_audio_dsp_init(void)
{
	if (!audio_dsp)
		return 0;

	smem = ioremap(SMEM_PHYS, SMEM_MAP_SZ);
	if (!smem) {
		pr_err("cannot map SMEM (0x%08x, %u B) - aborting\n",
		       SMEM_PHYS, SMEM_MAP_SZ);
		return 0;
	}
	/* The A2Q6 SMD kick base (APCS GCC), resolved 2026-12-18 - see the
	 * physical-block note.  Mapping it ungates the kick in apr_send() and
	 * the APR version query in probe(); a mapping failure falls back to the
	 * SMEM-only channel diagnostics. */
	apcs_gcc = ioremap(APCS_GCC_PHYS, SZ_4K);
	if (!apcs_gcc)
		pr_err("cannot map the APCS GCC (0x%08x) - the version query stays gated\n",
		       APCS_GCC_PHYS);

	rainier_audio_dsp_probe();
	return 0;
}

late_initcall(rainier_audio_dsp_init);

static int __init rainier_audio_dsp_setup(char *p)
{
	if (!strcmp(p, "dsp")) {
		audio_dsp = true;
		return 1;
	}
	/* Not this driver's value (e.g. "state" belongs to rainier_audio_state.c).
	 * Return 0 so obsolete_checksetup() keeps iterating - returning 1 here
	 * would starve every other rainier.audio= handler (Boot #47 pitfall). */
	return 0;
}
__setup("rainier.audio=", rainier_audio_dsp_setup);

static void __exit rainier_audio_dsp_exit(void)
{
	if (apcs_gcc)
		iounmap(apcs_gcc);
	if (smem)
		iounmap(smem);
}

module_exit(rainier_audio_dsp_exit);

MODULE_DESCRIPTION("Rainier Q6 audio-DSP adoption spike (M1.2c-3, apr_audio_svc)");
MODULE_AUTHOR("Project Rainier");
MODULE_LICENSE("GPL");