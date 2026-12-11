// SPDX-License-Identifier: GPL-2.0-only
/*
 * Two-phase PID 1 that proves the ramoops persistent RAM console survives a
 * reset and can be recovered -- the "capture without serial" path.
 *
 * Phase 1 (no prior record): write a unique marker into the kernel log (which
 * the ramoops console mirrors into the reserved RAM region), then trigger a
 * WARM reset. Phase 2 (a record now exists in pstore): mount pstore, read the
 * recovered console record back, and report whether our phase-1 marker is in
 * it. The marker is passed on the command line as rainier.pstore=<token>.
 *
 * On a real handset the readback is done from BB10 instead of from a second
 * Linux boot, but the mechanism under test -- "console text written before a
 * reset is still in the ramoops region afterwards" -- is identical.
 */
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <unistd.h>
#include <linux/reboot.h>

static const char *cmdline_token(char *buf, size_t n)
{
	int fd = open("/proc/cmdline", O_RDONLY);
	ssize_t r = fd >= 0 ? read(fd, buf, n - 1) : -1;
	char *p;
	if (fd >= 0)
		close(fd);
	if (r <= 0)
		return "none";
	buf[r] = 0;
	p = strstr(buf, "rainier.pstore=");
	if (!p)
		return "none";
	p += strlen("rainier.pstore=");
	p[strcspn(p, " \n")] = 0;
	return p;
}

#define SENTINEL "RAINIER_PH1_SENTINEL"

/* Scan recovered pstore console records for needles; list the files seen. */
static int scan_pstore(const char *marker, int *saw_sentinel)
{
	DIR *d = opendir("/sys/fs/pstore");
	struct dirent *e;
	int saw_marker = 0;
	char path[320], data[16384];
	*saw_sentinel = 0;
	if (!d)
		return 0;
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.')
			continue;
		printf("PSTORE-TEST found record %s\n", e->d_name);
		snprintf(path, sizeof(path), "/sys/fs/pstore/%s", e->d_name);
		int fd = open(path, O_RDONLY);
		ssize_t r;
		while (fd >= 0 && (r = read(fd, data, sizeof(data) - 1)) > 0) {
			data[r] = 0;
			if (strstr(data, marker))
				saw_marker = 1;
			if (strstr(data, SENTINEL))
				*saw_sentinel = 1;
		}
		if (fd >= 0)
			close(fd);
	}
	closedir(d);
	return saw_marker;
}

int main(void)
{
	char buf[1024];
	const char *token;
	int kmsg, sentinel = 0, marker;

	mount("proc", "/proc", "proc", 0, 0);
	mount("sysfs", "/sys", "sysfs", 0, 0);
	mount("pstore", "/sys/fs/pstore", "pstore", 0, 0);

	token = cmdline_token(buf, sizeof(buf));
	marker = scan_pstore(token, &sentinel);

	if (marker) {
		/* Phase 2: our marker written before the reset is still in RAM. */
		printf("PSTORE-TEST recovered marker %s across warm reset: PASS\n", token);
		sync();
		reboot(LINUX_REBOOT_CMD_POWER_OFF);
	} else if (sentinel) {
		/* We already did phase 1 (sentinel persisted) but the marker did
		 * not: report and stop, so the test never loops. */
		printf("PSTORE-TEST phase1 ran but marker %s not recovered: FAIL\n", token);
		sync();
		reboot(LINUX_REBOOT_CMD_POWER_OFF);
	} else {
		/* Phase 1: write the sentinel + marker to the log (mirrored into the
		 * ramoops RAM console), then warm-reset. */
		kmsg = open("/dev/kmsg", O_WRONLY);
		if (kmsg >= 0) {
			dprintf(kmsg, "%s %s\n", SENTINEL, token);
			close(kmsg);
		}
		printf("PSTORE-TEST phase1 wrote %s %s; warm-resetting\n", SENTINEL, token);
		sync();
		reboot(LINUX_REBOOT_CMD_RESTART);
	}
	for (;;)
		pause();
	return 0;
}
