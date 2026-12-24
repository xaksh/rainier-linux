/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * BlackBerry Q5 (Rainier) / Q20: stock TrustZone watchdog pet protocol.
 * Adapted from bb2droid q20_tz_proto.h for mainline Linux 7.3.8.
 */
#ifndef __RAINIER_TZ_PROTO_H
#define __RAINIER_TZ_PROTO_H

#define Q20Z_OFFSET		0x400	/* in the park page */
#define Q20Z_BYTES		0x80
#define Q20Z_MAGIC		0x5A303251
#define Q20Z_VERSION		1
#define Q20Z_O_MAGIC		0x00
#define Q20Z_O_VERSION		0x04
#define Q20Z_O_COUNTER		0x08
#define Q20Z_O_BUF_PA		0x0C
#define Q20Z_O_PERIOD_MS	0x10
#define Q20Z_O_LEFT_MS		0x14
#define Q20Z_O_PID		0x18
#define Q20Z_O_H		0x20
#define Q20Z_O_SUM		0x40
#define Q20Z_O_NSUM		0x44
#define Q20Z_H_BYTES		32

enum {
	Q20Z_OK,
	Q20Z_E_EMPTY,
	Q20Z_E_MAGIC,
	Q20Z_E_VERSION,
	Q20Z_E_SUM,
	Q20Z_E_NSUM,
	Q20Z_E_TAIL,
};

struct q20z_block {
	u32 counter;
	u32 tzbuf_pa;
	u32 period_ms;
	u32 left_ms;
	u32 pid;
	u8 h[Q20Z_H_BYTES];
};

static inline u32 q20z_get32(const u8 *p)
{
	return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}

static inline void q20z_put32(u8 *p, u32 v)
{
	p[0] = v;
	p[1] = v >> 8;
	p[2] = v >> 16;
	p[3] = v >> 24;
}

static inline int q20z_parse(const u8 *raw, struct q20z_block *out)
{
	u32 sum = 0, any = 0, i;

	for (i = 0; i < Q20Z_BYTES; i++)
		any |= raw[i];
	if (!any)
		return Q20Z_E_EMPTY;
	if (q20z_get32(raw + Q20Z_O_MAGIC) != Q20Z_MAGIC)
		return Q20Z_E_MAGIC;
	if (q20z_get32(raw + Q20Z_O_VERSION) != Q20Z_VERSION)
		return Q20Z_E_VERSION;
	for (i = 0; i < Q20Z_O_SUM; i += 4)
		sum += q20z_get32(raw + i);
	if (q20z_get32(raw + Q20Z_O_SUM) != sum)
		return Q20Z_E_SUM;
	if (q20z_get32(raw + Q20Z_O_NSUM) != ~sum)
		return Q20Z_E_NSUM;
	for (i = Q20Z_O_NSUM + 4; i < Q20Z_BYTES; i++)
		if (raw[i])
			return Q20Z_E_TAIL;
	out->counter = q20z_get32(raw + Q20Z_O_COUNTER);
	out->tzbuf_pa = q20z_get32(raw + Q20Z_O_BUF_PA);
	out->period_ms = q20z_get32(raw + Q20Z_O_PERIOD_MS);
	out->left_ms = q20z_get32(raw + Q20Z_O_LEFT_MS);
	out->pid = q20z_get32(raw + Q20Z_O_PID);
	for (i = 0; i < Q20Z_H_BYTES; i++)
		out->h[i] = raw[Q20Z_O_H + i];
	return Q20Z_OK;
}

/* The inverse of q20z_parse(): what the handoff-loader writes. */
static inline void q20z_build(u8 raw[Q20Z_BYTES], const struct q20z_block *in)
{
	u32 sum = 0, i;

	for (i = 0; i < Q20Z_BYTES; i++)
		raw[i] = 0;
	q20z_put32(raw + Q20Z_O_MAGIC, Q20Z_MAGIC);
	q20z_put32(raw + Q20Z_O_VERSION, Q20Z_VERSION);
	q20z_put32(raw + Q20Z_O_COUNTER, in->counter);
	q20z_put32(raw + Q20Z_O_BUF_PA, in->tzbuf_pa);
	q20z_put32(raw + Q20Z_O_PERIOD_MS, in->period_ms);
	q20z_put32(raw + Q20Z_O_LEFT_MS, in->left_ms);
	q20z_put32(raw + Q20Z_O_PID, in->pid);
	for (i = 0; i < Q20Z_H_BYTES; i++)
		raw[Q20Z_O_H + i] = in->h[i];
	for (i = 0; i < Q20Z_O_SUM; i += 4)
		sum += q20z_get32(raw + i);
	q20z_put32(raw + Q20Z_O_SUM, sum);
	q20z_put32(raw + Q20Z_O_NSUM, ~sum);
}

#define Q20_TZ_TOKEN_BYTES	32
#define Q20_TZ_TOKEN_IN_BYTES	(4 + Q20Z_H_BYTES)

static inline void q20_tz_token_input(u8 in[Q20_TZ_TOKEN_IN_BYTES], u32 counter,
				      const u8 h[Q20Z_H_BYTES])
{
	u32 i;

	q20z_put32(in, counter);
	for (i = 0; i < Q20Z_H_BYTES; i++)
		in[4 + i] = h[i];
}

#define Q20_TZ_SCM_LEN		0x18
#define Q20_TZ_SCM_BUF_OFF	0x10
#define Q20_TZ_SCM_RESP_OFF	0
#define Q20_TZ_SCM_ID		0x0003F840
#define Q20_TZ_SCM_ARG_LEN	0x2C
#define Q20_TZ_BUF_STATUS	0x18
#define Q20_TZ_BUF_VALUE	0x1C
#define Q20_TZ_BUF_TOKEN	0x20
#define Q20_TZ_BUF_HLEN		0x40
#define Q20_TZ_BUF_BYTES	0x44
#define Q20_TZ_CMD_STEPS	15

#define Q20_TZ_RESP_W0		0xC
#define Q20_TZ_RESP_W1		0xC
#define Q20_TZ_RESP_W2		1

static inline int q20_tz_cmd_step(unsigned int step, u32 buf_pa,
				  const u8 token[Q20_TZ_TOKEN_BYTES],
				  u32 *off, u32 *val)
{
	if (step < 8) {
		*off = Q20_TZ_BUF_TOKEN + 4 * step;
		*val = q20z_get32(token + 4 * step);
		return 1;
	}
	switch (step) {
	case 8:
		*off = Q20_TZ_BUF_HLEN;
		*val = Q20_TZ_TOKEN_BYTES;
		return 1;
	case 9:
		*off = 0x00;
		*val = Q20_TZ_SCM_LEN;
		return 1;
	case 10:
		*off = 0x04;
		*val = Q20_TZ_SCM_BUF_OFF;
		return 1;
	case 11:
		*off = 0x08;
		*val = Q20_TZ_SCM_RESP_OFF;
		return 1;
	case 12:
		*off = 0x0C;
		*val = Q20_TZ_SCM_ID;
		return 1;
	case 13:
		*off = 0x10;
		*val = buf_pa + Q20_TZ_BUF_STATUS;
		return 1;
	case 14:
		*off = 0x14;
		*val = Q20_TZ_SCM_ARG_LEN;
		return 1;
	}
	return 0;
}

#endif
