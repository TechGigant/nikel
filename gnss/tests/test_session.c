// SPDX-License-Identifier: BSD-2-Clause
/* Boot state machine with its retry rules, epoch assembly, and hostile input. */
#include <math.h>
#include <stdlib.h>

#include "sim.h"

static struct sim sim;
static uint8_t *image;
static size_t image_len;

static const uint8_t ack_ok[10] = { 0x00, 0x00, 0x43, 0x13 };	/* as the phone's ROM answers */

static void make_image(void)
{
	size_t i;

	image_len = NG_IMAGE_HDR + 2 * 0x7800;
	image = calloc(1, image_len);
	if (!image)
		abort();
	memcpy(image, "\x00\x78\x00\x80\x04\x80\x7b\x00", 8);
	for (i = 8; i < image_len; i++)
		image[i] = (uint8_t)(i * 7 + (i >> 8));
	/* chunk 3 gets escape bytes, so there are 45 fragments like the stock image */
	memset(image + 8 + 2 * 1400, 0x55, 1400);
	memset(image + 8 + 2 * 1400 + 10, 0xaa, 14);
	/* no other chunk may split */
	for (i = 8; i < image_len; i++)
		if ((i < 8 + 2800 || i >= 8 + 4200) && (image[i] == 0xaa || image[i] == 0xde))
			image[i] = 0x11;
}

static void start(struct ng_config *cfg)
{
	ng_config_default(cfg);
	cfg->dsp_image = image;
	cfg->dsp_image_len = image_len;
	sim_init(&sim, cfg);
}

static int is_stage1(unsigned int i)
{
	return sim.tx[i].type == NG_TX_CTRL8 && sim.tx[i].plen == 106 && sim.tx[i].first[0] == 0x1a;
}

static int is_reset(unsigned int i)
{
	return sim.tx[i].len == 12 && hex_eq(sim.tx[i].data, 12, "aaf0060005fe04000d01aa0f");
}

static void ack_frag(uint16_t k, uint64_t now)
{
	uint8_t p[2] = { (uint8_t)k, (uint8_t)(k >> 8) };

	sim_rx(&sim, NG_RX_BOOT2_ACK, p, 2, now);
}

static void test_boot_ok(void)
{
	struct ng_config cfg;
	struct ng_decoder d;
	struct ng_frame f;
	uint8_t wire[NG_TX_BUF];
	size_t used, n;
	unsigned int k;

	start(&cfg);
	CHECK(ng_poll(&sim.ctx, 0) == UINT64_MAX);
	CHECK(ng_start(&sim.ctx, 1000) == 0);
	CHECK(sim.ctx.state == NG_ST_BOOT_STAGE1 && sim.n_tx == 1 && is_stage1(0));
	CHECK(ng_start(&sim.ctx, 1000) == -NG_E_STATE);
	CHECK(ng_poll(&sim.ctx, 1001) == 1200);
	/* the first 34 bytes of the frame the phone accepted (tests/test_boot.c has all of it) */
	CHECK_HEX(sim.tx[0].data, 34,
		  "aaf06e0008fe1a0000000000c301a502000000000078008004807b002d0000000000");

	sim_rx(&sim, NG_RX_BOOT1_ACK, ack_ok, sizeof(ack_ok), 1002);
	CHECK(sim.ctx.state == NG_ST_BOOT_STAGE2 && sim.ctx.rom_code == 0x1343 && sim.n_tx == 2);
	CHECK(sim.tx[1].type == NG_TX_BOOT_FRAG && sim.tx[1].first[0] == 1);
	CHECK(sim.tx[1].first[1] == 0);
	CHECK(sim.ctx.image.n_frag == 45);

	for (k = 1; k <= 45; k++) {
		CHECK(sim.n_tx == 1 + k);
		CHECK(sim.tx[k].type == NG_TX_BOOT_FRAG && sim.tx[k].first[0] == k);
		CHECK(sim.ctx.state == NG_ST_BOOT_STAGE2);
		ack_frag((uint16_t)k, 1002 + k);
	}
	CHECK(sim.n_tx == 46 && sim.ctx.state == NG_ST_WAIT_ALIVE);
	CHECK(ng_poll(&sim.ctx, 1100) == 1047 + 5000);
	/* fragment 3: sequence number, 700 bytes, of which 14 are escaped */
	CHECK(sim.tx[3].plen == 702 && sim.tx[3].len >= 2 + 4 + 2 + 700 + 14 + 2 + 2);
	CHECK(sim.tx[4].plen == 702 && sim.tx[5].plen == 1402 && sim.tx[45].plen == 1242);

	/* a fragment frame carries exactly the image bytes */
	sim.ctx.frag_idx = 3;
	sim.ctx.state = NG_ST_BOOT_STAGE2;
	sim.ctx.attempt = 0;
	sim.ctx.deadline = 0;
	sim.ctx.cb.write = NULL;
	ng_poll(&sim.ctx, 1);
	memcpy(wire, sim.ctx.tx, sizeof(wire));
	n = sim.tx[3].len;
	ng_decoder_init(&d);
	CHECK(ng_decoder_feed(&d, wire, n, &used, &f) == 1 && used == n);
	CHECK(f.status == NG_FRAME_OK && f.id == 0xfe0c && f.len == 702);
	CHECK(f.payload[0] == 3 && f.payload[1] == 0);
	CHECK(!memcmp(f.payload + 2, image + 8 + 2800, 700));
	sim.ctx.cb.write = sim_write;
	sim.ctx.frag_idx = 45;
	sim.ctx.state = NG_ST_WAIT_ALIVE;
	sim.ctx.deadline = 6047;

	sim_tag(&sim, 11, 1300);
	CHECK(sim.ctx.state == NG_ST_RUNNING && sim.n_epochs == 1 && sim.last.tag.tick == 11);
	CHECK(sim.last.tag.len == 44 && sim.last.tag.latch_tick == 1);
	CHECK(!(sim.last.flags & NG_EPF_HDR));
	CHECK(sim.n_tx == 46 + 8 && sim.tx[50].type == NG_TX_KILL_MASK);
	CHECK(ng_poll(&sim.ctx, 99999) == UINT64_MAX && sim.ctx.state == NG_ST_RUNNING);
	sim_tag(&sim, 1011, 2300);
	CHECK(sim.n_tx == 46 + 8 + 7);

	CHECK(ng_stop(&sim.ctx) == 0 && sim.ctx.state == NG_ST_STOPPED);
	CHECK_HEX(sim.tx[61].data, sim.tx[61].len, "aaf0060005fe00000901aa0f");
	/* epochs that still arrive are decoded, nothing more is sent */
	sim_tag(&sim, 2011, 3300);
	CHECK(sim.n_epochs == 3 && sim.n_tx == 62);
	CHECK(sim.n_states == 5 && sim.states[0] == NG_ST_BOOT_STAGE1 &&
	      sim.states[1] == NG_ST_BOOT_STAGE2 && sim.states[2] == NG_ST_WAIT_ALIVE &&
	      sim.states[3] == NG_ST_RUNNING && sim.states[4] == NG_ST_STOPPED);
}

/* waits of 200 ms << r, three resets and 500 ms * r between attempts */
static void test_stage1_retries(void)
{
	static const uint8_t busy[10] = { 0x01 };
	struct ng_config cfg;
	uint64_t t = 0;

	start(&cfg);
	CHECK(ng_start(&sim.ctx, 0) == 0);
	sim_rx(&sim, NG_RX_BOOT1_ACK, busy, sizeof(busy), 50);	/* state != 0: keep waiting */
	CHECK(sim.ctx.state == NG_ST_BOOT_STAGE1 && sim.n_tx == 1);
	sim_rx(&sim, NG_RX_BOOT1_ACK, busy, 1, 60);		/* too short to mean anything */
	CHECK(sim.ctx.stats.rx_malformed == 1);

	CHECK(ng_poll(&sim.ctx, 199) == 200 && sim.n_tx == 1);
	/* attempt 0 timed out: resets, no pause, attempt 1 waits 400 ms */
	CHECK(ng_poll(&sim.ctx, 200) == 600);
	CHECK(sim.n_tx == 5 && is_reset(1) && is_reset(2) && is_reset(3) && is_stage1(4));
	/* attempt 1 timed out: resets, 500 ms pause, attempt 2 waits 800 ms */
	CHECK(ng_poll(&sim.ctx, 600) == 1100 && sim.n_tx == 8 && is_reset(7));
	CHECK(sim.ctx.state == NG_ST_BOOT_BACKOFF);
	/* an answer that comes during the pause belongs to no attempt */
	sim_rx(&sim, NG_RX_BOOT1_ACK, ack_ok, sizeof(ack_ok), 700);
	CHECK(sim.ctx.state == NG_ST_BOOT_BACKOFF && sim.n_tx == 8);
	CHECK(ng_poll(&sim.ctx, 1100) == 1900 && sim.n_tx == 9 && is_stage1(8));
	CHECK(ng_poll(&sim.ctx, 1900) == 2900 && sim.n_tx == 12);
	CHECK(ng_poll(&sim.ctx, 2900) == 4500 && sim.n_tx == 13);
	CHECK(ng_poll(&sim.ctx, 4500) == 6000 && sim.n_tx == 16);
	CHECK(ng_poll(&sim.ctx, 6000) == 9200 && sim.n_tx == 17 && is_stage1(16));
	CHECK(sim.ctx.state == NG_ST_BOOT_STAGE1 && sim.ctx.attempt == 4);
	/* the fifth attempt is the last */
	CHECK(ng_poll(&sim.ctx, 9199) == 9200 && sim.ctx.state == NG_ST_BOOT_STAGE1);
	CHECK(ng_poll(&sim.ctx, 9200) == UINT64_MAX);
	CHECK(sim.ctx.state == NG_ST_FAILED && sim.ctx.fail == NG_FAIL_STAGE1 && sim.n_tx == 17);

	/* and a late answer in a retry still boots */
	start(&cfg);
	ng_start(&sim.ctx, t);
	ng_poll(&sim.ctx, 200);
	sim_rx(&sim, NG_RX_BOOT1_ACK, ack_ok, sizeof(ack_ok), 450);
	CHECK(sim.ctx.state == NG_ST_BOOT_STAGE2 && sim.n_tx == 6);
	/* a restart after a failure is allowed */
	sim.ctx.state = NG_ST_FAILED;
	CHECK(ng_start(&sim.ctx, 5000) == 0 && sim.ctx.state == NG_ST_BOOT_STAGE1);
}

/* 3.3 b: the same fragment again after 200 ms << r, five attempts */
static void test_stage2_retries(void)
{
	struct ng_config cfg;

	start(&cfg);
	ng_start(&sim.ctx, 0);
	sim_rx(&sim, NG_RX_BOOT1_ACK, ack_ok, sizeof(ack_ok), 0);
	ack_frag(1, 0);
	CHECK(sim.n_tx == 3 && sim.tx[2].first[0] == 2);
	ack_frag(1, 10);	/* stale */
	ack_frag(3, 20);	/* not sent yet */
	CHECK(sim.n_tx == 3);
	CHECK(ng_poll(&sim.ctx, 100) == 200);
	CHECK(ng_poll(&sim.ctx, 200) == 600 && sim.n_tx == 4 && sim.tx[3].first[0] == 2);
	CHECK(sim.tx[3].len == sim.tx[2].len);
	ack_frag(2, 300);
	CHECK(sim.n_tx == 5 && sim.tx[4].first[0] == 3 && sim.ctx.attempt == 0);
	CHECK(ng_poll(&sim.ctx, 400) == 500);
	CHECK(ng_poll(&sim.ctx, 500) == 900);
	CHECK(ng_poll(&sim.ctx, 900) == 1700);
	CHECK(ng_poll(&sim.ctx, 1700) == 3300);
	CHECK(ng_poll(&sim.ctx, 3300) == 6500 && sim.n_tx == 9 && sim.tx[8].first[0] == 3);
	CHECK(ng_poll(&sim.ctx, 6500) == UINT64_MAX);
	CHECK(sim.ctx.state == NG_ST_FAILED && sim.ctx.fail == NG_FAIL_STAGE2 && sim.n_tx == 9);
	CHECK(sim.ctx.stats.boot_retries == 5);
}

static void test_boot_failures(void)
{
	struct ng_config cfg;
	unsigned int k;

	/* no epoch after the upload */
	start(&cfg);
	ng_start(&sim.ctx, 0);
	sim_rx(&sim, NG_RX_BOOT1_ACK, ack_ok, sizeof(ack_ok), 0);
	for (k = 1; k <= 45; k++)
		ack_frag((uint16_t)k, 10);
	CHECK(sim.ctx.state == NG_ST_WAIT_ALIVE);
	CHECK(ng_poll(&sim.ctx, 5009) == 5010 && sim.ctx.state == NG_ST_WAIT_ALIVE);
	CHECK(ng_poll(&sim.ctx, 5010) == UINT64_MAX);
	CHECK(sim.ctx.state == NG_ST_FAILED && sim.ctx.fail == NG_FAIL_NO_EPOCH);

	/* the device refuses the write */
	start(&cfg);
	sim.fail_writes = 1;
	CHECK(ng_start(&sim.ctx, 0) == -NG_E_IO);
	CHECK(sim.ctx.state == NG_ST_FAILED && sim.ctx.fail == NG_FAIL_IO);
	CHECK(sim.ctx.stats.tx_errors == 1);
	start(&cfg);
	ng_start(&sim.ctx, 0);
	sim_rx(&sim, NG_RX_BOOT1_ACK, ack_ok, sizeof(ack_ok), 0);
	sim.fail_writes = 1;
	ack_frag(1, 0);
	CHECK(sim.ctx.state == NG_ST_FAILED && sim.ctx.fail == NG_FAIL_IO);

	/* not an image */
	start(&cfg);
	sim.ctx.cfg.dsp_image_len--;
	CHECK(ng_start(&sim.ctx, 0) == -NG_E_IMAGE && sim.ctx.state == NG_ST_OFF && sim.n_tx == 0);
	sim.ctx.cfg.dsp_image = NULL;
	CHECK(ng_start(&sim.ctx, 0) == -NG_E_IMAGE);
}

static void put16(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

/* A measurement record with every field different, to catch a wrong offset. */
static void make_meas(uint8_t p[NG_MEAS_LEN], uint8_t chan, uint8_t svid, uint8_t sys)
{
	memset(p, 0, NG_MEAS_LEN);
	p[0] = chan;
	p[1] = svid;
	p[2] = sys;
	p[3] = 41;
	p[4] = 0xb4;
	p[5] = 0xb5;
	p[6] = 0x40;
	put16(p + 7, 0x632c);
	put16(p + 9, 0x2088);
	p[11] = 0xbb;
	put16(p + 12, 14012);
	put16(p + 14, 14013);
	put16(p + 16, 14014);
	p[18] = 0x18;
	put16(p + 19, 24);
	sim_put32w(p + 21, 325700);		/* 488550 s in 1.5 s units */
	sim_put32w(p + 25, 10840);
	put16(p + 29, 0x8000);
	sim_put32w(p + 31, (uint32_t)(-1244 * 65536 - 0x4000));
	sim_put32w(p + 35, (uint32_t)-19267);
	put16(p + 39, 0xc000);
	put16(p + 41, 0x4141);
	put16(p + 43, 0x4343);
	put16(p + 45, 0x0165);
	put16(p + 47, 0xfffe);
	put16(p + 49, 0x4949);
	put16(p + 51, 0x5151);
	put16(p + 53, 0x5353);
	put16(p + 55, 0x5555);
}

static void test_epoch(void)
{
	/* three records, tick 1011 */
	static const uint8_t hdr[8] = { 3, 0x00, 0x00, 0xf3, 0x03, 0x79, 0x69, 0x00 };
	static const uint8_t nav_hdr[10] = { 0x21, 0x00, 0x00, 0xf0, 0x03 };
	uint8_t m[NG_MEAS_LEN + 8], sf[46], rf[57], tag[47];
	const struct ng_meas *r;
	const struct ng_subframe *s;
	struct ng_config cfg;
	unsigned int i;

	ng_config_default(&cfg);
	cfg.flags = NG_CF_NO_PLAN;
	sim_init(&sim, &cfg);
	CHECK(ng_last_epoch(&sim.ctx) == NULL);

	sim_rx(&sim, NG_RX_EPOCH_HDR, hdr, sizeof(hdr), 5);
	make_meas(m, 0, 28, NG_SYS_GPS);
	sim_rx(&sim, NG_RX_MEAS, m, NG_MEAS_LEN, 5);
	make_meas(m, 37, 12, NG_SYS_GPS);
	m[6] = 0;
	sim_rx(&sim, NG_RX_MEAS, m, NG_MEAS_LEN + 8, 5);	/* longer: the known part is used */
	make_meas(m, 4, 7, NG_SYS_BDS);
	sim_rx(&sim, NG_RX_MEAS, m, NG_MEAS_LEN, 5);
	make_meas(m, 5, 129, NG_SYS_SBAS);
	sim_rx(&sim, NG_RX_MEAS, m, NG_MEAS_LEN, 5);
	sim_rx(&sim, NG_RX_MEAS, m, NG_MEAS_LEN - 1, 5);	/* too short: dropped */

	sim_rx(&sim, NG_RX_GPSNAV_HDR, nav_hdr, sizeof(nav_hdr), 5);
	memset(sf, 0, sizeof(sf));
	put16(sf, 0x0204);
	put16(sf + 2, 28);
	sf[4] = 3;
	sf[5] = 0x55;
	sim_put32w(sf + 6, 0x2f8b0638);
	/* hand-over word: TOW count 81425 (488550 s), subframe id 3 */
	sim_put32w(sf + 10, 0x11000000 | 81425u << 7 | 3u << 2);
	for (i = 2; i < 10; i++)
		sim_put32w(sf + 6 + 4 * i, 0xa0000000 | i);
	sim_rx(&sim, NG_RX_GPSNAV, sf, sizeof(sf), 5);
	sim_rx(&sim, NG_RX_GPSNAV, sf, 45, 5);			/* too short */

	for (i = 0; i < sizeof(rf); i++)
		rf[i] = (uint8_t)(i + 1);
	sim_rx(&sim, NG_RX_RF_STATUS, rf, sizeof(rf), 5);
	sim_rx(&sim, 0x99, rf, 5, 5);				/* an id nobody knows */

	memset(tag, 0, sizeof(tag));
	sim_put32w(tag, 1011);
	sim_put32w(tag + 4, 0x12345678);
	put16(tag + 8, 0x4321);
	tag[10] = 26;
	tag[11] = 0x80;
	put16(tag + 12, 11);
	put16(tag + 14, 27);
	put16(tag + 16, 16);
	put16(tag + 18, 43);
	put16(tag + 20, 59);
	put16(tag + 22, 7782);
	sim_put32w(tag + 24, 1001);
	put16(tag + 28, 13000);
	put16(tag + 30, 191);
	put16(tag + 36, 0xaabb);
	put16(tag + 38, 0xccdd);
	sim_put32w(tag + 40, 11);
	tag[44] = 0xfe;
	CHECK(sim.n_epochs == 0);
	sim_rx(&sim, NG_RX_EPOCH_TAG, tag, sizeof(tag), 7);

	CHECK(sim.n_epochs == 1 && ng_last_epoch(&sim.ctx) != NULL);
	CHECK(sim.last.flags == (NG_EPF_HDR | NG_EPF_RF_STATUS) && sim.last.mono_ms == 7);
	CHECK(sim.last.hdr.n_rec == 3 && sim.last.hdr.tick == 1011 && sim.last.hdr.b5 == 0x79);
	CHECK(sim.last.hdr.b6 == 0x69 && sim.last.seq == 0 && sim.last.tick_step == 0);
	CHECK(sim.last.n_meas == 4 && sim.last.dropped == 2 && sim.ctx.stats.rx_malformed == 2);

	r = &sim.last.meas[0];
	CHECK(r->chan == 0 && r->svid == 28 && r->sys == NG_SYS_GPS && r->cn0 == 41);
	CHECK(r->b4 == 0xb4 && r->b5 == 0xb5 && r->trk == NG_TRK_COMPLETE && r->status == 0x632c);
	CHECK(r->status2 == 0x2088 && r->b11 == 0xbb && r->code_lock == 14012);
	CHECK(r->freq_lock == 14013 && r->lock3 == 14014 && r->b18 == 0x18 && r->n_int == 24);
	CHECK(r->units == 325700 && r->chips == 10840 && r->chip_frac == 0x8000);
	CHECK(r->doppler_q16 == -1244 * 65536 - 0x4000 && r->adr_int == -19267);
	CHECK(r->adr_frac == 0xc000 && r->lock4 == 0x4141 && r->w43 == 0x4343);
	CHECK(r->lock_conf == 0x0165 && r->w47 == -2 && r->w49 == 0x4949 && r->w51 == 0x5151);
	CHECK(r->w53 == 0x5353 && r->w55 == 0x5555 && !ng_meas_is_search(r));
	CHECK(r->doppler_hz == -1244.25 && r->adr_cycles == -19266.25);
	CHECK(fabs(r->tx_time_s - (488550.0 + 10840.5 / 1.023e6)) < 1e-10);
	CHECK(ng_meas_is_search(&sim.last.meas[1]) && sim.last.meas[1].trk == 0);
	/* BeiDou: seconds, 2.046 Mchip/s, 14 s ahead */
	CHECK(fabs(sim.last.meas[2].tx_time_s - (325700 + 10840.5 / 2.046e6 + 14.0)) < 1e-10);
	CHECK(isnan(sim.last.meas[3].tx_time_s) && sim.last.meas[3].svid == 129);

	CHECK(sim.last.n_subframes == 1 && sim.ctx.stats.subframes == 1);
	s = &sim.last.subframe[0];
	CHECK(s->bad_mask == 0x0204 && s->svid == 28 && s->sf_id == 3 && s->b5 == 0x55);
	CHECK(s->hdr_b0 == 0x21 && s->hdr_tick == 1008 && s->word[0] == 0x2f8b0638);
	CHECK(ng_subframe_data(s, 0) >> 16 == 0x8b && ng_subframe_tow(s) == 488550);
	CHECK(s->word[9] == 0xa0000009 && ng_subframe_data(s, 9) == 9);

	CHECK(sim.last.rf_status_len == 57 && sim.last.rf_status[0] == 1);
	CHECK(sim.last.rf_status[56] == 57);
	CHECK(sim.ctx.stats.rx_by_type[0x99] == 1 && sim.ctx.stats.rx_by_type[NG_RX_MEAS] == 5);

	CHECK(sim.last.tag.len == 47 && sim.last.tag.tick == 1011 && sim.last.tag.t2 == 0x12345678);
	CHECK(sim.last.tag.frac18 == (0x4321u << 2 | 2) && sim.last.tag.b10 == 26);
	CHECK(sim.last.tag.rtc_fail == 1 && sim.last.tag.rtc_month == 11);
	CHECK(sim.last.tag.rtc_day == 27);
	CHECK(sim.last.tag.rtc_hour == 16 && sim.last.tag.rtc_minute == 43);
	CHECK(sim.last.tag.rtc_second == 59 && sim.last.tag.rtc_subsec == 7782);
	CHECK(sim.last.tag.latch_tick == 1001 && sim.last.tag.latch_frac == 13000);
	CHECK(sim.last.tag.w30 == 191 && sim.last.tag.thermistor == 0xaabbccdd);
	CHECK(sim.last.tag.tick_prev == 11);

	/* the next epoch starts empty; the RF status block stays, without its flag */
	sim_tag(&sim, 2011, 1007);
	CHECK(sim.n_epochs == 2 && sim.last.n_meas == 0 && sim.last.n_subframes == 0);
	CHECK(sim.last.flags == 0 && sim.last.tick_step == 1000 && sim.last.dropped == 0);
	CHECK(sim.last.rf_status_len == 57 && sim.last.seq == 1 && sim.last.tag.rtc_fail == 0);

	/* the DSP restarted: its tick starts again */
	sim_tag(&sim, 11, 2007);
	CHECK((sim.last.flags & NG_EPF_TICK_BACK) && sim.ctx.stats.tick_back == 1);
	CHECK(sim.last.tick_step == -2000);
	/* a wrap of the 32-bit tick is not a restart */
	sim_tag(&sim, 0xfffffc00, 3007);
	sim_tag(&sim, 0x000003e8 - 0x400 + 0x400, 4007);
	CHECK(!(sim.last.flags & NG_EPF_TICK_BACK) && sim.last.tick_step == 2024);

	/* an epoch tag too short to hold a tick and the latch closes nothing */
	sim_rx(&sim, NG_RX_EPOCH_TAG, tag, 29, 5007);
	CHECK(sim.n_epochs == 5);
	sim_rx(&sim, NG_RX_EPOCH_TAG, tag, 30, 5007);
	CHECK(sim.n_epochs == 6 && sim.last.tag.len == 30 && sim.last.tag.tick_prev == 0);
}

static void test_limits(void)
{
	static const uint8_t nav_hdr[11] = { 0 };
	uint8_t m[NG_MEAS_LEN], sf[46] = { 0 }, big[200];
	struct ng_config cfg;
	unsigned int i;

	ng_config_default(&cfg);
	cfg.flags = NG_CF_NO_PLAN;
	sim_init(&sim, &cfg);

	/* more records than any DSP has channels */
	for (i = 0; i < 70; i++) {
		make_meas(m, (uint8_t)i, (uint8_t)(i + 1), NG_SYS_GPS);
		sim_rx(&sim, NG_RX_MEAS, m, sizeof(m), 0);
	}
	/* more subframes than a batch holds, then a second batch */
	sim_rx(&sim, NG_RX_GPSNAV_HDR, nav_hdr, sizeof(nav_hdr), 0);
	for (i = 0; i < 13; i++) {
		sf[2] = (uint8_t)(i + 1);
		sim_rx(&sim, NG_RX_GPSNAV, sf, sizeof(sf), 0);
	}
	sim_rx(&sim, NG_RX_GPSNAV_HDR, nav_hdr, sizeof(nav_hdr), 0);
	for (i = 0; i < 13; i++)
		sim_rx(&sim, NG_RX_GPSNAV, sf, sizeof(sf), 0);
	sim_rx(&sim, NG_RX_GPSNAV_HDR, nav_hdr, sizeof(nav_hdr), 0);
	sim_rx(&sim, NG_RX_GPSNAV, sf, sizeof(sf), 0);
	/* an oversized status block is cut to what we keep */
	memset(big, 0x77, sizeof(big));
	sim_rx(&sim, NG_RX_RF_STATUS, big, sizeof(big), 0);
	sim_tag(&sim, 11, 0);

	CHECK(sim.last.n_meas == NG_MAX_MEAS);
	CHECK(sim.last.meas[NG_MAX_MEAS - 1].chan == NG_MAX_MEAS - 1);
	CHECK(sim.last.n_subframes == NG_MAX_SUBFRAMES && sim.last.subframe[10].svid == 11);
	CHECK(sim.last.dropped == 14 + 2 + 2 + 1);
	CHECK(sim.last.rf_status_len == NG_RF_STATUS_MAX && sim.last.rf_status[60] == 0x77);

	/* a second header before the tag: the unfinished epoch's records are replaced */
	sim_rx(&sim, NG_RX_MEAS, m, sizeof(m), 0);
	sim_rx(&sim, NG_RX_EPOCH_HDR, big, 5, 0);
	sim_rx(&sim, NG_RX_EPOCH_HDR, big, 4, 0);
	sim_rx(&sim, NG_RX_MEAS, m, sizeof(m), 0);
	sim_tag(&sim, 1011, 0);
	CHECK(sim.last.n_meas == 1 && sim.last.hdr.b5 == 0 && sim.last.hdr.n_rec == 0x77);
}

/* Random and half-valid input in every state: the checks are ASan's and UBSan's. */
static void test_hostile(void)
{
	static uint8_t pay[NG_MAX_PAYLOAD], junk[512];
	static const uint8_t known[] = {
		0x14, 0x1d, 0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2e, 0x2f, 0x30, 0x31, 0x32, 0x33, 0x37,
		0x3a, 0x3b, 0x40, 0x41, 0x42, 0x4a, 0x4b, 0x4c, 0x4d,
	};
	struct ng_config cfg;
	uint32_t seed = 99;
	unsigned int round, i;
	uint64_t now = 0;

	start(&cfg);
	for (round = 0; round < 60000; round++) {
		uint32_t r = test_rand(&seed);
		size_t len = (r >> 4) % 12 ? (r >> 8) % 80 : (r >> 8) % (NG_MAX_PAYLOAD + 1);
		uint8_t type = r & 1 ? known[(r >> 1) % sizeof(known)] : (uint8_t)(r >> 1);

		for (i = 0; i < len && i < 128; i++)
			pay[i] = (uint8_t)test_rand(&seed);
		now += r % 300;
		switch (round % 5) {
		case 0:
			for (i = 0; i < sizeof(junk); i++)
				junk[i] = (uint8_t)test_rand(&seed);
			ng_input(&sim.ctx, junk, 1 + r % sizeof(junk), now);
			break;
		case 1:
			/* boot replies with every sequence number that can matter */
			pay[0] = (uint8_t)(r % 48);
			pay[1] = 0;
			sim_rx(&sim, r & 0x100 ? NG_RX_BOOT1_ACK : NG_RX_BOOT2_ACK, pay, len, now);
			break;
		default:
			sim_rx(&sim, type, pay, len, now);
			break;
		}
		ng_poll(&sim.ctx, now);
		if (round % 997 == 0) {
			if (sim.ctx.state == NG_ST_RUNNING)
				ng_stop(&sim.ctx);
			else if (sim.ctx.state != NG_ST_BOOT_STAGE1 &&
				 sim.ctx.state != NG_ST_BOOT_STAGE2 &&
				 sim.ctx.state != NG_ST_BOOT_BACKOFF &&
				 sim.ctx.state != NG_ST_WAIT_ALIVE)
				ng_start(&sim.ctx, now);
		}
		sim.n_tx = 0;
	}
	CHECK(sim.ctx.stats.epochs > 100 && sim.ctx.stats.rx_malformed > 100);
	CHECK(sim.ctx.cur.n_meas <= NG_MAX_MEAS && sim.ctx.cur.n_subframes <= NG_MAX_SUBFRAMES);
	CHECK(sim.ctx.frag_idx <= sim.ctx.image.n_frag);

	/* bad arguments */
	CHECK(ng_input(NULL, junk, 1, 0) == -NG_E_INVAL);
	CHECK(ng_input(&sim.ctx, NULL, 1, 0) == -NG_E_INVAL);
	CHECK(ng_input(&sim.ctx, NULL, 0, 0) == 0 && ng_send(&sim.ctx, junk, 0) == -NG_E_INVAL);
	CHECK(ng_init(NULL, &cfg, NULL) == -NG_E_INVAL && ng_poll(NULL, 0) == UINT64_MAX);
	cfg.api_version = 7;
	CHECK(ng_init(&sim.ctx, &cfg, NULL) == -NG_E_INVAL);
	CHECK(!strcmp(ng_state_name(NG_ST_RUNNING), "running") && !strcmp(ng_state_name(99), "?"));
	CHECK(!strcmp(ng_fail_name(NG_FAIL_NONE), "none") && !strcmp(ng_fail_name(99), "?"));
}

int main(void)
{
	make_image();
	test_boot_ok();
	test_stage1_retries();
	test_stage2_retries();
	test_boot_failures();
	test_epoch();
	test_limits();
	test_hostile();
	free(image);
	return test_done("test_session");
}
