/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * libnikelgnss - open host side of the MT6797 ("nikel") GNSS DSP link.
 *
 * Written from the author's own notes on the link and from public standards. This is the
 * part that exists today (framing, boot, epoch assembly, the "lists" plan); position, NMEA,
 * aiding and persistent state are not in here yet.
 *
 * Model: the library owns no threads, no file descriptors, no clock and no heap memory. The
 * caller allocates a struct ng_ctx, passes in DSP bytes and its monotonic time, and gets frames
 * to write and decoded epochs back through callbacks, all on its own thread.
 *
 * Wire conventions: u16 is little endian; "u32w" is two little-endian 16-bit words, most
 * significant word first.
 */
#ifndef NIKEL_GNSS_H
#define NIKEL_GNSS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NG_API_VERSION 1

/* ------------------------------------------------------------------------------- framing */

/*
 * AA F0 | esc(LEN:u16 ID:u16 PAYLOAD SUM:u16) | AA 0F, LEN = payload length + 4 (12 bits),
 * SUM = 16-bit byte sum of LEN, ID and PAYLOAD; between the sync pairs AA -> DE DF, DE -> DE E0.
 */
#define NG_ID_BASE	0xfe00u
#define NG_MAX_PAYLOAD	4091u			/* LEN has 12 bits and counts LEN + ID too */
#define NG_MAX_BODY	(NG_MAX_PAYLOAD + 6u)	/* LEN ID PAYLOAD SUM, unescaped */
#define NG_MAX_FRAME	(2u * NG_MAX_BODY + 4u)	/* worst case on the wire */
#define NG_FRAME_SIZE(n) (2u * ((n) + 6u) + 4u)	/* worst case for an n-byte payload */

enum ng_frame_status {
	NG_FRAME_OK,
	NG_FRAME_BAD_SUM,	/* payload = the payload as received */
	NG_FRAME_BAD_LENGTH,	/* LEN disagrees with the bytes received; payload = whole body */
};

struct ng_frame {
	enum ng_frame_status status;
	uint16_t id;		/* 0xFExx for everything the DSP and the host send */
	uint8_t len_hi;		/* bits 12-15 of LEN (0 in everything seen) */
	const uint8_t *payload;	/* inside the decoder, valid until the next ng_decoder_feed() */
	size_t len;
};

struct ng_decoder_stats {
	uint32_t ok, bad_sum, bad_length;
	uint32_t runt;		/* AA F0 .. AA 0F with fewer than 6 bytes in between */
	uint32_t overrun;	/* longer than any legal frame */
	uint32_t bad_escape;	/* DE followed by something other than DF, E0 or AA */
	uint32_t bad_sync;	/* in a frame: AA followed by something other than F0, 0F, AA */
};

struct ng_decoder {
	uint8_t state;
	uint8_t in_frame;
	uint32_t n;
	struct ng_decoder_stats stats;
	uint8_t buf[NG_MAX_BODY];
};

void ng_decoder_init(struct ng_decoder *d);
/*
 * Consume bytes until one frame is complete or the input is used up. Returns 1 with *f filled
 * when a frame (of any status) is complete, else 0. *used = bytes consumed; call again with the
 * rest. A frame with a bad checksum or length is reported, not hidden: the caller decides.
 */
int ng_decoder_feed(struct ng_decoder *d, const uint8_t *data, size_t len, size_t *used,
		    struct ng_frame *f);

/* Returns the frame length, or 0 if it does not fit or the payload is too long. */
size_t ng_frame_encode(uint16_t id, const uint8_t *payload, size_t len, uint8_t *out, size_t cap);

/*
 * DSP -> host payloads are scrambled once the firmware runs: plain = ror8(b, 3) ^ 0x59. The
 * replies of the boot ROM (FE31, FE32, FE33) are plain. Checksums cover the scrambled bytes.
 */
static inline uint8_t ng_deobf_byte(uint8_t b)
{
	return (uint8_t)(((b >> 3) | (b << 5)) ^ 0x59);
}

static inline uint8_t ng_obf_byte(uint8_t b)
{
	b ^= 0x59;
	return (uint8_t)((b << 3) | (b >> 5));
}

void ng_deobf(uint8_t *p, size_t n);
void ng_obf(uint8_t *p, size_t n);
int ng_id_is_plain(uint16_t id);

static inline uint16_t ng_get_u16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static inline uint32_t ng_get_u32w(const uint8_t *p)
{
	return (uint32_t)ng_get_u16(p) << 16 | ng_get_u16(p + 2);
}

/* -------------------------------------------------------------------------- message ids */

enum ng_rx_type {		/* DSP -> host, low byte of the id */
	NG_RX_REG_REPLY = 0x14, NG_RX_ACK_EVENT = 0x1d,
	NG_RX_EPOCH_HDR = 0x28, NG_RX_MEAS = 0x29, NG_RX_GPSNAV_HDR = 0x2a, NG_RX_GPSNAV = 0x2b,
	NG_RX_EPOCH_TAG = 0x2c, NG_RX_TIME_PULSE = 0x2e, NG_RX_STATUS_SUB = 0x2f,
	NG_RX_RF_STATUS = 0x30, NG_RX_BOOT1_ACK = 0x31, NG_RX_BOOT2_ACK = 0x32,
	NG_RX_BOOT_ALT_ACK = 0x33, NG_RX_AJ_DEBUG = 0x37,
	NG_RX_GLONAV_HDR = 0x3a, NG_RX_GLONAV = 0x3b, NG_RX_GALNAV_HDR = 0x40, NG_RX_GALNAV = 0x41,
	NG_RX_XTAL_OFFSET = 0x42, NG_RX_BDS1NAV_HDR = 0x4a, NG_RX_BDS1NAV = 0x4b,
	NG_RX_BDS2NAV_HDR = 0x4c, NG_RX_BDS2NAV = 0x4d,
};

enum ng_tx_type {		/* host -> DSP */
	NG_TX_NEXT = 0x00, NG_TX_PLAN_HDR = 0x01, NG_TX_PLAN_ENTRY = 0x02, NG_TX_SV_LIST = 0x03,
	NG_TX_KILL_MASK = 0x04, NG_TX_COMD = 0x05, NG_TX_CHAN_ACTION = 0x07, NG_TX_CTRL8 = 0x08,
	NG_TX_BIT_AIDING = 0x09, NG_TX_RTC_TIME = 0x0a, NG_TX_BOOT_FRAG = 0x0c,
	NG_TX_TIME_AIDING = 0x0f, NG_TX_CFOA = 0x10, NG_TX_EPOCH_END = 0x1c,
};

enum ng_comd {			/* the ones this library sends */
	NG_COMD_STOP = 0x00, NG_COMD_SLEEP = 0x01, NG_COMD_WAKE = 0x02, NG_COMD_RESET = 0x04,
	NG_COMD_INTERVAL = 0x0f, NG_COMD_EPOCH_DONE = 0x29,
};

/* System codes in measurement records, plan entries and lists. */
enum ng_sys {
	NG_SYS_GPS = 0x01, NG_SYS_SBAS = 0x02, NG_SYS_GAL = 0x04, NG_SYS_QZSS = 0x08,
	NG_SYS_GLO = 0x10, NG_SYS_BDS = 0x20,
};

/* ----------------------------------------------------------------------------- boot */

/* RF set for the stage-1 message (the DSP firmware's own bitmap; a change needs a re-boot). */
#define NG_RF_GPS	0x01u
#define NG_RF_GLO	0x02u
#define NG_RF_BDS	0x10u

#define NG_STAGE1_LEN	106u
#define NG_FRAG_CHUNK	1400u
#define NG_FRAG_SPLIT	700u
#define NG_FRAG_ESC_MIN	14u	/* chunks with this many AA/DE bytes go out in two halves */
#define NG_MAX_FRAGS	255u
#define NG_IMAGE_HDR	8u

struct ng_boot_cfg {
	uint32_t tcxo_hz;	/* 26000000 on nikel */
	uint32_t link_baud;	/* 115200 on nikel (no meaning on STP, but part of stage 1) */
	uint8_t clock_type;	/* 0xff TCXO (nikel), 0xfe wide-range crystal */
	uint8_t lna_internal;	/* 0 = external LNA (nikel) */
	uint8_t rf_set;		/* NG_RF_* */
};

struct ng_frag {
	uint32_t off;		/* into the image file */
	uint16_t len;
};

struct ng_image_info {
	uint16_t code_words, load_addr, entry_addr, cipher_key;
	uint16_t n_frag;
};

/*
 * Check a firmware image (as written by tools/extract_dsp_fw.py) and cut it
 * into stage-2 fragments. frags may be NULL. Returns 0 or a negative enum ng_error.
 */
int ng_image_parse(const uint8_t *img, size_t len, struct ng_image_info *info,
		   struct ng_frag frags[NG_MAX_FRAGS]);
/* The 106-byte stage-1 payload (TX type 0x08). Returns 0 or a negative enum ng_error. */
int ng_stage1_build(const struct ng_boot_cfg *cfg, const struct ng_image_info *info,
		    uint8_t out[NG_STAGE1_LEN]);
uint8_t ng_stage1_rf_code(uint8_t rf_set);

/* ------------------------------------------------------------- host -> DSP frame builders */

/* All builders return the length of the complete frame written to out, or 0 if it does not fit. */

struct ng_plan_hdr {		/* TX 0x01, 17 bytes */
	int16_t dopp_common_hz;	/* -(clock drift) * 1575.42e6 */
	uint16_t dopp_halfwidth_hz;
	uint32_t tick_ref;	/* tick at which the entries' predictions hold; 0 without entries */
	uint8_t n_entries;	/* TX 0x02 frames that follow */
	uint32_t tow_z;		/* receiver time of week / 1.5 s, NG_TOW_UNKNOWN if not known */
	int16_t code_corr_chips;
};
#define NG_TOW_UNKNOWN	0xffffffffu
#define NG_DOPP_HALFWIDTH_2PPM 7092u	/* what a 2 ppm TCXO needs */

struct ng_plan_entry {		/* TX 0x02, 20 bytes: aided search request for one satellite */
	uint8_t sv;		/* PRN in its system; GLONASS frequency number + 8 */
	uint8_t sys;		/* enum ng_sys */
	uint32_t units;		/* predicted transmit time at tick_ref: GPS/QZSS 1.5 s, others s */
	uint32_t chips;		/* chips within that unit */
	int16_t dopp_hz;	/* Doppler centre */
	uint16_t dopp_halfwidth_hz;
	uint16_t code_halfwidth;	/* chips; ng_full_code() covers every phase */
	uint8_t aid;
	uint8_t level;		/* code-phase aiding level 0, 1, 3 */
	uint16_t flags;		/* NG_PEF_* */
};
#define NG_PEF_FULL_POWER	0x0001u
#define NG_PEF_LOW_ELEV		0x0002u
#define NG_PEF_SUSPECT		0x0004u
#define NG_PEF_BIT_AIDING	0x0100u

struct ng_sv_id {
	uint8_t sv;
	uint8_t sys;
};
#define NG_LIST_VISIBLE	0u
#define NG_LIST_UNKNOWN	1u
#define NG_LIST_MAX	119u

struct ng_kill_mask {		/* TX 0x04, 28 bytes */
	uint8_t all;		/* 28 bytes of 0xFF, the other fields are ignored */
	uint32_t gps;		/* bit n = PRN n+1 */
	uint32_t gal, gal_hi;	/* bit n = E(n+1), E(n+33) */
	uint32_t qzss;		/* bit n = PRN 193+n */
	uint16_t glo;		/* bit n = frequency number + 8 = n+1 */
	uint32_t bds;		/* bit n = C(n+1) */
	uint16_t bds_hi;	/* bit n = C(n+33) */
};

#define NG_MODE_DEFAULT	0xa810u

uint16_t ng_full_code(uint8_t sys);
size_t ng_build_next(uint8_t *out, size_t cap, uint32_t tick);
size_t ng_build_plan_hdr(uint8_t *out, size_t cap, const struct ng_plan_hdr *h);
size_t ng_build_plan_entry(uint8_t *out, size_t cap, const struct ng_plan_entry *e);
size_t ng_build_sv_list(uint8_t *out, size_t cap, uint8_t list, const struct ng_sv_id *sv,
			size_t n);
size_t ng_build_kill_mask(uint8_t *out, size_t cap, const struct ng_kill_mask *m);
size_t ng_build_mode(uint8_t *out, size_t cap, uint16_t mode, uint16_t interval_ms, uint16_t w3,
		     uint16_t w4);
size_t ng_build_epoch_end(uint8_t *out, size_t cap);
/* COMD, short form: one u16 (ids 0, 1, 2, 4, 0x29). */
size_t ng_build_comd16(uint8_t *out, size_t cap, uint16_t id);
/* COMD, long form: id byte and up to three u32w arguments. */
size_t ng_build_comd(uint8_t *out, size_t cap, uint8_t id, const uint32_t *args, size_t n);

/* --------------------------------------------------------------------- decoded messages */

#define NG_MEAS_LEN	57u
#define NG_MAX_MEAS	56u	/* records kept per epoch (the DSP has at most 48 + 2 channels) */
#define NG_MAX_SUBFRAMES 22u	/* GPS/QZSS subframes kept per epoch (the DSP sends at most 11) */
#define NG_BATCH_SUBFRAMES 11u
#define NG_RF_STATUS_MAX 61u
#define NG_TRK_COMPLETE	0x40u	/* tracking stage of a usable measurement */

/* FE29: one channel. Names and marks. */
struct ng_meas {
	uint8_t chan;		/* 0..47; 37 and 48 are the two search engines on MT6797 */
	uint8_t svid;
	uint8_t sys;		/* enum ng_sys */
	uint8_t cn0;		/* dB-Hz */
	uint8_t b4, b5;
	uint8_t trk;		/* tracking stage, NG_TRK_COMPLETE = measurement usable */
	uint16_t status;	/* 0x0008, 0x0100, 0x0200 known to matter */
	uint16_t status2;
	uint8_t b11;
	uint16_t code_lock;	/* lock timers, probably ms */
	uint16_t freq_lock;
	uint16_t lock3;
	uint8_t b18;
	uint16_t n_int;
	int32_t units;		/* coarse transmit time: GPS/QZSS 1.5 s units, others seconds */
	int32_t chips;		/* chips since that unit */
	uint16_t chip_frac;	/* 2^-16 chip */
	int32_t doppler_q16;	/* 2^-16 Hz */
	int32_t adr_int;	/* accumulated carrier phase, cycles */
	uint16_t adr_frac;	/* 2^-16 cycle */
	uint16_t lock4;
	uint16_t w43;
	uint16_t lock_conf;	/* low byte = lock confidence */
	int16_t w47;
	uint16_t w49, w51, w53, w55;
	/* derived */
	double tx_time_s;	/* per constellation; NaN for a system without a formula (SBAS) */
	double doppler_hz;
	double adr_cycles;
};

static inline int ng_meas_is_search(const struct ng_meas *m)
{
	return m->chan == 37 || m->chan == 48;
}

struct ng_epoch_hdr {		/* FE28 */
	uint8_t n_rec;		/* number of FE29 records the DSP announces */
	uint32_t tick;
	uint8_t b5, b6, b7;
};

struct ng_epoch_tag {		/* FE2C: epoch tick and RTC latch */
	uint8_t len;		/* payload bytes received (44 from the stock firmware) */
	uint32_t tick;		/* ms */
	uint32_t t2;
	uint32_t frac18;	/* sub-tick fraction, 2^-18 ms (unit inferred) */
	uint8_t b10;		/* RTC year - 2000 */
	uint8_t rtc_fail;
	uint16_t rtc_month, rtc_day, rtc_hour, rtc_minute, rtc_second;
	uint16_t rtc_subsec;	/* 1/32768 s */
	uint32_t latch_tick;	/* DSP tick of the RTC latch */
	uint16_t latch_frac;	/* fraction of that ms in periods of 16.368 MHz */
	uint16_t w30;
	uint32_t thermistor;	/* crystal thermistor reading, 0 with a TCXO */
	uint32_t tick_prev;
};

struct ng_subframe {		/* FE2B: one GPS/QZSS LNAV subframe */
	uint16_t bad_mask;	/* bit i: word i+1 is not trustworthy */
	uint16_t svid;		/* 1..32 GPS, 193..195 QZSS */
	uint8_t sf_id;		/* 1..5 as framed by the DSP */
	uint8_t b5;
	uint8_t hdr_b0;		/* from the FE2A before it */
	uint32_t hdr_tick;
	uint32_t word[10];	/* data bits d1..d24 in bits 23..0, polarity resolved */
};

static inline uint32_t ng_subframe_data(const struct ng_subframe *s, unsigned int i)
{
	return s->word[i] & 0xffffffu;
}

/* Seconds of week at the start of the next subframe, from the hand-over word. */
static inline uint32_t ng_subframe_tow(const struct ng_subframe *s)
{
	return (ng_subframe_data(s, 1) >> 7) * 6u;
}

#define NG_EPF_HDR		0x01u	/* FE28 seen */
#define NG_EPF_TICK_BACK	0x02u	/* tick went backwards: the DSP restarted by itself */
#define NG_EPF_RF_STATUS	0x04u	/* FE30 arrived in this epoch */
#define NG_EPF_NEXT_MISMATCH	0x08u	/* tick differs from the NEXT we asked for */

struct ng_epoch {
	uint32_t seq;		/* epochs since ng_init() */
	uint32_t flags;		/* NG_EPF_* */
	uint64_t mono_ms;	/* caller time when the epoch tag arrived */
	int32_t tick_step;	/* tick - previous tick, 0 on the first epoch */
	struct ng_epoch_hdr hdr;
	struct ng_epoch_tag tag;
	uint8_t n_meas;
	uint8_t n_subframes;
	uint8_t rf_status_len;
	uint16_t dropped;	/* records beyond the limits above or of the wrong size */
	struct ng_meas meas[NG_MAX_MEAS];
	struct ng_subframe subframe[NG_MAX_SUBFRAMES];
	uint8_t rf_status[NG_RF_STATUS_MAX];	/* last FE30, not decoded */
};

/* ---------------------------------------------------------------------------- session */

enum ng_error {
	NG_OK = 0,
	NG_E_INVAL = 1,		/* returned negated */
	NG_E_IMAGE,		/* firmware image malformed */
	NG_E_FRAGS,		/* more than 255 fragments */
	NG_E_STATE,
	NG_E_IO,		/* the write callback failed */
};

enum ng_state {
	NG_ST_OFF,
	NG_ST_BOOT_STAGE1,	/* stage 1 sent, waiting for FE31 */
	NG_ST_BOOT_BACKOFF,	/* between two stage-1 attempts */
	NG_ST_BOOT_STAGE2,	/* uploading fragments */
	NG_ST_WAIT_ALIVE,	/* firmware uploaded, waiting for the first epoch tag */
	NG_ST_RUNNING,
	NG_ST_STOPPED,		/* stop command sent */
	NG_ST_FAILED,
};

enum ng_fail {
	NG_FAIL_NONE,
	NG_FAIL_STAGE1,		/* no FE31 after five attempts */
	NG_FAIL_STAGE2,		/* a fragment was not acknowledged after five attempts */
	NG_FAIL_NO_EPOCH,	/* no epoch tag after the upload */
	NG_FAIL_IO,
};

#define NG_CF_NO_PLAN	0x01u	/* decode only, send nothing per epoch */

struct ng_config {
	uint32_t api_version;	/* NG_API_VERSION */
	struct ng_boot_cfg boot;
	uint32_t epoch_ms;	/* 1000 (500, 250, 200, 125, 100 are accepted, untested) */
	uint32_t gps_prn_mask;	/* bit n = PRN n+1 goes into the search list */
	uint16_t dopp_halfwidth_hz;
	uint32_t flags;		/* NG_CF_* */
	const uint8_t *dsp_image;	/* stays with the caller, must outlive the boot */
	size_t dsp_image_len;
};

struct ng_callbacks {
	void *user;
	/* One call = one frame = one write() on /dev/stpgps. Return < 0 on failure. */
	int (*write)(void *user, const uint8_t *frame, size_t len);
	void (*on_state)(void *user, enum ng_state st, enum ng_fail why);
	/* A complete epoch; the pointer is valid during the call (and through ng_last_epoch()). */
	void (*on_epoch)(void *user, const struct ng_epoch *ep);
	/* Every good DSP frame, payload de-scrambled, before the library looks at it. */
	void (*on_frame)(void *user, uint16_t id, const uint8_t *payload, size_t len);
	/*
	 * Recording hook. Received: f as it came off the wire (payload still scrambled), frame
	 * NULL. Sent: f NULL, frame = the wire bytes.
	 */
	void (*on_capture)(void *user, const struct ng_frame *f, const uint8_t *frame,
			   size_t len);
};

struct ng_stats {
	uint32_t rx_by_type[256];	/* good frames per low id byte */
	uint32_t rx_foreign;		/* good frames with an id outside 0xFExx */
	uint32_t rx_malformed;		/* known id, impossible length */
	uint32_t tx_frames, tx_errors;
	uint32_t epochs;
	uint32_t subframes;
	uint32_t tick_back;
	uint32_t next_mismatch;
	uint32_t boot_retries;
};

#define NG_TX_BUF	NG_FRAME_SIZE(NG_FRAG_CHUNK + 2u)

struct ng_ctx {
	struct ng_config cfg;
	struct ng_callbacks cb;
	enum ng_state state;
	enum ng_fail fail;
	uint64_t deadline;	/* UINT64_MAX = none */
	/* boot */
	struct ng_image_info image;
	uint8_t attempt;
	uint16_t frag_idx;	/* 1-based, the fragment waiting for its FE32 */
	uint16_t boot1_state, rom_code;
	struct ng_frag frags[NG_MAX_FRAGS];
	/* epochs */
	uint8_t first_plan;
	uint8_t have_tick, have_next;
	uint8_t batch_slot;
	uint8_t batch_b0;
	uint32_t batch_tick;
	uint32_t last_tick, last_next;
	struct ng_epoch cur, done;
	uint8_t have_done;
	struct ng_stats stats;
	struct ng_decoder dec;
	uint8_t tx[NG_TX_BUF];
	uint8_t scratch[NG_FRAG_CHUNK + 2u];
};

void ng_config_default(struct ng_config *cfg);
int ng_init(struct ng_ctx *ctx, const struct ng_config *cfg, const struct ng_callbacks *cb);
/* Begin the DSP boot; the caller has just opened /dev/stpgps, which powers the chip. */
int ng_start(struct ng_ctx *ctx, uint64_t now_ms);
/* Take over a DSP whose firmware already runs, or a recording: no boot, wait for an epoch. */
int ng_attach(struct ng_ctx *ctx);
/* Send the stop command. Keep feeding input for about 200 ms, then close the device. */
int ng_stop(struct ng_ctx *ctx);
/* DSP bytes in any chunking. Returns 0 or a negative enum ng_error. */
int ng_input(struct ng_ctx *ctx, const uint8_t *buf, size_t len, uint64_t now_ms);
/* Run the boot timeouts. Returns the next deadline (caller clock, ms), UINT64_MAX if none. */
uint64_t ng_poll(struct ng_ctx *ctx, uint64_t now_ms);
/* Send a frame built with the ng_build_*() functions (for plans this library does not make). */
int ng_send(struct ng_ctx *ctx, const uint8_t *frame, size_t len);
const struct ng_epoch *ng_last_epoch(const struct ng_ctx *ctx);
const char *ng_state_name(enum ng_state st);
const char *ng_fail_name(enum ng_fail why);

#ifdef __cplusplus
}
#endif
#endif /* NIKEL_GNSS_H */
