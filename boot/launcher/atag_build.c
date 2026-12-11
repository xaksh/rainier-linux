// SPDX-License-Identifier: GPL-2.0-only
/*
 * Build the ATAG list the Rainier launcher hands to the zImage in r2.
 *
 * The kernel is built with CONFIG_ARM_ATAG_DTB_COMPAT, so the self-decompressor
 * folds this ATAG list into the appended R094 DTB (see
 * docs/rainier-handoff-kernel.md). We emit a list that AGREES with the DTB so
 * either source is authoritative without contradiction:
 *
 *   ATAG_CORE
 *   ATAG_MEM  bank0: 0x90000000 + 0x2F100000  (753 MiB, VERIFIED live map)
 *   ATAG_MEM  bank1: 0xC0000000 + 0x40000000  (1024 MiB)
 *   ATAG_CMDLINE  "earlycon root=/dev/ram0 rw rdinit=/init"
 *   ATAG_NONE
 *
 * The list is placed at 0x90000100 (RAM base + 0x100), which is also the
 * decompressor's fallback ATAG address, so it is found whether or not the
 * launcher sets r2.
 *
 * This single file builds two ways:
 *   - as a host tool (default): `cc atag_build.c -o atag_build && ./atag_build out.bin`
 *     writes the blob to a file, for staging and for boot/tests/test_atag_list.py.
 *   - on-target inside the loader: define ATAG_NO_MAIN and call
 *     rainier_build_atags(buf, n) to fill a caller buffer.
 */
#include <stdint.h>
#include <string.h>

#define ATAG_CORE    0x54410001u
#define ATAG_MEM     0x54410002u
#define ATAG_CMDLINE 0x54410009u
#define ATAG_NONE    0x00000000u

#define RAINIER_RAM_BASE   0x90000000u
#define RAINIER_ATAG_ADDR  0x90000100u
#define RAINIER_ZIMAGE_ADDR 0x92000000u

#define BANK0_START 0x90000000u
#define BANK0_SIZE  0x2F100000u
#define BANK1_START 0xC0000000u
#define BANK1_SIZE  0x40000000u

static const char RAINIER_CMDLINE[] = "earlycon root=/dev/ram0 rw rdinit=/init";

/* ATAG words are in the CPU's native endianness (little on MSM8960). */
static uint32_t *put(uint32_t *p, uint32_t size_words, uint32_t tag)
{
	*p++ = size_words; /* size in 32-bit words, including the 2-word header */
	*p++ = tag;
	return p;
}

/*
 * Fill `buf` (capacity `cap` bytes) with the ATAG list. Returns the number of
 * bytes written, or 0 if the buffer is too small.
 */
unsigned long rainier_build_atags(void *buf, unsigned long cap)
{
	uint32_t *base = (uint32_t *)buf;
	uint32_t *p = base;
	unsigned long cmdline_len = sizeof(RAINIER_CMDLINE); /* includes the NUL */
	/* cmdline ATAG size in words: 2 header + ceil(len/4) */
	uint32_t cmd_words = 2 + (uint32_t)((cmdline_len + 3) / 4);
	unsigned long need = (2 + 2 + 4 + 4 + cmd_words + 2) * 4;

	if (cap < need)
		return 0;

	/* ATAG_CORE: size 2 means header only (no flags/pagesize/rootdev body). */
	p = put(p, 2, ATAG_CORE);

	/* ATAG_MEM: 4 words = 2 header + size + start. */
	p = put(p, 4, ATAG_MEM);
	*p++ = BANK0_SIZE;
	*p++ = BANK0_START;

	p = put(p, 4, ATAG_MEM);
	*p++ = BANK1_SIZE;
	*p++ = BANK1_START;

	/* ATAG_CMDLINE: header + NUL-padded string. */
	p = put(p, cmd_words, ATAG_CMDLINE);
	memset(p, 0, (cmd_words - 2) * 4);
	memcpy(p, RAINIER_CMDLINE, cmdline_len);
	p += (cmd_words - 2);

	/* ATAG_NONE terminator: size 0, tag 0. */
	p = put(p, 0, ATAG_NONE);

	return (unsigned long)((char *)p - (char *)base);
}

#ifndef ATAG_NO_MAIN
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
	unsigned char buf[512];
	unsigned long n = rainier_build_atags(buf, sizeof(buf));
	FILE *f;

	if (!n) {
		fprintf(stderr, "atag buffer too small\n");
		return 1;
	}
	if (argc < 2) {
		fprintf(stderr, "usage: %s <out.bin>\n", argv[0]);
		return 2;
	}
	f = fopen(argv[1], "wb");
	if (!f || fwrite(buf, 1, n, f) != n) {
		fprintf(stderr, "write failed\n");
		return 3;
	}
	fclose(f);
	printf("wrote %lu bytes: ATAG list for 0x%08x "
	       "(zImage 0x%08x, ram base 0x%08x)\n",
	       n, RAINIER_ATAG_ADDR, RAINIER_ZIMAGE_ADDR, RAINIER_RAM_BASE);
	return 0;
}
#endif
