// SPDX-License-Identifier: Apache-2.0
/*
 * Test tool for the matcher on captures of fpcollect.py (FINGER.SESSION-NNN.i16; the session
 * "enrol" is a finger's reference set).
 *   nfp_tool score DIR [full]     per probe and finger: "probe finger score"; "full" = every
 *                                 rotation against every reference instead of the search
 *   nfp_tool bench DIR THREADS    time of preparing the references and of one search per probe
 *   nfp_tool capture DIR LABEL N  N touches from the sensor into DIR/LABEL-NNN.i16
 *   nfp_tool identify DIR [THRESHOLD]   live: every touch is searched in DIR's reference sets
 * The live modes take the device from NFP_DEV (default /dev/spidev0.0) and show the result on the
 * notification LED where there is one (green: go on / match, red: no match).
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <errno.h>
#include <unistd.h>

#include "nfp_match.h"
#include "nfp_sensor.h"

#define MAXF 8
#define MAXR 64

struct set {
	char finger[32];
	struct nfp_ref *refs[MAXR];
	int n;
};

static struct set sets[MAXF];
static int nsets;
static char *names[2048];
static int nnames;

static int cmp(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

static int load(const char *dir, const char *name, int16_t *diff)
{
	char path[512];
	FILE *f;
	size_t got;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	f = fopen(path, "rb");
	if (!f)
		return -1;
	got = fread(diff, 2, NFP_PIXELS, f);
	fclose(f);
	return got == NFP_PIXELS ? 0 : -1;
}

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void led(const char *colour, int on)
{
	char path[96];
	FILE *f;

	snprintf(path, sizeof(path), "/sys/class/leds/%s:indicator/brightness", colour);
	f = fopen(path, "w");
	if (f) {
		fputs(on ? "255" : "0", f);
		fclose(f);
	}
}

static struct nfp_sensor *sensor_open(void)
{
	const char *dev = getenv("NFP_DEV");
	struct nfp_sensor *s;
	int ret = nfp_sensor_open(&s, dev ? dev : "/dev/spidev0.0", 8000000);

	if (!ret)
		ret = nfp_sensor_calibrate(s);
	if (ret) {
		fprintf(stderr, "sensor: %s\n", strerror(-ret));
		exit(1);
	}
	return s;
}

static int capture_main(const char *dir, const char *label, int count)
{
	struct nfp_sensor *s = sensor_open();
	int16_t diff[NFP_PIXELS];
	char path[512];
	int n, ret;

	for (n = 0; n < count; n++) {
		FILE *f;

		led("green", 1);
		ret = nfp_sensor_touch(s, diff, 60000, NULL);
		led("green", 0);
		if (ret) {
			fprintf(stderr, "touch: %s\n", strerror(-ret));
			break;
		}
		snprintf(path, sizeof(path), "%s/%s-%03d.i16", dir, label, n);
		f = fopen(path, "wb");
		if (!f || fwrite(diff, 2, NFP_PIXELS, f) != NFP_PIXELS) {
			perror(path);
			return 1;
		}
		fclose(f);
		printf("%s\n", path);
		fflush(stdout);
		nfp_sensor_lift(s, 20000, NULL);
		usleep(250000);
	}
	nfp_sensor_close(s);
	return 0;
}

/* Does an event of the sensor reach the kernel? (the service must be stopped) */
static void irq_count(const char *when)
{
	char line[512];
	FILE *f = fopen("/proc/interrupts", "r");

	while (f && fgets(line, sizeof(line), f))
		if (strstr(line, "Fingerprint"))
			printf("%s: %.60s\n", when, line);
	if (f)
		fclose(f);
}

static int irqtest_main(void)
{
	struct nfp_sensor *s;
	int ret, pass;

	if ((ret = nfp_sensor_open(&s, "/dev/spidev0.0", 8000000))) {
		fprintf(stderr, "sensor: %s\n", strerror(-ret));
		return 1;
	}
	if ((ret = nfp_sensor_calibrate(s)))
		fprintf(stderr, "calibrate: %s\n", strerror(-ret));
	irq_count("start");
	for (pass = 0; pass < 2; pass++) {
		ret = pass ? nfp_sensor_arm_with(s, 0xff) : nfp_sensor_arm(s);
		printf("%s: %d\n", pass ? "armed with bases 0xff (should fire)" : "armed normally (should stay quiet)", ret);
		usleep(500000);
		irq_count("after 0.5 s");
		printf("status as if fired: 0x%04x\n", nfp_sensor_disarm(s, 1));
		irq_count("after acknowledge");
	}
	nfp_sensor_close(s);
	return 0;
}

int main(int argc, char **argv)
{
	int16_t diff[NFP_PIXELS];
	struct dirent *e;
	double t0, tsum = 0, tmax = 0;
	int i, s, full, bench, threads = 4, probes = 0;
	DIR *d;

	int identify;
	float threshold = 0.76f;

	if (argc == 2 && !strcmp(argv[1], "irqtest"))
		return irqtest_main();
	if (argc == 5 && !strcmp(argv[1], "capture"))
		return capture_main(argv[2], argv[3], atoi(argv[4]));
	if (argc < 3 || !(d = opendir(argv[2])))
		return 2;
	identify = !strcmp(argv[1], "identify");
	if (identify && argc > 3)
		threshold = atof(argv[3]);
	bench = !strcmp(argv[1], "bench");
	full = argc > 3 && !strcmp(argv[3], "full");
	if (bench && argc > 3)
		threads = atoi(argv[3]);
	while ((e = readdir(d)))
		if (strlen(e->d_name) > 4 && !strcmp(e->d_name + strlen(e->d_name) - 4, ".i16") && nnames < 2048)
			names[nnames++] = strdup(e->d_name);
	closedir(d);
	qsort(names, nnames, sizeof(names[0]), cmp);

	t0 = now();
	for (i = 0; i < nnames; i++) {
		char *dot = strchr(names[i], '.');

		if (!dot || strncmp(dot + 1, "enrol-", 6) || load(argv[2], names[i], diff))
			continue;
		for (s = 0; s < nsets; s++)
			if (strlen(sets[s].finger) == (size_t)(dot - names[i]) &&
			    !strncmp(sets[s].finger, names[i], dot - names[i]))
				break;
		if (s == nsets) {
			if (nsets == MAXF)
				continue;
			memcpy(sets[nsets++].finger, names[i], dot - names[i]);
		}
		if (sets[s].n < MAXR)
			sets[s].refs[sets[s].n++] = nfp_ref_new(diff);
	}
	if (bench) {
		int n = 0;

		for (s = 0; s < nsets; s++)
			n += sets[s].n;
		printf("%d references prepared in %.0f ms (%.1f ms each)\n", n, (now() - t0) * 1e3,
		       n ? (now() - t0) * 1e3 / n : 0);
	}
	if (identify) {
		struct nfp_sensor *sn = sensor_open();

		printf("%d fingers enrolled, threshold %.2f; touch the sensor (Ctrl-C to stop)\n", nsets, threshold);
		fflush(stdout);
		for (;;) {
			struct nfp_probe *p;
			float best = 0, v;
			int who = -1, ret;

			ret = nfp_sensor_touch(sn, diff, -1, NULL);
			if (ret) {
				fprintf(stderr, "touch: %s\n", strerror(-ret));
				return 1;
			}
			t0 = now();
			p = nfp_probe_new(diff);
			for (s = 0; s < nsets; s++) {
				v = nfp_search(p, sets[s].refs, sets[s].n, threshold, 2, NULL);
				if (v > best) {
					best = v;
					who = s;
				}
				if (best >= threshold)
					break;
			}
			nfp_probe_free(p);
			printf("%s  score %.3f (best: %s)  %.0f ms\n", best >= threshold ? "MATCH   " : "no match",
			       best, who >= 0 ? sets[who].finger : "-", (now() - t0) * 1e3);
			fflush(stdout);
			led(best >= threshold ? "green" : "red", 1);
			nfp_sensor_lift(sn, 20000, NULL);
			led("green", 0);
			led("red", 0);
		}
	}
	for (i = 0; i < nnames; i++) {
		char *dot = strchr(names[i], '.');
		struct nfp_probe *p;

		if (!dot || !strncmp(dot + 1, "enrol-", 6) || load(argv[2], names[i], diff))
			continue;
		if (bench && probes >= 30)
			break;
		t0 = now();
		p = nfp_probe_new(diff);
		for (s = 0; s < nsets; s++) {
			float best = 0, v;
			int r;

			if (full) {
				for (r = 0; r < sets[s].n; r++) {
					v = nfp_score_full(p, sets[s].refs[r]);
					if (v > best)
						best = v;
				}
			} else {
				best = nfp_search(p, sets[s].refs, sets[s].n, 2.0f, threads, NULL);
			}
			if (!bench)
				printf("%.*s %s %.4f %.3f\n", (int)(dot - names[i]), names[i], sets[s].finger,
				       best, nfp_probe_coverage(p));
		}
		nfp_probe_free(p);
		t0 = now() - t0;
		tsum += t0;
		if (t0 > tmax)
			tmax = t0;
		probes++;
	}
	if (bench && probes)
		printf("%d probes against %d fingers, %d threads: %.0f ms average, %.0f ms worst per probe\n",
		       probes, nsets, threads, tsum / probes * 1e3, tmax * 1e3);
	return 0;
}
