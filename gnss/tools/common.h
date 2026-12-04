/* SPDX-License-Identifier: BSD-2-Clause */
/* Shared by the nikel-gnss tools: frame-list capture files and the per-epoch output. */
#ifndef NIKEL_GNSS_TOOLS_COMMON_H
#define NIKEL_GNSS_TOOLS_COMMON_H

#include <stdio.h>

#include "nikel_gnss.h"

/*
 * Frame-list text format, one frame per line, the same as the Python tools write:
 *   <seconds> <status> <id hex> <payload hex>     received (payload as on the wire, scrambled)
 *   <seconds> tx <frame hex>                      sent (complete wire frame)
 * status is ok, bad-sum or bad-length.
 */
struct cap_line {
	double t;
	int is_tx;
	enum ng_frame_status status;	/* received frames */
	uint16_t id;
	size_t len;
	uint8_t data[NG_MAX_FRAME];	/* payload (received) or wire frame (sent) */
};

/* Returns 1 with *l filled, 0 at the end of the file, -1 for a line it cannot read. */
int cap_read(FILE *f, struct cap_line *l);
void cap_write_rx(FILE *f, double t, const struct ng_frame *fr);
void cap_write_tx(FILE *f, double t, const uint8_t *frame, size_t len);

char sys_letter(uint8_t sys);
/* One line per epoch, one more per subframe. verbose adds the search engines. */
void print_epoch(FILE *f, const struct ng_epoch *ep, int verbose);
void print_stats(FILE *f, const struct ng_ctx *ctx);
/* "1-32" or "1,5,7-9" -> bit n = PRN n+1. Returns 0, or -1 for anything outside 1..32. */
int parse_prns(const char *s, uint32_t *mask);

#endif
