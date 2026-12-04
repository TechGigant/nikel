// SPDX-License-Identifier: Apache-2.0
#include <errno.h>
#include <fcntl.h>
#include <linux/spi/spidev.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "nfp_sensor.h"

#define FRAME	0x37b4		/* 108 x 88 pixels of 12 bits and a CRC */
#define BORDER	4		/* left out of the contact score */

struct nfp_sensor {
	int fd;
	unsigned int speed;
	unsigned int dac;	/* register 0x5c, from the OTP */
	float bg[NFP_PIXELS];
	float noise, threshold;
	int have_bg;
	int asleep;
	int quiet;		/* frames in a row without a finger, for the background refresh */
};

static void wake(struct nfp_sensor *s);

static int64_t now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int xfer(struct nfp_sensor *s, const uint8_t *tx, uint8_t *rx, unsigned int len)
{
	struct spi_ioc_transfer t = {
		.tx_buf = (unsigned long)tx, .rx_buf = (unsigned long)rx, .len = len,
		.speed_hz = s->speed, .bits_per_word = 8,
	};

	return ioctl(s->fd, SPI_IOC_MESSAGE(1), &t) < 0 ? -errno : 0;
}

static int cmd(struct nfp_sensor *s, uint8_t c)
{
	return xfer(s, &c, NULL, 1);
}

static int reg_write(struct nfp_sensor *s, unsigned int reg, unsigned int val)
{
	uint8_t tx[] = { 0xf0, reg >> 8, reg, 0, 1, val >> 8, val };

	return xfer(s, tx, NULL, sizeof(tx));
}

static int reg_read(struct nfp_sensor *s, unsigned int reg, uint8_t *buf, unsigned int n)
{
	static _Thread_local uint8_t tx[FRAME + 1], rx[FRAME + 1];
	uint8_t a[] = { 0xf0, reg >> 8, reg };
	int ret;

	if (n > FRAME)
		return -EINVAL;
	ret = xfer(s, a, NULL, sizeof(a));
	if (ret)
		return ret;
	memset(tx, 0, n + 1);
	tx[0] = 0xf1;
	ret = xfer(s, tx, rx, n + 1);
	if (!ret)
		memcpy(buf, rx + 1, n);
	return ret;
}

static int reg_read16(struct nfp_sensor *s, unsigned int reg)
{
	uint8_t b[2];
	int ret = reg_read(s, reg, b, 2);

	return ret ? ret : b[0] << 8 | b[1];
}

static uint32_t crc32_mpeg2(const uint8_t *d, unsigned int n)
{
	uint32_t crc = 0xffffffff;
	unsigned int i, k;

	for (i = 0; i < n; i++) {
		crc ^= (uint32_t)d[i] << 24;
		for (k = 0; k < 8; k++)
			crc = crc & 0x80000000 ? crc << 1 ^ 0x04c11db7 : crc << 1;
	}
	return crc;
}

/* One raw frame as 12-bit pixels. -EIO on a bad checksum, -ETIMEDOUT without "image ready". */
static int frame(struct nfp_sensor *s, uint16_t *px)
{
	static _Thread_local uint8_t f[FRAME];
	int64_t end;
	uint32_t c;
	int ret, i, v = 0;

	wake(s);
	if ((ret = cmd(s, 0xc0)))
		return ret;
	usleep(1000);
	reg_write(s, 0x124, 0x00ff);
	reg_write(s, 0x05c, 0x0080);
	reg_write(s, 0x120, 0x0408);
	reg_write(s, 0x052, 0x0008);
	reg_write(s, 0x050, 0x0501);
	if (s->dac)
		reg_write(s, 0x05c, s->dac);
	cmd(s, 0xc2);
	usleep(1000);
	reg_write(s, 0x054, 0x0110);
	end = now_ms() + 500;
	for (;;) {
		v = reg_read16(s, 0x126);
		if (v < 0)
			return v;
		if ((v & 0x1ff) == 0x008)
			break;
		if (now_ms() > end)
			return -ETIMEDOUT;
		usleep(1000);
	}
	reg_write(s, 0x124, v);
	if ((ret = reg_read(s, 0xaaaa, f, FRAME)))
		return ret;
	/* the checksum's two 16-bit halves come swapped */
	c = crc32_mpeg2(f, FRAME - 4);
	if (f[FRAME - 4] != ((c >> 8) & 0xff) || f[FRAME - 3] != (c & 0xff) ||
	    f[FRAME - 2] != (c >> 24) || f[FRAME - 1] != ((c >> 16) & 0xff))
		return -EIO;
	for (i = 0; i < NFP_PIXELS / 4; i++) {
		const uint8_t *b = f + 6 * i;

		px[4 * i] = (b[0] & 0xf) << 8 | b[1];
		px[4 * i + 1] = b[3] << 4 | b[0] >> 4;
		px[4 * i + 2] = (b[5] & 0xf) << 8 | b[2];
		px[4 * i + 3] = b[4] << 4 | b[5] >> 4;
	}
	return 0;
}

static int good_frame(struct nfp_sensor *s, uint16_t *px)
{
	int i, ret = -EIO;

	for (i = 0; i < 5 && ret; i++)
		ret = frame(s, px);
	return ret;
}

static float contact_bg(const float *bg, const uint16_t *px)
{
	double sum = 0;
	int x, y;

	for (y = BORDER; y < NFP_H - BORDER; y++)
		for (x = BORDER; x < NFP_W - BORDER; x++) {
			float d = bg[y * NFP_W + x] - px[y * NFP_W + x];

			sum += d < 0 ? -d : d;
		}
	return sum / ((NFP_H - 2 * BORDER) * (NFP_W - 2 * BORDER));
}

static float contact(const struct nfp_sensor *s, const uint16_t *px)
{
	return contact_bg(s->bg, px);
}

/*
 * Finger detection by the chip itself ("FDT"): it compares twelve areas with a base we give it
 * and raises its interrupt line. Values and sequence are those of the stock firmware's
 * finger-down mode: a block of registers 0x020..0x22b, of which
 * these are not zero; 0x084..0x09a take the bases.
 */
#define FDT_REG0	0x020
#define FDT_BYTES	524
#define FDT_AREAS	12
#define FDT_BASE	0x084

static const struct { uint16_t reg, val; } fdt_down[] = {
	{ 0x020, 0x4010 },
	{ 0x022, 0x2001 },
	{ 0x024, 0x0014 },
	{ 0x026, 0x1200 },
	{ 0x030, 0x2408 },
	{ 0x032, 0x5c40 },
	{ 0x034, 0x0500 },
	{ 0x038, 0x0001 },
	{ 0x050, 0x0501 },
	{ 0x054, 0x0100 },
	{ 0x056, 0x2808 },
	{ 0x058, 0x0048 },
	{ 0x05a, 0xff44 },
	{ 0x05c, 0x0100 },
	{ 0x072, 0x5678 },
	{ 0x074, 0x1234 },
	{ 0x076, 0xffff },
	{ 0x078, 0xffff },
	{ 0x080, 0x0401 },
	{ 0x082, 0x157f },
	{ 0x0ba, 0x0001 },
	{ 0x0ca, 0x0007 },
	{ 0x0d0, 0x0002 },
	{ 0x100, 0x0100 },
	{ 0x106, 0x0039 },
	{ 0x120, 0x0482 },
	{ 0x122, 0x00ff },
	{ 0x124, 0xffff },
	{ 0x130, 0x0064 },
	{ 0x200, 0x2b19 },
	{ 0x202, 0x2918 },
	{ 0x210, 0x0053 },
	{ 0x212, 0x0080 },
	{ 0x220, 0x0398 },
	{ 0x222, 0x0805 },
};

/* where the stock firmware's image mode differs from that block */
static const struct { uint16_t reg, val; } image_mode[] = {
	{ 0x020, 0x0010 }, { 0x022, 0x0001 }, { 0x024, 0xffff }, { 0x052, 0x0008 },
	{ 0x05c, 0x0080 }, { 0x080, 0x4900 }, { 0x082, 0x2880 }, { 0x0ca, 0x0000 },
	{ 0x0d0, 0x0000 }, { 0x120, 0x0408 },
};

/* The block for finger detection with @bases, or (NULL) the one for taking images. */
static int mode_block(struct nfp_sensor *s, const uint8_t *bases)
{
	uint8_t tx[5 + FDT_BYTES] = { 0xf0, FDT_REG0 >> 8, FDT_REG0, (FDT_BYTES / 2) >> 8, (FDT_BYTES / 2) & 0xff };
	uint8_t *b = tx + 5;
	unsigned int i;

	for (i = 0; i < sizeof(fdt_down) / sizeof(fdt_down[0]); i++) {
		b[fdt_down[i].reg - FDT_REG0] = fdt_down[i].val >> 8;
		b[fdt_down[i].reg - FDT_REG0 + 1] = fdt_down[i].val;
	}
	for (i = 0; i < FDT_AREAS; i++) {
		b[FDT_BASE - FDT_REG0 + 2 * i] = bases ? bases[i] : 0x80;
		b[FDT_BASE - FDT_REG0 + 2 * i + 1] = 0x7f;
	}
	for (i = 0; !bases && i < sizeof(image_mode) / sizeof(image_mode[0]); i++) {
		b[image_mode[i].reg - FDT_REG0] = image_mode[i].val >> 8;
		b[image_mode[i].reg - FDT_REG0 + 1] = image_mode[i].val;
	}
	return xfer(s, tx, NULL, sizeof(tx));
}

/*
 * Frames only compare with each other while these registers hold the same values: after the
 * detection block the empty sensor reads differently enough to pass for a finger. So the image
 * block goes in at the start and after every use of the detection.
 */
static void wake(struct nfp_sensor *s)
{
	if (!s->asleep)
		return;
	reg_write(s, 0x124, 0x0d00);
	reg_write(s, 0x204, 0x0000);
	cmd(s, 0xc0);
	usleep(10000);
	mode_block(s, NULL);
	s->asleep = 0;
}

int nfp_sensor_arm_with(struct nfp_sensor *s, uint8_t base)
{
	uint8_t bases[FDT_AREAS];
	int ret;

	wake(s);
	if ((ret = cmd(s, 0xc0)))
		return ret;
	usleep(1000);
	memset(bases, base, sizeof(bases));
	if ((ret = mode_block(s, bases)))
		return ret;
	return cmd(s, 0xc1);
}

int nfp_sensor_arm(struct nfp_sensor *s)
{
	uint8_t raw[2 * FDT_AREAS], bases[FDT_AREAS];
	int ret, i;

	wake(s);
	/* one detect sample of the sensor as it is now gives the bases */
	if ((ret = cmd(s, 0xc0)))
		return ret;
	usleep(1000);
	memset(bases, 0x80, sizeof(bases));
	mode_block(s, bases);
	reg_write(s, 0x120, 0x0400);
	reg_write(s, 0x022, 0x2010);
	cmd(s, 0xc1);
	usleep(1000);
	cmd(s, 0xa1);
	usleep(6000);
	cmd(s, 0xc0);
	usleep(1000);
	if ((ret = reg_read(s, 0x0a2, raw, sizeof(raw))))
		return ret;
	for (i = 0; i < FDT_AREAS; i++)
		bases[i] = (raw[2 * i] << 8 | raw[2 * i + 1]) >> 1;
	/* the block also clears pending interrupts (0x124) and enables the detect ones (0x120) */
	if ((ret = mode_block(s, bases)))
		return ret;
	return cmd(s, 0xc1);
}

int nfp_sensor_disarm(struct nfp_sensor *s, int fired)
{
	int ret, v = 0;

	/* registers only read back once the chip has raised its line */
	if (fired) {
		v = reg_read16(s, 0x126);
		if (v < 0)
			return v;
		reg_write(s, 0x124, v);
	}
	if ((ret = cmd(s, 0xc0)))
		return ret;
	usleep(1000);
	if ((ret = mode_block(s, NULL)))
		return ret;
	return v;
}

void nfp_sensor_sleep(struct nfp_sensor *s)
{
	cmd(s, 0xc0);
	usleep(1000);
	cmd(s, 0xc8);
	s->asleep = 1;
}

static int read_otp(struct nfp_sensor *s, uint8_t *otp)
{
	int i, v;

	/* register 0x102 only ever takes 0x20/0x21/0x22: other values may program the OTP */
	for (i = 0; i < 32; i++) {
		reg_write(s, 0x102, 0x20);
		reg_write(s, 0x104, i >> 2);
		reg_write(s, 0x102, 0x21);
		reg_write(s, 0x102, 0x20);
		reg_write(s, 0x104, (i & 3) << 8);
		reg_write(s, 0x102, 0x22);
		reg_write(s, 0x102, 0x20);
		v = reg_read16(s, 0x106);
		if (v < 0)
			return v;
		otp[i] = v;
	}
	return 0;
}

int nfp_sensor_open(struct nfp_sensor **out, const char *dev, unsigned int speed_hz)
{
	struct nfp_sensor *s = calloc(1, sizeof(*s));
	uint8_t mode = SPI_MODE_0, id[4], otp[32];
	int ret;

	if (!s)
		return -ENOMEM;
	s->speed = speed_hz;
	s->fd = open(dev, O_RDWR | O_CLOEXEC);
	if (s->fd < 0) {
		ret = -errno;
		goto err;
	}
	if (ioctl(s->fd, SPI_IOC_WR_MODE, &mode) < 0) {
		ret = -errno;
		goto err_close;
	}
	/* it may have been left asleep or armed: neither answers a register read */
	s->asleep = 1;
	wake(s);
	if ((ret = reg_read(s, 0, id, 4)))
		goto err_close;
	if (id[2] != 0x00 || id[3] != 0x22 || id[0] != 0x02) {	/* 0x002202xx */
		ret = -ENODEV;
		goto err_close;
	}
	reg_write(s, 0x124, 0x0d00);
	reg_write(s, 0x204, 0x0000);
	cmd(s, 0xc0);
	usleep(10000);
	if (!read_otp(s, otp) && otp[0x16] && otp[0x16] + otp[0x17] == 0xff)
		s->dac = ((otp[0x16] >> 4) + 1) * 0x10;
	*out = s;
	return 0;
err_close:
	close(s->fd);
err:
	free(s);
	return ret;
}

void nfp_sensor_close(struct nfp_sensor *s)
{
	if (!s)
		return;
	cmd(s, 0xc0);
	close(s->fd);
	free(s);
}

int nfp_sensor_calibrate_once(struct nfp_sensor *s, int force)
{
	static _Thread_local uint16_t f[4][NFP_PIXELS];
	static _Thread_local float bg[NFP_PIXELS];
	float noise = 0, t;
	int i, k, ret;

	for (k = 0; k < 4; k++)
		if ((ret = good_frame(s, f[k])))
			return ret;
	for (i = 0; i < NFP_PIXELS; i++)
		bg[i] = (f[0][i] + f[1][i] + f[2][i] + f[3][i]) / 4.0f;
	for (k = 0; k < 4; k++) {
		float c = contact_bg(bg, f[k]);

		if (c > noise)
			noise = c;
	}
	if (noise > 15)
		return -EBUSY;
	/* a finger lying still looks like an empty sensor, except against the old background */
	if (!force && s->have_bg && contact(s, f[0]) >= s->threshold)
		return -EBUSY;
	t = 8 * noise;
	memcpy(s->bg, bg, sizeof(bg));
	s->noise = noise;
	s->threshold = t < 60 ? 60 : t > 150 ? 150 : t;
	s->have_bg = 1;
	s->quiet = 0;
	return 0;
}

int nfp_sensor_calibrate(struct nfp_sensor *s)
{
	int tries, ret;

	for (tries = 0; tries < 10; tries++) {
		ret = nfp_sensor_calibrate_once(s, 1);
		if (ret != -EBUSY)
			return ret;
		usleep(300000);
	}
	return -EBUSY;
}

int nfp_sensor_contact(struct nfp_sensor *s, float *score)
{
	uint16_t px[NFP_PIXELS];
	float c;
	int ret, i;

	if (!s->have_bg && (ret = nfp_sensor_calibrate(s)))
		return ret;
	if ((ret = good_frame(s, px)))
		return ret;
	c = contact(s, px);
	if (score)
		*score = c;
	if (c < s->threshold / 3) {
		/* the empty sensor drifts with temperature: follow it slowly */
		if (++s->quiet >= 8)
			for (i = 0; i < NFP_PIXELS; i++)
				s->bg[i] += (px[i] - s->bg[i]) / 8;
	} else {
		s->quiet = 0;
	}
	return c >= s->threshold;
}

int nfp_sensor_touch(struct nfp_sensor *s, int16_t *diff, int timeout_ms, const volatile int *cancel)
{
	int64_t end = now_ms() + timeout_ms;
	uint16_t px[NFP_PIXELS];
	float c, c2;
	int ret, i, k;

	if (!s->have_bg && (ret = nfp_sensor_calibrate(s)))
		return ret;
	for (;;) {
		for (;;) {
			if (cancel && *cancel)
				return -ECANCELED;
			if (timeout_ms >= 0 && now_ms() > end)
				return -ETIMEDOUT;
			ret = nfp_sensor_contact(s, &c);
			if (ret < 0)
				return ret;
			if (ret)
				break;
			usleep(15000);
		}
		/* settled when the contact score rises by less than 3 % (two to six frames) */
		for (k = 0; k < 6; k++) {
			if ((ret = good_frame(s, px)))
				return ret;
			c2 = contact(s, px);
			if (k >= 1 && c2 < c * 1.03f) {
				c = c2;
				break;
			}
			c = c2;
		}
		if (c >= s->threshold)
			break;		/* else: lifted while settling */
	}
	for (i = 0; i < NFP_PIXELS; i++) {
		float d = s->bg[i] - px[i];

		diff[i] = d > 32767 ? 32767 : d < -32768 ? -32768 : (int16_t)(d + (d < 0 ? -0.5f : 0.5f));
	}
	return 0;
}

int nfp_sensor_lift(struct nfp_sensor *s, int timeout_ms, const volatile int *cancel)
{
	int64_t end = now_ms() + timeout_ms;
	float c;
	int ret;

	for (;;) {
		if (cancel && *cancel)
			return -ECANCELED;
		if (timeout_ms >= 0 && now_ms() > end)
			return -ETIMEDOUT;
		ret = nfp_sensor_contact(s, &c);
		if (ret < 0)
			return ret;
		if (c < s->threshold / 2)
			return 0;
		usleep(15000);
	}
}
