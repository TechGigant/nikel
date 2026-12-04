// SPDX-License-Identifier: Apache-2.0
/*
 * For a volunteer with a Redmi Note 4 MTK whose fingerprint sensor is not the GF3208: tells
 * which chip it is and measures what our stack needs, printing numbers only. It never writes
 * an image anywhere (fingerprint images are personal data; the output may be sent back).
 *
 *   nfp_variant_tool id [DEV]              read-only: the three ID reads, raw bytes
 *   nfp_variant_tool stats [DEV] [N]       chip, empty-sensor statistics, then N touches of one
 *                                          finger and N of another, and the matcher's scores
 *   nfp_variant_tool detect [DEV] EVDEV    the chip's own finger detection (where it has one):
 *                                          arm, wait for the KEY_PROG4 of gpio-keys, 3 times
 *   nfp_variant_tool sleep [DEV]           sleep, wake, frame: does the chip come back
 * DEV defaults to /dev/spidev0.0 (spidev loaded with bufsiz=16384 or more).
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/spi/spidev.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "nfp_sensor_priv.h"

#define MAXT 20

static int16_t touches[2 * MAXT][NFP_MAX_PIXELS];

static int raw(int fd, const uint8_t *tx, uint8_t *rx, unsigned int len)
{
	struct spi_ioc_transfer t = {
		.tx_buf = (unsigned long)tx, .rx_buf = (unsigned long)rx, .len = len,
		.speed_hz = NFP_PROBE_HZ, .bits_per_word = 8,
	};

	return ioctl(fd, SPI_IOC_MESSAGE(1), &t) < 0 ? -errno : 0;
}

static void hex(const char *what, const uint8_t *b, int n)
{
	int i;

	printf("%-44s", what);
	for (i = 0; i < n; i++)
		printf(" %02x", b[i]);
	printf("\n");
}

/* the probes' first reads, nothing else: no command, no write */
static int cmd_id(const char *dev)
{
	uint8_t tx[8] = { 0 }, rx[8];
	uint8_t mode = SPI_MODE_0;
	int fd = open(dev, O_RDWR);

	if (fd < 0 || ioctl(fd, SPI_IOC_WR_MODE, &mode) < 0) {
		perror(dev);
		return 1;
	}
	tx[0] = 0xf0;
	raw(fd, tx, rx, 3);
	tx[0] = 0xf1;
	raw(fd, tx, rx, 5);
	hex("Goodix ID (GF3208: 02 a0 00 22)", rx + 1, 4);
	memset(tx, 0, sizeof(tx));
	tx[0] = 0xfc;
	raw(fd, tx, rx, 3);
	hex("FPC HWID 0xfc (FPC1022: 01 11, 1035: 81 1x)", rx + 1, 2);
	tx[0] = 0x00;
	raw(fd, tx, rx, 3);
	hex("ICN HWID 0x00 (ICN7153: 71 53 or f1 5x)", rx + 1, 2);
	tx[0] = 0x14;
	raw(fd, tx, rx, 3);
	hex("FPC/ICN status 0x14 (idle: bits 0x0e)", rx + 1, 2);
	close(fd);
	return 0;
}

static int cmp_f(const void *a, const void *b)
{
	float d = *(const float *)a - *(const float *)b;

	return d < 0 ? -1 : d > 0;
}

static float pct(float *v, int n, float p)
{
	qsort(v, n, sizeof(float), cmp_f);
	return v[(int)(p * (n - 1) + 0.5f)];
}

static void empty_stats(struct nfp_sensor *s)
{
	static float v[NFP_MAX_PIXELS], col[NFP_MAX_W], row[NFP_MAX_H];
	int x, y, w = s->geo.w, h = s->geo.h, n = w * h, bad = 0;
	double sum = 0, sq = 0;
	float med, mad;

	for (y = 0; y < h; y++)
		row[y] = 0;
	for (x = 0; x < w; x++)
		col[x] = 0;
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++) {
			float b = s->bg[y * w + x];

			v[y * w + x] = b;
			sum += b;
			sq += b * b;
			col[x] += b / h;
			row[y] += b / w;
		}
	printf("empty: mean %.1f sd %.1f, p1 %.1f median %.1f p99 %.1f; frame noise (contact score of "
	       "empty frames) %.2f -> contact threshold %.2f\n", sum / n, sqrt(sq / n - sum * sum / n / n),
	       pct(v, n, 0.01f), med = pct(v, n, 0.5f), pct(v, n, 0.99f), s->noise, s->threshold);
	for (x = 0; x < n; x++)
		v[x] = fabsf(s->bg[x] - med);
	mad = pct(v, n, 0.5f);
	for (x = 0; x < n; x++)
		bad += fabsf(s->bg[x] - med) > 8 * (mad > 0.5f ? mad : 0.5f);
	printf("empty: %d pixels further than 8 MAD (%.1f) from the median\n", bad, mad);
	printf("empty: column means");
	for (x = 0; x < w; x++)
		printf("%s%.0f", x % 16 ? " " : "\n  ", col[x]);
	printf("\nempty: row means");
	for (y = 0; y < h; y++)
		printf("%s%.0f", y % 16 ? " " : "\n  ", row[y]);
	printf("\n");
}

static void touch_stats(int k, const int16_t *d, int n, float coverage, int ms)
{
	static float v[NFP_MAX_PIXELS];
	double sum = 0, sq = 0;
	int i;

	for (i = 0; i < n; i++) {
		v[i] = d[i];
		sum += d[i];
		sq += (double)d[i] * d[i];
	}
	printf("touch %2d: %4d ms, difference mean %.1f sd %.1f p5 %.0f p95 %.0f, coverage %.3f\n", k,
	       ms, sum / n, sqrt(sq / n - sum * sum / n / n), pct(v, n, 0.05f), pct(v, n, 0.95f), coverage);
}

static int cmd_stats(struct nfp_sensor *s, int n)
{
	const struct nfp_geometry *g = nfp_sensor_geometry(s);
	struct nfp_ref *refs[2 * MAXT];
	int64_t t0;
	int f, k, i, j, ret;

	if (n > MAXT)
		n = MAXT;
	t0 = nfp_now_ms();
	if ((ret = nfp_sensor_calibrate(s))) {
		printf("calibration failed: %s (finger on the sensor?)\n", strerror(-ret));
		return 1;
	}
	printf("calibration: %lld ms for at least 4 frames\n", (long long)(nfp_now_ms() - t0));
	empty_stats(s);
	if (nfp_match_setup(g->w, g->h, g->crop))
		return 1;
	for (f = 0; f < 2; f++) {
		printf("\n%s finger: touch the sensor %d times, lift in between\n", f ? "ANOTHER" : "ONE", n);
		fflush(stdout);
		for (k = 0; k < n; k++) {
			struct nfp_probe *p;

			t0 = nfp_now_ms();
			ret = nfp_sensor_touch(s, touches[f * n + k], 30000, NULL);
			if (ret) {
				printf("touch: %s\n", strerror(-ret));
				return 1;
			}
			p = nfp_probe_new(touches[f * n + k]);
			touch_stats(k + 1, touches[f * n + k], g->w * g->h, nfp_probe_coverage(p),
				    (int)(nfp_now_ms() - t0));
			nfp_probe_free(p);
			fflush(stdout);
			nfp_sensor_lift(s, 30000, NULL);
		}
	}
	for (i = 0; i < 2 * n; i++)
		refs[i] = nfp_ref_new(touches[i]);
	/* every touch against every other: same finger = genuine, other finger = impostor */
	printf("\nscores (exhaustive, one reference each):\n");
	for (i = 0; i < 2 * n; i++) {
		struct nfp_probe *p = nfp_probe_new(touches[i]);

		for (j = 0; j < 2 * n; j++)
			if (j != i)
				printf("%s %d %d %.3f\n", (i < n) == (j < n) ? "genuine" : "impostor", i, j,
				       nfp_score_full(p, refs[j]));
		nfp_probe_free(p);
	}
	/* and as the service does it: each touch of finger 1 searched among the other n - 1 */
	printf("\nsearch (as the service: probe against the rest of its finger / the other finger):\n");
	for (i = 0; i < n; i++) {
		struct nfp_probe *p = nfp_probe_new(touches[i]);
		struct nfp_ref *own[MAXT];
		int m = 0, best;

		for (j = 0; j < n; j++)
			if (j != i)
				own[m++] = refs[j];
		printf("probe %d: own %.3f other %.3f\n", i, nfp_search(p, own, m, 2.0f, 2, &best),
		       nfp_search(p, refs + n, n, 2.0f, 2, &best));
		nfp_probe_free(p);
	}
	for (i = 0; i < 2 * n; i++)
		nfp_ref_free(refs[i]);
	return 0;
}

static int cmd_detect(struct nfp_sensor *s, const char *evdev)
{
	int k, fd = open(evdev, O_RDONLY | O_NONBLOCK);

	if (fd < 0) {
		perror(evdev);
		return 1;
	}
	if (!nfp_sensor_has_detect(s)) {
		printf("%s: no finger detection of its own known\n", s->geo.name);
		return 1;
	}
	for (k = 0; k < 3; k++) {
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		struct input_event ev;
		int fired = 0, ret, v;
		int64_t t0;

		while (read(fd, &ev, sizeof(ev)) == sizeof(ev))
			;
		if ((ret = nfp_sensor_arm(s))) {
			printf("arm: %s\n", strerror(-ret));
			return 1;
		}
		printf("armed: touch the sensor (30 s)\n");
		fflush(stdout);
		t0 = nfp_now_ms();
		while (!fired && nfp_now_ms() - t0 < 30000 && poll(&pfd, 1, 1000) >= 0)
			while (read(fd, &ev, sizeof(ev)) == sizeof(ev))
				if (ev.type == EV_KEY && ev.code == KEY_PROG4 && ev.value == 1)
					fired = 1;
		v = nfp_sensor_disarm(s, fired);
		printf("%s after %lld ms, event 0x%03x\n", fired ? "line rose" : "nothing",
		       (long long)(nfp_now_ms() - t0), v < 0 ? 0 : v);
		nfp_sensor_lift(s, 10000, NULL);
	}
	return 0;
}

static int cmd_sleep(struct nfp_sensor *s)
{
	float c;
	int64_t t0;
	int ret;

	if ((ret = nfp_sensor_calibrate(s)))
		return 1;
	nfp_sensor_sleep(s);
	printf("asleep for 5 s (measure the current now if you can)\n");
	fflush(stdout);
	sleep(5);
	t0 = nfp_now_ms();
	ret = nfp_sensor_contact(s, &c);
	printf("woken: %s in %lld ms, contact score %.2f (empty sensor: below %.2f)\n",
	       ret < 0 ? strerror(-ret) : "frame", (long long)(nfp_now_ms() - t0), c, s->threshold);
	return ret < 0;
}

int main(int argc, char **argv)
{
	const char *dev = "/dev/spidev0.0";
	const struct nfp_geometry *g;
	struct nfp_sensor *s;
	int ret;

	if (argc < 2) {
		fprintf(stderr, "nfp_variant_tool id|stats|detect|sleep [DEV] [N|EVDEV]\n");
		return 2;
	}
	if (argc > 2)
		dev = argv[2];
	if (!strcmp(argv[1], "id"))
		return cmd_id(dev);
	ret = nfp_sensor_open(&s, dev, 8000000);
	if (ret) {
		printf("open: %s (run \"id\" and send its output)\n", strerror(-ret));
		return 1;
	}
	g = nfp_sensor_geometry(s);
	printf("chip %s, hwid 0x%04x, revision 0x%02x, %d x %d, %u Hz\n", g->name, g->hwid, g->rev,
	       g->w, g->h, s->cur_hz);
	if (!strcmp(argv[1], "stats"))
		ret = cmd_stats(s, argc > 3 ? atoi(argv[3]) : 10);
	else if (!strcmp(argv[1], "detect") && argc > 3)
		ret = cmd_detect(s, argv[3]);
	else if (!strcmp(argv[1], "sleep"))
		ret = cmd_sleep(s);
	else
		ret = 2;
	nfp_sensor_close(s);
	return ret;
}
