// SPDX-License-Identifier: MIT
/*
 * Minimal PID 1 for the Rainier kernel emulation test.
 *
 * Mounts the kernel filesystems, prints one line per check in the form
 * "RAINIER-PROBE key=value", echoes the marker passed on the kernel command
 * line as rainier.marker=<hex>, and powers the guest off. It needs no
 * shell, libraries or login, so the test exercises only the kernel.
 */
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

static void read_line(const char *path, char *buf, size_t len)
{
	FILE *f = fopen(path, "r");

	buf[0] = '\0';
	if (!f)
		return;
	if (fgets(buf, (int)len, f))
		buf[strcspn(buf, "\n")] = '\0';
	fclose(f);
}

static long meminfo_kb(const char *key)
{
	char line[256];
	long value = -1;
	size_t klen = strlen(key);
	FILE *f = fopen("/proc/meminfo", "r");

	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f))
		if (!strncmp(line, key, klen) && line[klen] == ':') {
			sscanf(line + klen + 1, "%ld", &value);
			break;
		}
	fclose(f);
	return value;
}

static int exists(const char *path)
{
	struct stat st;

	return stat(path, &st) == 0;
}

int main(void)
{
	static const char *const drivers[] = {
		"msm_serial", "gsbi", "msm8960-pinctrl", "gcc-msm8960",
	};
	char buf[1024], *marker;
	struct utsname uts;
	size_t i;

	mkdir("/proc", 0555);
	mkdir("/sys", 0555);
	mkdir("/dev", 0755);
	mount("proc", "/proc", "proc", 0, NULL);
	mount("sysfs", "/sys", "sysfs", 0, NULL);
	mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);

	setvbuf(stdout, NULL, _IONBF, 0);
	printf("\nRAINIER-PROBE begin\n");
	if (uname(&uts) == 0)
		printf("RAINIER-PROBE machine=%s release=%s\n", uts.machine, uts.release);
	read_line("/sys/devices/system/cpu/online", buf, sizeof(buf));
	printf("RAINIER-PROBE cpus_online=%s\n", buf);
	printf("RAINIER-PROBE memtotal_kb=%ld\n", meminfo_kb("MemTotal"));
	printf("RAINIER-PROBE hightotal_kb=%ld\n", meminfo_kb("HighTotal"));
	for (i = 0; i < sizeof(drivers) / sizeof(drivers[0]); i++) {
		snprintf(buf, sizeof(buf), "/sys/bus/platform/drivers/%s", drivers[i]);
		printf("RAINIER-PROBE driver.%s=%s\n", drivers[i], exists(buf) ? "registered" : "missing");
	}
	read_line("/proc/cmdline", buf, sizeof(buf));
	marker = strstr(buf, "rainier.marker=");
	if (marker) {
		marker += strlen("rainier.marker=");
		marker[strcspn(marker, " ")] = '\0';
		printf("RAINIER-PROBE end %s\n", marker);
	}
	sync();
	reboot(RB_POWER_OFF);
	for (;;)
		pause();
}
