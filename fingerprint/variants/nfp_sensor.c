// SPDX-License-Identifier: Apache-2.0
/*
 * Common part of the sensor layer: probing, background, contact detection and settling on frame
 * differences (the method of android/hal/core/nfp_sensor.c, unchanged for the GF3208), and the
 * calls that go to the backend.
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/spi/spidev.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "nfp_sensor_priv.h"

#define BORDER	4		/* left out of the contact score */

/* GF3208 first: the only chip tested, and its probe is a plain read on the other chips too */
static const struct nfp_backend *const backends[] = { &nfp_goodix, &nfp_fpc1022, &nfp_icn7153 };
#define NBACKENDS	((int)(sizeof(backends) / sizeof(backends[0])))

int64_t nfp_now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void nfp_sleep_us(unsigned int us)
{
	usleep(us);
}

static int spidev_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, unsigned int len, unsigned int hz)
{
	struct spi_ioc_transfer t = {
		.tx_buf = (unsigned long)tx, .rx_buf = (unsigned long)rx, .len = len,
		.speed_hz = hz, .bits_per_word = 8,
	};

	return ioctl(*(int *)ctx, SPI_IOC_MESSAGE(1), &t) < 0 ? -errno : 0;
}

/*
 * NFP_TRACE=1 in the environment: every register access to stderr (sent and received bytes);
 * image transfers only by their first two bytes and length, so a trace holds no image.
 */
static void trace(const uint8_t *tx, const uint8_t *rx, unsigned int len, int ret)
{
	static int on = -1;
	unsigned int i, n = len > 16 ? 2 : len;

	if (on < 0)
		on = getenv("NFP_TRACE") != NULL;
	if (!on)
		return;
	fprintf(stderr, "spi %5u tx", len);
	for (i = 0; i < n; i++)
		fprintf(stderr, " %02x", tx[i]);
	if (rx && len <= 16) {
		fprintf(stderr, " rx");
		for (i = 0; i < n; i++)
			fprintf(stderr, " %02x", rx[i]);
	}
	fprintf(stderr, ret ? " err %d\n" : "\n", ret);
}

int nfp_xfer(struct nfp_sensor *s, const uint8_t *tx, uint8_t *rx, unsigned int len)
{
	int ret = s->xfer(s->ctx, tx, rx, len, s->cur_hz);

	trace(tx, rx, len, ret);
	return ret;
}

int nfp_cmd(struct nfp_sensor *s, uint8_t c)
{
	return nfp_xfer(s, &c, NULL, 1);
}

static int probe_all(struct nfp_sensor *s)
{
	int pass, i;

	s->cur_hz = NFP_PROBE_HZ;
	for (pass = 0; pass < 2; pass++)
		for (i = 0; i < NBACKENDS; i++) {
			memset(&s->geo, 0, sizeof(s->geo));
			if (backends[i]->probe(s, pass))
				continue;
			s->be = backends[i];
			s->geo.chip = s->be->chip;
			s->geo.name = s->be->name;
			s->geo.w = s->be->w;
			s->geo.h = s->be->h;
			s->geo.dpi = s->be->dpi;
			s->geo.crop = s->be->crop;
			s->cur_hz = s->speed < s->be->max_hz ? s->speed : s->be->max_hz;
			return s->be->init(s);
		}
	return -ENODEV;
}

int nfp_sensor_open_bus(struct nfp_sensor **out, nfp_xfer_fn xfer, void *ctx, unsigned int speed_hz)
{
	struct nfp_sensor *s = calloc(1, sizeof(*s));
	int ret;

	if (!s)
		return -ENOMEM;
	s->fd = -1;
	s->xfer = xfer;
	s->ctx = ctx;
	s->speed = speed_hz;
	ret = probe_all(s);
	if (ret) {
		free(s);
		return ret;
	}
	*out = s;
	return 0;
}

int nfp_sensor_open(struct nfp_sensor **out, const char *dev, unsigned int speed_hz)
{
	uint8_t mode = SPI_MODE_0;
	int *fd = malloc(sizeof(*fd)), ret;

	if (!fd)
		return -ENOMEM;
	*fd = open(dev, O_RDWR | O_CLOEXEC);
	if (*fd < 0) {
		ret = -errno;
		free(fd);
		return ret;
	}
	if (ioctl(*fd, SPI_IOC_WR_MODE, &mode) < 0) {
		ret = -errno;
		goto err;
	}
	ret = nfp_sensor_open_bus(out, spidev_xfer, fd, speed_hz);
	if (ret)
		goto err;
	(*out)->fd = *fd;
	return 0;
err:
	close(*fd);
	free(fd);
	return ret;
}

void nfp_sensor_close(struct nfp_sensor *s)
{
	if (!s)
		return;
	if (s->be->close)
		s->be->close(s);
	if (s->fd >= 0) {
		close(s->fd);
		free(s->ctx);
	}
	free(s);
}

const struct nfp_geometry *nfp_sensor_geometry(const struct nfp_sensor *s)
{
	return &s->geo;
}

int nfp_sensor_has_detect(const struct nfp_sensor *s)
{
	return s->be->arm != NULL;
}

static int wake(struct nfp_sensor *s)
{
	int ret;

	if (!s->asleep)
		return 0;
	ret = s->be->wake(s);
	if (!ret)
		s->asleep = 0;
	return ret;
}

static int good_frame(struct nfp_sensor *s, uint16_t *px)
{
	int i, ret = wake(s);

	if (ret)
		return ret;
	ret = -EIO;
	for (i = 0; i < 5 && ret; i++)
		ret = s->be->frame(s, px);
	return ret;
}

static float contact_bg(const struct nfp_sensor *s, const float *bg, const uint16_t *px)
{
	int x, y, w = s->geo.w, h = s->geo.h;
	double sum = 0;

	for (y = BORDER; y < h - BORDER; y++)
		for (x = BORDER; x < w - BORDER; x++) {
			float d = bg[y * w + x] - px[y * w + x];

			sum += d < 0 ? -d : d;
		}
	return sum / ((h - 2 * BORDER) * (w - 2 * BORDER));
}

static float contact(const struct nfp_sensor *s, const uint16_t *px)
{
	return contact_bg(s, s->bg, px);
}

int nfp_sensor_arm(struct nfp_sensor *s)
{
	int ret;

	if (!s->be->arm)
		return -EOPNOTSUPP;
	if ((ret = wake(s)))
		return ret;
	return s->be->arm(s);
}

int nfp_sensor_disarm(struct nfp_sensor *s, int fired)
{
	if (!s->be->disarm)
		return -EOPNOTSUPP;
	return s->be->disarm(s, fired);
}

void nfp_sensor_sleep(struct nfp_sensor *s)
{
	if (s->asleep)
		return;
	s->be->sleep(s);
	s->asleep = 1;
}

int nfp_sensor_calibrate_once(struct nfp_sensor *s, int force)
{
	static _Thread_local uint16_t f[4][NFP_MAX_PIXELS];
	static _Thread_local float bg[NFP_MAX_PIXELS];
	int i, k, ret, n = s->geo.w * s->geo.h;
	float noise = 0, t;

	for (k = 0; k < 4; k++)
		if ((ret = good_frame(s, f[k])))
			return ret;
	for (i = 0; i < n; i++)
		bg[i] = (f[0][i] + f[1][i] + f[2][i] + f[3][i]) / 4.0f;
	for (k = 0; k < 4; k++) {
		float c = contact_bg(s, bg, f[k]);

		if (c > noise)
			noise = c;
	}
	if (noise > s->be->noise_max)
		return -EBUSY;
	/* a finger lying still looks like an empty sensor, except against the old background */
	if (!force && s->have_bg && contact(s, f[0]) >= s->threshold)
		return -EBUSY;
	t = 8 * noise;
	memcpy(s->bg, bg, n * sizeof(float));
	s->noise = noise;
	s->threshold = t < s->be->thr_min ? s->be->thr_min : t > s->be->thr_max ? s->be->thr_max : t;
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
	uint16_t px[NFP_MAX_PIXELS];
	int ret, i, n = s->geo.w * s->geo.h;
	float c;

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
			for (i = 0; i < n; i++)
				s->bg[i] += (px[i] - s->bg[i]) / 8;
	} else {
		s->quiet = 0;
	}
	return c >= s->threshold;
}

int nfp_sensor_touch(struct nfp_sensor *s, int16_t *diff, int timeout_ms, const volatile int *cancel)
{
	int64_t end = nfp_now_ms() + timeout_ms;
	uint16_t px[NFP_MAX_PIXELS];
	int ret, i, k, n = s->geo.w * s->geo.h;
	float c, c2;

	if (!s->have_bg && (ret = nfp_sensor_calibrate(s)))
		return ret;
	for (;;) {
		for (;;) {
			if (cancel && *cancel)
				return -ECANCELED;
			if (timeout_ms >= 0 && nfp_now_ms() > end)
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
	for (i = 0; i < n; i++) {
		float d = s->bg[i] - px[i];

		diff[i] = d > 32767 ? 32767 : d < -32768 ? -32768 : (int16_t)(d + (d < 0 ? -0.5f : 0.5f));
	}
	return 0;
}

int nfp_sensor_lift(struct nfp_sensor *s, int timeout_ms, const volatile int *cancel)
{
	int64_t end = nfp_now_ms() + timeout_ms;
	float c;
	int ret;

	for (;;) {
		if (cancel && *cancel)
			return -ECANCELED;
		if (timeout_ms >= 0 && nfp_now_ms() > end)
			return -ETIMEDOUT;
		ret = nfp_sensor_contact(s, &c);
		if (ret < 0)
			return ret;
		if (c < s->threshold / 2)
			return 0;
		usleep(15000);
	}
}
