// SPDX-License-Identifier: BSD-2-Clause
/*
 * Session: boot state machine, receive dispatch, epoch assembly and the per-epoch "lists" plan.
 *
 * The DSP is not trusted: every length is checked before use.
 */
#include <math.h>
#include <string.h>

#include "nikel_gnss.h"

#define BOOT_ATTEMPTS		5u
#define BOOT_WAIT_MS		200u	/* first attempt; doubles with every retry */
#define BOOT_BACKOFF_MS		500u	/* times the attempt number */
#define ALIVE_WAIT_MS		5000u
#define NO_DEADLINE		UINT64_MAX
#define TICK_WRAP_GUARD		0xfff80000u

static int16_t get_s16(const uint8_t *p)
{
	return (int16_t)ng_get_u16(p);
}

static int32_t get_s32w(const uint8_t *p)
{
	return (int32_t)ng_get_u32w(p);
}

const char *ng_state_name(enum ng_state st)
{
	static const char *const names[] = {
		"off", "boot stage 1", "boot back-off", "boot stage 2", "waiting for first epoch",
		"running", "stopped", "failed",
	};

	return (unsigned int)st < sizeof(names) / sizeof(names[0]) ? names[st] : "?";
}

const char *ng_fail_name(enum ng_fail why)
{
	static const char *const names[] = {
		"none", "stage 1 not acknowledged", "fragment not acknowledged",
		"no epoch after the upload", "write failed",
	};

	return (unsigned int)why < sizeof(names) / sizeof(names[0]) ? names[why] : "?";
}

void ng_config_default(struct ng_config *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->api_version = NG_API_VERSION;
	cfg->boot.tcxo_hz = 26000000;
	cfg->boot.link_baud = 115200;
	cfg->boot.clock_type = 0xff;
	cfg->boot.lna_internal = 0;
	cfg->boot.rf_set = NG_RF_GPS;
	cfg->epoch_ms = 1000;
	cfg->gps_prn_mask = 0xffffffffu;
	cfg->dopp_halfwidth_hz = NG_DOPP_HALFWIDTH_2PPM;
}

static int interval_ok(uint32_t ms)
{
	return ms == 1000 || ms == 500 || ms == 250 || ms == 200 || ms == 125 || ms == 100;
}

int ng_init(struct ng_ctx *ctx, const struct ng_config *cfg, const struct ng_callbacks *cb)
{
	if (!ctx || !cfg || cfg->api_version != NG_API_VERSION || !interval_ok(cfg->epoch_ms))
		return -NG_E_INVAL;
	memset(ctx, 0, sizeof(*ctx));
	ctx->cfg = *cfg;
	if (cb)
		ctx->cb = *cb;
	ctx->state = NG_ST_OFF;
	ctx->deadline = NO_DEADLINE;
	ng_decoder_init(&ctx->dec);
	return 0;
}

static void set_state(struct ng_ctx *ctx, enum ng_state st, enum ng_fail why)
{
	ctx->state = st;
	ctx->fail = why;
	if (st == NG_ST_FAILED || st == NG_ST_RUNNING || st == NG_ST_STOPPED || st == NG_ST_OFF)
		ctx->deadline = NO_DEADLINE;
	if (ctx->cb.on_state)
		ctx->cb.on_state(ctx->cb.user, st, why);
}

int ng_send(struct ng_ctx *ctx, const uint8_t *frame, size_t len)
{
	if (!ctx || !frame || !len)
		return -NG_E_INVAL;
	if (!ctx->cb.write)
		return 0;
	if (ctx->cb.on_capture)
		ctx->cb.on_capture(ctx->cb.user, NULL, frame, len);
	if (ctx->cb.write(ctx->cb.user, frame, len) < 0) {
		ctx->stats.tx_errors++;
		return -NG_E_IO;
	}
	ctx->stats.tx_frames++;
	return 0;
}

/* ------------------------------------------------------------------------------- boot */

static int send_stage1(struct ng_ctx *ctx, uint64_t now_ms)
{
	uint8_t p[NG_STAGE1_LEN];
	size_t n;
	int ret;

	ret = ng_stage1_build(&ctx->cfg.boot, &ctx->image, p);
	if (ret)
		return ret;
	n = ng_frame_encode(NG_ID_BASE | NG_TX_CTRL8, p, sizeof(p), ctx->tx, sizeof(ctx->tx));
	ctx->state = NG_ST_BOOT_STAGE1;
	ctx->deadline = now_ms + ((uint64_t)BOOT_WAIT_MS << ctx->attempt);
	return ng_send(ctx, ctx->tx, n);
}

static int send_fragment(struct ng_ctx *ctx, uint64_t now_ms)
{
	const struct ng_frag *fr = &ctx->frags[ctx->frag_idx - 1];
	size_t n;

	ctx->scratch[0] = (uint8_t)ctx->frag_idx;
	ctx->scratch[1] = (uint8_t)(ctx->frag_idx >> 8);
	memcpy(ctx->scratch + 2, ctx->cfg.dsp_image + fr->off, fr->len);
	n = ng_frame_encode(NG_ID_BASE | NG_TX_BOOT_FRAG, ctx->scratch, fr->len + 2u, ctx->tx,
			    sizeof(ctx->tx));
	ctx->deadline = now_ms + ((uint64_t)BOOT_WAIT_MS << ctx->attempt);
	return ng_send(ctx, ctx->tx, n);
}

static void boot_io_check(struct ng_ctx *ctx, int ret)
{
	if (ret == -NG_E_IO)
		set_state(ctx, NG_ST_FAILED, NG_FAIL_IO);
}

int ng_start(struct ng_ctx *ctx, uint64_t now_ms)
{
	int ret;

	if (!ctx)
		return -NG_E_INVAL;
	if (ctx->state != NG_ST_OFF && ctx->state != NG_ST_STOPPED && ctx->state != NG_ST_FAILED)
		return -NG_E_STATE;
	ret = ng_image_parse(ctx->cfg.dsp_image, ctx->cfg.dsp_image_len, &ctx->image, ctx->frags);
	if (ret)
		return ret;
	ctx->attempt = 0;
	ctx->frag_idx = 0;
	ctx->have_tick = 0;
	ctx->have_next = 0;
	ret = send_stage1(ctx, now_ms);
	if (ret && ret != -NG_E_IO)
		return ret;
	set_state(ctx, NG_ST_BOOT_STAGE1, NG_FAIL_NONE);
	boot_io_check(ctx, ret);
	return ret;
}

int ng_attach(struct ng_ctx *ctx)
{
	if (!ctx)
		return -NG_E_INVAL;
	ctx->have_tick = 0;
	ctx->have_next = 0;
	ctx->deadline = NO_DEADLINE;
	set_state(ctx, NG_ST_WAIT_ALIVE, NG_FAIL_NONE);
	return 0;
}

int ng_stop(struct ng_ctx *ctx)
{
	size_t n;
	int ret;

	if (!ctx)
		return -NG_E_INVAL;
	n = ng_build_comd16(ctx->tx, sizeof(ctx->tx), NG_COMD_STOP);
	ret = ng_send(ctx, ctx->tx, n);
	set_state(ctx, NG_ST_STOPPED, NG_FAIL_NONE);
	return ret;
}

uint64_t ng_poll(struct ng_ctx *ctx, uint64_t now_ms)
{
	size_t n;
	int i;

	if (!ctx)
		return NO_DEADLINE;
	if (ctx->deadline == NO_DEADLINE || now_ms < ctx->deadline)
		return ctx->deadline;

	switch (ctx->state) {
	case NG_ST_BOOT_STAGE1:
		if (ctx->attempt + 1u >= BOOT_ATTEMPTS) {
			set_state(ctx, NG_ST_FAILED, NG_FAIL_STAGE1);
			break;
		}
		/* a DSP that is still running its firmware goes back to the boot ROM on this */
		n = ng_build_comd16(ctx->tx, sizeof(ctx->tx), NG_COMD_RESET);
		for (i = 0; i < 3; i++)
			if (ng_send(ctx, ctx->tx, n) == -NG_E_IO)
				break;
		ctx->stats.boot_retries++;
		ctx->state = NG_ST_BOOT_BACKOFF;
		ctx->deadline = now_ms + (uint64_t)BOOT_BACKOFF_MS * ctx->attempt;
		ctx->attempt++;
		if (ctx->deadline > now_ms)
			break;
		/* fall through */
	case NG_ST_BOOT_BACKOFF:
		boot_io_check(ctx, send_stage1(ctx, now_ms));
		break;
	case NG_ST_BOOT_STAGE2:
		if (ctx->attempt + 1u >= BOOT_ATTEMPTS) {
			set_state(ctx, NG_ST_FAILED, NG_FAIL_STAGE2);
			break;
		}
		ctx->attempt++;
		ctx->stats.boot_retries++;
		boot_io_check(ctx, send_fragment(ctx, now_ms));
		break;
	case NG_ST_WAIT_ALIVE:
		set_state(ctx, NG_ST_FAILED, NG_FAIL_NO_EPOCH);
		break;
	default:
		ctx->deadline = NO_DEADLINE;
		break;
	}
	return ctx->deadline;
}

static void rx_boot1(struct ng_ctx *ctx, const uint8_t *p, size_t len, uint64_t now_ms)
{
	if (len < 2) {
		ctx->stats.rx_malformed++;
		return;
	}
	ctx->boot1_state = ng_get_u16(p);
	if (len >= 4)
		ctx->rom_code = ng_get_u16(p + 2);
	if (ctx->state != NG_ST_BOOT_STAGE1 || ctx->boot1_state != 0)
		return;
	ctx->attempt = 0;
	ctx->frag_idx = 1;
	set_state(ctx, NG_ST_BOOT_STAGE2, NG_FAIL_NONE);
	boot_io_check(ctx, send_fragment(ctx, now_ms));
}

static void rx_boot2(struct ng_ctx *ctx, const uint8_t *p, size_t len, uint64_t now_ms)
{
	if (len < 2) {
		ctx->stats.rx_malformed++;
		return;
	}
	if (ctx->state != NG_ST_BOOT_STAGE2 || ng_get_u16(p) != ctx->frag_idx)
		return;
	ctx->attempt = 0;
	if (ctx->frag_idx < ctx->image.n_frag) {
		ctx->frag_idx++;
		boot_io_check(ctx, send_fragment(ctx, now_ms));
		return;
	}
	ctx->deadline = now_ms + ALIVE_WAIT_MS;
	set_state(ctx, NG_ST_WAIT_ALIVE, NG_FAIL_NONE);
}

/* ------------------------------------------------------------------------- the plan */

/*
 * What the stock library sends in a cold start without almanac or time: no aided entries, the
 * "visible" list empty, every enabled satellite in the "unknown" list; the DSP's two search
 * engines walk that list. A kill mask of all ones resets the DSP's satellite state once.
 */
static void send_plan(struct ng_ctx *ctx, uint32_t tick)
{
	struct ng_plan_hdr hdr = {
		.dopp_halfwidth_hz = ctx->cfg.dopp_halfwidth_hz,
		.tow_z = NG_TOW_UNKNOWN,
	};
	struct ng_kill_mask all = { .all = 1 };
	struct ng_sv_id sv[32];
	uint8_t *tx = ctx->tx;
	size_t cap = sizeof(ctx->tx), n = 0;
	uint32_t next = tick + ctx->cfg.epoch_ms;
	unsigned int i;

	if (!ctx->cb.write)
		return;
	for (i = 0; i < 32; i++) {
		if (ctx->cfg.gps_prn_mask & (1u << i)) {
			sv[n].sv = (uint8_t)(i + 1);
			sv[n].sys = NG_SYS_GPS;
			n++;
		}
	}
	if (ng_send(ctx, tx, ng_build_next(tx, cap, next)) ||
	    ng_send(ctx, tx, ng_build_plan_hdr(tx, cap, &hdr)) ||
	    ng_send(ctx, tx, ng_build_sv_list(tx, cap, NG_LIST_VISIBLE, NULL, 0)) ||
	    ng_send(ctx, tx, ng_build_sv_list(tx, cap, NG_LIST_UNKNOWN, sv, n)))
		return;
	if (ctx->first_plan && ng_send(ctx, tx, ng_build_kill_mask(tx, cap, &all)))
		return;
	if (ng_send(ctx, tx, ng_build_mode(tx, cap, NG_MODE_DEFAULT, (uint16_t)ctx->cfg.epoch_ms,
					   0xffff, 0xffff)) ||
	    ng_send(ctx, tx, ng_build_epoch_end(tx, cap)) ||
	    ng_send(ctx, tx, ng_build_comd16(tx, cap, NG_COMD_EPOCH_DONE)))
		return;
	ctx->first_plan = 0;
	ctx->last_next = next;
	ctx->have_next = 1;
}

/* ------------------------------------------------------------------- epoch assembly */

static double wrap_week(double t)
{
	t = fmod(t, 604800.0);
	return t < 0 ? t + 604800.0 : t;
}

static void rx_meas(struct ng_ctx *ctx, const uint8_t *p, size_t len)
{
	struct ng_epoch *e = &ctx->cur;
	struct ng_meas *m;
	double code;

	if (len < NG_MEAS_LEN) {
		ctx->stats.rx_malformed++;
		e->dropped++;
		return;
	}
	if (e->n_meas >= NG_MAX_MEAS) {
		e->dropped++;
		return;
	}
	m = &e->meas[e->n_meas++];
	m->chan = p[0];
	m->svid = p[1];
	m->sys = p[2];
	m->cn0 = p[3];
	m->b4 = p[4];
	m->b5 = p[5];
	m->trk = p[6];
	m->status = ng_get_u16(p + 7);
	m->status2 = ng_get_u16(p + 9);
	m->b11 = p[11];
	m->code_lock = ng_get_u16(p + 12);
	m->freq_lock = ng_get_u16(p + 14);
	m->lock3 = ng_get_u16(p + 16);
	m->b18 = p[18];
	m->n_int = ng_get_u16(p + 19);
	m->units = get_s32w(p + 21);
	m->chips = get_s32w(p + 25);
	m->chip_frac = ng_get_u16(p + 29);
	m->doppler_q16 = get_s32w(p + 31);
	m->adr_int = get_s32w(p + 35);
	m->adr_frac = ng_get_u16(p + 39);
	m->lock4 = ng_get_u16(p + 41);
	m->w43 = ng_get_u16(p + 43);
	m->lock_conf = ng_get_u16(p + 45);
	m->w47 = get_s16(p + 47);
	m->w49 = ng_get_u16(p + 49);
	m->w51 = ng_get_u16(p + 51);
	m->w53 = ng_get_u16(p + 53);
	m->w55 = ng_get_u16(p + 55);

	m->doppler_hz = m->doppler_q16 / 65536.0;
	m->adr_cycles = m->adr_int + m->adr_frac / 65536.0;
	code = m->chips + m->chip_frac / 65536.0;
	switch (m->sys) {
	case NG_SYS_GPS:
	case NG_SYS_QZSS:
		m->tx_time_s = wrap_week(m->units * 1.5 + code / 1.023e6);
		break;
	case NG_SYS_GAL:
		m->tx_time_s = wrap_week(m->units + code / 1.023e6);
		break;
	case NG_SYS_GLO:
		/* GLONASS time of day; the offset to GPS time is the caller's business */
		m->tx_time_s = m->units + code / 0.511e6;
		break;
	case NG_SYS_BDS:
		m->tx_time_s = wrap_week(m->units + code / 2.046e6 + 14.0);
		break;
	default:
		m->tx_time_s = NAN;
		break;
	}
}

static void rx_subframe(struct ng_ctx *ctx, const uint8_t *p, size_t len)
{
	struct ng_epoch *e = &ctx->cur;
	struct ng_subframe *s;
	unsigned int i;

	if (len < 46) {
		ctx->stats.rx_malformed++;
		e->dropped++;
		return;
	}
	if (ctx->batch_slot >= NG_BATCH_SUBFRAMES || e->n_subframes >= NG_MAX_SUBFRAMES) {
		e->dropped++;
		return;
	}
	ctx->batch_slot++;
	s = &e->subframe[e->n_subframes++];
	s->bad_mask = ng_get_u16(p);
	s->svid = ng_get_u16(p + 2);
	s->sf_id = p[4];
	s->b5 = p[5];
	s->hdr_b0 = ctx->batch_b0;
	s->hdr_tick = ctx->batch_tick;
	for (i = 0; i < 10; i++)
		s->word[i] = ng_get_u32w(p + 6 + 4 * i);
	ctx->stats.subframes++;
}

static void rx_epoch_tag(struct ng_ctx *ctx, const uint8_t *payload, size_t len, uint64_t now_ms)
{
	struct ng_epoch *e = &ctx->cur;
	struct ng_epoch_tag *t = &e->tag;
	uint8_t p[47] = { 0 };
	uint32_t tick;

	if (len < 30) {
		ctx->stats.rx_malformed++;
		return;
	}
	if (len > sizeof(p))
		len = sizeof(p);
	memcpy(p, payload, len);

	tick = ng_get_u32w(p);
	t->len = (uint8_t)len;
	t->tick = tick;
	t->t2 = ng_get_u32w(p + 4);
	t->frac18 = (uint32_t)ng_get_u16(p + 8) << 2 | (p[44] & 3u);
	t->b10 = p[10];
	t->rtc_fail = p[11] >> 7;
	t->rtc_month = ng_get_u16(p + 12);
	t->rtc_day = ng_get_u16(p + 14);
	t->rtc_hour = ng_get_u16(p + 16);
	t->rtc_minute = ng_get_u16(p + 18);
	t->rtc_second = ng_get_u16(p + 20);
	t->rtc_subsec = ng_get_u16(p + 22);
	t->latch_tick = ng_get_u32w(p + 24);
	t->latch_frac = ng_get_u16(p + 28);
	t->w30 = ng_get_u16(p + 30);
	t->thermistor = (uint32_t)ng_get_u16(p + 36) << 16 | ng_get_u16(p + 38);
	t->tick_prev = ng_get_u32w(p + 40);

	e->seq = ctx->stats.epochs++;
	e->mono_ms = now_ms;
	if (ctx->have_tick) {
		e->tick_step = (int32_t)(tick - ctx->last_tick);
		if (tick < ctx->last_tick && ctx->last_tick < TICK_WRAP_GUARD) {
			e->flags |= NG_EPF_TICK_BACK;
			ctx->stats.tick_back++;
		}
	}
	if (ctx->have_next && tick != ctx->last_next) {
		e->flags |= NG_EPF_NEXT_MISMATCH;
		ctx->stats.next_mismatch++;
	}
	ctx->have_next = 0;
	ctx->last_tick = tick;
	ctx->have_tick = 1;

	/* the last RF status block stays valid across epochs, as in the stock library */
	ctx->done = *e;
	ctx->have_done = 1;
	e->flags = 0;
	e->tick_step = 0;
	e->n_meas = 0;
	e->n_subframes = 0;
	e->dropped = 0;
	memset(&e->hdr, 0, sizeof(e->hdr));
	ctx->batch_slot = 0;

	if (ctx->state == NG_ST_WAIT_ALIVE) {
		ctx->first_plan = 1;
		set_state(ctx, NG_ST_RUNNING, NG_FAIL_NONE);
	}
	if (ctx->cb.on_epoch)
		ctx->cb.on_epoch(ctx->cb.user, &ctx->done);
	if (ctx->state == NG_ST_RUNNING && !(ctx->cfg.flags & NG_CF_NO_PLAN))
		send_plan(ctx, tick);
}

static void dispatch(struct ng_ctx *ctx, uint16_t id, const uint8_t *p, size_t len,
		     uint64_t now_ms)
{
	struct ng_epoch *e = &ctx->cur;

	switch (id & 0xffu) {
	case NG_RX_BOOT1_ACK:
		rx_boot1(ctx, p, len, now_ms);
		break;
	case NG_RX_BOOT2_ACK:
		rx_boot2(ctx, p, len, now_ms);
		break;
	case NG_RX_EPOCH_HDR:
		if (len < 5) {
			ctx->stats.rx_malformed++;
			break;
		}
		/* a new header starts a new epoch: drop what an unfinished one left behind */
		e->n_meas = 0;
		e->flags |= NG_EPF_HDR;
		e->hdr.n_rec = p[0];
		e->hdr.tick = ng_get_u32w(p + 1);
		e->hdr.b5 = len > 5 ? p[5] : 0;
		e->hdr.b6 = len > 6 ? p[6] : 0;
		e->hdr.b7 = len > 7 ? p[7] : 0;
		break;
	case NG_RX_MEAS:
		rx_meas(ctx, p, len);
		break;
	case NG_RX_GPSNAV_HDR:
		if (len < 5) {
			ctx->stats.rx_malformed++;
			break;
		}
		ctx->batch_slot = 0;
		ctx->batch_b0 = p[0];
		ctx->batch_tick = ng_get_u32w(p + 1);
		break;
	case NG_RX_GPSNAV:
		rx_subframe(ctx, p, len);
		break;
	case NG_RX_RF_STATUS:
		e->rf_status_len = (uint8_t)(len < NG_RF_STATUS_MAX ? len : NG_RF_STATUS_MAX);
		memcpy(e->rf_status, p, e->rf_status_len);
		e->flags |= NG_EPF_RF_STATUS;
		break;
	case NG_RX_EPOCH_TAG:
		rx_epoch_tag(ctx, p, len, now_ms);
		break;
	default:
		/* counted in rx_by_type and handed to on_frame; nothing else to do yet */
		break;
	}
}

int ng_input(struct ng_ctx *ctx, const uint8_t *buf, size_t len, uint64_t now_ms)
{
	struct ng_frame f;
	size_t used;

	if (!ctx || (len && !buf))
		return -NG_E_INVAL;
	while (len) {
		int got = ng_decoder_feed(&ctx->dec, buf, len, &used, &f);

		buf += used;
		len -= used;
		if (!got)
			continue;
		if (ctx->cb.on_capture)
			ctx->cb.on_capture(ctx->cb.user, &f, NULL, 0);
		if (f.status != NG_FRAME_OK)
			continue;
		if ((f.id & 0xff00u) != NG_ID_BASE) {
			ctx->stats.rx_foreign++;
			continue;
		}
		/* the payload sits in our own decoder buffer: unscramble it in place */
		if (!ng_id_is_plain(f.id))
			ng_deobf(ctx->dec.buf + 4, f.len);
		ctx->stats.rx_by_type[f.id & 0xffu]++;
		if (ctx->cb.on_frame)
			ctx->cb.on_frame(ctx->cb.user, f.id, f.payload, f.len);
		dispatch(ctx, f.id, f.payload, f.len, now_ms);
	}
	return 0;
}

const struct ng_epoch *ng_last_epoch(const struct ng_ctx *ctx)
{
	return ctx && ctx->have_done ? &ctx->done : NULL;
}
