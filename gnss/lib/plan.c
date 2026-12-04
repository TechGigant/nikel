// SPDX-License-Identifier: BSD-2-Clause
/*
 * Builders for the frames the host sends every epoch.
 */
#include "nikel_gnss.h"

static uint8_t *put16(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	return p + 2;
}

static uint8_t *put32w(uint8_t *p, uint32_t v)
{
	return put16(put16(p, v >> 16), v);
}

uint16_t ng_full_code(uint8_t sys)
{
	switch (sys) {
	case NG_SYS_GLO:
		return 0x100;
	case NG_SYS_BDS:
		return 0x3ff;
	case NG_SYS_GAL:
		return 0x7fe;
	}
	return 0x200;
}

size_t ng_build_next(uint8_t *out, size_t cap, uint32_t tick)
{
	uint8_t p[4];

	put32w(p, tick);
	return ng_frame_encode(NG_ID_BASE | NG_TX_NEXT, p, sizeof(p), out, cap);
}

size_t ng_build_plan_hdr(uint8_t *out, size_t cap, const struct ng_plan_hdr *h)
{
	uint8_t p[17], *q = p;

	q = put16(q, (uint16_t)h->dopp_common_hz);
	q = put16(q, 0);
	q = put16(q, h->dopp_halfwidth_hz);
	q = put32w(q, h->tick_ref);
	*q++ = h->n_entries;
	q = put32w(q, h->tow_z);
	put16(q, (uint16_t)h->code_corr_chips);
	return ng_frame_encode(NG_ID_BASE | NG_TX_PLAN_HDR, p, sizeof(p), out, cap);
}

size_t ng_build_plan_entry(uint8_t *out, size_t cap, const struct ng_plan_entry *e)
{
	uint8_t p[20], *q = p;

	*q++ = e->sv;
	*q++ = e->sys;
	q = put32w(q, e->units);
	q = put32w(q, e->chips);
	q = put16(q, (uint16_t)e->dopp_hz);
	q = put16(q, e->dopp_halfwidth_hz);
	q = put16(q, e->code_halfwidth);
	*q++ = e->aid;
	*q++ = e->level;
	put16(q, e->flags);
	return ng_frame_encode(NG_ID_BASE | NG_TX_PLAN_ENTRY, p, sizeof(p), out, cap);
}

size_t ng_build_sv_list(uint8_t *out, size_t cap, uint8_t list, const struct ng_sv_id *sv,
			size_t n)
{
	uint8_t p[2 + 2 * NG_LIST_MAX];
	size_t i;

	if (n > NG_LIST_MAX || (n && !sv))
		return 0;
	p[0] = list;
	p[1] = (uint8_t)n;
	for (i = 0; i < n; i++) {
		p[2 + 2 * i] = sv[i].sv;
		p[3 + 2 * i] = sv[i].sys;
	}
	return ng_frame_encode(NG_ID_BASE | NG_TX_SV_LIST, p, 2 + 2 * n, out, cap);
}

size_t ng_build_kill_mask(uint8_t *out, size_t cap, const struct ng_kill_mask *m)
{
	uint8_t p[28], *q = p;
	size_t i;

	if (m->all) {
		for (i = 0; i < sizeof(p); i++)
			p[i] = 0xff;
	} else {
		q = put32w(q, m->gps);
		q = put32w(q, m->gal_hi);
		q = put32w(q, m->gal);
		q = put32w(q, m->qzss);
		q = put16(put16(q, 0), 0);
		q = put16(q, m->glo);
		q = put16(q, m->bds_hi);
		put32w(q, m->bds);
	}
	return ng_frame_encode(NG_ID_BASE | NG_TX_KILL_MASK, p, sizeof(p), out, cap);
}

size_t ng_build_mode(uint8_t *out, size_t cap, uint16_t mode, uint16_t interval_ms, uint16_t w3,
		     uint16_t w4)
{
	uint8_t p[10], *q = p;

	q = put16(q, 6);
	q = put16(q, mode);
	q = put16(q, interval_ms);
	q = put16(q, w3);
	put16(q, w4);
	return ng_frame_encode(NG_ID_BASE | NG_TX_CTRL8, p, sizeof(p), out, cap);
}

size_t ng_build_epoch_end(uint8_t *out, size_t cap)
{
	return ng_frame_encode(NG_ID_BASE | NG_TX_EPOCH_END, NULL, 0, out, cap);
}

size_t ng_build_comd16(uint8_t *out, size_t cap, uint16_t id)
{
	uint8_t p[2];

	put16(p, id);
	return ng_frame_encode(NG_ID_BASE | NG_TX_COMD, p, sizeof(p), out, cap);
}

size_t ng_build_comd(uint8_t *out, size_t cap, uint8_t id, const uint32_t *args, size_t n)
{
	uint8_t p[13], *q = p;
	size_t i;

	if (n > 3 || (n && !args))
		return 0;
	*q++ = id;
	for (i = 0; i < n; i++)
		q = put32w(q, args[i]);
	return ng_frame_encode(NG_ID_BASE | NG_TX_COMD, p, 1 + 4 * n, out, cap);
}
