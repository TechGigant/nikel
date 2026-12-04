/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Matcher for small fingerprint images: masked normalised cross-correlation (Padfield, "Masked
 * object registration in the Fourier domain", IEEE TIP 2012) over translations and a small range
 * of rotations. The sensors are too small for minutiae. Our own implementation; parameters from
 * our measurements on the GF3208.
 *
 * Variant of android/hal/core/nfp_match.h with the image size made a
 * run-time parameter: one geometry per process, set once before
 * the first reference or probe is made. With 108 x 88 it computes exactly what the original does.
 */
#ifndef NFP_MATCH_H
#define NFP_MATCH_H

#include <stdint.h>

/* largest image any backend delivers (landscape: width >= height) */
#define NFP_MAX_W 112
#define NFP_MAX_H 88
#define NFP_MAX_PIXELS (NFP_MAX_W * NFP_MAX_H)

/*
 * Image geometry of the fitted sensor, w x h pixels, @crop pixels left out on every side.
 * 0, or -EINVAL for a size outside the limits, or -EBUSY if a different geometry is already set.
 */
int nfp_match_setup(int w, int h, int crop);

struct nfp_ref;		/* an enrolled touch, ready for comparison */
struct nfp_probe;	/* the touch to be identified */

/* @diff: background minus frame, w * h values of the geometry set (ridges either sign) */
struct nfp_ref *nfp_ref_new(const int16_t *diff);
void nfp_ref_free(struct nfp_ref *r);
struct nfp_probe *nfp_probe_new(const int16_t *diff);
void nfp_probe_free(struct nfp_probe *p);

/* share of the image with usable finger contact, 0..1 */
float nfp_probe_coverage(const struct nfp_probe *p);

/* best correlation (0..1) against one reference, all rotations in 2-degree steps */
float nfp_score_full(struct nfp_probe *p, const struct nfp_ref *r);

/*
 * Best correlation against @n references: coarse rotation steps over all of them, fine steps
 * around the best few. Uses up to @threads threads. Stops early once a score reaches @stop
 * (pass 2.0 to search everything). @best gets the index of the best reference.
 */
float nfp_search(struct nfp_probe *p, struct nfp_ref *const *refs, int n, float stop,
		 int threads, int *best);

#endif
