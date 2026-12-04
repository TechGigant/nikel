// SPDX-License-Identifier: BSD-2-Clause
/*
 * Firmware image handling and the stage-1 boot message.
 * The arithmetic reproduces the stock library's values for every TCXO frequency, which is
 * why some products are single precision.
 */
#include <math.h>
#include <string.h>

#include "nikel_gnss.h"

#define LO_HZ	1571328000u	/* 1575.42 MHz - 4.092 MHz IF */

static void put16(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

/* nearest integer, halves up */
static long rnd(double x)
{
	double lo = floor(x), hi = ceil(x);

	return (long)(x < (lo + hi) * 0.5 ? lo : hi);
}

int ng_image_parse(const uint8_t *img, size_t len, struct ng_image_info *info,
		   struct ng_frag frags[NG_MAX_FRAGS])
{
	size_t off, n = 0;

	if (!img || !info || len <= NG_IMAGE_HDR)
		return -NG_E_IMAGE;
	info->code_words = ng_get_u16(img);
	info->load_addr = ng_get_u16(img + 2);
	info->entry_addr = ng_get_u16(img + 4);
	info->cipher_key = ng_get_u16(img + 6);
	if (len != NG_IMAGE_HDR + 2u * info->code_words)
		return -NG_E_IMAGE;

	for (off = NG_IMAGE_HDR; off < len; off += NG_FRAG_CHUNK) {
		size_t c = len - off < NG_FRAG_CHUNK ? len - off : NG_FRAG_CHUNK;
		size_t i, special = 0, parts = 1;

		for (i = 0; i < c; i++)
			special += img[off + i] == 0xaa || img[off + i] == 0xde;
		if (special >= NG_FRAG_ESC_MIN && c > NG_FRAG_SPLIT)
			parts = 2;
		if (n + parts > NG_MAX_FRAGS)
			return -NG_E_FRAGS;
		if (frags) {
			frags[n].off = (uint32_t)off;
			frags[n].len = (uint16_t)(parts == 2 ? NG_FRAG_SPLIT : c);
			if (parts == 2) {
				frags[n + 1].off = (uint32_t)(off + NG_FRAG_SPLIT);
				frags[n + 1].len = (uint16_t)(c - NG_FRAG_SPLIT);
			}
		}
		n += parts;
	}
	info->n_frag = (uint16_t)n;
	return 0;
}

uint8_t ng_stage1_rf_code(uint8_t rf_set)
{
	if (rf_set == NG_RF_GPS)
		return 5;
	if (rf_set & NG_RF_BDS)
		return rf_set & NG_RF_GLO ? 7 : 6;
	return 3;
}

static uint16_t baud_code(uint32_t baud)
{
	static const struct {
		uint32_t baud;
		uint16_t code;
	} tab[] = {
		{ 921600, 0x100 }, { 460800, 0x200 }, { 230400, 0x300 }, { 57600, 0x400 },
		{ 38400, 0x500 }, { 19200, 0x600 }, { 14400, 0x700 }, { 9600, 0x800 },
		{ 4800, 0x900 },
	};
	size_t i;

	for (i = 0; i < sizeof(tab) / sizeof(tab[0]); i++)
		if (tab[i].baud == baud)
			return tab[i].code;
	return 0;
}

static uint16_t clock_class(uint32_t f)
{
	if (f == 16368000)
		return 0x54;
	if (f == 26000000)
		return 157;
	if (f >= 12000000 && f < 19000000)
		return 100;
	if (f >= 19000000 && f < 26000000)
		return 150;
	if (f > 26000000 && f < 33000000)
		return 200;
	if (f >= 33000000 && f <= 40000000)
		return 250;
	return 0;
}

/* Block A: 14 words of clock and synthesiser settings, plus the two words at payload 6..9. */
static void block_a(uint32_t f, uint16_t flags, uint16_t w[14], uint16_t *t57, uint16_t *t38)
{
	static const uint32_t tcxo[5] = { 16368000, 26000000, 40000000, 12000000, 19200000 };
	static const uint16_t w5_tab[5] = { 138, 220, 307, 97, 151 };
	static const uint16_t w6_tab[5] = { 121, 193, 265, 84, 131 };
	const float fs = (float)f;
	const double fm = (double)f / 1e6;
	uint16_t k = clock_class(f);
	uint32_t nint = LO_HZ / f, frac, nco_if, nco_b, nco_code;
	long w5, w6;
	int idx = -1, i;
	float t;

	if (f == 16368000) {
		*t57 = 0x120;
		*t38 = 0x1aa;
		idx = 0;
	} else {
		*t57 = (uint16_t)(f / 57600);
		*t38 = (uint16_t)(f / 38400);
		for (i = 0; i < 5; i++) {
			if (fs == (float)tcxo[i]) {
				idx = i;
				break;
			}
		}
	}
	t = (float)k / (fs / 1e6f);
	t *= 3142.656005859375f;
	frac = (uint32_t)rnd((double)(LO_HZ - nint * f) * 16777216.0 / (double)f);
	if (idx < 0) {
		float a = 5852.0f * 4.0f * 16.0f * fs;
		float b = fs * 322560.0f;

		w5 = 15 + rnd((double)(a + a) / 1e11);
		w6 = 15 + rnd((double)(b + b) / 1e11);
	} else {
		w5 = w5_tab[idx];
		w6 = w6_tab[idx];
	}
	nco_if = (uint32_t)rnd(16777216.0 * 4.092 / fm);
	nco_b = (uint32_t)rnd(16777216.0 * 3.069 / fm);
	nco_code = (uint32_t)rnd(67108864.0 * 1.023 / fm);

	w[0] = k;
	w[1] = (uint16_t)((nint & 0xff) << 8 | ((frac >> 16) & 0xff));
	w[2] = (uint16_t)frac;
	w[3] = (uint16_t)rnd((double)t * 0.0625);
	w[4] = flags;
	w[5] = (uint16_t)w5;
	w[6] = (uint16_t)w6;
	w[7] = (uint16_t)(nco_if >> 16);
	w[8] = (uint16_t)nco_if;
	w[9] = (uint16_t)(nco_b >> 16);
	w[10] = (uint16_t)nco_b;
	w[11] = (uint16_t)(nco_code >> 16);
	w[12] = (uint16_t)nco_code;
	w[13] = (uint16_t)(f / 1000 - 1);
}

/* Block B: RF front-end table, only for the TCXO frequencies the firmware knows (+-2 ppm). */
static int block_b_applies(uint32_t f)
{
	static const uint32_t freqs[] = {
		12000000, 16000000, 19200000, 20000000, 24000000, 26000000, 32000000, 38400000,
		40000000, 52000000,
	};
	size_t i;

	for (i = 0; i < sizeof(freqs) / sizeof(freqs[0]); i++)
		if (freqs[i] * 0.999998 <= f && f <= freqs[i] * 1.000002)
			return 1;
	return 0;
}

int ng_stage1_build(const struct ng_boot_cfg *cfg, const struct ng_image_info *info,
		    uint8_t out[NG_STAGE1_LEN])
{
	static const uint16_t block_b[18] = {
		0x28, 0xff, 0x80, 0x47, 0x64, 0x50, 0xd8, 0x50, 0xbb, 0x03, 0x3c, 0x6f, 0x89, 0x88,
		0x02, 0xfb, 0x01, 0x00,
	};
	uint16_t a[14], t57, t38;
	int i;

	if (!cfg || !info || !out || cfg->tcxo_hz < 1000000 || info->n_frag == 0 ||
	    info->n_frag > NG_MAX_FRAGS)
		return -NG_E_INVAL;
	block_a(cfg->tcxo_hz, cfg->lna_internal == 1 ? 4 : 0, a, &t57, &t38);

	memset(out, 0, NG_STAGE1_LEN);
	out[0] = 0x1a;
	put16(out + 4, baud_code(cfg->link_baud));
	put16(out + 6, t57);
	put16(out + 8, t38);
	put16(out + 14, info->code_words);
	put16(out + 16, info->load_addr);
	put16(out + 18, info->entry_addr);
	put16(out + 20, info->cipher_key);
	put16(out + 22, info->n_frag);
	out[28] = 5;
	for (i = 0; i < 14; i++)
		put16(out + 30 + 2 * i, a[i]);
	out[58] = ng_stage1_rf_code(cfg->rf_set);
	put16(out + 60, cfg->clock_type == 0xfe);
	if (block_b_applies(cfg->tcxo_hz))
		for (i = 0; i < 18; i++)
			put16(out + 62 + 2 * i, block_b[i]);
	memcpy(out + 98, "HIJKLMNO", 8);
	return 0;
}
