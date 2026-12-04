// SPDX-License-Identifier: Apache-2.0
/*
 * The sensor layer on a simulated bus: a crude FPC1022 or ICN7153 that answers the registers our
 * backends use, so probing, set-up, frames, the transposition and the common touch logic run on
 * the PC. Prints every transfer of the set-up and of the first frame (the byte sequences to
 * compare with README.txt), then a touch and its matcher coverage. It checks our code against
 * our own reading of the recipes, not against a chip.
 *   test_sensor fpc|icn|none
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "nfp_sensor_priv.h"

enum { NONE, FPC, ICN };

struct mock {
	int type;
	int irq, state;		/* interrupt register, status bits (0x0e idle) */
	int frames;		/* images read so far */
	int log;		/* transfers left to print */
};

static void image(struct mock *m, uint8_t *d, int rows, int cols)
{
	int r, c, finger = m->frames >= 6 && m->frames < 14;	/* a touch from the 7th image on */

	for (r = 0; r < rows; r++)
		for (c = 0; c < cols; c++) {
			int v = 200 + ((r * 7 + c * 3 + m->frames) % 3) - 1;

			if (finger && (r - rows / 2) * (r - rows / 2) + (c - cols / 2) * (c - cols / 2) < 40 * 40)
				v -= 60 + (int)(50 * sin((r + 0.4 * c) * 2 * M_PI / 9));
			d[r * cols + c] = v;
		}
	m->frames++;
}

static int xfer(void *ctx, const uint8_t *tx, uint8_t *rx, unsigned int len, unsigned int hz)
{
	struct mock *m = ctx;
	uint8_t c = tx[0], tmp[16];
	unsigned int i;

	if (m->log > 0) {
		m->log--;
		printf("  %5.2f MHz %5u:", hz / 1e6, len);
		for (i = 0; i < len && i < 12; i++)
			printf(" %02x", tx[i]);
		printf(len > 12 ? " ...\n" : "\n");
	}
	if (rx)
		memset(rx, 0, len);
	else
		rx = memset(tmp, 0, sizeof(tmp));	/* answers to writes go nowhere */
	if (m->type == NONE)
		return 0;
	if (len == 1) {			/* commands */
		if (c == 0xf8)
			m->irq = 0xff, m->state = 0x0e;
		else if ((m->type == FPC && c == 0xc0) || (m->type == ICN && c == 0x30))
			m->irq = 0x20;
		else if ((m->type == FPC && (c == 0x28 || c == 0x2c)) || (m->type == ICN && (c == 0x34 || c == 0x38)))
			m->state = 0;
		return 0;
	}
	if (m->type == FPC) {
		if (c == 0xfc && len == 3)
			rx[1] = 0x01, rx[2] = 0x11;
		else if (c == 0x18)
			rx[1] = m->irq;
		else if (c == 0x1c)
			rx[1] = m->irq, m->irq = 0;
		else if (c == 0x14)
			rx[2] = m->state;
		else if (c == 0xc4 && len == 2 + 112 * 88)
			image(m, rx + 2, 88, 112);
	} else {
		if (c == 0x00 && len == 3)
			rx[1] = 0x71, rx[2] = 0x53;
		else if (c == 0x04 && len == 3)
			rx[1] = 0x00, rx[2] = 0x14;
		else if (c == 0x18)
			rx[1] = m->irq;
		else if (c == 0x1c)
			rx[1] = m->irq, m->irq = 0;
		else if (c == 0x14)
			rx[1] = m->state;
		else if (c == 0x2c && len == 2 + 112 * 88)
			image(m, rx + 2, 112, 88);
	}
	return 0;
}

int main(int argc, char **argv)
{
	struct mock m = { .type = NONE, .log = 60 };
	static int16_t diff[NFP_MAX_PIXELS];
	const struct nfp_geometry *g;
	struct nfp_sensor *s;
	struct nfp_probe *p;
	float score;
	int ret;

	if (argc > 1 && !strcmp(argv[1], "fpc"))
		m.type = FPC;
	else if (argc > 1 && !strcmp(argv[1], "icn"))
		m.type = ICN;
	printf("open (probe, set-up, transfers as sent):\n");
	ret = nfp_sensor_open_bus(&s, xfer, &m, 8000000);
	if (ret) {
		printf("open: %s\n", strerror(-ret));
		return m.type == NONE ? 0 : 1;
	}
	g = nfp_sensor_geometry(s);
	printf("chip %s, hwid 0x%04x rev 0x%02x, %d x %d at %d dpi, crop %d, own detection %s\n",
	       g->name, g->hwid, g->rev, g->w, g->h, g->dpi, g->crop,
	       nfp_sensor_has_detect(s) ? "yes" : "no");
	m.log = 16;
	printf("first frame of the calibration:\n");
	ret = nfp_sensor_calibrate(s);
	m.log = 0;
	printf("calibrate: %d, noise %.2f, threshold %.2f\n", ret, s->noise, s->threshold);
	ret = nfp_sensor_touch(s, diff, 2000, NULL);
	printf("touch: %d after %d images\n", ret, m.frames);
	if (ret)
		return 1;
	if (nfp_match_setup(g->w, g->h, g->crop))
		return 1;
	p = nfp_probe_new(diff);
	printf("coverage of the touch: %.3f\n", nfp_probe_coverage(p));
	nfp_probe_free(p);
	ret = nfp_sensor_lift(s, 2000, NULL);
	printf("lift: %d after %d images\n", ret, m.frames);
	nfp_sensor_sleep(s);
	printf("asleep, status 0x%02x\n", m.state);
	ret = nfp_sensor_contact(s, &score);
	printf("contact after sleep: %d (score %.2f), status 0x%02x\n", ret, score, m.state);
	if (nfp_sensor_has_detect(s)) {
		printf("arm: %d\n", nfp_sensor_arm(s));
		printf("disarm: %d\n", nfp_sensor_disarm(s, 0));
	}
	nfp_sensor_close(s);
	return 0;
}
