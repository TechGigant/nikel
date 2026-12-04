/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Goodix GF3208 ("Milan F", chip ID 0x2202) through spidev: frames, a background of the empty
 * sensor, finger detection by polling. Register recipe from the open libfprint driver's
 * protocol notes for the same die (goodix-gxfp3200-linux, docs/PROTOCOL.md), checked on the
 * phone.
 */
#ifndef NFP_SENSOR_H
#define NFP_SENSOR_H

#include <stdint.h>

#include "nfp_match.h"

struct nfp_sensor;

/* 0 or -errno. spidev's bufsiz must be at least 16384 (the frame is one 14,260-byte transfer). */
int nfp_sensor_open(struct nfp_sensor **out, const char *dev, unsigned int speed_hz);
void nfp_sensor_close(struct nfp_sensor *s);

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
 * Wait for a finger, let it settle, return background minus frame in @diff (NFP_PIXELS).
 * 0, -ETIMEDOUT, -ECANCELED (*@cancel became non-zero) or another -errno.
 */
int nfp_sensor_touch(struct nfp_sensor *s, int16_t *diff, int timeout_ms, const volatile int *cancel);

/*
 * Let the chip watch for a finger by itself: it raises its interrupt line (GPIO86, with our
 * device tree a KEY_PROG4 press on the gpio-keys input device) on a touch, and also when the
 * reading drifts the other way. The sensor as it is at this moment becomes the reference, so a
 * finger resting on it is only noticed after it has left and come back. No other call may be
 * made while armed except nfp_sensor_disarm(); with @fired (the line went high) it acknowledges
 * the event and returns the interrupt status: 0x002 touch, 0x080 the reading moved the other
 * way (a finger that was on the sensor when it was armed has left).
 */
int nfp_sensor_arm(struct nfp_sensor *s);
int nfp_sensor_disarm(struct nfp_sensor *s, int fired);

/* For testing the interrupt path: armed with one given base for all areas (0xff fires at once). */
int nfp_sensor_arm_with(struct nfp_sensor *s, uint8_t base);

/* Lowest power; the next call that needs the chip wakes it. */
void nfp_sensor_sleep(struct nfp_sensor *s);

/* Wait until the finger is gone. Same return values. */
int nfp_sensor_lift(struct nfp_sensor *s, int timeout_ms, const volatile int *cancel);

#endif
