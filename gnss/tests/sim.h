/* SPDX-License-Identifier: BSD-2-Clause */
/* Test helpers: a context whose sent frames are recorded, and frames as the DSP would send them. */
#ifndef NIKEL_GNSS_TEST_SIM_H
#define NIKEL_GNSS_TEST_SIM_H

#include "test.h"

#define SIM_MAX_TX	512
#define SIM_MAX_LEN	64	/* longer frames are kept by length and first bytes only */

struct sim {
	struct ng_ctx ctx;
	unsigned int n_tx;
	struct {
		uint16_t len;
		uint8_t data[SIM_MAX_LEN];
		uint8_t type;
		uint16_t plen;		/* payload length */
		uint8_t first[4];	/* first payload bytes */
	} tx[SIM_MAX_TX];
	int fail_writes;
	unsigned int n_epochs;
	struct ng_epoch last;
	enum ng_state states[32];
	unsigned int n_states;
};

static inline int sim_write(void *user, const uint8_t *frame, size_t len)
{
	static struct ng_decoder d;
	struct sim *s = user;
	struct ng_frame f;
	size_t used;

	if (s->fail_writes)
		return -1;
	/* everything the library sends must be one well-formed frame */
	ng_decoder_init(&d);
	CHECK(ng_decoder_feed(&d, frame, len, &used, &f) == 1 && used == len);
	CHECK(f.status == NG_FRAME_OK && (f.id & 0xff00) == NG_ID_BASE);
	if (s->n_tx < SIM_MAX_TX) {
		s->tx[s->n_tx].len = (uint16_t)len;
		memcpy(s->tx[s->n_tx].data, frame, len < SIM_MAX_LEN ? len : SIM_MAX_LEN);
		s->tx[s->n_tx].type = (uint8_t)f.id;
		s->tx[s->n_tx].plen = (uint16_t)f.len;
		memset(s->tx[s->n_tx].first, 0, 4);
		memcpy(s->tx[s->n_tx].first, f.payload, f.len < 4 ? f.len : 4);
	}
	s->n_tx++;
	return 0;
}

static inline void sim_epoch(void *user, const struct ng_epoch *ep)
{
	struct sim *s = user;

	s->n_epochs++;
	s->last = *ep;
}

static inline void sim_state(void *user, enum ng_state st, enum ng_fail why)
{
	struct sim *s = user;

	(void)why;
	if (s->n_states < 32)
		s->states[s->n_states++] = st;
}

static inline void sim_init(struct sim *s, const struct ng_config *cfg)
{
	struct ng_callbacks cb = {
		.user = s, .write = sim_write, .on_epoch = sim_epoch, .on_state = sim_state,
	};

	memset(s, 0, sizeof(*s));
	CHECK(ng_init(&s->ctx, cfg, &cb) == 0);
}

/* Deliver one message the way the DSP does: scrambled unless it is a boot reply, then framed. */
static inline void sim_rx(struct sim *s, uint8_t type, const uint8_t *payload, size_t len,
			  uint64_t now_ms)
{
	static uint8_t tmp[NG_MAX_PAYLOAD], wire[NG_MAX_FRAME];
	uint16_t id = (uint16_t)(NG_ID_BASE | type);
	size_t n;

	memcpy(tmp, payload, len);
	if (!ng_id_is_plain(id))
		ng_obf(tmp, len);
	n = ng_frame_encode(id, tmp, len, wire, sizeof(wire));
	CHECK(n != 0);
	CHECK(ng_input(&s->ctx, wire, n, now_ms) == 0);
}

static inline void sim_put32w(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 16);
	p[1] = (uint8_t)(v >> 24);
	p[2] = (uint8_t)v;
	p[3] = (uint8_t)(v >> 8);
}

/* An epoch tag as the stock firmware sends it: 44 bytes. */
static inline void sim_tag(struct sim *s, uint32_t tick, uint64_t now_ms)
{
	uint8_t p[44] = { 0 };

	sim_put32w(p, tick);
	sim_put32w(p + 24, tick - 10);
	sim_put32w(p + 40, tick - 1000);
	sim_rx(s, NG_RX_EPOCH_TAG, p, sizeof(p), now_ms);
}

#endif
