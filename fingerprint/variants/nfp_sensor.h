/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Fingerprint sensors of the Redmi Note 4 MTK through spidev (SPI1 CS0, power GPIO139, reset
 * GPIO43, interrupt GPIO86; the same pins for all three module variants). nfp_sensor_open()
 * probes Goodix GF3208, then FPC1022/FPC1035, then the Leadcore LC1550 module (ICN7153 chip)
 * and reports the image geometry of the one it found.
 *
 * Variant of android/hal/core/nfp_sensor.h (research only): the
 * calls are the same, apart from nfp_sensor_geometry() and nfp_sensor_has_detect(), and
 * nfp_sensor_touch() fills w * h values of that geometry instead of a fixed 108 x 88.
 */
#ifndef NFP_SENSOR_H
#define NFP_SENSOR_H

#include <stdint.h>

#include "nfp_match.h"

struct nfp_sensor;

enum nfp_chip {
	NFP_CHIP_GF3208 = 1,
	NFP_CHIP_FPC1022 = 2,	/* also reports FPC1035 (same 112 x 88 recipe in FPC's driver) */
	NFP_CHIP_ICN7153 = 3,	/* the "LC1550" (Leadcore) module */
};

struct nfp_geometry {
	enum nfp_chip chip;
	const char *name;	/* "gf3208", "fpc1022", "icn7153" */
	int w, h;		/* landscape, w >= h; a frame is w * h values, row by row */
	int dpi;
	int crop;		/* border the matcher should leave out: nfp_match_setup(w, h, crop) */
	unsigned int hwid;	/* chip ID as read (Goodix: the 32-bit word) */
	unsigned int rev;	/* chip revision where the chip has one, else 0 */
};

/*
 * 0 or -errno; -ENODEV if no known chip answers. spidev's bufsiz must be at least 16384 (the
 * Goodix frame is one 14,260-byte transfer, the others 9,858). @speed_hz is capped at the
 * chip's limit (GF3208 8 MHz as measured, FPC1022 5 MHz, ICN7153 8 MHz from vendor tables).
 */
int nfp_sensor_open(struct nfp_sensor **out, const char *dev, unsigned int speed_hz);
void nfp_sensor_close(struct nfp_sensor *s);
const struct nfp_geometry *nfp_sensor_geometry(const struct nfp_sensor *s);

/* 1 if nfp_sensor_arm() works on this chip (it raises GPIO86 by itself on a touch) */
int nfp_sensor_has_detect(const struct nfp_sensor *s);

/*
 * Background from the empty sensor, up to ten attempts over three seconds. -EBUSY if the
 * reading does not hold still (finger on it); an earlier background is then kept.
 */
int nfp_sensor_calibrate(struct nfp_sensor *s);

/*
 * One attempt (four frames). Without @force a still reading that differs from the background
 * we have by a finger's worth is refused as well (-EBUSY): a resting finger must not become
 * the background.
 */
int nfp_sensor_calibrate_once(struct nfp_sensor *s, int force);

/* One frame: contact score against the background (0 = empty) in @score; 1 if a finger is on. */
int nfp_sensor_contact(struct nfp_sensor *s, float *score);

/*
 * Wait for a finger, let it settle, return background minus frame in @diff (w * h values).
 * 0, -ETIMEDOUT, -ECANCELED (*@cancel became non-zero) or another -errno.
 */
int nfp_sensor_touch(struct nfp_sensor *s, int16_t *diff, int timeout_ms, const volatile int *cancel);

/*
 * Let the chip watch for a finger by itself (only where nfp_sensor_has_detect(); -EOPNOTSUPP
 * otherwise): it raises its interrupt line (GPIO86, with our device tree a KEY_PROG4 press on
 * the gpio-keys input device) on a touch. No other call may be made while armed except
 * nfp_sensor_disarm(); with @fired (the line went high) it acknowledges the event and returns
 * the event in the Goodix convention: 0x002 touch, 0x080 the reading moved the other way.
 */
int nfp_sensor_arm(struct nfp_sensor *s);
int nfp_sensor_disarm(struct nfp_sensor *s, int fired);

/* Lowest power we know for the chip; the next call that needs the chip wakes it. */
void nfp_sensor_sleep(struct nfp_sensor *s);

/* Wait until the finger is gone. Same return values. */
int nfp_sensor_lift(struct nfp_sensor *s, int timeout_ms, const volatile int *cancel);

#endif
