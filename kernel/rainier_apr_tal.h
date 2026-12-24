/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * rainier_apr_tal.h - APR transport interface (M1.2c-5a-ii).
 *
 * Port of the 3.4 arch/arm/mach-msm/include/mach/qdsp6v2/apr_tal.h
 * (restored under artifacts/upstream/lineage-base/qdsp6v2/, gitignored),
 * with two changes:
 *   - struct apr_svc_ch_dev.ch is void * here, not struct smd_channel *:
 *     this board has no smd.c channel (smd.c is never set up - it would
 *     write the applications SMSM state word the modem watches), the
 *     pointer only marks the client handle as open, exactly as bb2droid's
 *     apr_tal_q20.c used it ("not an smd.c channel: only marks it open").
 *   - APR_OPEN_TIMEOUT_MS is gone: the 3.4 apr_tal.c spent it on the SMD
 *     open handshake; the adopted channel is already OPENED on both sides,
 *     so there is nothing to handshake.
 *
 * The transport itself (rainier_apr_tal.c) adopts the shared-memory SMD
 * channel "apr_audio_svc" that BB10 left open to the Q6 audio DSP and
 * implements apr_tal_open/write/close over it - bb2droid's Q20-verified
 * apr_tal_q20.c (patch 0074) for this board, with the Q5-verified mechanics
 * of the M1.2c-3 spike (rainier_audio_dsp.c, Boot #51/#54/#55).
 */
#ifndef __RAINIER_APR_TAL_H_
#define __RAINIER_APR_TAL_H_

#include <linux/kernel.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/types.h>
#include <linux/wait.h>

/* APR Client IDs */
#define APR_CLIENT_AUDIO	0x0
#define APR_CLIENT_VOICE	0x1
#define APR_CLIENT_MAX		0x2

#define APR_DL_SMD		0
#define APR_DL_MAX		1

#define APR_DEST_MODEM		0
#define APR_DEST_QDSP6		1
#define APR_DEST_MAX		2

#define APR_MAX_BUF		8192

typedef void (*apr_svc_cb_fn)(void *buf, int len, void *priv);

struct apr_svc_ch_dev {
	void			*ch;	/* marks the handle open (see above) */
	spinlock_t		lock;
	spinlock_t		w_lock;
	struct mutex		m_lock;
	apr_svc_cb_fn		func;
	char			data[APR_MAX_BUF];
	wait_queue_head_t	wait;
	void			*priv;
	uint32_t		smd_state;
	wait_queue_head_t	dest;
	uint32_t		dest_state;
};

struct apr_svc_ch_dev *apr_tal_open(uint32_t svc, uint32_t dest,
				uint32_t dl, apr_svc_cb_fn func, void *priv);
int apr_tal_write(struct apr_svc_ch_dev *apr_ch, void *data, int len);
int apr_tal_close(struct apr_svc_ch_dev *apr_ch);

/*
 * rainier_apr_tal.c lifecycle (the bb2droid q20_apr_attach/q20_apr_status
 * pair): adopt the channel BB10 left open, drop the packets the DSP wrote
 * for QNX, start the RX pump and mark the DSP loaded; and log the full
 * channel state + packet counters.  Nothing is touched until attach.
 */
int rainier_apr_attach(void);
void rainier_apr_status(const char *when);

#endif /* __RAINIER_APR_TAL_H_ */