// SPDX-License-Identifier: BSD-2-Clause
/* Per-epoch host frames against vectors from the Python reference builder. */
#include "sim.h"

/* The frames after the first epoch tag (tick 1011) */
static const char *const epoch_1011_first[] = {
	"aaf0080000fe0000db07e801aa0f",
	"aaf0150001fe00000000b41b0000000000ffffffff0000df05aa0f",
	"aaf0060003fe00000701aa0f",
	("aaf0460003fe01200101020103010401050106010701080109010a010b010c010d010e010f01100111"
	 "01120113011401150116011701180119011a011b011c011d011e011f0120019803aa0f"),
	"aaf0200004feffffffffffffffffffffffffffffffffffffffffffffffffffffffff061daa0f",
	"aaf00e0008fe060010a8e803ffffffffb906aa0f",
	"aaf004001cfe1e01aa0f",
	"aaf0060005fe29003201aa0f",
};

/* Every later epoch (here tick 2011) */
static const char *const epoch_2011[] = {
	"aaf0080000fe0000c30bd401aa0f",
	"aaf0150001fe00000000b41b0000000000ffffffff0000df05aa0f",
	"aaf0060003fe00000701aa0f",
	("aaf0460003fe01200101020103010401050106010701080109010a010b010c010d010e010f01100111"
	 "01120113011401150116011701180119011a011b011c011d011e011f0120019803aa0f"),
	"aaf00e0008fe060010a8e803ffffffffb906aa0f",
	"aaf004001cfe1e01aa0f",
	"aaf0060005fe29003201aa0f",
};

static struct sim sim;

/* The context keeps long frames only in part; here every frame must be whole. */
static uint8_t full[32][160];
static size_t full_len[32];
static unsigned int n_full;

static int keep_write(void *user, const uint8_t *frame, size_t len)
{
	(void)user;
	if (n_full < 32 && len <= sizeof(full[0])) {
		memcpy(full[n_full], frame, len);
		full_len[n_full] = len;
	}
	n_full++;
	return 0;
}

static void test_lists_plan(void)
{
	struct ng_config cfg;
	unsigned int i;

	ng_config_default(&cfg);
	sim_init(&sim, &cfg);
	sim.ctx.cb.write = keep_write;
	CHECK(ng_attach(&sim.ctx) == 0);

	sim_tag(&sim, 1011, 100);
	CHECK(sim.ctx.state == NG_ST_RUNNING);
	CHECK(n_full == 8);
	for (i = 0; i < 8 && i < n_full; i++)
		CHECK_HEX(full[i], full_len[i], epoch_1011_first[i]);

	n_full = 0;
	sim_tag(&sim, 2011, 1100);
	CHECK(n_full == 7);
	for (i = 0; i < 7 && i < n_full; i++)
		CHECK_HEX(full[i], full_len[i], epoch_2011[i]);
	CHECK(sim.n_epochs == 2 && sim.last.tick_step == 1000);
	CHECK(!(sim.last.flags & NG_EPF_NEXT_MISMATCH));

	/* a tick other than the one we asked for is flagged; the plan follows the DSP */
	n_full = 0;
	sim_tag(&sim, 2866, 2000);
	CHECK(sim.last.flags & NG_EPF_NEXT_MISMATCH);
	CHECK(sim.last.tick_step == 855 && sim.ctx.stats.next_mismatch == 1);
	CHECK_HEX(full[0], full_len[0], "aaf0080000fe00001a0f2f01aa0f");
}

static void test_prn_selection(void)
{
	struct ng_config cfg;

	ng_config_default(&cfg);
	cfg.gps_prn_mask = 1u << 4 | 1u << 27 | 1u << 31;
	cfg.flags = 0;
	sim_init(&sim, &cfg);
	sim.ctx.cb.write = keep_write;
	n_full = 0;
	ng_attach(&sim.ctx);
	sim_tag(&sim, 11, 0);
	CHECK(n_full == 8);
	/* list 1 = PRN 5, 28, 32 */
	CHECK_HEX(full[3], full_len[3], "aaf00c0003fe010305011c0120015501aa0f");

	/* decode only: nothing is sent */
	cfg.flags = NG_CF_NO_PLAN;
	sim_init(&sim, &cfg);
	sim.ctx.cb.write = keep_write;
	n_full = 0;
	ng_attach(&sim.ctx);
	sim_tag(&sim, 11, 0);
	CHECK(n_full == 0 && sim.n_epochs == 1 && sim.ctx.state == NG_ST_RUNNING);

	cfg.epoch_ms = 300;
	CHECK(ng_init(&sim.ctx, &cfg, NULL) == -NG_E_INVAL);
}

/* The payload of a frame just built (it may hold escapes), checked against hex. */
#define CHECK_PAYLOAD(frame, n, hex) do { \
	struct ng_decoder d_; \
	struct ng_frame f_; \
	size_t used_; \
	ng_decoder_init(&d_); \
	CHECK(ng_decoder_feed(&d_, frame, n, &used_, &f_) == 1 && f_.status == NG_FRAME_OK); \
	CHECK_HEX(f_.payload, f_.len, hex); \
} while (0)

/* Byte vectors of the reference builder's self-test. */
static void test_builders(void)
{
	static const struct ng_plan_hdr hdr = {
		.dopp_common_hz = -321, .dopp_halfwidth_hz = 0x0abc, .tick_ref = 0x55667788,
		.n_entries = 2, .tow_z = 230452, .code_corr_chips = -100,
	};
	static const struct ng_plan_entry gps = {
		.sv = 5, .sys = NG_SYS_GPS, .units = 0x00aabbcc, .chips = 0x00112233,
		.dopp_hz = -1234, .dopp_halfwidth_hz = 0x1234, .code_halfwidth = 0x2e, .aid = 1,
		.level = 0x22, .flags = 0x0107,
	};
	static const struct ng_plan_entry glo = {
		.sv = 5, .sys = NG_SYS_GLO, .units = 0x01020304, .chips = 0x05060708,
		.dopp_hz = 777, .dopp_halfwidth_hz = 0x100, .code_halfwidth = 8, .level = 3,
		.flags = 1,
	};
	static const struct ng_sv_id list[] = {
		{ 0x81, NG_SYS_SBAS }, { 1, NG_SYS_GPS }, { 1, NG_SYS_GAL }, { 10, NG_SYS_GLO },
	};
	static const struct ng_kill_mask mask = {
		.gps = 0x80000004, .gal = 0x20000002, .qzss = 2, .glo = 0x10, .bds = 0x20000002,
	};
	static const struct ng_kill_mask all = { .all = 1, .gps = 5 };
	static const uint32_t interval = 1000;
	static struct ng_sv_id many[NG_LIST_MAX + 1];
	uint8_t f[NG_FRAME_SIZE(2 + 2 * NG_LIST_MAX)];
	size_t n, i;

	/* tow_z: 345678 s / 1.5 */
	n = ng_build_plan_hdr(f, sizeof(f), &hdr);
	CHECK(n == 17 + 10);
	CHECK_PAYLOAD(f, n, "bffe0000bc0a6655887702030034849cff");
	n = ng_build_plan_entry(f, sizeof(f), &gps);
	CHECK_PAYLOAD(f, n, "0501aa00ccbb110033222efb34122e0001220701");
	n = ng_build_plan_entry(f, sizeof(f), &glo);
	CHECK_PAYLOAD(f, n, "0510020104030605080709030001080000030100");
	n = ng_build_sv_list(f, sizeof(f), NG_LIST_VISIBLE, list, 4);
	CHECK_PAYLOAD(f, n, "00048102010101040a10");
	n = ng_build_kill_mask(f, sizeof(f), &mask);
	CHECK_PAYLOAD(f, n, "00800400000000000020020000000200000000001000000000200200");
	n = ng_build_kill_mask(f, sizeof(f), &all);
	CHECK(n == 28 + 10);
	for (i = 0; i < 28; i++)
		CHECK(f[6 + i] == 0xff);
	n = ng_build_next(f, sizeof(f), 2011);
	CHECK_HEX(f, n, "aaf0080000fe0000db07e801aa0f");
	n = ng_build_epoch_end(f, sizeof(f));
	CHECK_HEX(f, n, "aaf004001cfe1e01aa0f");
	n = ng_build_comd16(f, sizeof(f), NG_COMD_EPOCH_DONE);
	CHECK_HEX(f, n, "aaf0060005fe29003201aa0f");
	n = ng_build_comd16(f, sizeof(f), NG_COMD_RESET);
	CHECK_HEX(f, n, "aaf0060005fe04000d01aa0f");
	n = ng_build_comd16(f, sizeof(f), NG_COMD_STOP);
	CHECK_HEX(f, n, "aaf0060005fe00000901aa0f");
	/* COMD 0x0f with 1000 ms, long form */
	n = ng_build_comd(f, sizeof(f), NG_COMD_INTERVAL, &interval, 1);
	CHECK_HEX(f, n, "aaf0090005fe0f0000e8030602aa0f");
	n = ng_build_mode(f, sizeof(f), NG_MODE_DEFAULT, 1000, 0xffff, 0xffff);
	CHECK_HEX(f, n, "aaf00e0008fe060010a8e803ffffffffb906aa0f");

	CHECK(ng_full_code(NG_SYS_GPS) == 0x200 && ng_full_code(NG_SYS_GLO) == 0x100);
	CHECK(ng_full_code(NG_SYS_BDS) == 0x3ff && ng_full_code(NG_SYS_GAL) == 0x7fe);

	/* limits */
	CHECK(ng_build_sv_list(f, sizeof(f), 1, many, NG_LIST_MAX) != 0);
	CHECK(ng_build_sv_list(f, sizeof(f), 1, many, NG_LIST_MAX + 1) == 0);
	CHECK(ng_build_comd(f, sizeof(f), 1, &interval, 4) == 0);
	CHECK(ng_build_next(f, 13, 2011) == 0);
}

int main(void)
{
	test_lists_plan();
	test_prn_selection();
	test_builders();
	return test_done("test_plan");
}
