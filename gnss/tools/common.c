// SPDX-License-Identifier: BSD-2-Clause
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"

static int hexval(int c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	c = tolower(c);
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return -1;
}

/* Hex digits up to the next blank; returns the byte count or -1. */
static long unhex(const char **sp, uint8_t *out, size_t cap)
{
	const char *s = *sp;
	size_t n = 0;

	while (*s && !isspace((unsigned char)*s)) {
		int hi = hexval((unsigned char)s[0]), lo;

		if (hi < 0 || n >= cap)
			return -1;
		lo = hexval((unsigned char)s[1]);
		if (lo < 0)
			return -1;
		out[n++] = (uint8_t)(hi << 4 | lo);
		s += 2;
	}
	*sp = s;
	return (long)n;
}

static const char *skip_blank(const char *s)
{
	while (*s == ' ' || *s == '\t')
		s++;
	return s;
}

static const char *const status_names[] = { "ok", "bad-sum", "bad-length" };

int cap_read(FILE *f, struct cap_line *l)
{
	static char *line;
	static size_t cap;
	const char *s;
	char *end;
	uint8_t idb[2];
	size_t i, n;
	long r;

	for (;;) {
		if (getline(&line, &cap, f) < 0)
			return 0;
		s = skip_blank(line);
		if (*s && *s != '\n' && *s != '\r' && *s != '#')
			break;
	}
	l->t = strtod(s, &end);
	if (end == s)
		return -1;
	s = skip_blank(end);
	for (n = 0; s[n] && !isspace((unsigned char)s[n]); n++)
		;
	l->is_tx = n == 2 && !memcmp(s, "tx", 2);
	if (l->is_tx) {
		s = skip_blank(s + n);
		r = unhex(&s, l->data, sizeof(l->data));
		if (r < 0)
			return -1;
		l->len = (size_t)r;
		return 1;
	}
	for (i = 0; i < 3; i++)
		if (strlen(status_names[i]) == n && !memcmp(s, status_names[i], n))
			break;
	if (i == 3)
		return -1;
	l->status = (enum ng_frame_status)i;
	s = skip_blank(s + n);
	if (unhex(&s, idb, sizeof(idb)) != 2)
		return -1;
	l->id = (uint16_t)(idb[0] << 8 | idb[1]);
	s = skip_blank(s);
	r = unhex(&s, l->data, sizeof(l->data));
	if (r < 0)
		return -1;
	l->len = (size_t)r;
	return 1;
}

static void put_hex(FILE *f, const uint8_t *p, size_t n)
{
	static const char digits[] = "0123456789abcdef";
	size_t i;

	for (i = 0; i < n; i++) {
		putc(digits[p[i] >> 4], f);
		putc(digits[p[i] & 15], f);
	}
	putc('\n', f);
}

void cap_write_rx(FILE *f, double t, const struct ng_frame *fr)
{
	fprintf(f, "%.4f %s %04x ", t, status_names[fr->status], fr->id);
	put_hex(f, fr->payload, fr->len);
}

void cap_write_tx(FILE *f, double t, const uint8_t *frame, size_t len)
{
	fprintf(f, "%.4f tx ", t);
	put_hex(f, frame, len);
}

char sys_letter(uint8_t sys)
{
	switch (sys) {
	case NG_SYS_GPS:
		return 'G';
	case NG_SYS_SBAS:
		return 'S';
	case NG_SYS_GAL:
		return 'E';
	case NG_SYS_QZSS:
		return 'J';
	case NG_SYS_GLO:
		return 'R';
	case NG_SYS_BDS:
		return 'C';
	}
	return '?';
}

void print_epoch(FILE *f, const struct ng_epoch *ep, int verbose)
{
	unsigned int i, shown = 0;

	fprintf(f, "tick %u", ep->tag.tick);
	if (ep->tick_step && ep->tick_step != 1000)
		fprintf(f, " (step %d)", ep->tick_step);
	if (ep->flags & NG_EPF_TICK_BACK)
		fprintf(f, " (DSP restarted)");
	for (i = 0; i < ep->n_meas; i++) {
		const struct ng_meas *m = &ep->meas[i];

		if (ng_meas_is_search(m)) {
			if (verbose)
				fprintf(f, " | search%u %c%u", m->chan, sys_letter(m->sys),
					m->svid);
			continue;
		}
		fprintf(f, " | %c%u %u %02x %.0f", sys_letter(m->sys), m->svid, m->cn0, m->trk,
			m->doppler_hz);
		shown++;
	}
	if (!shown)
		fprintf(f, " | -");
	if (ep->dropped)
		fprintf(f, " | %u records dropped", ep->dropped);
	putc('\n', f);

	for (i = 0; i < ep->n_subframes; i++) {
		const struct ng_subframe *s = &ep->subframe[i];
		unsigned int k;

		fprintf(f, "subframe %c%u id %u tow %u bad %03x words",
			s->svid >= 193 ? 'J' : 'G', s->svid, s->sf_id, ng_subframe_tow(s),
			s->bad_mask);
		for (k = 0; k < 10; k++)
			fprintf(f, " %06x", ng_subframe_data(s, k));
		putc('\n', f);
	}
}

void print_stats(FILE *f, const struct ng_ctx *ctx)
{
	const struct ng_decoder_stats *d = &ctx->dec.stats;
	const struct ng_stats *s = &ctx->stats;
	unsigned int i;

	fprintf(f, "frames: %u good, %u bad checksum, %u bad length, %u runt, %u overrun, "
		"%u bad escape, %u bad sync\n", d->ok, d->bad_sum, d->bad_length, d->runt,
		d->overrun, d->bad_escape, d->bad_sync);
	fprintf(f, "by id:");
	for (i = 0; i < 256; i++)
		if (s->rx_by_type[i])
			fprintf(f, " fe%02x x%u", i, s->rx_by_type[i]);
	fprintf(f, "\nepochs %u, subframes %u, malformed %u, foreign %u, DSP restarts %u, "
		"NEXT not followed %u, sent %u (%u failed)\n", s->epochs, s->subframes,
		s->rx_malformed, s->rx_foreign, s->tick_back, s->next_mismatch, s->tx_frames,
		s->tx_errors);
}

int parse_prns(const char *s, uint32_t *mask)
{
	uint32_t m = 0;
	char *end;

	while (*s) {
		long lo = strtol(s, &end, 10), hi = lo;

		if (end == s)
			return -1;
		if (*end == '-') {
			s = end + 1;
			hi = strtol(s, &end, 10);
			if (end == s)
				return -1;
		}
		if (lo < 1 || hi > 32 || lo > hi)
			return -1;
		for (; lo <= hi; lo++)
			m |= 1u << (lo - 1);
		if (*end == ',')
			end++;
		else if (*end)
			return -1;
		s = end;
	}
	if (!m)
		return -1;
	*mask = m;
	return 0;
}
