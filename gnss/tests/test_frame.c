// SPDX-License-Identifier: BSD-2-Clause
/* Framing, escaping, checksums, resynchronisation, payload scrambling. */
#include <stdlib.h>

#include "test.h"

static struct ng_decoder dec;
static uint8_t wire[NG_MAX_FRAME + 16], pay[NG_MAX_PAYLOAD + 1];

/* Feed n bytes in pieces of `piece`; returns the number of frames, the last one in *last. */
static unsigned int feed(const uint8_t *p, size_t n, size_t piece, struct ng_frame *last)
{
	unsigned int frames = 0;
	size_t used;

	while (n) {
		size_t c = piece < n ? piece : n;

		while (c) {
			if (ng_decoder_feed(&dec, p, c, &used, last))
				frames++;
			p += used;
			n -= used;
			c -= used;
		}
	}
	return frames;
}

static void test_vectors(void)
{
	static const uint8_t comd4[] = { 0x04, 0x00 };
	static const uint8_t esc[] = { 0xaa, 0xde, 1, 2, 0xaa };
	static const uint8_t ack[] = { 0x05, 0x00 };
	struct ng_frame f;
	size_t n, used;

	/* COMD 4 */
	n = ng_frame_encode(0xfe05, comd4, 2, wire, sizeof(wire));
	CHECK_HEX(wire, n, "aaf0060005fe04000d01aa0f");
	/* an empty payload: the end-of-epoch marker */
	n = ng_frame_encode(0xfe1c, NULL, 0, wire, sizeof(wire));
	CHECK_HEX(wire, n, "aaf004001cfe1e01aa0f");

	/* junk, a frame full of escapes, a second frame right behind it */
	ng_decoder_init(&dec);
	wire[0] = 0x00;
	wire[1] = 0x13;
	n = 2 + ng_frame_encode(0xfe31, esc, sizeof(esc), wire + 2, sizeof(wire) - 2);
	CHECK(n == 2 + 2 + 4 + 5 + 3 + 2 + 2);	/* three payload bytes take two each */
	n += ng_frame_encode(0xfe32, ack, sizeof(ack), wire + n, sizeof(wire) - n);
	CHECK(ng_decoder_feed(&dec, wire, n, &used, &f) == 1);
	CHECK(f.status == NG_FRAME_OK && f.id == 0xfe31 && f.len == 5 && f.len_hi == 0);
	CHECK(!memcmp(f.payload, esc, 5));
	CHECK(ng_decoder_feed(&dec, wire + used, n - used, &used, &f) == 1);
	CHECK(f.status == NG_FRAME_OK && f.id == 0xfe32 && f.len == 2);
	CHECK(!memcmp(f.payload, ack, 2));
	CHECK(dec.stats.ok == 2);
}

static void test_round_trips(void)
{
	uint32_t seed = 1;
	struct ng_frame f;
	size_t len, n, i;

	for (len = 0; len <= 600; len++) {
		uint16_t id = (uint16_t)(0xfe00 | (test_rand(&seed) & 0xff));

		for (i = 0; i < len; i++) {
			uint32_t r = test_rand(&seed);

			/* a third of the bytes need escaping */
			pay[i] = r % 3 ? (uint8_t)r : (r & 0x100 ? 0xaa : 0xde);
		}
		n = ng_frame_encode(id, pay, len, wire, sizeof(wire));
		CHECK(n >= len + 10 && n <= NG_FRAME_SIZE(len));
		for (i = 2; i + 2 < n; i++)
			CHECK(wire[i] != 0xaa);
		ng_decoder_init(&dec);
		CHECK(feed(wire, n, 1 + len % 7, &f) == 1);
		CHECK(f.status == NG_FRAME_OK && f.id == id && f.len == len);
		CHECK(!memcmp(f.payload, pay, len));
	}

	/* the longest legal frame, every byte escaped; one byte more does not encode */
	memset(pay, 0xaa, sizeof(pay));
	n = ng_frame_encode(0xfe0c, pay, NG_MAX_PAYLOAD, wire, sizeof(wire));
	CHECK(n > 2 * NG_MAX_PAYLOAD && n <= NG_MAX_FRAME);
	ng_decoder_init(&dec);
	CHECK(feed(wire, n, 4096, &f) == 1);
	CHECK(f.status == NG_FRAME_OK && f.len == NG_MAX_PAYLOAD && f.payload[4090] == 0xaa);
	CHECK(ng_frame_encode(0xfe0c, pay, NG_MAX_PAYLOAD + 1, wire, sizeof(wire)) == 0);
	CHECK(ng_frame_encode(0xfe0c, pay, 10, wire, NG_FRAME_SIZE(10) - 1) == 0);
}

static void test_damage(void)
{
	static const uint8_t p[] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	static const uint8_t runt[] = { 0xaa, 0xf0, 0x01, 0x02, 0xaa, 0x0f };
	static const uint8_t stray_end[] = { 0xaa, 0x0f, 0xaa, 0x0f };
	static const uint8_t bad_esc[] = { 0xaa, 0xf0, 0x06, 0x00, 0xde, 0x55, 0x01, 0xaa, 0x0f };
	static const uint8_t bad_sync[] = { 0xaa, 0xf0, 0x06, 0x00, 0xaa, 0x55, 0x01, 0xaa, 0x0f };
	/* LEN says 2 payload bytes, 3 are there */
	static const uint8_t bad_len[] = {
		0xaa, 0xf0, 0x06, 0x00, 0x05, 0xfe, 0x04, 0x00, 0x00, 0x0d, 0x01, 0xaa, 0x0f,
	};
	/* LEN below the 4 bytes it always counts */
	static const uint8_t tiny_len[] = {
		0xaa, 0xf0, 0x03, 0x00, 0x05, 0xfe, 0x06, 0x01, 0xaa, 0x0f,
	};
	static uint8_t big[6000];
	struct ng_frame f;
	size_t n, i;

	n = ng_frame_encode(0xfe29, p, sizeof(p), wire, sizeof(wire));

	/* every single corrupted byte between the sync pairs is caught, never accepted as good */
	for (i = 2; i + 2 < n; i++) {
		unsigned int got;

		wire[i] ^= 0x01;
		ng_decoder_init(&dec);
		got = feed(wire, n, n, &f);
		CHECK(got == 0 || f.status != NG_FRAME_OK);
		wire[i] ^= 0x01;
	}
	ng_decoder_init(&dec);
	wire[8] ^= 0x40;
	CHECK(feed(wire, n, n, &f) == 1 && f.status == NG_FRAME_BAD_SUM && f.id == 0xfe29);
	CHECK(f.len == sizeof(p) && dec.stats.bad_sum == 1 && dec.stats.ok == 0);
	wire[8] ^= 0x40;
	/* the decoder recovers at once */
	CHECK(feed(wire, n, 3, &f) == 1 && f.status == NG_FRAME_OK);

	ng_decoder_init(&dec);
	CHECK(feed(bad_len, sizeof(bad_len), 2, &f) == 1 && f.status == NG_FRAME_BAD_LENGTH);
	CHECK(f.id == 0xfe05 && f.len == 9 && dec.stats.bad_length == 1);
	CHECK(feed(tiny_len, sizeof(tiny_len), 2, &f) == 1 && f.status == NG_FRAME_BAD_LENGTH);

	ng_decoder_init(&dec);
	CHECK(feed(runt, sizeof(runt), 1, &f) == 0 && dec.stats.runt == 1);
	CHECK(feed(stray_end, sizeof(stray_end), 1, &f) == 0);
	CHECK(feed(bad_esc, sizeof(bad_esc), 1, &f) == 0 && dec.stats.bad_escape == 1);
	CHECK(feed(bad_sync, sizeof(bad_sync), 1, &f) == 0 && dec.stats.bad_sync == 1);
	/* a frame is not delivered twice when its end mark repeats */
	CHECK(feed(wire, n, n, &f) == 1);
	CHECK(feed(stray_end, sizeof(stray_end), 4, &f) == 0);

	/* a start inside a frame restarts it */
	ng_decoder_init(&dec);
	CHECK(feed(runt, 4, 4, &f) == 0);
	CHECK(feed(wire, n, n, &f) == 1 && f.status == NG_FRAME_OK && f.len == sizeof(p));

	/* longer than any frame: dropped, counted, and the next frame is fine */
	big[0] = 0xaa;
	big[1] = 0xf0;
	memset(big + 2, 0x11, sizeof(big) - 4);
	big[sizeof(big) - 2] = 0xaa;
	big[sizeof(big) - 1] = 0x0f;
	ng_decoder_init(&dec);
	CHECK(feed(big, sizeof(big), 512, &f) == 0 && dec.stats.overrun == 1);
	CHECK(feed(wire, n, n, &f) == 1 && f.status == NG_FRAME_OK);
}

static void test_garbage(void)
{
	static uint8_t junk[4096];
	uint32_t seed = 7;
	struct ng_frame f;
	unsigned int round, good = 0;
	size_t i;

	ng_decoder_init(&dec);
	for (round = 0; round < 256; round++) {
		for (i = 0; i < sizeof(junk); i++) {
			uint32_t r = test_rand(&seed);

			/* plenty of sync and escape bytes to reach every state */
			junk[i] = r % 4 ? (uint8_t)r : "\xaa\xf0\x0f\xde\xdf\xe0"[(r >> 8) % 6];
		}
		good += feed(junk, sizeof(junk), 1 + round % 97, &f);
	}
	/* random bytes pass a 16-bit sum now and then; what matters is that nothing breaks */
	CHECK(dec.stats.ok + dec.stats.bad_sum + dec.stats.bad_length == good);
	CHECK(dec.n <= sizeof(dec.buf));
}

static void test_scrambling(void)
{
	/* start of the first epoch tag the phone sent: tick 11 */
	uint8_t tag[4] = { 0xca, 0xca, 0x92, 0xca };
	unsigned int b;
	uint8_t x;

	for (b = 0; b < 256; b++) {
		CHECK(ng_deobf_byte((uint8_t)b) ==
		      (uint8_t)((((b >> 3) | (b << 5)) & 0xff) ^ 0x59));
		CHECK(ng_obf_byte(ng_deobf_byte((uint8_t)b)) == b);
		x = (uint8_t)b;
		ng_obf(&x, 1);
		ng_deobf(&x, 1);
		CHECK(x == b);
	}
	ng_deobf(tag, sizeof(tag));
	CHECK(ng_get_u32w(tag) == 11);
	CHECK(ng_id_is_plain(0xfe31) && ng_id_is_plain(0xfe32) && ng_id_is_plain(0xfe33));
	CHECK(!ng_id_is_plain(0xfe2c) && !ng_id_is_plain(0xfe29) && !ng_id_is_plain(0xfe30));
}

int main(void)
{
	test_vectors();
	test_round_trips();
	test_damage();
	test_garbage();
	test_scrambling();
	return test_done("test_frame");
}
