// SPDX-License-Identifier: Apache-2.0
/*
 * Goodix GF3208 ("Milan F", chip ID 0x2202): the code of android/hal/core/nfp_sensor.c moved
 * behind the backend interface, values unchanged.
 */
#include <errno.h>
#include <string.h>

#include "nfp_sensor_priv.h"

#define FRAME	0x37b4		/* 108 x 88 pixels of 12 bits and a CRC */

static int reg_write(struct nfp_sensor *s, unsigned int reg, unsigned int val)
{
	uint8_t tx[] = { 0xf0, reg >> 8, reg, 0, 1, val >> 8, val };

	return nfp_xfer(s, tx, NULL, sizeof(tx));
}

static int reg_read(struct nfp_sensor *s, unsigned int reg, uint8_t *buf, unsigned int n)
{
	static _Thread_local uint8_t tx[FRAME + 1], rx[FRAME + 1];
	uint8_t a[] = { 0xf0, reg >> 8, reg };
	int ret;

	if (n > FRAME)
		return -EINVAL;
	ret = nfp_xfer(s, a, NULL, sizeof(a));
	if (ret)
		return ret;
	memset(tx, 0, n + 1);
	tx[0] = 0xf1;
	ret = nfp_xfer(s, tx, rx, n + 1);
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

static void wake_seq(struct nfp_sensor *s)
{
	reg_write(s, 0x124, 0x0d00);
	reg_write(s, 0x204, 0x0000);
	nfp_cmd(s, 0xc0);
	nfp_sleep_us(10000);
}

static int probe(struct nfp_sensor *s, int pass)
{
	uint8_t id[4];

	/* pass 1: the chip may be in its sleep mode (c8), where it reads ID 0 */
	if (pass)
		wake_seq(s);
	if (reg_read(s, 0, id, 4))
		return -ENODEV;
	if (id[2] != 0x00 || id[3] != 0x22 || id[0] != 0x02)	/* 0x002202xx */
		return -ENODEV;
	s->geo.hwid = (uint32_t)id[2] << 24 | id[3] << 16 | id[0] << 8 | id[1];
	return 0;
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

static int init(struct nfp_sensor *s)
{
	uint8_t otp[32];

	wake_seq(s);
	if (!read_otp(s, otp) && otp[0x16] && otp[0x16] + otp[0x17] == 0xff)
		s->dac = ((otp[0x16] >> 4) + 1) * 0x10;
	return 0;
}

static int wake(struct nfp_sensor *s)
{
	wake_seq(s);
	return 0;
}

/* One raw frame as 12-bit pixels. -EIO on a bad checksum, -ETIMEDOUT without "image ready". */
static int frame(struct nfp_sensor *s, uint16_t *px)
{
	static _Thread_local uint8_t f[FRAME];
	int64_t end;
	uint32_t c;
	int ret, i, v = 0;

	if ((ret = nfp_cmd(s, 0xc0)))
		return ret;
	nfp_sleep_us(1000);
	reg_write(s, 0x124, 0x00ff);
	reg_write(s, 0x05c, 0x0080);
	reg_write(s, 0x120, 0x0408);
	reg_write(s, 0x052, 0x0008);
	reg_write(s, 0x050, 0x0501);
	if (s->dac)
		reg_write(s, 0x05c, s->dac);
	nfp_cmd(s, 0xc2);
	nfp_sleep_us(1000);
	reg_write(s, 0x054, 0x0110);
	end = nfp_now_ms() + 500;
	for (;;) {
		v = reg_read16(s, 0x126);
		if (v < 0)
			return v;
		if ((v & 0x1ff) == 0x008)
			break;
		if (nfp_now_ms() > end)
			return -ETIMEDOUT;
		nfp_sleep_us(1000);
	}
	reg_write(s, 0x124, v);
	if ((ret = reg_read(s, 0xaaaa, f, FRAME)))
		return ret;
	/* the checksum's two 16-bit halves come swapped */
	c = crc32_mpeg2(f, FRAME - 4);
	if (f[FRAME - 4] != ((c >> 8) & 0xff) || f[FRAME - 3] != (c & 0xff) ||
	    f[FRAME - 2] != (c >> 24) || f[FRAME - 1] != ((c >> 16) & 0xff))
		return -EIO;
	for (i = 0; i < 108 * 88 / 4; i++) {
		const uint8_t *b = f + 6 * i;

		px[4 * i] = (b[0] & 0xf) << 8 | b[1];
		px[4 * i + 1] = b[3] << 4 | b[0] >> 4;
		px[4 * i + 2] = (b[5] & 0xf) << 8 | b[2];
		px[4 * i + 3] = b[4] << 4 | b[5] >> 4;
	}
	return 0;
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
	{ 0x020, 0x4010 }, { 0x022, 0x2001 }, { 0x024, 0x0014 }, { 0x026, 0x1200 },
	{ 0x030, 0x2408 }, { 0x032, 0x5c40 }, { 0x034, 0x0500 }, { 0x038, 0x0001 },
	{ 0x050, 0x0501 }, { 0x054, 0x0100 }, { 0x056, 0x2808 }, { 0x058, 0x0048 },
	{ 0x05a, 0xff44 }, { 0x05c, 0x0100 }, { 0x072, 0x5678 }, { 0x074, 0x1234 },
	{ 0x076, 0xffff }, { 0x078, 0xffff }, { 0x080, 0x0401 }, { 0x082, 0x157f },
	{ 0x0ba, 0x0001 }, { 0x0ca, 0x0007 }, { 0x0d0, 0x0002 }, { 0x100, 0x0100 },
	{ 0x106, 0x0039 }, { 0x120, 0x0482 }, { 0x122, 0x00ff }, { 0x124, 0xffff },
	{ 0x130, 0x0064 }, { 0x200, 0x2b19 }, { 0x202, 0x2918 }, { 0x210, 0x0053 },
	{ 0x212, 0x0080 }, { 0x220, 0x0398 }, { 0x222, 0x0805 },
};

static int fdt_block(struct nfp_sensor *s, const uint8_t *bases)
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
	return nfp_xfer(s, tx, NULL, sizeof(tx));
}

static int arm(struct nfp_sensor *s)
{
	uint8_t raw[2 * FDT_AREAS], bases[FDT_AREAS];
	int ret, i;

	/* one detect sample of the sensor as it is now gives the bases */
	if ((ret = nfp_cmd(s, 0xc0)))
		return ret;
	nfp_sleep_us(1000);
	fdt_block(s, NULL);
	reg_write(s, 0x120, 0x0400);
	reg_write(s, 0x022, 0x2010);
	nfp_cmd(s, 0xc1);
	nfp_sleep_us(1000);
	nfp_cmd(s, 0xa1);
	nfp_sleep_us(6000);
	nfp_cmd(s, 0xc0);
	nfp_sleep_us(1000);
	if ((ret = reg_read(s, 0x0a2, raw, sizeof(raw))))
		return ret;
	for (i = 0; i < FDT_AREAS; i++)
		bases[i] = (raw[2 * i] << 8 | raw[2 * i + 1]) >> 1;
	/* the block also clears pending interrupts (0x124) and enables the detect ones (0x120) */
	if ((ret = fdt_block(s, bases)))
		return ret;
	return nfp_cmd(s, 0xc1);
}

static int disarm(struct nfp_sensor *s, int fired)
{
	int ret, v = 0;

	/* registers only read back once the chip has raised its line */
	if (fired) {
		v = reg_read16(s, 0x126);
		if (v < 0)
			return v;
		reg_write(s, 0x124, v);
	}
	if ((ret = nfp_cmd(s, 0xc0)))
		return ret;
	nfp_sleep_us(1000);
	return v;
}

static void sleep_(struct nfp_sensor *s)
{
	nfp_cmd(s, 0xc0);
	nfp_sleep_us(1000);
	nfp_cmd(s, 0xc8);
}

static void close_(struct nfp_sensor *s)
{
	nfp_cmd(s, 0xc0);
}

const struct nfp_backend nfp_goodix = {
	.name = "gf3208", .chip = NFP_CHIP_GF3208,
	.w = 108, .h = 88, .dpi = 508, .crop = 3,	/* dpi: I (about 500) */
	.max_hz = 8000000,
	.noise_max = 15, .thr_min = 60, .thr_max = 150,
	.probe = probe, .init = init, .frame = frame, .arm = arm, .disarm = disarm,
	.sleep = sleep_, .wake = wake, .close = close_,
};
