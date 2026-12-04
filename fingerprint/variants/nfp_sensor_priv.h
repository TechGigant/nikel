/* SPDX-License-Identifier: Apache-2.0 */
/* Between the common sensor code (nfp_sensor.c) and the chip backends. */
#ifndef NFP_SENSOR_PRIV_H
#define NFP_SENSOR_PRIV_H

#include <stdint.h>

#include "nfp_sensor.h"

#define NFP_PROBE_HZ	1000000u	/* identification always at 1 MHz */

struct nfp_backend {
	const char *name;
	enum nfp_chip chip;
	int w, h, dpi, crop;
	unsigned int max_hz;
	/*
	 * Contact detection on frame differences, in this chip's pixel counts: calibration is
	 * refused above @noise_max; the contact threshold is 8 x noise, clamped to [thr_min,
	 * thr_max]. Measured for the GF3208 only.
	 */
	float noise_max, thr_min, thr_max;
	/*
	 * 0 if it is this chip (fills s->geo.hwid/rev), -ENODEV if not. Pass 0 may only read;
	 * pass 1 may also send the chip's own wake-up or reset first.
	 */
	int (*probe)(struct nfp_sensor *s, int pass);
	int (*init)(struct nfp_sensor *s);			/* after a probe or a wake */
	int (*frame)(struct nfp_sensor *s, uint16_t *px);	/* w * h, landscape */
	int (*arm)(struct nfp_sensor *s);			/* NULL: no own detection known */
	int (*disarm)(struct nfp_sensor *s, int fired);
	void (*sleep)(struct nfp_sensor *s);
	int (*wake)(struct nfp_sensor *s);
	void (*close)(struct nfp_sensor *s);
};

extern const struct nfp_backend nfp_goodix, nfp_fpc1022, nfp_icn7153;

typedef int (*nfp_xfer_fn)(void *ctx, const uint8_t *tx, uint8_t *rx, unsigned int len,
			   unsigned int hz);

struct nfp_sensor {
	int fd;
	nfp_xfer_fn xfer;	/* spidev, or a simulated chip in the tests */
	void *ctx;
	unsigned int speed;	/* for frames and setup, capped at the chip's limit */
	unsigned int cur_hz;	/* what transfers use right now */
	const struct nfp_backend *be;
	struct nfp_geometry geo;
	unsigned int dac;	/* GF3208: register 0x5c from the OTP */
	int asleep;
	float bg[NFP_MAX_PIXELS];
	float noise, threshold;
	int have_bg;
	int quiet;		/* frames in a row without a finger, for the background refresh */
};

int64_t nfp_now_ms(void);
void nfp_sleep_us(unsigned int us);
int nfp_xfer(struct nfp_sensor *s, const uint8_t *tx, uint8_t *rx, unsigned int len);
int nfp_cmd(struct nfp_sensor *s, uint8_t c);

/* for the tests: a sensor on a simulated bus */
int nfp_sensor_open_bus(struct nfp_sensor **out, nfp_xfer_fn xfer, void *ctx, unsigned int speed_hz);

#endif
