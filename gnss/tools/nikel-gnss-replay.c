// SPDX-License-Identifier: BSD-2-Clause
/*
 * nikel-gnss-replay - run a recording of the GNSS DSP link through libnikelgnss.
 *
 * Reads a frame-list capture (tools/common.h), turns every received frame back into wire bytes
 * and feeds them, in uneven pieces, through the library's streaming decoder; prints the same
 * lines as nikel-gnss-cli. Sent frames in the recording are only checked for valid framing.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"

static int verbose, quiet;

static void on_epoch(void *user, const struct ng_epoch *ep)
{
	(void)user;
	if (!quiet)
		print_epoch(stdout, ep, verbose);
}

static void usage(void)
{
	fprintf(stderr, "usage: nikel-gnss-replay [-v] [-q] CAPTURE\n"
		"  -v  also show the two search engines\n"
		"  -q  summary only\n");
}

int main(int argc, char **argv)
{
	static struct ng_ctx ctx;
	static struct ng_decoder txdec;
	static struct cap_line l;
	static uint8_t wire[NG_MAX_FRAME];
	struct ng_callbacks cb = { .on_epoch = on_epoch };
	struct ng_config cfg;
	struct ng_frame fr;
	const char *path = NULL;
	unsigned int tx_ok = 0, tx_bad = 0, marked_bad = 0, unreadable = 0, step = 0;
	size_t n, off, used;
	FILE *f;
	int i, r;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-v"))
			verbose = 1;
		else if (!strcmp(argv[i], "-q"))
			quiet = 1;
		else if (argv[i][0] == '-' || path)
			return usage(), 2;
		else
			path = argv[i];
	}
	if (!path)
		return usage(), 2;
	f = fopen(path, "r");
	if (!f) {
		perror(path);
		return 2;
	}

	ng_config_default(&cfg);
	cfg.flags |= NG_CF_NO_PLAN;
	if (ng_init(&ctx, &cfg, &cb) || ng_attach(&ctx))
		return 2;
	ng_decoder_init(&txdec);

	while ((r = cap_read(f, &l)) != 0) {
		if (r < 0) {
			unreadable++;
			continue;
		}
		if (l.is_tx) {
			for (off = 0; off < l.len; off += used) {
				if (!ng_decoder_feed(&txdec, l.data + off, l.len - off, &used, &fr))
					continue;
				if (fr.status == NG_FRAME_OK)
					tx_ok++;
				else
					tx_bad++;
			}
			continue;
		}
		if (l.status != NG_FRAME_OK) {
			marked_bad++;
			continue;
		}
		n = ng_frame_encode(l.id, l.data, l.len, wire, sizeof(wire));
		if (!n) {
			unreadable++;
			continue;
		}
		/* pieces of 1, 8, 15, .. bytes: frames straddle every kind of boundary */
		for (off = 0; off < n; off += used) {
			used = 1 + (step++ % 5) * 7;
			if (used > n - off)
				used = n - off;
			ng_input(&ctx, wire + off, used, (uint64_t)(l.t * 1000.0));
		}
	}
	fclose(f);

	print_stats(stdout, &ctx);
	printf("recording: %u sent frames well-formed, %u not; %u received frames marked bad, "
	       "%u unreadable lines\n", tx_ok, tx_bad + txdec.stats.runt + txdec.stats.overrun,
	       marked_bad, unreadable);
	return ctx.dec.stats.bad_sum || ctx.dec.stats.bad_length || ctx.dec.stats.runt ||
	       ctx.dec.stats.overrun || tx_bad || unreadable;
}
