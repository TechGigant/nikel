/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Matcher for the Goodix GF3208's 108x88 images: masked normalised cross-correlation (Padfield,
 * "Masked object registration in the Fourier domain", IEEE TIP 2012) over translations and a
 * small range of rotations. The sensor is too small for minutiae. Our own implementation;
 * parameters from our own measurements on the phone.
 */
#ifndef NFP_MATCH_H
#define NFP_MATCH_H

#include <stdint.h>

#define NFP_W 108
#define NFP_H 88
#define NFP_PIXELS (NFP_W * NFP_H)

struct nfp_ref;		/* an enrolled touch, ready for comparison */
struct nfp_probe;	/* the touch to be identified */

/* @diff: background minus frame, NFP_PIXELS values (ridges positive) */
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
