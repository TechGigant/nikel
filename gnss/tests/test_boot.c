// SPDX-License-Identifier: BSD-2-Clause
/* Stage-1 generator and firmware fragmenter against the reference tools' output. */
#include <stdlib.h>

#include "test.h"

/*
 * The stage-1 frame the phone's boot ROM accepted (26 MHz TCXO, external LNA, GPS only, stock
 * MT6797 image: 0x7800 words, load 0x8000, entry 0x8004, key 0x7b, 45 fragments).
 * Equal to the first frame sent in a recording of the stock library's boot.
 */
static const char stage1_frame[] =
	"aaf06e0008fe1a0000000000c301a502000000000078008004807b002d0000000000"
	"05009d006f3c8889a2040000dc00c10028005c4a1e00c53728005c4a8f6505000000"
	"2800ff008000470064005000d8005000bb0003003c006f00890088000200fb0001000000"
	"48494a4b4c4d4e4f0b17aa0f";

/*
 * Another configuration, from the Python reference generator: 19.2 MHz TCXO, constellation
 * bitmap 0x31, 921600 baud, clock type 0xfe, internal LNA.
 */
static const char stage1_other[] =
	"1a00000000014d01f401000000000078008004807b002d0000000000"
	"05009600d7513d0afe0504009700830036005c8f280085eb36005c8fff4a06000100"
	"2800ff008000470064005000d8005000bb0003003c006f00890088000200fb0001000000"
	"48494a4b4c4d4e4f";

/*
 * Block A (payload 30..57) for other TCXO frequencies, values of the stock generator.
 */
static const struct {
	uint32_t hz;
	const char *block_a;
	int has_block_b;
} tcxo_vec[] = {
	{ 12000000, "6400f182fca96506000061005400570" "0c74b4100d5785700c74bdf2e", 1 },
	{ 13000000, "6400df781013e7050000700063005000b7943c008a6f5000b794c732", 0 },
	{ 16368000, "540000600000f00300008a007900400000003000000040000000ef3f", 0 },
	{ 19200000, "9600d7513d0afe0500009700830036005c8f280085eb36005c8fff4a", 1 },
	{ 24000000, "96007841fed4cc040000c300aa002b00e3a520006abc2b00e3a5bf5d", 1 },
	{ 26000000, "9d006f3c8889a2040000dc00c10028005c4a1e00c53728005c4a8f65", 1 },
	{ 38400000, "fa00eb281f85ff0400002f0107011b00ae471400c3751b00ae47ff95", 1 },
	{ 52000000, "0000371ec4c40000000095015e0114002e250f00e21b14002e251fcb", 1 },
};

static const struct ng_image_info stock_info = {
	.code_words = 0x7800, .load_addr = 0x8000, .entry_addr = 0x8004, .cipher_key = 0x7b,
	.n_frag = 45,
};

static void test_stage1(void)
{
	struct ng_boot_cfg cfg = {
		.tcxo_hz = 26000000, .link_baud = 115200, .clock_type = 0xff, .rf_set = NG_RF_GPS,
	};
	uint8_t p[NG_STAGE1_LEN], frame[NG_FRAME_SIZE(NG_STAGE1_LEN)];
	static const uint8_t zero[36];
	size_t n, i;

	CHECK(ng_stage1_build(&cfg, &stock_info, p) == 0);
	n = ng_frame_encode(NG_ID_BASE | NG_TX_CTRL8, p, sizeof(p), frame, sizeof(frame));
	CHECK_HEX(frame, n, stage1_frame);

	cfg = (struct ng_boot_cfg){
		.tcxo_hz = 19200000, .link_baud = 921600, .clock_type = 0xfe, .lna_internal = 1,
		.rf_set = NG_RF_GPS | NG_RF_BDS | 0x20,
	};
	CHECK(ng_stage1_build(&cfg, &stock_info, p) == 0);
	CHECK_HEX(p, sizeof(p), stage1_other);

	for (i = 0; i < sizeof(tcxo_vec) / sizeof(tcxo_vec[0]); i++) {
		cfg = (struct ng_boot_cfg){ .tcxo_hz = tcxo_vec[i].hz, .rf_set = NG_RF_GPS };
		CHECK(ng_stage1_build(&cfg, &stock_info, p) == 0);
		CHECK_HEX(p + 30, 28, tcxo_vec[i].block_a);
		CHECK(!memcmp(p + 62, zero, 36) == !tcxo_vec[i].has_block_b);
	}
	/* block B: within 2 ppm of a known frequency, not beyond */
	cfg = (struct ng_boot_cfg){ .tcxo_hz = 26000050, .rf_set = NG_RF_GPS };
	CHECK(ng_stage1_build(&cfg, &stock_info, p) == 0 && p[62] == 0x28);
	cfg.tcxo_hz = 26000060;
	CHECK(ng_stage1_build(&cfg, &stock_info, p) == 0 && p[62] == 0);

	CHECK(ng_stage1_rf_code(0x01) == 5 && ng_stage1_rf_code(0x03) == 3);
	CHECK(ng_stage1_rf_code(0x33) == 7 && ng_stage1_rf_code(0x31) == 6);
	CHECK(ng_stage1_rf_code(0x30) == 6 && ng_stage1_rf_code(0x02) == 3);

	cfg.tcxo_hz = 0;
	CHECK(ng_stage1_build(&cfg, &stock_info, p) == -NG_E_INVAL);
}

static void test_fragments(void)
{
	static struct ng_frag fr[NG_MAX_FRAGS];
	struct ng_image_info info;
	size_t len = NG_IMAGE_HDR + 2 * 0x7800, i, total = 0;
	uint8_t *img = calloc(1, len);

	if (!img)
		abort();
	img[0] = 0x00;
	img[1] = 0x78;
	img[2] = 0x00;
	img[3] = 0x80;
	img[4] = 0x04;
	img[5] = 0x80;
	img[6] = 0x7b;

	/* nothing to escape: 44 chunks, the last one 1240 bytes */
	CHECK(ng_image_parse(img, len, &info, fr) == 0);
	CHECK(info.code_words == 0x7800 && info.load_addr == 0x8000 && info.entry_addr == 0x8004);
	CHECK(info.cipher_key == 0x7b && info.n_frag == 44);
	CHECK(fr[0].off == 8 && fr[0].len == 1400);
	CHECK(fr[43].off == 8 + 43 * 1400 && fr[43].len == 1240);

	/* 13 escape bytes in the third chunk: still one fragment; the 14th splits it 700 + 700 */
	for (i = 0; i < 13; i++)
		img[8 + 2 * 1400 + 100 * i] = i & 1 ? 0xaa : 0xde;
	CHECK(ng_image_parse(img, len, &info, fr) == 0 && info.n_frag == 44);
	img[8 + 2 * 1400 + 1399] = 0xde;
	CHECK(ng_image_parse(img, len, &info, fr) == 0 && info.n_frag == 45);
	CHECK(fr[2].off == 8 + 2800 && fr[2].len == 700);
	CHECK(fr[3].off == 8 + 3500 && fr[3].len == 700);
	CHECK(fr[4].off == 8 + 4200 && fr[4].len == 1400 && fr[44].len == 1240);
	for (i = 0; i < info.n_frag; i++) {
		CHECK(fr[i].off == 8 + total);
		total += fr[i].len;
	}
	CHECK(total == len - 8);
	/* the last chunk splits into 700 + 540 */
	for (i = 0; i < 14; i++)
		img[len - 1 - i] = 0xaa;
	CHECK(ng_image_parse(img, len, &info, fr) == 0 && info.n_frag == 46);
	CHECK(fr[44].len == 700 && fr[45].len == 540 && fr[45].off + fr[45].len == len);
	CHECK(ng_image_parse(img, len, &info, NULL) == 0 && info.n_frag == 46);

	/* not an image */
	CHECK(ng_image_parse(img, len - 1, &info, fr) == -NG_E_IMAGE);
	CHECK(ng_image_parse(img, len + 2, &info, fr) == -NG_E_IMAGE);
	CHECK(ng_image_parse(img, 8, &info, fr) == -NG_E_IMAGE);
	CHECK(ng_image_parse(img, 3, &info, fr) == -NG_E_IMAGE);
	CHECK(ng_image_parse(NULL, 0, &info, fr) == -NG_E_IMAGE);
	free(img);

	/* a short image whose only chunk is too small to split */
	img = calloc(1, 8 + 600);
	if (!img)
		abort();
	img[0] = 300 & 0xff;
	img[1] = 300 >> 8;
	memset(img + 8, 0xaa, 600);
	CHECK(ng_image_parse(img, 608, &info, fr) == 0 && info.n_frag == 1 && fr[0].len == 600);
	free(img);
}

int main(void)
{
	test_stage1();
	test_fragments();
	return test_done("test_boot");
}
