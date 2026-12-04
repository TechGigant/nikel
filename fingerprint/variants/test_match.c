// SPDX-License-Identifier: Apache-2.0
/*
 * Synthetic check of the matcher: ridge patterns (a curved sinusoid "finger"), shifted, rotated
 * and noisy, compared with themselves and with other fingers. Built against the original
 * library (108 x 88 only) and against the parametrised copy; for 108 x 88 both must print the
 * same numbers. With W H CROP arguments (parametrised copy only) it runs at another size.
 *   test_match [W H CROP]
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "nfp_match.h"

static int W = 108, H = 88;

static double rnd(unsigned int *st)
{
	*st = *st * 1103515245u + 12345u;
	return ((*st >> 8) & 0xffff) / 65536.0;
}

/* a finger: ridge field of period ~9 px with a seed-dependent curvature, seen at (dx, dy, deg) */
static void finger(int16_t *d, int seed, double dx, double dy, double deg, unsigned int noise_seed)
{
	double t = deg * M_PI / 180, c = cos(t), s = sin(t);
	double a = 0.02 + 0.01 * (seed % 5), b = 0.6 + 0.37 * seed, k = 2 * M_PI / (8.5 + seed % 3);
	unsigned int st = noise_seed;
	int x, y;

	for (y = 0; y < H; y++)
		for (x = 0; x < W; x++) {
			double u = c * (x - W / 2.0) - s * (y - H / 2.0) + dx;
			double v = s * (x - W / 2.0) + c * (y - H / 2.0) + dy;
			double ph = k * (u * cos(b) + v * sin(b) + a * (u * u + v * v) / 10);
			double val = 120 * sin(ph) + 30 * (rnd(&st) - 0.5) * 2;

			/* an elliptic contact area, empty (only noise) outside */
			if ((u * u) / (0.36 * W * W) + (v * v) / (0.36 * H * H) > 1)
				val = 6 * (rnd(&st) - 0.5);
			d[y * W + x] = (int16_t)lrint(val + 200);
		}
}

int main(int argc, char **argv)
{
	static int16_t img[112 * 112];
	struct nfp_ref *refs[8];
	int f, i, best;

	if (argc == 4) {
#ifdef NFP_PARAM
		W = atoi(argv[1]);
		H = atoi(argv[2]);
		if (nfp_match_setup(W, H, atoi(argv[3]))) {
			fprintf(stderr, "bad geometry\n");
			return 1;
		}
#else
		fprintf(stderr, "original library: 108 x 88 only\n");
		return 1;
#endif
	}
	/* two fingers, four references each */
	for (f = 0; f < 2; f++)
		for (i = 0; i < 4; i++) {
			finger(img, f, 3.0 * i - 4, 2.0 * i - 3, 3.0 * i - 4, 100 * f + i);
			refs[4 * f + i] = nfp_ref_new(img);
		}
	for (f = 0; f < 4; f++) {
		struct nfp_probe *p;
		float s, full;

		/* probes 0, 1: genuine (fingers 0, 1), new shift, rotation and noise; 2, 3: impostors */
		finger(img, f, 7.0 - 3 * f, -5.0 + 2 * f, 5.0 - 4 * f, 999 + f);
		p = nfp_probe_new(img);
		full = nfp_score_full(p, refs[f < 2 ? 4 * f : 0]);
		s = nfp_search(p, refs, 8, 2.0f, 2, &best);
		printf("probe %d (finger %d): coverage %.4f full %.6f search %.6f best ref %d\n",
		       f, f, nfp_probe_coverage(p), full, s, best);
		nfp_probe_free(p);
	}
	for (i = 0; i < 8; i++)
		nfp_ref_free(refs[i]);
	return 0;
}
