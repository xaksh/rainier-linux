/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * rainier_audio_acdb.h - ACDB (Audio Calibration Database) stand-in,
 * M1.2c-5b.
 *
 * The 3.4 clients include <mach/qdsp6v2/audio_acdb.h> and the ACDB driver
 * (arch/arm/mach-msm/qdsp6v2/audio_acdb.c, which bb2droid's patch 0078
 * keeps in the Q20 build) fills it from calibration data loaded at
 * runtime.  This board has no ACDB data and loads none: bb2droid's Q20
 * speaker card - verified on this same MSM8960 DSP - runs with the ACDB
 * tables empty, and the clients skip what an empty table gives them:
 *
 *   - afe_send_cal_block() (q6afe.c):  cal_size <= 0  -> "No AFE cal to
 *     send", nothing is mapped or sent;
 *   - send_adm_cal()/send_adm_cal_block() (q6adm.c):  cal_size == 0 ->
 *     "No ADM cal to send", nothing is mapped or sent;
 *   - adm_open()/adm_multi_ch_copp_open():  get_adm_rx/tx_topology() == 0
 *     -> the COPP open falls back to the topology the caller passes.
 *
 * So the stand-in below reproduces exactly that runtime state: every
 * get_*_cal() zeroes its block (the callers' skip paths then do the
 * rest), and the topology getters return 0.  If a later milestone ever
 * needs real calibration, port audio_acdb.c and feed it the data; until
 * then this is the proven-empty shape, not a missing feature.
 *
 * Shapes and prototypes mirror the 3.4 header (audio_acdb.h) for the
 * three functions the ported clients actually call plus the two topology
 * getters adm_open() calls; the voice/CVP/vocproc getters the 3.4 header
 * also declares belong to q6voice.c, which this board does not build.
 */
#ifndef __RAINIER_AUDIO_ACDB_H_
#define __RAINIER_AUDIO_ACDB_H_

#include <linux/errno.h>
#include <linux/string.h>
#include <linux/types.h>

enum {
	RX_CAL,
	TX_CAL,
	MAX_AUDPROC_TYPES
};

struct acdb_cal_block {
	uint32_t		cal_size;
	uint32_t		cal_kvaddr;
	uint32_t		cal_paddr;
};

/*
 * The callers pass an uninitialized struct and read cal_size/cal_paddr
 * back, so every getter must fill the whole block - zero means "no cal".
 */
static inline void rainier_acdb_no_cal(struct acdb_cal_block *cal_block)
{
	if (cal_block)
		memset(cal_block, 0, sizeof(*cal_block));
}

static inline void get_afe_cal(int32_t path, struct acdb_cal_block *cal_block)
{
	(void)path;
	rainier_acdb_no_cal(cal_block);
}

static inline void get_audproc_cal(int32_t path,
				   struct acdb_cal_block *cal_block)
{
	(void)path;
	rainier_acdb_no_cal(cal_block);
}

static inline void get_audvol_cal(int32_t path,
				  struct acdb_cal_block *cal_block)
{
	(void)path;
	rainier_acdb_no_cal(cal_block);
}

/* Topology ids come from ACDB too; 0 sends adm_open() to the topology
 * parameter the caller passes (the M1.2c-5b proof passes 0). */
static inline uint32_t get_adm_rx_topology(void)
{
	return 0;
}

static inline uint32_t get_adm_tx_topology(void)
{
	return 0;
}

/* rtac.c's voice bookkeeping reads these; 0 = "no voice topology" (this
 * board builds no voice path - q6voice.c is not here, as on bb2droid's
 * Q20, whose patch 0075 answers the voice calls with -EPERM). */
static inline uint32_t get_voice_rx_topology(void)
{
	return 0;
}

static inline uint32_t get_voice_tx_topology(void)
{
	return 0;
}

/* q6asm_open_read() falls back to DEFAULT_POPP_TOPOLOGY when this is 0. */
static inline uint32_t get_asm_topology(void)
{
	return 0;
}

struct hw_delay_entry {
	uint32_t		sample_rate;
	uint32_t		delay_usec;
};

/* The real get_hw_delay() returns -EINVAL when the ACDB holds no delay
 * entries (num_entries == 0) - the state this board is always in; the
 * caller (afe_send_hw_delay) then skips the hw-delay command. */
static inline int get_hw_delay(int32_t path, struct hw_delay_entry *delay_info)
{
	(void)path;
	(void)delay_info;
	return -EINVAL;
}

#endif /* __RAINIER_AUDIO_ACDB_H_ */