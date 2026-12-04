// SPDX-License-Identifier: Apache-2.0
/*
 * Variant of android/hal/core/nfp_match.c: the image geometry is set
 * at run time (nfp_match_setup); the arithmetic is unchanged, so 108 x 88 gives the same scores.
 */
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "pffft.h"
#include "nfp_match.h"

#define BOX	11
#define MAX_IPIX	(NFP_MAX_W * NFP_MAX_H)
#define MAX_HPIX	((NFP_MAX_W / 2) * (NFP_MAX_H / 2))

/*
 * Geometry. The input image is g_w x g_h; CROP pixels are left out on every side, leaving
 * IW x IH. Transform size: circular correlation of size NX x NY is exact for shifts up to NX - IW
 * in x and NY - IH in y; NX and NY are the smallest valid pffft sizes of at least 1.5 IW and
 * 1.5 IH, so every shift up to half the image is exact (108 x 88, crop 3: 160 x 128, as before).
 * The same at half resolution (2x2 means): a quarter of the work, good enough to rank the
 * references and to pick the rotation; the few best are then scored at full resolution.
 */
static int g_w, g_h, g_crop;
#define NFP_W	g_w
#define CROP	g_crop
static int IW, IH, IPIX, HW, HH;

struct grid {
	int w, h, nx, ny;
	float min_need;
	PFFFT_Setup *sx, *sy;
};

static struct grid full = { 0, 0, 0, 0, 200, NULL, NULL }, half = { 0, 0, 0, 0, 50, NULL, NULL };
#define NX	full.nx
#define NY	full.ny
#define NN	(NX * NY)
#define OVERLAP	0.5f			/* least overlap, share of the smaller contact area */
#define NROT	13			/* -12..12 degrees in steps of 2 */
#define ROT0	6			/* index of 0 degrees */
#define REFINE	4			/* references scored at full resolution */

static pthread_mutex_t setup_lock = PTHREAD_MUTEX_INITIALIZER;

static int fft_size(int pixels)
{
	return pffft_nearest_transform_size((3 * pixels + 1) / 2, PFFFT_COMPLEX, 1);
}

int nfp_match_setup(int w, int h, int crop)
{
	int ret = 0;

	if (w < 32 || h < 32 || w > NFP_MAX_W || h > NFP_MAX_H || crop < 0 || 2 * crop > h - 32)
		return -EINVAL;
	pthread_mutex_lock(&setup_lock);
	if (g_w) {
		ret = g_w == w && g_h == h && g_crop == crop ? 0 : -EBUSY;
		pthread_mutex_unlock(&setup_lock);
		return ret;
	}
	g_crop = crop;
	IW = w - 2 * crop;
	IH = h - 2 * crop;
	IPIX = IW * IH;
	HW = IW / 2;
	HH = IH / 2;
	full.w = IW;
	full.h = IH;
	full.nx = fft_size(IW);
	full.ny = fft_size(IH);
	half.w = HW;
	half.h = HH;
	half.nx = fft_size(HW);
	half.ny = fft_size(HH);
	full.sx = pffft_new_setup(full.nx, PFFFT_COMPLEX);
	full.sy = pffft_new_setup(full.ny, PFFFT_COMPLEX);
	half.sx = pffft_new_setup(half.nx, PFFFT_COMPLEX);
	half.sy = pffft_new_setup(half.ny, PFFFT_COMPLEX);
	g_h = h;
	g_w = w;		/* last: the geometry is in use from here on */
	pthread_mutex_unlock(&setup_lock);
	return 0;
}

/* the GF3208's geometry when nobody set one: the original library's behaviour */
static void setup_default(void)
{
	if (!g_w)
		nfp_match_setup(108, 88, 3);
}

struct spectra {
	float *f, *f2, *m;		/* forward transforms of image, image squared, mask */
	float area;
};

struct nfp_ref {
	struct spectra s, hs;		/* full and half resolution */
};

struct nfp_probe {
	float img[MAX_IPIX], mask[MAX_IPIX];
	float coverage;
	struct spectra rot[NROT], hrot[NROT];
	pthread_mutex_t lock[NROT];
};

/* Work memory of one thread: allocating it per comparison made the threads queue in malloc. */
struct scratch {
	float *a, *b, *c, *col, *work;
};

static void scratch_init(struct scratch *sc)
{
	sc->a = pffft_aligned_malloc(2 * NN * sizeof(float));
	sc->b = pffft_aligned_malloc(2 * NN * sizeof(float));
	sc->c = pffft_aligned_malloc(2 * NN * sizeof(float));
	sc->col = pffft_aligned_malloc(2 * NY * sizeof(float));
	sc->work = pffft_aligned_malloc(2 * NX * sizeof(float));
}

static void scratch_free(struct scratch *sc)
{
	pffft_aligned_free(sc->a);
	pffft_aligned_free(sc->b);
	pffft_aligned_free(sc->c);
	pffft_aligned_free(sc->col);
	pffft_aligned_free(sc->work);
}

/* In-place 2-D transform of ny rows of nx interleaved complex values; backward is unscaled. */
static void fft2(const struct grid *g, struct scratch *sc, float *d, pffft_direction_t dir)
{
	float *col = sc->col, *work = sc->work;
	int x, y, nx = g->nx, ny = g->ny;

	for (y = 0; y < ny; y++)
		pffft_transform_ordered(g->sx, d + 2 * nx * y, d + 2 * nx * y, work, dir);
	for (x = 0; x < nx; x++) {
		for (y = 0; y < ny; y++) {
			col[2 * y] = d[2 * (nx * y + x)];
			col[2 * y + 1] = d[2 * (nx * y + x) + 1];
		}
		pffft_transform_ordered(g->sy, col, col, work, dir);
		for (y = 0; y < ny; y++) {
			d[2 * (nx * y + x)] = col[2 * y];
			d[2 * (nx * y + x) + 1] = col[2 * y + 1];
		}
	}
}

static float *forward(const struct grid *g, struct scratch *sc, const float *img)
{
	float *d = pffft_aligned_malloc(2 * g->nx * g->ny * sizeof(float));
	int x, y;

	memset(d, 0, 2 * g->nx * g->ny * sizeof(float));
	for (y = 0; y < g->h; y++)
		for (x = 0; x < g->w; x++)
			d[2 * (g->nx * y + x)] = img[g->w * y + x];
	fft2(g, sc, d, PFFFT_FORWARD);
	return d;
}

static void spectra_make(const struct grid *g, struct spectra *s, const float *img, const float *mask)
{
	struct scratch sc;
	float sq[MAX_IPIX];
	int i;

	scratch_init(&sc);
	s->area = 0;
	for (i = 0; i < g->w * g->h; i++) {
		sq[i] = img[i] * img[i];
		s->area += mask[i];
	}
	s->f = forward(g, &sc, img);
	s->f2 = forward(g, &sc, sq);
	s->m = forward(g, &sc, mask);
	scratch_free(&sc);
}

/* 2x2 means; a half-resolution pixel is valid where all four are */
static void halve(const float *img, const float *mask, float *himg, float *hmask)
{
	int x, y;

	for (y = 0; y < HH; y++) {
		for (x = 0; x < HW; x++) {
			const float *p = img + 2 * y * IW + 2 * x, *m = mask + 2 * y * IW + 2 * x;
			int ok = m[0] > 0 && m[1] > 0 && m[IW] > 0 && m[IW + 1] > 0;

			hmask[y * HW + x] = ok;
			himg[y * HW + x] = ok ? (p[0] + p[1] + p[IW] + p[IW + 1]) / 4 : 0;
		}
	}
}

static void spectra_both(struct spectra *s, struct spectra *hs, const float *img, const float *mask)
{
	float himg[MAX_HPIX], hmask[MAX_HPIX];

	if (s)
		spectra_make(&full, s, img, mask);
	if (hs) {
		halve(img, mask, himg, hmask);
		spectra_make(&half, hs, himg, hmask);
	}
}

static void spectra_free(struct spectra *s)
{
	if (s->f) {
		pffft_aligned_free(s->f);
		pffft_aligned_free(s->f2);
		pffft_aligned_free(s->m);
	}
	s->f = NULL;
}

/* sums over BOX x BOX windows, clipped at the edges */
static void box(const double *a, double *out)
{
	static _Thread_local double integ[(NFP_MAX_H + 1) * (NFP_MAX_W + 1)];
	int x, y, p = BOX / 2;

	memset(integ, 0, (IH + 1) * (IW + 1) * sizeof(double));
	for (y = 0; y < IH; y++)
		for (x = 0; x < IW; x++)
			integ[(y + 1) * (IW + 1) + x + 1] = a[y * IW + x] + integ[y * (IW + 1) + x + 1] +
				integ[(y + 1) * (IW + 1) + x] - integ[y * (IW + 1) + x];
	for (y = 0; y < IH; y++) {
		int y0 = y - p < 0 ? 0 : y - p, y1 = y + p + 1 > IH ? IH : y + p + 1;

		for (x = 0; x < IW; x++) {
			int x0 = x - p < 0 ? 0 : x - p, x1 = x + p + 1 > IW ? IW : x + p + 1;

			out[y * IW + x] = integ[y1 * (IW + 1) + x1] - integ[y0 * (IW + 1) + x1] -
				integ[y1 * (IW + 1) + x0] + integ[y0 * (IW + 1) + x0];
		}
	}
}

static int cmp_double(const void *a, const void *b)
{
	double d = *(const double *)a - *(const double *)b;

	return d < 0 ? -1 : d > 0;
}

static double percentile90(const double *a)
{
	static _Thread_local double tmp[MAX_IPIX];
	double pos = 0.9 * (IPIX - 1);
	int i = (int)pos;

	memcpy(tmp, a, IPIX * sizeof(double));
	qsort(tmp, IPIX, sizeof(double), cmp_double);
	return tmp[i] + (tmp[i + 1 < IPIX ? i + 1 : i] - tmp[i]) * (pos - i);
}

/* difference frame -> locally normalised image and contact mask */
static void prep(const int16_t *diff, float *img, float *mask)
{
	static _Thread_local double a[MAX_IPIX], t[MAX_IPIX], cnt[MAX_IPIX], mean[MAX_IPIX], sd[MAX_IPIX], level[MAX_IPIX];
	double lp, sp;
	int i, x, y;

	for (y = 0; y < IH; y++)
		for (x = 0; x < IW; x++)
			a[y * IW + x] = diff[(y + CROP) * NFP_W + x + CROP];
	for (i = 0; i < IPIX; i++)
		t[i] = 1;
	box(t, cnt);
	box(a, mean);
	for (i = 0; i < IPIX; i++)
		t[i] = a[i] * a[i];
	box(t, sd);
	for (i = 0; i < IPIX; i++)
		t[i] = fabs(a[i]);
	box(t, level);
	for (i = 0; i < IPIX; i++) {
		double v;

		mean[i] /= cnt[i];
		v = sd[i] / cnt[i] - mean[i] * mean[i];
		sd[i] = v > 0 ? sqrt(v) : 0;
		level[i] /= cnt[i];
	}
	lp = percentile90(level);
	sp = percentile90(sd);
	for (i = 0; i < IPIX; i++) {
		/* contact: the finger changed the reading and there is ridge structure */
		int m = level[i] > 0.35 * lp && sd[i] > 0.25 * sp;

		mask[i] = m;
		img[i] = m ? (a[i] - mean[i]) / (sd[i] > 1e-6 ? sd[i] : 1e-6) : 0;
	}
}

static void rotate(const float *img, const float *mask, float deg, float *oimg, float *omask)
{
	double t = deg * M_PI / 180, c = cos(t), s = sin(t);
	double cy = (IH - 1) / 2.0, cx = (IW - 1) / 2.0;
	int x, y;

	for (y = 0; y < IH; y++) {
		for (x = 0; x < IW; x++) {
			double xs = c * (x - cx) + s * (y - cy) + cx;
			double ys = -s * (x - cx) + c * (y - cy) + cy;
			int x0 = (int)floor(xs), y0 = (int)floor(ys), i = y * IW + x;
			double fx = xs - x0, fy = ys - y0, m, v;
			const float *p;

			oimg[i] = omask[i] = 0;
			if (x0 < 0 || y0 < 0 || x0 >= IW - 1 || y0 >= IH - 1)
				continue;
			p = mask + y0 * IW + x0;
			m = (p[0] * (1 - fx) + p[1] * fx) * (1 - fy) + (p[IW] * (1 - fx) + p[IW + 1] * fx) * fy;
			if (m <= 0.99)
				continue;
			p = img + y0 * IW + x0;
			v = (p[0] * (1 - fx) + p[1] * fx) * (1 - fy) + (p[IW] * (1 - fx) + p[IW + 1] * fx) * fy;
			oimg[i] = v;
			omask[i] = 1;
		}
	}
}

struct nfp_ref *nfp_ref_new(const int16_t *diff)
{
	struct nfp_ref *r = calloc(1, sizeof(*r));
	float img[MAX_IPIX], mask[MAX_IPIX];

	setup_default();
	prep(diff, img, mask);
	spectra_both(&r->s, &r->hs, img, mask);
	return r;
}

void nfp_ref_free(struct nfp_ref *r)
{
	if (!r)
		return;
	spectra_free(&r->s);
	spectra_free(&r->hs);
	free(r);
}

struct nfp_probe *nfp_probe_new(const int16_t *diff)
{
	struct nfp_probe *p = calloc(1, sizeof(*p));
	int i;

	setup_default();
	for (i = 0; i < NROT; i++)
		pthread_mutex_init(&p->lock[i], NULL);
	prep(diff, p->img, p->mask);
	for (i = 0; i < IPIX; i++)
		p->coverage += p->mask[i];
	p->coverage /= IPIX;
	return p;
}

void nfp_probe_free(struct nfp_probe *p)
{
	int i;

	if (!p)
		return;
	for (i = 0; i < NROT; i++) {
		spectra_free(&p->rot[i]);
		spectra_free(&p->hrot[i]);
		pthread_mutex_destroy(&p->lock[i]);
	}
	free(p);
}

float nfp_probe_coverage(const struct nfp_probe *p)
{
	return p->coverage;
}

/* the probe at rotation index @k, at half or full resolution; made on first use */
static const struct spectra *probe_rot(struct nfp_probe *p, int k, int want_half)
{
	struct spectra *s = want_half ? &p->hrot[k] : &p->rot[k];

	pthread_mutex_lock(&p->lock[k]);
	if (!s->f) {
		float img[MAX_IPIX], mask[MAX_IPIX];
		const float *i = p->img, *m = p->mask;

		if (k != ROT0) {
			rotate(p->img, p->mask, (k - ROT0) * 2.0f, img, mask);
			i = img;
			m = mask;
		}
		spectra_both(want_half ? NULL : s, want_half ? s : NULL, i, m);
	}
	pthread_mutex_unlock(&p->lock[k]);
	return s;
}

/* out = a * conj(b) + i * (c * conj(d)): two real correlations in one complex transform */
static void combine(int n, float *out, const float *a, const float *b, const float *c, const float *d)
{
	int i;

	for (i = 0; i < 2 * n; i += 2) {
		float xr = a[i] * b[i] + a[i + 1] * b[i + 1], xi = a[i + 1] * b[i] - a[i] * b[i + 1];
		float yr = c[i] * d[i] + c[i + 1] * d[i + 1], yi = c[i + 1] * d[i] - c[i] * d[i + 1];

		out[i] = xr - yi;
		out[i + 1] = xi + yr;
	}
}

static float score_one(const struct grid *g, struct scratch *sc, const struct spectra *p,
		       const struct spectra *r)
{
	float need = OVERLAP * (p->area < r->area ? p->area : r->area), best = 0;
	float *a = sc->a, *b = sc->b, *c = sc->c;
	int x, y, nx = g->nx, ny = g->ny, nn = nx * ny, maxdx = nx - g->w, maxdy = ny - g->h;

	if (need < g->min_need)
		return 0;
	combine(nn, a, p->m, r->m, p->f, r->f);		/* overlap count; raw correlation */
	combine(nn, b, p->f, r->m, p->m, r->f);		/* sums of each image inside the overlap */
	combine(nn, c, p->f2, r->m, p->m, r->f2);	/* sums of squares */
	fft2(g, sc, a, PFFFT_BACKWARD);
	fft2(g, sc, b, PFFFT_BACKWARD);
	fft2(g, sc, c, PFFFT_BACKWARD);
	for (y = 0; y < ny; y++) {
		if (y > maxdy && y < ny - maxdy)
			continue;
		for (x = 0; x < nx; x++) {
			int i = 2 * (nx * y + x);
			float n, sp, sr, num, vp, vr, s;

			if (x > maxdx && x < nx - maxdx)
				continue;
			n = a[i] / nn;
			if (n < need)
				continue;
			sp = b[i] / nn;
			sr = b[i + 1] / nn;
			num = a[i + 1] / nn - sp * sr / n;
			vp = c[i] / nn - sp * sp / n;
			vr = c[i + 1] / nn - sr * sr / n;
			if (vp < 0.01f * n || vr < 0.01f * n)
				continue;
			s = num / sqrtf(vp * vr);
			if (s > best)
				best = s;
		}
	}
	return best;
}

float nfp_score_full(struct nfp_probe *p, const struct nfp_ref *r)
{
	struct scratch sc;
	float best = 0, s;
	int k;

	scratch_init(&sc);
	for (k = 0; k < NROT; k++) {
		s = score_one(&full, &sc, probe_rot(p, k, 0), &r->s);
		if (s > best)
			best = s;
	}
	scratch_free(&sc);
	return best;
}

struct job {
	struct nfp_probe *p;
	struct nfp_ref *const *refs;
	int n, next;
	float stop;
	float *score;		/* per reference: best half-resolution score */
	int *rot;		/* and its rotation index */
	int cand[REFINE];	/* second pass: the references scored at full resolution */
	float fine[REFINE];
	int ncand, fine_phase;
	int done;
	pthread_mutex_t lock;
};

static const int coarse[] = { ROT0, ROT0 - 3, ROT0 + 3, ROT0 - 6, ROT0 + 6 };	/* 0, -6, 6, -12, 12 */
static const int fine[] = { 0, -1, 1 };		/* around the coarse rotation: 0, -2, 2 degrees */

static void *worker(void *arg)
{
	struct job *j = arg;
	struct scratch sc;

	scratch_init(&sc);
	for (;;) {
		int limit = j->fine_phase ? j->ncand : j->n;
		float best = 0, s;
		int i, k, rot = ROT0;

		pthread_mutex_lock(&j->lock);
		i = j->done ? limit : j->next++;
		pthread_mutex_unlock(&j->lock);
		if (i >= limit)
			break;
		if (j->fine_phase) {
			int ref = j->cand[i];

			for (k = 0; k < 3; k++) {
				int r = j->rot[ref] + fine[k];

				if (r < 0 || r >= NROT)
					continue;
				s = score_one(&full, &sc, probe_rot(j->p, r, 0), &j->refs[ref]->s);
				if (s > best)
					best = s;
				if (best >= j->stop)
					break;
			}
			j->fine[i] = best;
			if (best >= j->stop) {
				pthread_mutex_lock(&j->lock);
				j->done = 1;
				pthread_mutex_unlock(&j->lock);
			}
		} else {
			for (k = 0; k < 5; k++) {
				s = score_one(&half, &sc, probe_rot(j->p, coarse[k], 1), &j->refs[i]->hs);
				if (s > best) {
					best = s;
					rot = coarse[k];
				}
			}
			j->score[i] = best;
			j->rot[i] = rot;
		}
	}
	scratch_free(&sc);
	return NULL;
}

static void run(struct job *j, int threads)
{
	pthread_t th[16];
	int t;

	j->next = 0;
	for (t = 1; t < threads; t++)
		pthread_create(&th[t], NULL, worker, j);
	worker(j);
	for (t = 1; t < threads; t++)
		pthread_join(th[t], NULL);
}

float nfp_search(struct nfp_probe *p, struct nfp_ref *const *refs, int n, float stop,
		 int threads, int *best_idx)
{
	struct job j = { .p = p, .refs = refs, .n = n, .stop = stop };
	float best = 0;
	char *taken;
	int i, k, bi = -1;

	if (n <= 0)
		return 0;
	j.score = calloc(n, sizeof(float));
	j.rot = calloc(n, sizeof(int));
	taken = calloc(n, 1);
	pthread_mutex_init(&j.lock, NULL);
	if (threads > 16)
		threads = 16;
	if (threads < 1)
		threads = 1;
	/* rank every reference at half resolution */
	run(&j, threads < n ? threads : n);
	/* the best few at full resolution: only these scores count */
	for (k = 0; k < REFINE && k < n; k++) {
		float top = 0;
		int ti = -1;

		for (i = 0; i < n; i++)
			if (!taken[i] && j.score[i] > top) {
				top = j.score[i];
				ti = i;
			}
		if (ti < 0)
			break;
		taken[ti] = 1;
		j.cand[j.ncand++] = ti;
	}
	j.fine_phase = 1;
	if (j.ncand)
		run(&j, threads < j.ncand ? threads : j.ncand);
	for (k = 0; k < j.ncand; k++)
		if (j.fine[k] > best) {
			best = j.fine[k];
			bi = j.cand[k];
		}
	pthread_mutex_destroy(&j.lock);
	free(taken);
	free(j.score);
	free(j.rot);
	if (best_idx)
		*best_idx = bi;
	return best;
}
