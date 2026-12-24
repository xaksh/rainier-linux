/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * rainier-slim.h - the SLIMbus channel API the Rainier (BlackBerry Q5)
 * MSM8960 manager (drivers/slimbus/rainier_slim_ctrl.c, M1.2c-5d) exports for
 * its SLIMbus clients - the WCD9310 codec's RX port setup is the first user.
 *
 * The 3.4 kernel got these from the CAF slim core (slim_query_ch /
 * slim_define_ch / slim_connect_sink / slim_control_ch ...); this kernel's
 * slimbus core has no channel machinery, so the manager driver carries a port
 * of it (from the CAF slimbus.c the project fetched) and exports exactly what
 * a client needs.  The encoding, the enums and the semantics follow the CAF
 * definitions one-for-one (artifacts/upstream/lineage-slim-core/slimbus.h);
 * the names carry the rainier_ prefix because the mainline private
 * drivers/slimbus/slimbus.h already owns the slim_* message constants.
 */
#ifndef _LINUX_RAINIER_SLIM_H
#define _LINUX_RAINIER_SLIM_H

/*
 * Slave-port handle: the CAF SLIM_PORT_HDL(la, flow, port) encoding -
 * logical address in bits 31:24, flow in bits 23:16, port number in bits
 * 7:0.  The flow says whether the port produces (RAINIER_SLIM_SRC) or
 * consumes (RAINIER_SLIM_SINK) the channel's data.
 */
#define RAINIER_SLIM_PORT_HDL(la, flow, port) \
	(((la) << 24) | ((flow) << 16) | (port))
#define RAINIER_SLIM_SRC	0
#define RAINIER_SLIM_SINK	1

/*
 * Channel protocol families, in the CAF enum slim_ch_proto order: hard
 * isochronous (scheduled only when the bus frequency runs the channel
 * without flow control), auto isochronous (hard iso or push-pull depending
 * on the bus frequency), then push/pull/async/extended - which the ported
 * scheduler does not support (calc_prrate answers 0 for them, and
 * nextdefine_ch refuses the non-exact auto-iso cases).
 */
#define RAINIER_SLIM_PROT_HARD_ISO	0
#define RAINIER_SLIM_PROT_AUTO_ISO	1
#define RAINIER_SLIM_PROT_PUSH		2
#define RAINIER_SLIM_PROT_EXT_SMPLX	6

/* Channel base-rate families, in the CAF enum slim_ch_rate order. */
#define RAINIER_SLIM_RATE_1HZ		0
#define RAINIER_SLIM_RATE_4000HZ	1
#define RAINIER_SLIM_RATE_11025HZ	2

/* Channel control, in the CAF enum slim_ch_control order. */
#define RAINIER_SLIM_CH_ACTIVATE	0
#define RAINIER_SLIM_CH_SUSPEND		1
#define RAINIER_SLIM_CH_REMOVE		2

/*
 * Channel parameters (the CAF struct slim_ch): protocol, base-rate family,
 * data format (LPCM audio etc.), auxiliary format, rate multiplier (a 48 kHz
 * channel on the 4 kHz base family has ratem 12) and sample size in bits.
 */
struct rainier_slim_ch {
	u8	prot;
	u8	baser;
	u8	dataf;
	u8	auxf;
	u32	ratem;
	u32	sampleszbits;
};

/*
 * Get a reference-counted handle for a SLIMbus channel number.  If the number
 * is not in use it is allocated (ref 1); if it is, the handle comes back and
 * the reference count grows.  -ENOSPC when the channel table is full.
 */
int rainier_slim_query_ch(u8 chan, u16 *chanh);

/* Drop the last reference of a handle; -EISCONN is not returned (void). */
void rainier_slim_dealloc_ch(u16 chanh);

/*
 * Define the channel parameters for one channel (nchan 1) or a group of
 * channels sharing them (nchan > 1, grp true); grph receives the group handle
 * (nchan << 8 | first channel's handle index).  -ENXIO when a channel is not
 * allocated yet, -EISCONN when a channel is already used with different
 * parameters.
 */
int rainier_slim_define_ch(struct rainier_slim_ch *prop, u16 *chanh,
			   u8 nchan, bool grp, u16 *grph);

/* Connect one sink port to a channel (the CAF slim_connect_sink, nsink 1). */
int rainier_slim_connect_sink(u32 sph, u16 chanh);

/* Connect one source port to a channel (the CAF slim_connect_src). */
int rainier_slim_connect_src(u32 srch, u16 chanh);

/* Disconnect port handles from their channels. */
int rainier_slim_disconnect_ports(u32 *ph, int nph);

/*
 * Activate / suspend / remove a channel (or group); commit true runs the bus
 * reconfiguration right away, commit false only marks (the caller - the DSP
 * satellite's own RECONFIG_NOW, or the codec's batched setup - commits).
 */
int rainier_slim_control_ch(u16 chanh, int chctrl, bool commit);

/*
 * The card's hold on the speaker amplifier (PM GPIO 18, active high;
 * rainier_slim_ctrl.c drives it).  on = both speaker widgets are powered and
 * a stream runs through the SLIMBUS_0_RX back end; settle = the widgets have
 * just come up, so the LINEOUT PAs get 50 ms to settle first (bb2droid 0089).
 * Process context (it sleeps).  4 ms after every switch, as msm8960.c does.
 */
int rainier_amp_dapm(bool on, bool settle);
int rainier_amp_readback(void);

#endif /* _LINUX_RAINIER_SLIM_H */