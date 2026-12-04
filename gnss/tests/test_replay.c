// SPDX-License-Identifier: BSD-2-Clause
/*
 * Replay of two recordings made on the phone (private, not in this directory: they hold
 * position data; skipped when absent).
 *
 * Each recording is replayed as a complete session: the library boots a simulated DSP that
 * answers with the recorded frames, and every frame the library sends is compared with the one
 * the Python tools sent to the real chip. The firmware image for that is put together in memory
 * from the recorded upload. Received frames are turned back into wire bytes and fed in uneven
 * pieces, so the streaming decoder is part of the test.
 */
#include <math.h>
#include <stdlib.h>

#include "common.h"
#include "test.h"

#define QUEUE	16

static struct ng_ctx ctx;
static struct cap_line line;
static uint8_t image[NG_IMAGE_HDR + 2 * 65535];
static size_t image_len;

static struct {
	uint8_t data[NG_TX_BUF];
	size_t len;
} queue[QUEUE];
static unsigned int q_head, q_count, q_lost;

struct sv_stats {
	uint8_t svid;
	unsigned int complete;		/* epochs at tracking stage 0x40 */
	unsigned int cn0_min, cn0_max, cn0_26_31;
	double dop_min, dop_max, dop_last;
	uint32_t first_tick;
};

static struct {
	unsigned int epochs, subframes, clean_subframes, steps_other, early_steps_other;
	unsigned int bad_preamble, tow_errors;
	int seen_subframe;
	uint32_t last_tow;
	struct sv_stats sv;
} st;

static int on_write(void *user, const uint8_t *frame, size_t len)
{
	unsigned int slot = (q_head + q_count) % QUEUE;

	(void)user;
	if (q_count == QUEUE || len > sizeof(queue[0].data)) {
		q_lost++;
		return 0;
	}
	memcpy(queue[slot].data, frame, len);
	queue[slot].len = len;
	q_count++;
	return 0;
}

static void on_epoch(void *user, const struct ng_epoch *ep)
{
	unsigned int i;

	(void)user;
	st.epochs++;
	if (ep->n_subframes)
		st.seen_subframe = 1;
	if (ep->seq && ep->tick_step != 1000) {
		st.steps_other++;
		/* until the DSP has the time of week it must keep its own 1000 ms raster */
		if (!st.seen_subframe)
			st.early_steps_other++;
	}
	for (i = 0; i < ep->n_subframes; i++) {
		const struct ng_subframe *s = &ep->subframe[i];
		uint32_t tow = ng_subframe_tow(s);

		st.subframes++;
		st.clean_subframes += !s->bad_mask;
		/* the DSP's bad-word mask says which words to believe: 1 = TLM, 2 = HOW */
		if (!(s->bad_mask & 1) && ng_subframe_data(s, 0) >> 16 != 0x8b)
			st.bad_preamble++;
		if (s->bad_mask & 2)
			continue;
		if (s->sf_id < 1 || s->sf_id > 5 || s->sf_id != ((ng_subframe_data(s, 1) >> 2) & 7))
			st.bad_preamble++;
		/* one satellite: subframes are a multiple of 6 s apart */
		if (st.last_tow && (tow <= st.last_tow || (tow - st.last_tow) % 6))
			st.tow_errors++;
		st.last_tow = tow;
	}
	for (i = 0; i < ep->n_meas; i++) {
		const struct ng_meas *m = &ep->meas[i];
		struct sv_stats *sv = &st.sv;

		if (m->sys != NG_SYS_GPS || m->svid != sv->svid || m->trk != NG_TRK_COMPLETE ||
		    ng_meas_is_search(m))
			continue;
		if (!sv->complete++) {
			sv->first_tick = ep->tag.tick;
			sv->cn0_min = sv->cn0_max = m->cn0;
			sv->dop_min = sv->dop_max = m->doppler_hz;
		}
		if (m->cn0 < sv->cn0_min)
			sv->cn0_min = m->cn0;
		if (m->cn0 > sv->cn0_max)
			sv->cn0_max = m->cn0;
		sv->cn0_26_31 += m->cn0 >= 26 && m->cn0 <= 31;
		sv->dop_min = fmin(sv->dop_min, m->doppler_hz);
		sv->dop_max = fmax(sv->dop_max, m->doppler_hz);
		sv->dop_last = m->doppler_hz;
	}
}

/* First pass: the firmware image as it was uploaded, and how many frames of each kind there are. */
static int scan(FILE *f, uint32_t rx_count[256], unsigned int *n_tx, unsigned int *n_boot_tx)
{
	static struct ng_decoder d;
	struct ng_frame fr;
	unsigned int seq = 0;
	size_t used;
	int r, have_hdr = 0;

	image_len = NG_IMAGE_HDR;
	*n_tx = *n_boot_tx = 0;
	ng_decoder_init(&d);
	while ((r = cap_read(f, &line)) != 0) {
		if (r < 0)
			return -1;
		if (!line.is_tx) {
			if (line.status != NG_FRAME_OK || (line.id & 0xff00) != NG_ID_BASE)
				return -1;
			rx_count[line.id & 0xff]++;
			continue;
		}
		++*n_tx;
		if (ng_decoder_feed(&d, line.data, line.len, &used, &fr) != 1 || used != line.len ||
		    fr.status != NG_FRAME_OK)
			return -1;
		if (fr.id == (NG_ID_BASE | NG_TX_CTRL8) && fr.len == NG_STAGE1_LEN && !have_hdr) {
			memcpy(image, fr.payload + 14, NG_IMAGE_HDR);
			have_hdr = 1;
			++*n_boot_tx;
		} else if (fr.id == (NG_ID_BASE | NG_TX_BOOT_FRAG)) {
			if (fr.len < 2 || ng_get_u16(fr.payload) != ++seq ||
			    image_len + fr.len - 2 > sizeof(image))
				return -1;
			memcpy(image + image_len, fr.payload + 2, fr.len - 2);
			image_len += fr.len - 2;
			++*n_boot_tx;
		}
	}
	rewind(f);
	return have_hdr && seq ? 0 : -1;
}

/*
 * Returns 0 when the recording is absent. compare_plan: the recording was made with the "lists"
 * plan, so every frame sent after the boot must match as well.
 */
static int replay(const char *dir, const char *name, int compare_plan, uint8_t svid)
{
	static uint8_t wire[NG_MAX_FRAME];
	struct ng_callbacks cb = { .write = on_write, .on_epoch = on_epoch };
	struct ng_config cfg;
	uint32_t rx_count[256] = { 0 };
	unsigned int n_tx, n_boot_tx, tx_seen = 0, tx_same = 0, extra = 0, step = 0, i;
	const struct ng_decoder_stats *ds = &ctx.dec.stats;
	char path[512];
	size_t n, off, used;
	int started = 0;
	FILE *f;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	f = fopen(path, "r");
	if (!f) {
		printf("test_replay: %s not there, skipped\n", path);
		return 0;
	}
	memset(&st, 0, sizeof(st));
	st.sv.svid = svid;
	q_head = q_count = q_lost = 0;
	CHECK(scan(f, rx_count, &n_tx, &n_boot_tx) == 0);

	ng_config_default(&cfg);
	cfg.dsp_image = image;
	cfg.dsp_image_len = image_len;
	if (!compare_plan)
		cfg.flags |= NG_CF_NO_PLAN;
	CHECK(ng_init(&ctx, &cfg, &cb) == 0);

	while (cap_read(f, &line) > 0) {
		uint64_t now = (uint64_t)(line.t * 1000.0);

		if (!started) {
			/* the recording begins with the stage-1 frame */
			CHECK(line.is_tx);
			CHECK(ng_start(&ctx, now) == 0);
			started = 1;
		}
		if (line.is_tx) {
			tx_seen++;
			if (!q_count) {
				/* the Python tool's own plan or stop command, not ours */
				extra++;
				continue;
			}
			if (queue[q_head].len == line.len &&
			    !memcmp(queue[q_head].data, line.data, line.len))
				tx_same++;
			else if (tx_seen - tx_same < 4)
				fprintf(stderr, "%s: sent frame %u differs\n", name, tx_seen);
			q_head = (q_head + 1) % QUEUE;
			q_count--;
			continue;
		}
		n = ng_frame_encode(line.id, line.data, line.len, wire, sizeof(wire));
		CHECK(n != 0);
		for (off = 0; off < n; off += used) {
			used = 1 + (step++ % 5) * 7;
			if (used > n - off)
				used = n - off;
			CHECK(ng_input(&ctx, wire + off, used, now) == 0);
		}
	}
	fclose(f);

	/* framing: every frame of the recording decodes, none is damaged or lost */
	CHECK(ds->bad_sum == 0 && ds->bad_length == 0 && ds->runt == 0 && ds->overrun == 0);
	CHECK(ds->bad_escape == 0 && ds->bad_sync == 0);
	for (i = 0; i < 256; i++)
		CHECK(ctx.stats.rx_by_type[i] == rx_count[i]);
	CHECK(ctx.stats.rx_malformed == 0 && ctx.stats.rx_foreign == 0);
	CHECK(st.epochs == rx_count[NG_RX_EPOCH_TAG] && st.epochs == ctx.stats.epochs);
	CHECK(st.subframes == rx_count[NG_RX_GPSNAV]);

	/* boot: stage 1 and every fragment exactly as the phone accepted them */
	CHECK(ctx.image.n_frag + 1u == n_boot_tx && ctx.rom_code == 0x1343);
	CHECK(ctx.state == NG_ST_RUNNING && ctx.stats.boot_retries == 0);
	CHECK(q_lost == 0 && q_count == 0);
	if (compare_plan) {
		/* all but the Python tool's own stop command, which has another form */
		CHECK(tx_same == n_tx - 1 && extra == 1);
		CHECK(ctx.stats.tx_frames == n_tx - 1);
		/* the DSP moved its epoch by itself where the step is not 1000 ms */
		CHECK(ctx.stats.next_mismatch == st.steps_other);
	} else {
		CHECK(tx_same == n_boot_tx && extra == n_tx - n_boot_tx);
	}

	CHECK(st.early_steps_other == 0);
	CHECK(st.bad_preamble == 0 && st.tow_errors == 0);
	CHECK(ctx.stats.tick_back == 0);
	printf("test_replay: %s: %u epochs, %u frames sent and compared, %u subframes (%u clean), "
	       "%u epoch steps other than 1000 ms (all after the first subframe)\n"
	       "             G%u complete in %u epochs from tick %u, C/N0 %u..%u, "
	       "Doppler %.0f..%.0f, last %.0f Hz\n", name, st.epochs, tx_same, st.subframes,
	       st.clean_subframes, st.steps_other, svid, st.sv.complete, st.sv.first_tick,
	       st.sv.cn0_min, st.sv.cn0_max, st.sv.dop_min, st.sv.dop_max, st.sv.dop_last);
	return 1;
}

int main(void)
{
	const char *dir = getenv("CAPDIR");

	if (!dir)
		dir = "captures";

	/* 200 s at a window with the "lists" plan: one satellite, G28, from 115 s on */
	if (replay(dir, "cap4-window-lists-200s.txt", 1, 28)) {
		CHECK(st.epochs == 201 && st.subframes == 13 && st.clean_subframes == 12);
		CHECK(st.sv.complete >= 80 && st.sv.first_tick == 115011);
		CHECK(st.sv.cn0_min >= 25 && st.sv.cn0_max <= 31);
		CHECK(st.sv.cn0_26_31 * 100 >= st.sv.complete * 95);
		CHECK(st.sv.dop_min > -1296 && st.sv.dop_max < -1228);
		CHECK(fabs(st.sv.dop_last - -1291) < 2);
	}
	/* 10 minutes with the earlier experimental plan: G29 and 14 subframes */
	if (replay(dir, "cap3-window-e2c-10min.txt", 0, 29)) {
		CHECK(st.epochs == 601 && st.subframes == 14);
		CHECK(st.sv.complete >= 90);
		CHECK(st.sv.cn0_min >= 23 && st.sv.cn0_max <= 28);
	}
	return test_done("test_replay");
}
