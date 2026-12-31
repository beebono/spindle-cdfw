// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The lid's IMU, an ICM-42607 on the I2C bus of the T618's CM4, and the hall
 * switch.
 *
 * The CM4's stock firmware can set the sensor up from a "recipe" and should
 * then stream samples. It does not stream here, and one recipe after another
 * now and then hangs the CM4. It also reads and writes the chip's registers on
 * request (command 0x0e), some 3000 a second, so this uses only that.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/rpmsg.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "imu.h"

#define ARRAY_SIZE(a)	(sizeof(a) / sizeof((a)[0]))
#define SHUB_DRV	"/sys/bus/rpmsg/drivers/sprd-shub"

#define ALL_SENSORS	0xff
enum { REGISTER = 0x0e, VERSION = 0xcd };	/* commands */
enum { READ = 1, WRITE = 2 };			/* what to do to a register */

#define IMU_BUS		0	/* never ask for bus 1: it hangs the CM4 */
#define IMU_ADDR	0x68

static int hub = -1;

int64_t now_us(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000000LL + t.tv_nsec / 1000;
}

static int fail(const char *what)
{
	fprintf(stderr, "imu: %s: %s\n", what, errno ? strerror(errno) : "failed");
	return -1;
}

/* --- messages: "~~~~", sensor, command, length, checksum, data, checksum --- */

static void put_sum(uint8_t *to, const uint8_t *p, int n)
{
	uint32_t s = 0;

	for (; n > 1; n -= 2, p += 2)
		s += p[0] << 8 | p[1];
	if (n)
		s += p[0] << 8;
	s = (s >> 16) + (s & 0xffff);
	s += s >> 16;
	to[0] = ~s >> 8;
	to[1] = ~s;
}

static int frame(uint8_t *p, int sensor, int cmd, const void *data, int n)
{
	memset(p, '~', 4);
	p[4] = sensor;
	p[5] = cmd;
	p[6] = n >> 8;
	p[7] = n;
	put_sum(p + 8, p, 8);
	memcpy(p + 10, data, n);
	put_sum(p + 10 + n, data, n);
	return n + 12;
}

static uint8_t rx[4096];
static int rx_len;

/* The next message's data, up to a deadline; its length, or -1. */
static int next(int *cmd, uint8_t *data, int max, int64_t deadline)
{
	for (;;) {
		int skip = 0;

		while (rx_len - skip >= 12) {
			uint8_t *p = rx + skip;
			int n = p[6] << 8 | p[7];

			if (memcmp(p, "~~~~", 4) || n > 1024) {
				skip++;
				continue;
			}
			if (rx_len - skip < n + 12)
				break;
			*cmd = p[5];
			memcpy(data, p + 10, n < max ? n : max);
			rx_len -= skip + n + 12;
			memmove(rx, p + n + 12, rx_len);
			return n;
		}
		memmove(rx, rx + skip, rx_len -= skip);

		int64_t left = deadline - now_us();
		struct pollfd f = { hub, POLLIN, 0 };

		if (left <= 0 || poll(&f, 1, left / 1000 + 1) <= 0)
			return -1;
		int r = read(hub, rx + rx_len, sizeof(rx) - rx_len);
		if (r <= 0)
			return -1;
		rx_len += r;
	}
}

static int send_cmd(int sensor, int cmd, const void *data, int n)
{
	static const uint8_t none = 0xff;
	uint8_t p[512];

	n = n ? frame(p, sensor, cmd, data, n) : frame(p, sensor, cmd, &none, 1);
	return write(hub, p, n) == n ? 0 : -1;
}

static int wait_for(int want, uint8_t *data, int max, int ms)
{
	int64_t end = now_us() + ms * 1000;
	int cmd, n;

	while ((n = next(&cmd, data, max, end)) >= 0)
		if (cmd == want)
			return n;
	return -1;
}

/* --- samples --- */

/* Low and high registers: gyro X Y Z, accelerometer X Y Z. */
static const uint8_t low[6] = { 0x12, 0x14, 0x16, 0x0c, 0x0e, 0x10 };

/* High, low, high again for each axis: if the high byte changed in between,
 * the chip updated the value half way through and it is read again. */
static int read_axes(int first, int count, uint8_t *val)
{
	uint8_t p[18 * 18], reg[18], ans[8];
	int len = 0, n = count * 3;

	for (int i = 0; i < n; i++) {
		reg[i] = low[first + i / 3] - (i % 3 != 1);

		uint8_t d[6] = { READ, IMU_BUS, IMU_ADDR, reg[i], 0, 0xff };

		len += frame(p + len, ALL_SENSORS, REGISTER, d, sizeof(d));
	}
	if (write(hub, p, len) != len)
		return -1;
	/* answers come in the order asked */
	for (int i = 0; i < n; i++)
		if (wait_for(REGISTER, ans, sizeof(ans), 100) != 6 ||
		    ans[3] != reg[i] || !ans[5])
			return -1;
		else
			val[i] = ans[4];
	return 0;
}

int imu_sample(int first, int count, int16_t *v, int64_t *t, int *retries)
{
	uint8_t r[18];

	for (*retries = 0; *retries < 4; ++*retries) {
		int64_t t0 = now_us();
		int torn = 0;

		if (read_axes(first, count, r)) {
			uint8_t late[256];

			/* answers that are late would be taken for the next ones */
			usleep(20000);
			while (hub >= 0 && read(hub, late, sizeof(late)) > 0)
				;
			rx_len = 0;
			return -1;
		}
		*t = (t0 + now_us()) / 2;
		for (int i = 0; i < count; i++) {
			torn |= r[i * 3] != r[i * 3 + 2];
			v[i] = r[i * 3] << 8 | r[i * 3 + 1];
		}
		if (!torn)
			return 0;
	}
	return 0;	/* kept, with its count of retries */
}

/* --- devices --- */

static int read_line(const char *path, char *b, int n)
{
	int fd = open(path, O_RDONLY), r = fd < 0 ? -1 : read(fd, b, n - 1);

	if (fd >= 0)
		close(fd);
	b[r > 0 ? r : 0] = 0;
	b[strcspn(b, "\n")] = 0;
	return r;
}

static int open_hub(void)
{
	struct rpmsg_endpoint_info ept = { "shub_main", 0, 0 };
	char path[300], link[300], name[64];
	struct dirent *e;
	int ctl = -1;
	DIR *d;

	/* the kernel's sensor driver holds the channel, and gets nothing from it */
	d = opendir(SHUB_DRV);
	while (d && (e = readdir(d)))
		if (!strncmp(e->d_name, "remoteproc", 10)) {
			int fd = open(SHUB_DRV "/unbind", O_WRONLY);

			if (fd < 0 || write(fd, e->d_name, strlen(e->d_name)) < 0)
				return fail("freeing the sensor channel");
			close(fd);
		}
	if (d)
		closedir(d);

	errno = 0;
	d = opendir("/sys/class/rpmsg");
	while (d && ctl < 0 && (e = readdir(d))) {
		snprintf(path, sizeof(path), "/sys/class/rpmsg/%s", e->d_name);
		ssize_t n = readlink(path, link, sizeof(link) - 1);

		link[n > 0 ? n : 0] = 0;
		if (strstr(link, "sipc.4.sbuf") && !strncmp(e->d_name, "rpmsg_ctrl", 10)) {
			snprintf(path, sizeof(path), "/dev/%s", e->d_name);
			ctl = open(path, O_RDWR);
		}
	}
	if (d)
		closedir(d);
	if (ctl < 0 || ioctl(ctl, RPMSG_CREATE_EPT_IOCTL, &ept))
		return fail("no sensor channel (is the CM4 running? a reboot restores it)");
	close(ctl);

	for (int i = 0; i < 40 && hub < 0; i++, usleep(50000)) {
		d = opendir("/sys/class/rpmsg");
		while (d && hub < 0 && (e = readdir(d))) {
			snprintf(path, sizeof(path), "/sys/class/rpmsg/%s/name", e->d_name);
			if (strncmp(e->d_name, "rpmsg_ctrl", 10) &&
			    read_line(path, name, sizeof(name)) > 0 && !strcmp(name, "shub_main")) {
				snprintf(path, sizeof(path), "/dev/%s", e->d_name);
				hub = open(path, O_RDWR | O_NONBLOCK);
			}
		}
		if (d)
			closedir(d);
	}
	if (hub < 0)
		return fail("opening the sensor channel");
	return 0;
}

int hall_open(int *closed)
{
	unsigned long sw = 0;

	for (int i = 0; i < 16; i++) {
		char path[32], name[64] = "";
		int fd, clk = CLOCK_MONOTONIC;

		snprintf(path, sizeof(path), "/dev/input/event%d", i);
		fd = open(path, O_RDONLY | O_NONBLOCK);
		if (fd < 0)
			continue;
		ioctl(fd, EVIOCGNAME(sizeof(name)), name);
		if (!strcmp(name, "gpio-keys-system")) {
			if (ioctl(fd, EVIOCSCLOCKID, &clk) || ioctl(fd, EVIOCGSW(sizeof(sw)), &sw) < 0)
				return fail("the hall switch");
			*closed = sw >> SW_LID & 1;
			return fd;
		}
		close(fd);
	}
	return fail("no hall switch");
}

static int write_reg(uint8_t reg, uint8_t val)
{
	uint8_t d[6] = { WRITE, IMU_BUS, IMU_ADDR, reg, val, 0xff }, ans[8];

	return send_cmd(ALL_SENSORS, REGISTER, d, sizeof(d)) ||
	       wait_for(REGISTER, ans, sizeof(ans), 300) != 6 || !ans[5] ? -1 : 0;
}

int imu_start(void)
{
	uint8_t b[16];

	if (open_hub())
		return -1;
	errno = 0;
	if (send_cmd(ALL_SENSORS, VERSION, NULL, 0) ||
	    wait_for(VERSION, b, sizeof(b), 1000) < 0) {
		fail("the CM4 does not answer (a reboot or two restores it)");
		goto out;
	}
	/* +-2000 deg/s and +-8 g, both at 400 Hz, then both on, low noise */
	if (write_reg(0x20, 0x07) || write_reg(0x21, 0x27) || write_reg(0x1f, 0x0f)) {
		fail("switching the sensor on");
		goto out;
	}
	usleep(100000);
	return 0;
out:
	ioctl(hub, RPMSG_DESTROY_EPT_IOCTL);
	close(hub);
	hub = -1;
	return -1;
}

void imu_stop(void)
{
	if (hub < 0)
		return;
	write_reg(0x1f, 0);
	ioctl(hub, RPMSG_DESTROY_EPT_IOCTL);
	close(hub);
	hub = -1;
}
