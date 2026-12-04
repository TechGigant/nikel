// SPDX-License-Identifier: Apache-2.0
/*
 * ICN7153 in the "LC1550" module (Leadcore; the stock kernel registers "LC1550", the stock
 * trustlet 05220000000000000000000000000000.tlbin knows ICN7123/7153/7183): 112 rows x 88
 * columns of 8 bits, delivered here transposed to 112 x 88 landscape.
 *
 * The trustlet's driver is a port of FPC's FPC1020 driver (its function names are FPC's with
 * "fpsensor_"), but with its own register addresses and command bytes. Every value below was
 * read in its disassembly (Thumb, load address 0x1000 = file offset 0; V + address) unless
 * marked I. The disassembly itself is not published.
 * NOT RUN ON HARDWARE: nobody has such a unit yet.
 *
 * Bus (V 0xd150, reg_access): one chip-select frame: address byte, then the data, most
 * significant byte first; reads clock one more byte for registers 0x14 and 0xf4 and take the
 * data from the bytes right after the address.
 */
#include <errno.h>
#include <string.h>

#include "nfp_sensor_priv.h"

#define ROWS	112		/* V chip table 0x4e760, entry 6: rows 0x70, columns 0x58 */
#define COLS	88

#define R_HWID		0x00	/* 2, V 0xc060-0xc072 */
#define R_REV		0x04	/* 2, low byte = revision, V 0xc11e-0xc148 */
#define R_UNLOCK	0x08	/* 1, written 0x55 after a reset, V 0xbfee-0xc00a; meaning I */
#define R_STATUS	0x14	/* 1 (+1), 0x0e in idle, 0 asleep, V 0xc9c4, 0xca8c */
#define R_IRQ		0x18	/* 1, V 0xc6d4 */
#define R_IRQ_CLR	0x1c	/* 1, V 0xc6d6 */
#define R_ZONES		0x80	/* 2, finger-present zones (12 bits), V 0xc916 */
#define R_DET_THRES	0x84	/* 1, V 0xc5c0 */
#define R_88		0x88	/* 2, V 0xc5e4; meaning I */
#define R_ADC_SHIFT_GAIN 0x94	/* 2, shift << 8 | gain, V 0xbbec */
#define R_IMG_RD	0xa0	/* 1, V 0xbccc */
#define R_CAPT_SIZE	0xa8	/* 4, first row, rows, first column, columns, V 0xbd88 */
#define R_IMAGE_SETUP	0xac	/* 1, V 0xbc82 */
#define R_PXL_CTRL	0xb0	/* 2, V 0xbc10 */
#define R_DRIVE_CONF	0xc4	/* 1, V 0xc51c */
#define R_CC		0xcc	/* 2, V 0xc650; meaning I */
#define R_D0		0xd0	/* 8, V 0xc61e; meaning I */

#define C_QUERY		0x24	/* finger present query, V 0xc908 */
#define C_CAPTURE	0x30	/* V 0xbdce */
#define C_READ_IMAGE	0x2c	/* plus one dummy byte, V 0xd4b2 */
#define C_SLEEP		0x34	/* V 0xca38 */
#define C_DEEP_SLEEP	0x38	/* V 0xca3a */
#define C_SOFT_RESET	0xf8	/* V 0xbf52 */

#define I_ERROR		0x04	/* V 0xd4da */
#define I_NEW_DATA	0x20	/* V 0xbdd0 */
#define I_CMD_DONE	0x80	/* V 0xc90a */
#define I_REBOOT	0xff	/* V 0xbf84 */

/*
 * Analogue settings of the 112 x 88 parts (V set-up table 0x4e8b4 for 0x7153, identical at
 * 0x4e88c for 0xf150): gain {2,2,2,6}, shift {10,10,10,13}, pxl_ctrl {0x1e,0x0e,0x0a,0x10};
 * mux 0 for images, 3 for detection; finger-detect threshold 0xf0.
 */
#define GAIN_IMG	2
#define SHIFT_IMG	10
#define PXL_IMG		0x1e
#define GAIN_DET	6
#define SHIFT_DET	13
#define PXL_DET		0x10
#define DET_THRES	0xf0

static int rd(struct nfp_sensor *s, uint8_t reg, uint8_t *val, unsigned int n)
{
	unsigned int extra = reg == R_STATUS || reg == 0xf4;
	uint8_t tx[20] = { reg }, rx[20];
	int ret;

	if (n + 1 + extra > sizeof(tx))
		return -EINVAL;
	ret = nfp_xfer(s, tx, rx, n + 1 + extra);
	if (!ret)
		memcpy(val, rx + 1, n);
	return ret;
}

static int rd8(struct nfp_sensor *s, uint8_t reg)
{
	uint8_t v;
	int ret = rd(s, reg, &v, 1);

	return ret ? ret : v;
}

static int wrn(struct nfp_sensor *s, uint8_t reg, uint64_t v, unsigned int n)
{
	uint8_t tx[9] = { reg };
	unsigned int i;

	for (i = 0; i < n; i++)
		tx[1 + i] = v >> (8 * (n - 1 - i));
	return nfp_xfer(s, tx, NULL, n + 1);
}

/*
 * A command (V 0xd458): clear the interrupt register, send the byte, poll the register (the
 * trustlet polls three times 1 ms; I: longer here, for the capture).
 */
static int cmd(struct nfp_sensor *s, uint8_t c, int mask, int timeout_ms)
{
	int64_t end = nfp_now_ms() + timeout_ms;
	int ret, v;

	rd8(s, R_IRQ_CLR);
	if ((ret = nfp_cmd(s, c)) || !mask)
		return ret;
	for (;;) {
		nfp_sleep_us(500);
		v = rd8(s, R_IRQ);
		if (v < 0)
			return v;
		if (v != I_REBOOT && (v & mask))
			return rd8(s, R_IRQ_CLR);
		if (nfp_now_ms() > end)
			return -ETIMEDOUT;
	}
}

static int probe(struct nfp_sensor *s, int pass)
{
	uint8_t id[2];
	unsigned int hwid;

	if (pass) {
		nfp_cmd(s, C_SOFT_RESET);
		nfp_sleep_us(5000);
	}
	if (rd(s, R_HWID, id, 2))
		return -ENODEV;
	hwid = id[0] << 8 | id[1];
	/*
	 * 0x7153 as read, or 0xf150 after the trustlet's optional masking (| 0x8000, & ~0xf)
	 * (V 0xc074-0xc0b0, 0xc0d2-0xc0ea). 0x7183/0xf180 (160 x 160) and 0x140b/0x9400 (192 x 56)
	 * are in the same table but larger than the matcher takes; not handled.
	 */
	if (hwid != 0x7153 && ((hwid | 0x8000) & 0xfff0) != 0xf150)
		return -ENODEV;
	s->geo.hwid = hwid;
	return 0;
}

/* soft reset as the trustlet does it (V 0xbf50-0xc034) */
static int reset(struct nfp_sensor *s)
{
	int v, i, ret;

	if ((ret = cmd(s, C_SOFT_RESET, 0, 0)))
		return ret;
	for (i = 0, v = 0; i < 2 && v != I_REBOOT; i++) {
		nfp_sleep_us(1000);	/* I: the trustlet reads back at once */
		v = rd8(s, R_IRQ_CLR);
	}
	if (v != I_REBOOT)
		return v < 0 ? v : -EIO;	/* "Maybe the CS pin is pull down when Chip reset" */
	v = rd8(s, R_IRQ_CLR);
	if (v)
		return v < 0 ? v : -EIO;
	return wrn(s, R_UNLOCK, 0x55, 1);
}

static int set_analog(struct nfp_sensor *s, int gain, int shift, int pxl)
{
	int ret = wrn(s, R_PXL_CTRL, 0x0f00 | pxl, 2);		/* V 0xbbec-0xbc66 */

	return ret ? ret : wrn(s, R_ADC_SHIFT_GAIN, shift << 8 | gain, 2);
}

static int init(struct nfp_sensor *s)
{
	uint8_t rev[2];
	int v, ret;

	if ((ret = reset(s)))
		return ret;
	if ((ret = rd(s, R_REV, rev, 2)))
		return ret;
	s->geo.rev = rev[1];
	v = rd8(s, R_STATUS);			/* idle after the reset (V 0xc990-0xc9da) */
	if (v < 0)
		return v;
	if ((v & 0x0e) != 0x0e)
		return -EIO;
	/* write_sensor_setup, chip type 6 = 0x7153 (V 0xc502-0xc668) */
	wrn(s, R_DRIVE_CONF, 0x12, 1);		/* 0x22 with "TX boost", 0x02 external supply */
	wrn(s, R_ADC_SHIFT_GAIN, SHIFT_DET << 8 | GAIN_DET, 2);
	wrn(s, R_PXL_CTRL, 0x0f00 | PXL_DET, 2);
	wrn(s, R_IMAGE_SETUP, 0x0b, 1);
	wrn(s, R_DET_THRES, DET_THRES, 1);
	wrn(s, R_88, 0x0006, 2);
	/* revision 0x14: two more registers, later revisions only the second (V 0xc606-0xc6bc) */
	if (s->geo.rev == 0x14) {
		wrn(s, R_D0, 0x30310184660000ffull, 8);
		wrn(s, R_CC, 0x010a, 2);
	} else if (s->geo.rev > 0x14) {
		wrn(s, R_CC, 0x060a, 2);
	}
	/* the whole sensor (V 0xbd88; rows and column groups from the set-up table) */
	wrn(s, R_CAPT_SIZE, (uint32_t)0 << 24 | ROWS << 16 | 0 << 8 | COLS, 4);
	/* normal sample mode (V 0xbc7c: 0xac = 0x0b, 0xa0 = 0x0e; single: 0x0a, 0x0c) */
	wrn(s, R_IMAGE_SETUP, 0x0b, 1);
	return wrn(s, R_IMG_RD, 0x0e, 1);
}

static int frame(struct nfp_sensor *s, uint16_t *px)
{
	static _Thread_local uint8_t tx[2 + ROWS * COLS], rx[2 + ROWS * COLS];
	int r, c, v, ret;

	if ((ret = set_analog(s, GAIN_IMG, SHIFT_IMG, PXL_IMG)))
		return ret;
	v = cmd(s, C_CAPTURE, I_NEW_DATA, 100);	/* V 0xbdc4 */
	if (v < 0)
		return v;
	memset(tx, 0, sizeof(tx));
	tx[0] = C_READ_IMAGE;			/* V 0xd4a8: command, dummy, data */
	if ((ret = nfp_xfer(s, tx, rx, sizeof(tx))))
		return ret;
	v = rd8(s, R_IRQ_CLR);
	if (v < 0)
		return v;
	if (v & I_ERROR)
		return -EIO;
	/* rows of 88 (I: row order as in FPC's driver); out: landscape, x = row, y = column */
	for (r = 0; r < ROWS; r++)
		for (c = 0; c < COLS; c++)
			px[c * ROWS + r] = rx[2 + r * COLS + c];
	return 0;
}

/* sleep (V 0xc9e4: 0x34, deep 0x38; asleep when status bits 1..3 read 0 within 5 ms) */
static void sleep_(struct nfp_sensor *s)
{
	int i;

	cmd(s, C_SLEEP, 0, 0);
	for (i = 0; i < 5; i++) {
		int v = rd8(s, R_STATUS);

		if (v >= 0 && !(v & 0x0e))
			return;
		nfp_sleep_us(1000);
	}
}

/* the trustlet's wake-up is the soft reset (V 0xc990); the set-up has to be written again (I) */
static int wake(struct nfp_sensor *s)
{
	return init(s);
}

static void close_(struct nfp_sensor *s)
{
	sleep_(s);
}

const struct nfp_backend nfp_icn7153 = {
	.name = "icn7153", .chip = NFP_CHIP_ICN7153,
	.w = ROWS, .h = COLS,
	.dpi = 508,		/* V algorithm table, data 0x642ec (file 0x61caa): "ICN7153", 88, 112, 0x1fc */
	.crop = 3,		/* I */
	.max_hz = 8000000,	/* V chip table: 0x1f40 kHz */
	.noise_max = 4, .thr_min = 6, .thr_max = 40,	/* I: guesses, to be measured */
	.probe = probe, .init = init, .frame = frame,
	.arm = NULL,		/* no finger-detect command in the trustlet: it polls C_QUERY */
	.disarm = NULL,
	.sleep = sleep_, .wake = wake, .close = close_,
};
