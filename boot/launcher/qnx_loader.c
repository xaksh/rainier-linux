// SPDX-License-Identifier: GPL-2.0-only
/*
 * ============================================================================
 *  RAINIER QNX-SIDE ROOT LOADER  --  REFERENCE SOURCE, NOT BUILT OR RUN HERE
 * ============================================================================
 *
 * This is the BB10/QNX program that performs the actual hand-off into Linux:
 * it is the irreversible, in-the-moment step. It is provided as a reviewed
 * reference implementation only. It is deliberately NOT compiled in this repo
 * (it needs the QNX Momentics toolchain and QNX headers that only exist in a
 * BB10 SDK), and it must NOT be copied to the phone or executed until there is
 * an explicit, specific go for exactly this step. Running it stops QNX and
 * jumps into our kernel; if the kernel does not come up, the phone reboots (it
 * recovers on its own power cycle -- see docs/rainier-launcher.md "Recovery").
 *
 * It mirrors bb2droid's root loader, pointed at our kernel instead of Android:
 *
 *   1. Map the physical RAM windows we will write (MAP_PHYS, as root).
 *   2. Load the zImage file to 0x92000000.
 *   3. Build the ATAG list (rainier_build_atags) at 0x90000100.
 *   4. Copy the transfer stub (rainier_handoff, handoff_head.S) to a page that
 *      is IDENTITY-mapped (virtual == physical), because the stub turns the
 *      MMU off and the instructions after that must still fetch correctly.
 *   5. Clean the D-cache for every range we wrote, so the values are in RAM
 *      before the stub turns the cache off.
 *   6. Park the secondary CPU (CPU1) so it is not running QNX when Linux
 *      cold-boots it.
 *   7. Mask interrupts and branch into the stub's PHYSICAL address.
 *
 * Steps 1-5 are ordinary root operations. Steps 6-7 are the genuinely
 * device-specific, point-of-no-return parts; the QNX APIs for them are marked
 * VERIFY below rather than guessed, because getting them wrong is what turns a
 * clean "it rebooted" into a harder hang.
 */

#ifdef RAINIER_BUILD_THIS_ON_QNX_ONLY   /* never defined in this repo */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

/* Physical layout, from docs/memory-map.md and docs/q5-root-findings.md. */
#define RAM_BASE      0x90000000u
#define ATAG_PHYS     0x90000100u
#define ZIMAGE_PHYS   0x92000000u
#define STUB_PHYS     0x91000000u   /* a free, identity-mappable scratch page */
#define WINDOW_SIZE   0x04000000u   /* 64 MiB window covering ATAG..zImage..stub */

/* From atag_build.c, compiled with -DATAG_NO_MAIN into this program. */
extern unsigned long rainier_build_atags(void *buf, unsigned long cap);
/* From handoff_head.S, linked in; its address is where WE run it, not the PA. */
extern void rainier_handoff(void);
extern char __rainier_handoff_end[];   /* provide via the link script */

static void *map_phys(uint64_t phys, size_t len)
{
	/* MAP_PHYS|MAP_SHARED gives a virtual mapping of physical RAM (root). */
	void *p = mmap(0, len, PROT_READ | PROT_WRITE | PROT_EXEC,
		       MAP_SHARED | MAP_PHYS, NOFD, (off_t)phys);
	if (p == MAP_FAILED) {
		perror("mmap MAP_PHYS");
		exit(1);
	}
	return p;
}

/*
 * Map a page so that its virtual address equals its physical address. QNX can
 * do this with MAP_PHYS|MAP_FIXED when the VA range is free. VERIFY: on this
 * BB10 build the identity VA may be occupied; bb2droid picks STUB_PHYS in a
 * hole it has confirmed is free. We reuse STUB_PHYS (0x91000000), which lies
 * between the ATAG page and the zImage and is not a firmware carve-out.
 */
static void *map_identity(uint64_t phys, size_t len)
{
	void *p = mmap((void *)(uintptr_t)phys, len,
		       PROT_READ | PROT_WRITE | PROT_EXEC,
		       MAP_SHARED | MAP_PHYS | MAP_FIXED, NOFD, (off_t)phys);
	if (p == MAP_FAILED || (uintptr_t)p != (uintptr_t)phys) {
		fprintf(stderr, "identity map of 0x%llx failed (got %p)\n",
			(unsigned long long)phys, p);
		exit(1);
	}
	return p;
}

static void load_file(const char *path, void *dst, size_t cap, size_t *out_len)
{
	int fd = open(path, O_RDONLY);
	ssize_t n;
	if (fd < 0) { perror(path); exit(1); }
	n = read(fd, dst, cap);
	if (n <= 0) { perror("read zImage"); exit(1); }
	close(fd);
	*out_len = (size_t)n;
}

int main(int argc, char **argv)
{
	const char *zimage = (argc > 1) ? argv[1] : "/tmp/rainier/zImage-dtb";
	void *win, *stub_page;
	unsigned char *atag_va, *zimage_va, *stub_va;
	size_t zlen = 0, atag_len, stub_len;

	/* 1. Map the 64 MiB window that covers the ATAG, zImage and stub pages. */
	win = map_phys(RAM_BASE, WINDOW_SIZE);
	atag_va   = (unsigned char *)win + (ATAG_PHYS   - RAM_BASE);
	zimage_va = (unsigned char *)win + (ZIMAGE_PHYS - RAM_BASE);

	/* 2. Load the appended-DTB zImage to 0x92000000. */
	load_file(zimage, zimage_va, WINDOW_SIZE - (ZIMAGE_PHYS - RAM_BASE), &zlen);
	printf("loaded %zu bytes of zImage-dtb to 0x%08x\n", zlen, ZIMAGE_PHYS);

	/* 3. Build the ATAG list at 0x90000100. */
	atag_len = rainier_build_atags(atag_va, 512);
	if (!atag_len) { fprintf(stderr, "atag build failed\n"); return 1; }
	printf("wrote %zu-byte ATAG list to 0x%08x\n", atag_len, ATAG_PHYS);

	/* 4. Copy the transfer stub to an identity-mapped page. */
	stub_len = (size_t)(__rainier_handoff_end - (char *)rainier_handoff);
	stub_page = map_identity(STUB_PHYS, 0x1000);
	stub_va = (unsigned char *)stub_page;
	memcpy(stub_va, (const void *)rainier_handoff, stub_len);
	printf("copied %zu-byte stub to identity page 0x%08x\n", stub_len, STUB_PHYS);

	/*
	 * 5. Clean the D-cache for everything we wrote, so the stub (which turns
	 *    the cache off) sees it in RAM. VERIFY: the exact QNX call. msync()
	 *    with MS_SYNC|MS_INVALIDATE on each mapping is the portable form;
	 *    bb2droid uses a cache-flush devctl. Do zImage, ATAG and stub ranges.
	 */
	msync(zimage_va, zlen, MS_SYNC | MS_INVALIDATE);
	msync(atag_va, atag_len, MS_SYNC | MS_INVALIDATE);
	msync(stub_va, stub_len, MS_SYNC | MS_INVALIDATE);

	/*
	 * 6. Park CPU1. VERIFY: QNX secondary-core offline path. The intent is
	 *    that CPU1 is in WFI / powered down via the KPSS ACC before we jump,
	 *    so Linux's qcom,kpss-acc-v1 SMP bring-up cold-starts it cleanly. On
	 *    MSM8960 this is done through the ACC at 0x02098000 (acc1). bb2droid
	 *    IPIs the secondary into a WFI pen; we mirror that. Leaving CPU1 in
	 *    QNX is the main cause of a post-jump hang, so this must be real
	 *    before any live attempt.
	 */
	/* rainier_park_secondary_cpu();  <-- device-specific, see launcher doc */

	/*
	 * 7. Point of no return: mask interrupts and branch into the stub at its
	 *    PHYSICAL address (identity-mapped, so the VA equals STUB_PHYS). The
	 *    stub disables the MMU and enters the zImage. Control never returns.
	 */
	printf("HANDOFF: jumping to stub @0x%08x -> zImage @0x%08x\n",
	       STUB_PHYS, ZIMAGE_PHYS);
	fflush(stdout);

	InterruptDisable();               /* VERIFY: QNX global IRQ mask */
	((void (*)(void))(uintptr_t)STUB_PHYS)();

	/* Not reached. */
	return 0;
}

#endif /* RAINIER_BUILD_THIS_ON_QNX_ONLY */
