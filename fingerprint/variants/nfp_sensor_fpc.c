// SPDX-License-Identifier: Apache-2.0
/*
 * FPC1022 (also FPC1035): 112 x 88 pixels of 8 bits. Register map, set-up values and sequences
 * are facts read from Fingerprint Cards' own GPL driver as MediaTek ships it for MT6797
 * (drivers/input/fingerprint/fpc/ in MediaTek's MT6797 3.18 kernel trees, identical in the
 * published trees checked); the stock nikel kernel registers
 * "FPC1022" as its FPC part. Comments name the source as file:line (V) or say I (inferred).
 * NOT RUN ON HARDWARE: nobody has an FPC unit yet.
 *
 * Bus (V fpc1020_common.c:1852-1972, fetch 2273-2367): one chip-select frame per access:
 * address byte, one dummy byte for registers 0x14 and 0xd0, then the data, most significant
 * byte first. Commands are a single byte.
 */
#include <errno.h>
#include <string.h>

#include "nfp_sensor_priv.h"

#define W	112		/* columns, 14 ADC groups of 8 (V fpc1020_common.c:56-57, 103) */
#define H	88		/* rows */

/* registers (V fpc1020_regs.h:13-62; the "fpc1022 specific" ones minus their 2000 offset) */
#define R_STATUS	0x14	/* 1 byte + dummy; bits 1..3 = 0x0e in idle, 0 asleep */
#define R_IRQ		0x18	/* 1 byte, read without clearing */
#define R_IRQ_CLR	0x1c	/* 1 byte, read and clear */
#define R_CAPT_SIZE	0x54	/* 4: first row, rows, first column, columns */
#define R_IMAGE_SETUP	0x5c	/* 1 */
#define R_IMG_RD	0x64	/* 1 */
#define R_SAMPLE_DLY	0x68	/* 9 on the 1022 */
#define R_PXL_RST_DLY	0x6c	/* 1 */
#define R_DRIVE_CONF	0x8c	/* 1 */
#define R_DRIVE_DLY	0x90	/* 8 on the 1022 */
#define R_ADC_WEIGHTS	0x98	/* 10 */
#define R_ADC_SETUP	0x9c	/* 5 */
#define R_ADC_SHIFT_GAIN 0xa0	/* 2: shift << 8 | gain */
#define R_PXL_CTRL	0xa8	/* 2 */
#define R_DET_THRES	0xd8	/* 10 on the 1022 */
#define R_DET_CNTR	0xdc	/* 4 on the 1022 */
#define R_HWID		0xfc	/* 2 */

/* commands (V fpc1020_common.h:91-99) */
#define C_WAIT_FINGER	0x24
#define C_SLEEP		0x28
#define C_DEEP_SLEEP	0x2c
#define C_IDLE		0x34
#define C_CAPTURE	0xc0
#define C_READ_IMAGE	0xc4
#define C_SOFT_RESET	0xf8

/* interrupt bits (V fpc1020_common.h:102-107) */
#define I_FINGER_DOWN	0x01
#define I_ERROR		0x04
#define I_NEW_DATA	0x20
#define I_CMD_DONE	0x80
#define I_REBOOT	0xff

/*
 * Analogue settings, "mux" 0 for images and 3 for finger detection (V fpc1020_common.c:252-268,
 * setup_default_1022: gain {2,2,2,2}, shift {10,10,10,10}, pxl_ctrl {0x1e,0x0e,0x0a,0x0a};
 * PXL_CTRL gets 0x0f00 added, FPC1020_PXL_BIAS_CTRL, fpc1020_common.h:76).
 */
#define GAIN_IMG	2
#define SHIFT_IMG	10
#define PXL_IMG		0x1e
#define GAIN_DET	2
#define SHIFT_DET	10
#define PXL_DET		0x0a

static int rd(struct nfp_sensor *s, uint8_t reg, uint8_t *val, unsigned int n)
{
	unsigned int dummy = reg == R_STATUS || reg == 0xd0;
	uint8_t tx[16] = { reg }, rx[16];
	int ret;

	if (n + 1 + dummy > sizeof(tx))
		return -EINVAL;
	ret = nfp_xfer(s, tx, rx, n + 1 + dummy);
	if (!ret)
		memcpy(val, rx + 1 + dummy, n);
	return ret;
}

static int rd8(struct nfp_sensor *s, uint8_t reg)
{
	uint8_t v;
	int ret = rd(s, reg, &v, 1);

	return ret ? ret : v;
}

/* @val: n bytes in bus order (most significant first) */
static int wr(struct nfp_sensor *s, uint8_t reg, const uint8_t *val, unsigned int n)
{
	uint8_t tx[16] = { reg };

	if (n + 1 > sizeof(tx))
		return -EINVAL;
	memcpy(tx + 1, val, n);
	return nfp_xfer(s, tx, NULL, n + 1);
}

static int wrn(struct nfp_sensor *s, uint8_t reg, uint64_t v, unsigned int n)
{
	uint8_t b[8];
	unsigned int i;

	for (i = 0; i < n; i++)
		b[i] = v >> (8 * (n - 1 - i));
	return wr(s, reg, b, n);
}

/* wait for any of @mask in the interrupt register (the driver waits for the line), then clear */
static int wait_irq(struct nfp_sensor *s, int mask, int timeout_ms)
{
	int64_t end = nfp_now_ms() + timeout_ms;
	int v;

	for (;;) {
		v = rd8(s, R_IRQ);
		if (v < 0)
			return v;
		if (v != I_REBOOT && (v & mask))
			return rd8(s, R_IRQ_CLR);
		if (nfp_now_ms() > end)
			return -ETIMEDOUT;
		nfp_sleep_us(500);
	}
}

static int probe(struct nfp_sensor *s, int pass)
{
	uint8_t id[2];
	unsigned int hwid;

	/* pass 1: a soft reset first, in case the chip sleeps (I: whether it answers asleep) */
	if (pass) {
		nfp_cmd(s, C_SOFT_RESET);
		nfp_sleep_us(5000);
	}
	if (rd(s, R_HWID, id, 2))
		return -ENODEV;
	hwid = id[0] << 8 | id[1];
	/*
	 * FPC1022 is 0x0111, FPC1035 0x8110 after the driver's "fpc2050" masking (set by the stock
	 * DT and forced by the MTK build): | 0x8000, & 0xfff0 (V fpc1020_common.c:103-104, 660-675).
	 * Both take the 1022 set-up (V :438-440, :890-892). The raw ID of the nikel part: I.
	 */
	if (((hwid | 0x8000) & 0xfff0) != 0x8110)
		return -ENODEV;
	s->geo.hwid = hwid;
	return 0;
}

static int set_analog(struct nfp_sensor *s, int gain, int shift, int pxl)
{
	int ret = wrn(s, R_PXL_CTRL, 0x0f00 | pxl, 2);		/* V fpc1020_capture.c:642-679 */

	return ret ? ret : wrn(s, R_ADC_SHIFT_GAIN, shift << 8 | gain, 2);
}

static int init(struct nfp_sensor *s)
{
	static const uint8_t sample_dly[9] = { 0x01, 0x08, 0x08, 0x09, 0x09, 0x12, 0x12, 0x13, 0x13 };
	static const uint8_t weights[10] = { 0x03, 0xe9, 0xbf, 0x37, 0xfe, 0x05, 0x19, 0x32, 0x9b, 0x66 };
	static const uint8_t det_thres[10] = { 0x1f, 0x1f, 0x1f, 0x1f, 0x00, 0xaa, 0x20, 0x14, 0x20, 0x20 };
	int v, ret;

	/* soft reset: the chip answers with interrupt 0xff (V fpc1020_common.c:554-591, 1749) */
	rd8(s, R_IRQ_CLR);
	if ((ret = nfp_cmd(s, C_SOFT_RESET)))
		return ret;
	nfp_sleep_us(1250);	/* I: the GPIO reset waits 1250 us after release (common.h:68) */
	{
		int64_t end = nfp_now_ms() + 100;

		while ((v = rd8(s, R_IRQ)) == 0 && nfp_now_ms() < end)
			nfp_sleep_us(500);
	}
	v = rd8(s, R_IRQ_CLR);
	if (v != I_REBOOT)
		return v < 0 ? v : -EIO;
	/* idle: status bits 1..3 set (V fpc1020_common.c:2174-2191, common.h:44-57, 81-89) */
	v = rd8(s, R_STATUS);
	if (v < 0)
		return v;
	if ((v & 0x0e) != 0x0e)
		return -EIO;
	/* fpc1020_write_sensor_1022_setup, in order (V fpc1020_common.c:1616-1727) */
	wrn(s, R_DRIVE_CONF, 0x12, 1);			/* internal TX supply, no boost: 1628-1629 */
	wrn(s, R_DRIVE_DLY, 0x0a0a0a0a00000000ull, 8);	/* 1635 */
	wr(s, R_SAMPLE_DLY, sample_dly, 9);		/* 1641-1650, bus order */
	wrn(s, R_ADC_SHIFT_GAIN, SHIFT_DET << 8 | GAIN_DET, 2);	/* mux 3: 1655-1659 */
	wrn(s, R_PXL_CTRL, 0x0f00 | PXL_DET, 2);	/* 1664-1666 */
	wrn(s, R_IMAGE_SETUP, 0x0b, 1);			/* 1671 */
	wr(s, R_ADC_WEIGHTS, weights, 10);		/* 1677-1687 */
	wr(s, R_DET_THRES, det_thres, 10);		/* 1692-1702 */
	wrn(s, R_DET_CNTR, 0x190100ff, 4);		/* 1707 */
	wrn(s, R_ADC_SETUP, 0x5540003f00ull, 5);	/* 1713 */
	wrn(s, R_PXL_RST_DLY, 0x00, 1);			/* 1719 */
	/* whole sensor: rows 0..87, columns 0..111 (V fpc1020_capture.c:752-772) */
	wrn(s, R_CAPT_SIZE, (uint32_t)0 << 24 | H << 16 | 0 << 8 | W, 4);
	/* normal (not single) sample mode as after every capture (V fpc1020_capture.c:681-712) */
	wrn(s, R_IMAGE_SETUP, 0x0b, 1);
	return wrn(s, R_IMG_RD, 0x0e, 1);
}

static int frame(struct nfp_sensor *s, uint16_t *px)
{
	static _Thread_local uint8_t tx[2 + W * H], rx[2 + W * H];
	int i, v, ret;

	/* fpc1020_capture_task: settings of mux 0, capture, fetch (V fpc1020_capture.c:290-540, 775-800) */
	if ((ret = set_analog(s, GAIN_IMG, SHIFT_IMG, PXL_IMG)))
		return ret;
	rd8(s, R_IRQ_CLR);
	if ((ret = nfp_cmd(s, C_CAPTURE)))
		return ret;
	v = wait_irq(s, I_NEW_DATA, 100);	/* I: 100 ms; the driver waits up to 100 ms too */
	if (v < 0)
		return v;
	memset(tx, 0, sizeof(tx));
	tx[0] = C_READ_IMAGE;			/* command and one dummy byte (V :2281, 2306) */
	if ((ret = nfp_xfer(s, tx, rx, sizeof(tx))))
		return ret;
	v = rd8(s, R_IRQ_CLR);
	if (v < 0)
		return v;
	if (v & I_ERROR)			/* V :2363-2364 */
		return -EIO;
	/* rows of 112 bytes (V fpc1020_common.c:789-797 indexes it so); a finger lowers values (I) */
	for (i = 0; i < W * H; i++)
		px[i] = rx[2 + i];
	return 0;
}

/*
 * Finger detection by the chip: detection settings (mux 3), clear, "wait for finger present";
 * the line rises with FINGER_DOWN (V fpc1020_common.c:2028-2077, capture.c wait_finger_down).
 * The 1022 thresholds are those of the set-up (det_thres, det_cntr). Not tried on hardware.
 */
static int arm(struct nfp_sensor *s)
{
	int ret = set_analog(s, GAIN_DET, SHIFT_DET, PXL_DET);

	if (ret)
		return ret;
	rd8(s, R_IRQ_CLR);
	return nfp_cmd(s, C_WAIT_FINGER);
}

static int disarm(struct nfp_sensor *s, int fired)
{
	int v = rd8(s, R_IRQ_CLR);

	/* I: that the idle command ends the wait; the driver only ever leaves it by an event */
	nfp_cmd(s, C_IDLE);
	if (v < 0)
		return v;
	return fired && (v & (I_FINGER_DOWN | I_CMD_DONE)) ? 0x002 : 0;
}

/*
 * Sleep (0x28), status bits 1..3 clear (V fpc1020_common.c:2196-2269). The driver uses deep
 * sleep (0x2c) and leaves it by a GPIO reset; our GPIO43 is a pinctrl state, not a line we can
 * drive, so regular sleep and a soft reset to wake (I: that the soft reset works from sleep).
 */
static void sleep_(struct nfp_sensor *s)
{
	int i;

	nfp_cmd(s, C_SLEEP);
	for (i = 0; i < 5; i++) {
		int v = rd8(s, R_STATUS);

		if (v >= 0 && !(v & 0x0e))
			return;
		nfp_sleep_us(1000);
	}
}

static int wake(struct nfp_sensor *s)
{
	return init(s);
}

static void close_(struct nfp_sensor *s)
{
	sleep_(s);
}

const struct nfp_backend nfp_fpc1022 = {
	.name = "fpc1022", .chip = NFP_CHIP_FPC1022,
	.w = W, .h = H,
	.dpi = 508,		/* I: FPC's 50.8 um pitch; not in the driver */
	.crop = 3,		/* I; the driver warns of a bad first ADC group on some parts (:2449) */
	.max_hz = 5000000,	/* V fpc1020_common.c:103 (5000 kHz) */
	/* I: guesses for 8-bit pixels; to be measured on a unit (checklist) */
	.noise_max = 4, .thr_min = 6, .thr_max = 40,
	.probe = probe, .init = init, .frame = frame, .arm = arm, .disarm = disarm,
	.sleep = sleep_, .wake = wake, .close = close_,
};
