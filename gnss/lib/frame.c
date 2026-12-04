// SPDX-License-Identifier: BSD-2-Clause
/*
 * Link framing and payload scrambling of the MT6797 GNSS DSP link.
 */
#include "nikel_gnss.h"

enum { ST_HUNT, ST_BODY, ST_AFTER_AA, ST_AFTER_DE };

void ng_decoder_init(struct ng_decoder *d)
{
	d->state = ST_HUNT;
	d->in_frame = 0;
	d->n = 0;
	d->stats = (struct ng_decoder_stats){ 0 };
}

static void put(struct ng_decoder *d, uint8_t b)
{
	if (d->n < sizeof(d->buf)) {
		d->buf[d->n++] = b;
		return;
	}
	d->stats.overrun++;
	d->in_frame = 0;
	d->state = ST_HUNT;
}

static int finish(struct ng_decoder *d, struct ng_frame *f)
{
	const uint8_t *b = d->buf;
	uint32_t n = d->n, sum = 0, i, pl;
	uint16_t lenw;

	d->in_frame = 0;
	d->n = 0;
	if (n < 6) {
		d->stats.runt++;
		return 0;
	}
	lenw = ng_get_u16(b);
	f->id = ng_get_u16(b + 2);
	f->len_hi = (uint8_t)(lenw >> 12);
	pl = lenw & 0xfffu;
	if (pl < 4 || n != pl + 2) {
		f->status = NG_FRAME_BAD_LENGTH;
		f->payload = b;
		f->len = n;
		d->stats.bad_length++;
		return 1;
	}
	pl -= 4;
	for (i = 0; i < pl + 4; i++)
		sum += b[i];
	f->payload = b + 4;
	f->len = pl;
	if ((sum & 0xffffu) == ng_get_u16(b + 4 + pl)) {
		f->status = NG_FRAME_OK;
		d->stats.ok++;
	} else {
		f->status = NG_FRAME_BAD_SUM;
		d->stats.bad_sum++;
	}
	return 1;
}

int ng_decoder_feed(struct ng_decoder *d, const uint8_t *data, size_t len, size_t *used,
		    struct ng_frame *f)
{
	size_t i;

	for (i = 0; i < len; i++) {
		uint8_t x = data[i];

		switch (d->state) {
		case ST_BODY:
			if (x == 0xaa)
				d->state = ST_AFTER_AA;
			else if (x == 0xde)
				d->state = ST_AFTER_DE;
			else
				put(d, x);
			break;
		case ST_AFTER_AA:
			if (x == 0xf0) {
				d->n = 0;
				d->in_frame = 1;
				d->state = ST_BODY;
			} else if (x == 0x0f) {
				d->state = ST_HUNT;
				if (d->in_frame && finish(d, f)) {
					*used = i + 1;
					return 1;
				}
			} else if (x != 0xaa) {
				if (d->in_frame)
					d->stats.bad_sync++;
				d->in_frame = 0;
				d->state = ST_HUNT;
			}
			break;
		case ST_AFTER_DE:
			if (x == 0xdf || x == 0xe0) {
				d->state = ST_BODY;
				put(d, x == 0xdf ? 0xaa : 0xde);
			} else if (x == 0xaa) {
				d->state = ST_AFTER_AA;
			} else {
				d->stats.bad_escape++;
				d->in_frame = 0;
				d->state = ST_HUNT;
			}
			break;
		default:
			if (x == 0xaa)
				d->state = ST_AFTER_AA;
			break;
		}
	}
	*used = len;
	return 0;
}

static size_t esc(uint8_t *out, size_t o, uint8_t b)
{
	if (b == 0xaa || b == 0xde) {
		out[o++] = 0xde;
		out[o++] = b == 0xaa ? 0xdf : 0xe0;
	} else {
		out[o++] = b;
	}
	return o;
}

size_t ng_frame_encode(uint16_t id, const uint8_t *payload, size_t len, uint8_t *out, size_t cap)
{
	uint8_t hdr[4];
	uint32_t sum = 0;
	size_t o = 0, i;

	if (len > NG_MAX_PAYLOAD || cap < NG_FRAME_SIZE(len))
		return 0;
	hdr[0] = (uint8_t)(len + 4);
	hdr[1] = (uint8_t)((len + 4) >> 8);
	hdr[2] = (uint8_t)id;
	hdr[3] = (uint8_t)(id >> 8);
	out[o++] = 0xaa;
	out[o++] = 0xf0;
	for (i = 0; i < 4; i++) {
		sum += hdr[i];
		o = esc(out, o, hdr[i]);
	}
	for (i = 0; i < len; i++) {
		sum += payload[i];
		o = esc(out, o, payload[i]);
	}
	o = esc(out, o, (uint8_t)sum);
	o = esc(out, o, (uint8_t)(sum >> 8));
	out[o++] = 0xaa;
	out[o++] = 0x0f;
	return o;
}

void ng_deobf(uint8_t *p, size_t n)
{
	while (n--) {
		*p = ng_deobf_byte(*p);
		p++;
	}
}

void ng_obf(uint8_t *p, size_t n)
{
	while (n--) {
		*p = ng_obf_byte(*p);
		p++;
	}
}

int ng_id_is_plain(uint16_t id)
{
	switch (id & 0xffu) {
	case NG_RX_BOOT1_ACK:
	case NG_RX_BOOT2_ACK:
	case NG_RX_BOOT_ALT_ACK:
		return 1;
	}
	return 0;
}
