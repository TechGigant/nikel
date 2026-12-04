/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef NIKEL_GNSS_TEST_H
#define NIKEL_GNSS_TEST_H

#include <stdio.h>
#include <string.h>

#include "nikel_gnss.h"

static int test_failures;

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #cond); \
		test_failures++; \
	} \
} while (0)

static inline int hex_eq(const uint8_t *p, size_t n, const char *hex)
{
	static const char digits[] = "0123456789abcdef";
	size_t i;

	if (strlen(hex) != 2 * n)
		return 0;
	for (i = 0; i < n; i++)
		if (hex[2 * i] != digits[p[i] >> 4] || hex[2 * i + 1] != digits[p[i] & 15])
			return 0;
	return 1;
}

#define CHECK_HEX(p, n, hex) do { \
	if (!hex_eq(p, n, hex)) { \
		size_t i_; \
		fprintf(stderr, "%s:%d: FAILED: bytes differ\n  got  ", __FILE__, __LINE__); \
		for (i_ = 0; i_ < (size_t)(n); i_++) \
			fprintf(stderr, "%02x", (p)[i_]); \
		fprintf(stderr, "\n  want %s\n", hex); \
		test_failures++; \
	} \
} while (0)

/* small deterministic generator, so that a failure can be repeated */
static inline uint32_t test_rand(uint32_t *s)
{
	*s = *s * 1664525u + 1013904223u;
	return *s >> 8;
}

static inline int test_done(const char *name)
{
	if (test_failures) {
		fprintf(stderr, "%s: %d check(s) FAILED\n", name, test_failures);
		return 1;
	}
	printf("%s: ok\n", name);
	return 0;
}

#endif
