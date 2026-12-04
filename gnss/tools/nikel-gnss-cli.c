// SPDX-License-Identifier: BSD-2-Clause
/*
 * nikel-gnss-cli - boot the MT6797 GNSS DSP with open code and show what it tracks.
 *
 *   nikel-gnss-cli [options] FIRMWARE
 *
 * FIRMWARE is the DSP image the user extracted from their own copy of the vendor library with
 * tools/extract_dsp_fw.py. Opening /dev/stpgps powers the GNSS part of the
 * chip; closing it powers it down.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "common.h"

#define SETTLE_MS	300	/* let the chip power up before the first frame */
#define DRAIN_MS	200	/* keep reading after the stop command */
#define WRITE_RETRY_MS	2000

static struct app {
	struct ng_ctx ctx;
	int fd;
	FILE *dump;
	uint64_t t0;
	uint64_t end;		/* 0 until the firmware is up */
	unsigned int seconds;
	int verbose;
	int booted;
} app;

static volatile sig_atomic_t quit;

static void on_signal(int sig)
{
	(void)sig;
	quit = 1;
}

static uint64_t now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static double rel_s(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + ts.tv_nsec / 1e9 - app.t0 / 1000.0;
}

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void say(const char *fmt, ...)
{
	va_list ap;

	printf("%8.3f ", rel_s());
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	putchar('\n');
	fflush(stdout);
}

/* One frame per write(). The STP layer answers EAGAIN or ENOSPC while its window is full. */
static int dsp_write(void *user, const uint8_t *frame, size_t len)
{
	uint64_t give_up = now_ms() + WRITE_RETRY_MS;
	struct timespec nap = { 0, 3000000 };

	(void)user;
	while (len) {
		ssize_t n = write(app.fd, frame, len);

		if (n > 0) {
			frame += n;
			len -= (size_t)n;
			continue;
		}
		if (n < 0 && errno == EINTR && !quit)
			continue;
		if (n < 0 && errno != EAGAIN && errno != ENOSPC && errno != EINTR)
			return -1;
		if (now_ms() > give_up)
			return -1;
		nanosleep(&nap, NULL);
	}
	return 0;
}

static void on_capture(void *user, const struct ng_frame *f, const uint8_t *frame, size_t len)
{
	(void)user;
	if (f && f->status != NG_FRAME_OK)
		say("bad frame (%s) id %04x, %zu bytes",
		    f->status == NG_FRAME_BAD_SUM ? "checksum" : "length", f->id, f->len);
	if (!app.dump)
		return;
	if (f)
		cap_write_rx(app.dump, rel_s(), f);
	else
		cap_write_tx(app.dump, rel_s(), frame, len);
}

static void on_state(void *user, enum ng_state st, enum ng_fail why)
{
	(void)user;
	switch (st) {
	case NG_ST_BOOT_STAGE2:
		say("boot ROM answered (code %04x), uploading %u fragments", app.ctx.rom_code,
		    app.ctx.image.n_frag);
		break;
	case NG_ST_WAIT_ALIVE:
		say("firmware uploaded");
		app.booted = 1;
		app.end = now_ms() + (uint64_t)app.seconds * 1000u;
		break;
	case NG_ST_RUNNING:
		say("DSP running");
		break;
	case NG_ST_FAILED:
		say("failed: %s", ng_fail_name(why));
		break;
	default:
		break;
	}
}

static void on_epoch(void *user, const struct ng_epoch *ep)
{
	(void)user;
	printf("%8.3f ", rel_s());
	print_epoch(stdout, ep, app.verbose);
	fflush(stdout);
}

static uint8_t *read_file(const char *path, size_t *len)
{
	struct stat st;
	uint8_t *buf;
	FILE *f = fopen(path, "rb");

	if (!f || fstat(fileno(f), &st) || st.st_size <= 0 || st.st_size > (1 << 20)) {
		if (f)
			fclose(f);
		return NULL;
	}
	buf = malloc((size_t)st.st_size);
	if (buf && fread(buf, 1, (size_t)st.st_size, f) != (size_t)st.st_size) {
		free(buf);
		buf = NULL;
	}
	fclose(f);
	*len = (size_t)st.st_size;
	return buf;
}

/*
 * One round: run the library's timeouts, wait for input until the next deadline or the given
 * time (caller clock), process what arrived. Returns 0 once that time has come, -1 on a device
 * error, else 1.
 */
static int pump(uint64_t until)
{
	static uint8_t buf[4096];
	struct pollfd pfd = { .fd = app.fd, .events = POLLIN };
	uint64_t now = now_ms(), wake = ng_poll(&app.ctx, now);
	ssize_t n;

	if (now >= until)
		return 0;
	if (wake > until)
		wake = until;
	if (wake > now + 1000)
		wake = now + 1000;
	if (poll(&pfd, 1, wake > now ? (int)(wake - now) : 0) < 0)
		return errno == EINTR ? 1 : -1;
	if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))
		return -1;
	if (!(pfd.revents & POLLIN))
		return 1;
	n = read(app.fd, buf, sizeof(buf));
	if (n < 0 && errno != EAGAIN && errno != EINTR)
		return -1;
	if (n > 0)
		ng_input(&app.ctx, buf, (size_t)n, now_ms());
	return 1;
}

static void usage(void)
{
	fprintf(stderr,
		"usage: nikel-gnss-cli [options] FIRMWARE\n"
		"  --seconds N    run N seconds after the firmware is up (default 60)\n"
		"  --dump FILE    record every frame, both directions (holds position data once\n"
		"                 satellites are tracked)\n"
		"  --prns LIST    GPS satellites to search, e.g. 1-32 (default) or 3,7,20-24\n"
		"  --device PATH  default /dev/stpgps\n"
		"  -v             also show the two search engines\n");
}

int main(int argc, char **argv)
{
	struct ng_callbacks cb = {
		.write = dsp_write, .on_state = on_state, .on_epoch = on_epoch,
		.on_capture = on_capture,
	};
	struct sigaction sa = { .sa_handler = on_signal };
	const char *fw = NULL, *dev = "/dev/stpgps", *dump = NULL;
	struct ng_config cfg;
	int i, ret, rc = 0;

	ng_config_default(&cfg);
	app.seconds = 60;
	for (i = 1; i < argc; i++) {
		const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;

		if (!strcmp(a, "-v")) {
			app.verbose = 1;
		} else if (!strcmp(a, "--seconds") && v) {
			app.seconds = (unsigned int)strtoul(v, NULL, 10);
			i++;
		} else if (!strcmp(a, "--dump") && v) {
			dump = v;
			i++;
		} else if (!strcmp(a, "--device") && v) {
			dev = v;
			i++;
		} else if (!strcmp(a, "--prns") && v) {
			if (parse_prns(v, &cfg.gps_prn_mask)) {
				fprintf(stderr, "bad PRN list '%s'\n", v);
				return 2;
			}
			i++;
		} else if (a[0] == '-' || fw) {
			return usage(), 2;
		} else {
			fw = a;
		}
	}
	if (!fw)
		return usage(), 2;

	cfg.dsp_image = read_file(fw, &cfg.dsp_image_len);
	if (!cfg.dsp_image) {
		fprintf(stderr, "cannot read firmware image %s\n", fw);
		return 2;
	}
	if (ng_init(&app.ctx, &cfg, &cb) ||
	    ng_image_parse(cfg.dsp_image, cfg.dsp_image_len, &app.ctx.image, NULL)) {
		fprintf(stderr, "%s is not a DSP firmware image (use extract_dsp_fw.py)\n", fw);
		return 2;
	}
	if (dump) {
		app.dump = fopen(dump, "w");
		if (!app.dump) {
			perror(dump);
			return 2;
		}
	}
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);

	app.t0 = now_ms();
	app.fd = open(dev, O_RDWR | O_NONBLOCK);
	if (app.fd < 0) {
		perror(dev);
		return 1;
	}
	while (!quit && pump(app.t0 + SETTLE_MS) > 0)
		;

	ret = quit ? 0 : ng_start(&app.ctx, now_ms());
	if (ret) {
		say("cannot start the boot (error %d)", -ret);
		rc = 1;
	}
	while (!quit && !rc) {
		if (app.ctx.state == NG_ST_FAILED) {
			rc = 1;
			break;
		}
		if (app.end && now_ms() >= app.end)
			break;
		if (pump(app.end ? app.end : UINT64_MAX) < 0) {
			say("device error: %s", strerror(errno));
			rc = 1;
		}
		fflush(app.dump ? app.dump : stdout);
	}

	if (app.booted) {
		uint64_t until;

		quit = 0;
		ng_stop(&app.ctx);
		until = now_ms() + DRAIN_MS;
		while (pump(until) > 0)
			;
	}
	close(app.fd);
	if (app.dump)
		fclose(app.dump);
	print_stats(stdout, &app.ctx);
	return rc;
}
