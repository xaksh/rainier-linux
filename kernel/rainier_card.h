/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * rainier_card.h - the Q5 speaker card's handle for the in-kernel stream
 * test (M1.2c-5c).  The card itself lives in rainier_q20_classic.c; the
 * test in rainier_audio_apr.c polls rainier_snd_card.probed and opens the
 * front-end PCM through the card's runtime devices.  Copied next to the
 * sources into arch/arm/mach-qcom/ by scripts/build-sysadmin-kernel.sh.
 */
#ifndef _RAINIER_CARD_H
#define _RAINIER_CARD_H

struct snd_soc_card;
extern struct snd_soc_card rainier_snd_card;

#endif /* _RAINIER_CARD_H */