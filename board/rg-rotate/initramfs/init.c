// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The first stage, built into the kernel. Finds the system by its partition's
 * name in the GPT, mounts it and starts its init. There is no bootloader to
 * pass a root= option.
 */
#include <dirent.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <unistd.h>

#define PART "userdata"

static void say(const char *fmt, ...)
{
	static const char *const to[] = { "/dev/kmsg", "/dev/tty0" };
	char msg[256];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	for (unsigned int i = 0; i < 2; i++) {
		int fd = open(to[i], O_WRONLY | O_CLOEXEC);

		if (fd >= 0) {
			dprintf(fd, "spindle: %s\n", msg);
			close(fd);
		}
	}
}

static void __attribute__((noreturn)) die(const char *what)
{
	say("%s: %m", what);
	say("cannot start; write spindle-rootfs.img to " PART);
	for (;;)
		pause();
}

/* The /dev path of the partition called PART. */
static int find_part(char *dev, size_t len)
{
	DIR *d = opendir("/sys/class/block");
	struct dirent *e;
	int found = 0;

	while (d && !found && (e = readdir(d))) {
		char path[300], line[128], name[64] = "";
		int match = 0;
		FILE *f;

		snprintf(path, sizeof(path), "/sys/class/block/%s/uevent", e->d_name);
		f = fopen(path, "r");
		if (!f)
			continue;
		while (fgets(line, sizeof(line), f)) {
			line[strcspn(line, "\n")] = 0;
			sscanf(line, "DEVNAME=%63s", name);
			match |= !strcmp(line, "PARTNAME=" PART);
		}
		fclose(f);
		if (match && name[0]) {
			snprintf(dev, len, "/dev/%s", name);
			found = 1;
		}
	}
	if (d)
		closedir(d);
	return found;
}

int main(void)
{
	char dev[80] = "";

	mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
	mount("sysfs", "/sys", "sysfs", 0, NULL);

	/* the eMMC is probed in the background: up to 10 s */
	for (int i = 0; i < 100 && !find_part(dev, sizeof(dev)); i++)
		usleep(100000);
	if (!dev[0])
		die("no " PART " partition");
	if (mount(dev, "/root", "ext4", MS_NOATIME, NULL))
		die("mounting " PART);

	umount("/sys");
	if (mount("/dev", "/root/dev", NULL, MS_MOVE, NULL))
		die("moving /dev");
	if (chdir("/root") || mount(".", "/", NULL, MS_MOVE, NULL) ||
	    chroot(".") || chdir("/"))
		die("switching root");
	execl("/sbin/init", "init", (char *)NULL);
	die("/sbin/init");
}
