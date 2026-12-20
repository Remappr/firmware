/*
 * Control protocol suite (§18): device info, the full config push pipeline
 * (begin -> chunk -> validate -> commit -> activate) end-to-end with a RAM
 * config store and a real behavior engine, read-back, rollback, version guard,
 * and error paths. Proves runtime remap without reflash.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/function.h>
#include <remappr/control.h>
#include <remappr/node_uid.h>
#include <remappr/control_contributor.h>
#include <remappr/config_blob.h>
#include <remappr/link_profile.h> /* N6: GET_LINK_LIMITS source-of-truth table */
#include <remappr/behavior.h>
#include <remappr/identity.h>
#include <remappr/role.h>
#include "blob_builder.h" /* from tests/config_blob/src (see CMakeLists) */
#include <zephyr/ztest.h>
#include <zephyr/sys/byteorder.h>

#define U_A 0x04
#define U_Z 0x1d
#define SLOT_SZ 4096

/* ---- RAM-backed config store ---- */
static uint8_t ram[REMAPPR_CONFIG_SLOTS][SLOT_SZ];
static uint8_t scratch[SLOT_SZ];
static struct remappr_config_store store;

static int r_read(void *c, uint8_t s, uint32_t o, void *d, size_t n)
{ ARG_UNUSED(c); memcpy(d, &ram[s][o], n); return 0; }
static int r_erase(void *c, uint8_t s)
{ ARG_UNUSED(c); memset(ram[s], 0xFF, SLOT_SZ); return 0; }
static int r_write(void *c, uint8_t s, uint32_t o, const void *d, size_t n)
{ ARG_UNUSED(c); memcpy(&ram[s][o], d, n); return 0; }

static const struct remappr_flash_backend be = {
	.slot_size = SLOT_SZ, .read = r_read, .erase = r_erase, .write = r_write,
};

/* ---- engine + activation ---- */
static struct remappr_behavior dec_behaviors[8];
static struct remappr_behavior dec_cells[16];
static struct remappr_combo dec_combos[4];
static uint16_t dec_combo_pos[16];
static const struct remappr_config_pools pools = {
	.behaviors = dec_behaviors, .behaviors_cap = 8,
	.cells = dec_cells, .cells_cap = 16,
	.combos = dec_combos, .combos_cap = 4,
	.combo_positions = dec_combo_pos, .combo_positions_cap = 16,
};
static struct remappr_keymap active_km;
static struct remappr_pos_state eng_pos[REMAPPR_BEHAVIOR_POSITIONS_MAX];
static struct remappr_engine eng;
static uint8_t last_report[REMAPPR_KBD_NKRO_LEN];
static int activate_calls;
static uint32_t activate_fail_version; /* 0 = never fail */

static void report_cb(void *u, const struct remappr_kbd_state *st)
{ ARG_UNUSED(u); remappr_kbd_build_nkro(st, last_report); }

static int activate(void *user, const uint8_t *blob, size_t len)
{
	ARG_UNUSED(user);
	if (activate_fail_version != 0U && len >= 12U &&
	    sys_get_le32(&blob[8]) == activate_fail_version) {
		return -1;
	}
	if (remappr_config_decode_keymap(blob, len, &pools, &active_km) !=
	    REMAPPR_CONFIG_OK) {
		return -1;
	}
	remappr_engine_set_keymap(&eng, &active_km);
	activate_calls++;
	return 0;
}

static bool key_down(uint8_t usage)
{ return (last_report[1 + (usage >> 3)] & (1U << (usage & 0x7))) != 0; }

static struct remappr_control ctrl;

static void setup_all(void)
{
	memset(ram[0], 0xFF, SLOT_SZ);
	memset(ram[1], 0xFF, SLOT_SZ);
	memset(last_report, 0, sizeof(last_report));
	activate_calls = 0;
	activate_fail_version = 0U;
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);

	struct remappr_device_info info = {
		.schema_version = 2, .fw_major = 0, .fw_minor = 1,
		.fw_patch = 0, .hw_rev = 1,
	};
	remappr_control_init(&ctrl, &info, &store, activate, NULL);

	/* A throwaway initial keymap so the engine is usable pre-config. */
	static struct remappr_behavior boot_cell;
	static struct remappr_keymap boot_km;

	boot_cell = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_Z};
	boot_km = (struct remappr_keymap){
		.cells = &boot_cell, .num_layers = 1, .num_positions = 1,
		.default_tapping_term_ms = 200,
	};
	remappr_engine_set_positions(&eng, eng_pos, REMAPPR_BEHAVIOR_POSITIONS_MAX);
	remappr_engine_init(&eng, &boot_km, report_cb, NULL);
}

/* Build a blob: 1 layer, 1 position -> KEY A, config_version = ver. */
static void build_blob(struct bb *b, uint32_t ver)
{
	static const uint16_t binds[1] = {0};

	bb_init(b);
	bb_layer(b, 1, 1, 200, 0);
	bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, binds, 1);
	bb_finalize(b, 2, 1, ver);
}

/* Dispatch one command; returns response length, fills resp. */
static size_t req(uint8_t cmd, const uint8_t *arg, uint16_t arg_len,
		  uint8_t *resp, size_t cap)
{
	uint8_t buf[1024];

	buf[0] = cmd;
	buf[1] = 0x42; /* seq */
	buf[2] = (uint8_t)(arg_len & 0xFF);
	buf[3] = (uint8_t)(arg_len >> 8);
	if (arg_len) {
		memcpy(&buf[4], arg, arg_len);
	}
	return remappr_control_dispatch(&ctrl, buf, 4U + arg_len, resp, cap);
}

/* Push a full config through the protocol; returns the COMMIT status byte. */
static uint8_t push_config(uint32_t ver)
{
	struct bb b;
	uint8_t resp[64];

	build_blob(&b, ver);
	req(REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0, resp, sizeof(resp));
	req(REMAPPR_CMD_WRITE_CONFIG_CHUNK, b.buf, (uint16_t)b.len, resp,
	    sizeof(resp));
	req(REMAPPR_CMD_VALIDATE_CONFIG, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "validate");
	req(REMAPPR_CMD_COMMIT_CONFIG, NULL, 0, resp, sizeof(resp));
	return resp[2];
}

ZTEST(control, test_device_info)
{
	setup_all();
	uint8_t resp[64];
	size_t n = req(REMAPPR_CMD_GET_DEVICE_INFO, NULL, 0, resp, sizeof(resp));

	zassert_true(n >= REMAPPR_CONTROL_RESP_HDR_LEN + 16);
	zassert_equal(resp[0], REMAPPR_CMD_GET_DEVICE_INFO);
	zassert_equal(resp[1], 0x42, "seq echoed");
	zassert_equal(resp[2], REMAPPR_CTRL_OK);
	const uint8_t *d = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];

	zassert_equal(d[0] | (d[1] << 8), REMAPPR_CONTROL_PROTO_MIN);
	zassert_equal(d[2] | (d[3] << 8), REMAPPR_CONTROL_PROTO_MAX);
	zassert_equal(d[4] | (d[5] << 8), 2, "schema version");
	zassert_equal(d[11], 0, "no active config yet");
}

ZTEST(control, test_push_commit_activates)
{
	setup_all();
	zassert_equal(push_config(1), REMAPPR_CTRL_OK);
	zassert_equal(activate_calls, 1, "activate called once");

	/* The decoded config now drives the engine: pos0 -> A. */
	remappr_engine_key(&eng, 0, true, 0);
	zassert_true(key_down(U_A), "runtime-remapped key types A");

	/* Device info reflects the active config. */
	uint8_t resp[64];

	req(REMAPPR_CMD_GET_DEVICE_INFO, NULL, 0, resp, sizeof(resp));
	const uint8_t *d = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];

	zassert_equal(d[11], 1, "has active");
	zassert_equal(d[12] | (d[13] << 8), 1, "config version 1");
}

ZTEST(control, test_read_back_matches)
{
	setup_all();
	zassert_equal(push_config(1), REMAPPR_CTRL_OK);

	struct bb b;

	build_blob(&b, 1);

	uint8_t arg[6];
	uint8_t resp[256];

	memset(arg, 0, sizeof(arg));        /* offset 0 */
	arg[4] = (uint8_t)(b.len & 0xFF);   /* len */
	arg[5] = (uint8_t)(b.len >> 8);
	req(REMAPPR_CMD_READ_CONFIG_CHUNK, arg, sizeof(arg), resp, sizeof(resp));

	zassert_equal(resp[2], REMAPPR_CTRL_OK);
	uint16_t dlen = resp[4] | (resp[5] << 8);

	zassert_equal(dlen, b.len, "read back full blob");
	zassert_mem_equal(&resp[REMAPPR_CONTROL_RESP_HDR_LEN], b.buf, b.len,
			  "read-back bytes match committed blob");
}

ZTEST(control, test_rollback_keeps_active)
{
	setup_all();
	zassert_equal(push_config(5), REMAPPR_CTRL_OK);

	uint8_t resp[64];

	req(REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0, resp, sizeof(resp));
	zassert_equal(req(REMAPPR_CMD_ROLLBACK_CONFIG, NULL, 0, resp,
			  sizeof(resp)),
		      REMAPPR_CONTROL_RESP_HDR_LEN);
	zassert_equal(resp[2], REMAPPR_CTRL_OK);
	zassert_equal(store.active_version, 5, "active unchanged after rollback");
	zassert_equal(activate_calls, 1, "no re-activation on rollback");
}

ZTEST(control, test_stale_version_rejected)
{
	setup_all();
	zassert_equal(push_config(5), REMAPPR_CTRL_OK);
	zassert_equal(push_config(3), REMAPPR_CTRL_ERR_VERSION,
		      "older config_version refused at commit");
	zassert_equal(activate_calls, 1, "stale config not activated");
}

ZTEST(control, test_unknown_command)
{
	setup_all();
	uint8_t resp[16];
	size_t n = req(0xEE, NULL, 0, resp, sizeof(resp));

	zassert_equal(n, REMAPPR_CONTROL_RESP_HDR_LEN);
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD);
}

ZTEST(control, test_short_frame_no_reply)
{
	setup_all();
	uint8_t req2[2] = {REMAPPR_CMD_GET_DEVICE_INFO, 0};
	uint8_t resp[16];

	zassert_equal(remappr_control_dispatch(&ctrl, req2, sizeof(req2), resp,
					       sizeof(resp)),
		      0, "frame too short to parse");
}

/* ---- BLE profile-slot commands (§13, M6.3) ---- */
#include <remappr/profile_slots.h>

static struct remappr_profile_mgr profiles;
static uint32_t last_action;
static int action_calls;

static void cap_action(void *u, uint32_t a)
{ ARG_UNUSED(u); last_action = a; action_calls++; }

static void setup_profiles(uint8_t count)
{
	setup_all();
	remappr_profile_init(&profiles, count);
	last_action = 0;
	action_calls = 0;
	remappr_control_set_profiles(&ctrl, &profiles, cap_action, NULL);
}

ZTEST(control, test_profile_status_reports_slots)
{
	setup_profiles(3);

	/* Reflect some manager-side state the glue would have set. */
	remappr_profile_on_bonded(&profiles, 1);
	remappr_profile_on_connected(&profiles, 1);

	uint8_t resp[32];
	size_t n = req(REMAPPR_CMD_GET_PROFILE_STATUS, NULL, 0, resp, sizeof(resp));

	zassert_equal(resp[2], REMAPPR_CTRL_OK);
	const uint8_t *d = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];

	zassert_equal(n, REMAPPR_CONTROL_RESP_HDR_LEN + 2 + 3, "count+active+3 flags");
	zassert_equal(d[0], 3, "slot count");
	zassert_equal(d[1], 0, "active slot");
	zassert_equal(d[2], 0, "slot 0 empty");
	zassert_equal(d[3], 0x3, "slot 1 bonded+connected");
	zassert_equal(d[4], 0, "slot 2 empty");
}

ZTEST(control, test_profile_select_fires_action)
{
	setup_profiles(3);

	uint8_t resp[16];

	zassert_equal(req(REMAPPR_CMD_SELECT_PROFILE, (uint8_t[]){1}, 1, resp,
			  sizeof(resp)), REMAPPR_CONTROL_RESP_HDR_LEN);
	zassert_equal(resp[2], REMAPPR_CTRL_OK);
	zassert_equal(action_calls, 1, "glue action fired once");
	zassert_equal(last_action,
		      REMAPPR_PSLOT_ACT_STOP_ADV | REMAPPR_PSLOT_ACT_ADV_PAIRABLE);
	zassert_equal(remappr_profile_active(&profiles), 1, "active switched");
}

ZTEST(control, test_profile_clear_fires_action)
{
	setup_profiles(3);
	remappr_profile_on_bonded(&profiles, 0);
	remappr_profile_on_connected(&profiles, 0);

	uint8_t resp[16];

	req(REMAPPR_CMD_CLEAR_PROFILE, (uint8_t[]){0}, 1, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK);
	zassert_equal(last_action, REMAPPR_PSLOT_ACT_UNBOND |
				   REMAPPR_PSLOT_ACT_DISCONNECT |
				   REMAPPR_PSLOT_ACT_ADV_PAIRABLE);
	zassert_false(remappr_profile_slot(&profiles, 0)->bonded);
}

ZTEST(control, test_profile_bad_index_is_arg_error)
{
	setup_profiles(3);

	uint8_t resp[16];

	req(REMAPPR_CMD_SELECT_PROFILE, (uint8_t[]){9}, 1, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG, "out-of-range select");
	req(REMAPPR_CMD_CLEAR_PROFILE, (uint8_t[]){9}, 1, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG, "out-of-range clear");
	zassert_equal(action_calls, 0, "no action on rejected index");

	/* Missing arg byte. */
	req(REMAPPR_CMD_SELECT_PROFILE, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG, "missing index arg");
}

ZTEST(control, test_profile_commands_disabled_when_unwired)
{
	setup_all(); /* no remappr_control_set_profiles */

	uint8_t resp[16];

	req(REMAPPR_CMD_GET_PROFILE_STATUS, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD, "status w/o manager");
	req(REMAPPR_CMD_SELECT_PROFILE, (uint8_t[]){0}, 1, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD, "select w/o manager");
}

/* ---- SET_RGB (§7/§18) ---------------------------------------------------- */

static int rgb_calls;
static uint8_t rgb_last[5];
static int rgb_ret;

static int rgb_handler(void *user, uint8_t effect, uint8_t hue, uint8_t sat,
		       uint8_t val, uint8_t speed)
{
	ARG_UNUSED(user);
	rgb_last[0] = effect;
	rgb_last[1] = hue;
	rgb_last[2] = sat;
	rgb_last[3] = val;
	rgb_last[4] = speed;
	rgb_calls++;
	return rgb_ret;
}

ZTEST(control, test_set_rgb_disabled_when_unwired)
{
	setup_all(); /* no remappr_control_set_rgb_handler */

	uint8_t resp[16];
	uint8_t arg[5] = {1, 2, 3, 4, 5};

	req(REMAPPR_CMD_SET_RGB, arg, sizeof(arg), resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD, "SET_RGB w/o handler");
}

ZTEST(control, test_set_rgb_forwards_state)
{
	setup_all();
	rgb_calls = 0;
	rgb_ret = 0;
	remappr_control_set_rgb_handler(&ctrl, rgb_handler, NULL);

	uint8_t resp[16];
	uint8_t arg[5] = {3 /*rainbow*/, 0x10, 0x20, 0x30, 0x40};

	req(REMAPPR_CMD_SET_RGB, arg, sizeof(arg), resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "SET_RGB status");
	zassert_equal(rgb_calls, 1, "handler called once");
	zassert_mem_equal(rgb_last, arg, sizeof(arg), "forwarded state");
}

ZTEST(control, test_set_rgb_short_arg_is_arg_error)
{
	setup_all();
	remappr_control_set_rgb_handler(&ctrl, rgb_handler, NULL);
	rgb_calls = 0;

	uint8_t resp[16];
	uint8_t arg[4] = {1, 2, 3, 4}; /* one byte short */

	req(REMAPPR_CMD_SET_RGB, arg, sizeof(arg), resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG, "short arg");
	zassert_equal(rgb_calls, 0, "handler not called on bad arg");
}

ZTEST(control, test_set_rgb_handler_error_is_invalid)
{
	setup_all();
	rgb_ret = -1; /* e.g. unknown effect rejected downstream */
	remappr_control_set_rgb_handler(&ctrl, rgb_handler, NULL);

	uint8_t resp[16];
	uint8_t arg[5] = {0xFF, 0, 0, 0, 0};

	req(REMAPPR_CMD_SET_RGB, arg, sizeof(arg), resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_INVALID, "handler error maps to INVALID");
}

/* ---- HAPTIC_PULSE / SET_DISPLAY (§7/§18) --------------------------------- */

static int haptic_calls;
static uint8_t haptic_effect, haptic_intensity;
static uint16_t haptic_duration;
static int haptic_ret;

static int haptic_handler(void *user, uint8_t effect, uint8_t intensity,
			  uint16_t duration_ms)
{
	ARG_UNUSED(user);
	haptic_effect = effect;
	haptic_intensity = intensity;
	haptic_duration = duration_ms;
	haptic_calls++;
	return haptic_ret;
}

static int display_calls;
static uint8_t display_body[64];
static uint16_t display_body_len;
static int display_ret;

static int display_handler(void *user, const uint8_t *body, uint16_t len)
{
	ARG_UNUSED(user);
	display_body_len = len > sizeof(display_body) ? 0 : len;
	memcpy(display_body, body, display_body_len);
	display_calls++;
	return display_ret;
}

ZTEST(control, test_haptic_display_disabled_when_unwired)
{
	setup_all(); /* neither handler wired */

	uint8_t resp[16];
	uint8_t harg[4] = {1, 200, 50, 0};
	uint8_t darg[5] = {0, 0, 2, 'h', 'i'};

	req(REMAPPR_CMD_HAPTIC_PULSE, harg, sizeof(harg), resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD, "HAPTIC_PULSE w/o handler");
	req(REMAPPR_CMD_SET_DISPLAY, darg, sizeof(darg), resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD, "SET_DISPLAY w/o handler");
}

ZTEST(control, test_haptic_forwards_trigger)
{
	setup_all();
	haptic_calls = 0;
	haptic_ret = 0;
	remappr_control_set_haptic_handler(&ctrl, haptic_handler, NULL);

	uint8_t resp[16];
	uint8_t arg[4] = {2 /*double click*/, 0xC0, 0x2C, 0x01}; /* 300 ms LE */

	req(REMAPPR_CMD_HAPTIC_PULSE, arg, sizeof(arg), resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "HAPTIC_PULSE status");
	zassert_equal(haptic_calls, 1, "handler called once");
	zassert_equal(haptic_effect, 2, "effect");
	zassert_equal(haptic_intensity, 0xC0, "intensity");
	zassert_equal(haptic_duration, 300, "duration LE-decoded");

	/* Handler rejection (e.g. unknown effect) maps to ERR_INVALID. */
	haptic_ret = -1;
	req(REMAPPR_CMD_HAPTIC_PULSE, arg, sizeof(arg), resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_INVALID, "handler reject");

	/* Short arg is ERR_ARG before the handler runs. */
	haptic_calls = 0;
	req(REMAPPR_CMD_HAPTIC_PULSE, arg, 3, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG, "short arg");
	zassert_equal(haptic_calls, 0, "handler not called on a short arg");
}

ZTEST(control, test_set_display_forwards_body)
{
	setup_all();
	display_calls = 0;
	display_ret = 0;
	remappr_control_set_display_handler(&ctrl, display_handler, NULL);

	uint8_t resp[16];
	uint8_t arg[8] = {1 /*slot*/, 0 /*flags*/, 5 /*len*/,
			  'h', 'e', 'l', 'l', 'o'};

	req(REMAPPR_CMD_SET_DISPLAY, arg, sizeof(arg), resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "SET_DISPLAY status");
	zassert_equal(display_calls, 1, "handler called once");
	zassert_equal(display_body_len, sizeof(arg), "raw body length");
	zassert_mem_equal(display_body, arg, sizeof(arg), "raw body verbatim");

	/* Handler rejection (bad slot / oversized text) maps to ERR_INVALID. */
	display_ret = -1;
	req(REMAPPR_CMD_SET_DISPLAY, arg, sizeof(arg), resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_INVALID, "handler reject");

	/* A frame shorter than the fixed header is ERR_ARG. */
	display_calls = 0;
	req(REMAPPR_CMD_SET_DISPLAY, arg, 2, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG, "short arg");
	zassert_equal(display_calls, 0, "handler not called on a short arg");
}

/* ---- GET_ERROR_COUNTERS (§20) --------------------------------------------- */

static struct remappr_control_err_counters ec_snapshot;
static int ec_ret;

static int ec_source(void *user, struct remappr_control_err_counters *out)
{
	ARG_UNUSED(user);
	*out = ec_snapshot;
	return ec_ret;
}

ZTEST(control, test_error_counters_verb)
{
	setup_all(); /* no source wired yet */

	uint8_t resp[32];

	req(REMAPPR_CMD_GET_ERROR_COUNTERS, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD, "verb w/o source");

	/* Wired: the snapshot encodes as version|flags|u32|u16|u16 (LE). */
	ec_snapshot = (struct remappr_control_err_counters){
		.radio_valid = true,
		.mic_fail = 0x01020304,
		.tx_chan_fail = 0x0506,
		.link_resync = 0x0708,
	};
	ec_ret = 0;
	remappr_control_set_err_counters_source(&ctrl, ec_source, NULL);

	size_t n = req(REMAPPR_CMD_GET_ERROR_COUNTERS, NULL, 0, resp,
		       sizeof(resp));

	zassert_equal(n, REMAPPR_CONTROL_RESP_HDR_LEN +
			      REMAPPR_CONTROL_ERR_COUNTERS_LEN);
	zassert_equal(resp[2], REMAPPR_CTRL_OK);

	const uint8_t *d = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];

	zassert_equal(d[0], 1, "reply format version");
	zassert_equal(d[1], REMAPPR_CONTROL_ERR_F_RADIO_VALID, "valid flag");
	zassert_equal((uint32_t)d[2] | ((uint32_t)d[3] << 8) |
			      ((uint32_t)d[4] << 16) | ((uint32_t)d[5] << 24),
		      0x01020304, "mic_fail LE");
	zassert_equal(d[6] | (d[7] << 8), 0x0506, "tx_chan_fail LE");
	zassert_equal(d[8] | (d[9] << 8), 0x0708, "link_resync LE");

	/* An invalid radio (split tier / wired-only) encodes zeros, flag clear. */
	ec_snapshot = (struct remappr_control_err_counters){0};
	req(REMAPPR_CMD_GET_ERROR_COUNTERS, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[REMAPPR_CONTROL_RESP_HDR_LEN + 1], 0, "flag clear");

	/* A failing source maps to ERR_STATE. */
	ec_ret = -1;
	req(REMAPPR_CMD_GET_ERROR_COUNTERS, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_STATE, "source failure");
}

ZTEST(control, test_error_counters_relay_tail)
{
	setup_all();

	ec_snapshot = (struct remappr_control_err_counters){
		.radio_valid = true,
		.mic_fail = 3,
		.relay_valid = true,
	};
	for (size_t i = 0; i < REMAPPR_RELAY_STAT_COUNT; i++) {
		ec_snapshot.relay[i] = (uint16_t)(0x0100U + i);
	}
	ec_ret = 0;
	remappr_control_set_err_counters_source(&ctrl, ec_source, NULL);

	/* Room for it: the tail follows the v1 body, one u16 LE per outcome in
	 * enum order, flagged; the version stays 1. */
	uint8_t resp[64];
	size_t n = req(REMAPPR_CMD_GET_ERROR_COUNTERS, NULL, 0, resp,
		       sizeof(resp));
	const uint8_t *d = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];

	zassert_equal(resp[2], REMAPPR_CTRL_OK);
	zassert_equal(n, REMAPPR_CONTROL_RESP_HDR_LEN +
			      REMAPPR_CONTROL_ERR_COUNTERS_LEN +
			      REMAPPR_CONTROL_ERR_RELAY_TAIL_LEN);
	zassert_equal(d[0], 1, "version unchanged");
	zassert_equal(d[1], REMAPPR_CONTROL_ERR_F_RADIO_VALID |
				    REMAPPR_CONTROL_ERR_F_RELAY_VALID);
	zassert_equal(d[2], 3, "v1 body intact");
	for (size_t i = 0; i < REMAPPR_RELAY_STAT_COUNT; i++) {
		const uint8_t *t = &d[REMAPPR_CONTROL_ERR_COUNTERS_LEN + 2U * i];

		zassert_equal(t[0] | (t[1] << 8), 0x0100U + i, "relay[%u]", i);
	}

	/* No room (a sealed single-frame reply): body only, flag clear. */
	uint8_t small[REMAPPR_CONTROL_RESP_HDR_LEN + REMAPPR_CONTROL_ERR_COUNTERS_LEN];

	n = req(REMAPPR_CMD_GET_ERROR_COUNTERS, NULL, 0, small, sizeof(small));
	zassert_equal(small[2], REMAPPR_CTRL_OK);
	zassert_equal(n, sizeof(small), "tail left out");
	zassert_equal(small[REMAPPR_CONTROL_RESP_HDR_LEN + 1],
		      REMAPPR_CONTROL_ERR_F_RADIO_VALID, "relay flag clear");
}

/* ---- GET_CAPABILITIES (§18, M12.4) -------------------------------------- */

static uint32_t resp_u32(const uint8_t *resp)
{
	const uint8_t *d = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];

	return (uint32_t)d[0] | ((uint32_t)d[1] << 8) | ((uint32_t)d[2] << 16) |
	       ((uint32_t)d[3] << 24);
}

ZTEST(control, test_capabilities_reflect_wired_handlers)
{
	setup_all(); /* nothing optional wired */

	uint8_t resp[32];
	size_t n = req(REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp, sizeof(resp));

	zassert_equal(n, REMAPPR_CONTROL_RESP_HDR_LEN + 4, "u32 bitmask");
	zassert_equal(resp[2], REMAPPR_CTRL_OK);
	zassert_equal(resp_u32(resp), (uint32_t)REMAPPR_CTRL_VERB_CAP_CONFIG,
		      "config always, nothing else wired");

	/* Wire each optional handler -> its bit turns on. */
	remappr_profile_init(&profiles, 2);
	remappr_control_set_profiles(&ctrl, &profiles, cap_action, NULL);
	remappr_control_set_rgb_handler(&ctrl, rgb_handler, NULL);
	remappr_control_set_haptic_handler(&ctrl, haptic_handler, NULL);
	remappr_control_set_display_handler(&ctrl, display_handler, NULL);

	req(REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp_u32(resp),
		      (uint32_t)(REMAPPR_CTRL_VERB_CAP_CONFIG | REMAPPR_CTRL_VERB_CAP_PROFILES |
				 REMAPPR_CTRL_VERB_CAP_RGB | REMAPPR_CTRL_VERB_CAP_HAPTIC |
				 REMAPPR_CTRL_VERB_CAP_DISPLAY),
		      "profiles + rgb + haptic + display bits set");
}

/* ---- runtime layer ops (§28, M12.4) ------------------------------------- */

static int tl_set_base(void *u, uint8_t layer)
{
	return remappr_engine_set_base_layer((struct remappr_engine *)u, layer)
		       ? 0
		       : -1;
}

static void tl_get_state(void *u, uint8_t *base, uint8_t *active,
			 uint8_t *count)
{
	struct remappr_engine *e = u;

	*base = remappr_engine_base_layer(e);
	*active = remappr_engine_active_layer(e);
	*count = remappr_engine_num_layers(e);
}

static const struct remappr_control_layer_ops test_layer_ops = {
	.set_base = tl_set_base, .get_state = tl_get_state,
};

static struct remappr_behavior ml_cells[3];
static struct remappr_keymap ml_km;

/* 3-layer, 1-position keymap on the real engine, with layer ops wired. */
static void setup_layers(void)
{
	setup_all();
	ml_cells[0] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_A};
	ml_cells[1] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_Z};
	ml_cells[2] = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_Z};
	ml_km = (struct remappr_keymap){
		.cells = ml_cells, .num_layers = 3, .num_positions = 1,
		.default_tapping_term_ms = 200,
	};
	remappr_engine_set_keymap(&eng, &ml_km);
	remappr_control_set_layer_ops(&ctrl, &test_layer_ops, &eng);
}

ZTEST(control, test_set_base_layer_switches)
{
	setup_layers();

	uint8_t resp[32];

	req(REMAPPR_CMD_SET_BASE_LAYER, (uint8_t[]){2}, 1, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "set base layer 2");
	zassert_equal(remappr_engine_base_layer(&eng), 2, "engine base switched");

	size_t n = req(REMAPPR_CMD_GET_LAYER_STATE, NULL, 0, resp, sizeof(resp));

	zassert_equal(n, REMAPPR_CONTROL_RESP_HDR_LEN +
				 REMAPPR_CONTROL_LAYER_STATE_LEN);
	zassert_equal(resp[2], REMAPPR_CTRL_OK);
	const uint8_t *d = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];

	zassert_equal(d[0], 2, "base");
	zassert_equal(d[1], 2, "active (no momentary stack)");
	zassert_equal(d[2], 3, "layer count");
}

ZTEST(control, test_set_base_layer_out_of_range)
{
	setup_layers();

	uint8_t resp[32];

	req(REMAPPR_CMD_SET_BASE_LAYER, (uint8_t[]){3}, 1, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG, "layer >= count refused");
	zassert_equal(remappr_engine_base_layer(&eng), 0, "base unchanged");

	/* Missing arg byte. */
	req(REMAPPR_CMD_SET_BASE_LAYER, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG, "missing layer arg");
}

/* ---- unicode input method (§5.2-E) --------------------------------------- */

static uint8_t g_uni_mode;
static uint8_t g_uni_persisted;

static void test_uni_get(void *user, uint8_t *mode, uint8_t *supported)
{
	ARG_UNUSED(user);
	*mode = g_uni_mode;
	*supported = 0x1FU; /* NONE + the four methods */
}

static int test_uni_set(void *user, uint8_t mode)
{
	ARG_UNUSED(user);
	if (mode > REMAPPR_UNICODE_WINCOMPOSE) {
		return -EINVAL;
	}
	g_uni_mode = mode;
	g_uni_persisted++;
	return 0;
}

static const struct remappr_control_unicode_ops test_unicode_ops = {
	.get = test_uni_get,
	.set = test_uni_set,
};

static void setup_unicode(void)
{
	setup_all();
	g_uni_mode = REMAPPR_UNICODE_NONE;
	g_uni_persisted = 0;
	remappr_control_set_unicode_ops(&ctrl, &test_unicode_ops, NULL);
}

ZTEST(control, test_unicode_mode_round_trip)
{
	setup_unicode();

	uint8_t resp[32];

	req(REMAPPR_CMD_SET_UNICODE_MODE, (uint8_t[]){REMAPPR_UNICODE_MACOS}, 1,
	    resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "mode selected");
	zassert_equal(g_uni_mode, REMAPPR_UNICODE_MACOS, "op saw the mode");
	zassert_equal(g_uni_persisted, 1, "and persisted it once");

	size_t n = req(REMAPPR_CMD_GET_UNICODE_MODE, NULL, 0, resp, sizeof(resp));

	zassert_equal(n, REMAPPR_CONTROL_RESP_HDR_LEN +
				 REMAPPR_CONTROL_UNICODE_MODE_LEN);
	zassert_equal(resp[2], REMAPPR_CTRL_OK);

	const uint8_t *d = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];

	zassert_equal(d[0], REMAPPR_UNICODE_MACOS, "reads back the selection");
	zassert_equal(d[1], 0x1FU, "supported bitmask reported");
}

ZTEST(control, test_unicode_mode_rejects_unknown_method)
{
	setup_unicode();

	uint8_t resp[32];

	req(REMAPPR_CMD_SET_UNICODE_MODE, (uint8_t[]){99}, 1, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG, "unknown method refused");
	zassert_equal(g_uni_mode, REMAPPR_UNICODE_NONE, "selection unchanged");

	req(REMAPPR_CMD_SET_UNICODE_MODE, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG, "missing mode arg");
}

ZTEST(control, test_unicode_verbs_disabled_when_unwired)
{
	setup_all(); /* no remappr_control_set_unicode_ops */

	uint8_t resp[32];

	req(REMAPPR_CMD_GET_UNICODE_MODE, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD, "get w/o ops");
	req(REMAPPR_CMD_SET_UNICODE_MODE, (uint8_t[]){1}, 1, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD, "set w/o ops");

	req(REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp, sizeof(resp));
	zassert_false(resp_u32(resp) & REMAPPR_CTRL_VERB_CAP_UNICODE,
		      "no UNICODE cap");
}

ZTEST(control, test_unicode_cap_set_when_wired)
{
	setup_unicode();

	uint8_t resp[32];

	req(REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp, sizeof(resp));
	zassert_true(resp_u32(resp) & REMAPPR_CTRL_VERB_CAP_UNICODE,
		     "UNICODE cap set");
}

ZTEST(control, test_layer_verbs_disabled_when_unwired)
{
	setup_all(); /* no remappr_control_set_layer_ops */

	uint8_t resp[32];

	req(REMAPPR_CMD_SET_BASE_LAYER, (uint8_t[]){0}, 1, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD, "set w/o ops");
	req(REMAPPR_CMD_GET_LAYER_STATE, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD, "get w/o ops");

	/* And the capability bit stays clear. */
	req(REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp, sizeof(resp));
	zassert_false(resp_u32(resp) & REMAPPR_CTRL_VERB_CAP_LAYERS, "no LAYERS cap");
}

ZTEST(control, test_layer_cap_set_when_wired)
{
	setup_layers();

	uint8_t resp[32];

	req(REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp, sizeof(resp));
	zassert_true(resp_u32(resp) & REMAPPR_CTRL_VERB_CAP_LAYERS, "LAYERS cap set");
}

/* ---- radio unpair (P1 node re-pair) ------------------------------------ */

static int up_calls;
static int up_ret;

static int tl_unpair(void *u)
{
	ARG_UNUSED(u);
	up_calls++;
	return up_ret;
}

ZTEST(control, test_unpair_fires_hook)
{
	setup_all();
	up_calls = 0;
	up_ret = 0;
	remappr_control_set_unpair(&ctrl, tl_unpair, NULL);

	uint8_t resp[32];
	size_t n = req(REMAPPR_CMD_UNPAIR_RADIO, NULL, 0, resp, sizeof(resp));

	zassert_equal(n, REMAPPR_CONTROL_RESP_HDR_LEN, "status-only reply, no data");
	/* Golden wire opcode: UNPAIR_RADIO is frozen at 0x18 (COMMON). */
	zassert_equal(resp[0], 0x18, "wire opcode frozen at 0x18");
	zassert_equal(resp[0], REMAPPR_CMD_UNPAIR_RADIO, "opcode echoed");
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "unpair ok");
	zassert_equal(up_calls, 1, "hook fired exactly once");
}

ZTEST(control, test_unpair_hook_error_is_state)
{
	setup_all();
	up_calls = 0;
	up_ret = -1; /* e.g. the link enqueue queue is full */
	remappr_control_set_unpair(&ctrl, tl_unpair, NULL);

	uint8_t resp[32];
	req(REMAPPR_CMD_UNPAIR_RADIO, NULL, 0, resp, sizeof(resp));

	zassert_equal(resp[2], REMAPPR_CTRL_ERR_STATE, "hook failure -> ERR_STATE");
	zassert_equal(up_calls, 1, "hook attempted once");
}

ZTEST(control, test_unpair_disabled_when_unwired)
{
	setup_all(); /* no remappr_control_set_unpair */

	uint8_t resp[32];
	req(REMAPPR_CMD_UNPAIR_RADIO, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD, "unpair w/o hook -> ERR_CMD");

	/* And the capability bit stays clear. */
	req(REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp, sizeof(resp));
	zassert_false(resp_u32(resp) & REMAPPR_CTRL_VERB_CAP_PAIRING, "no PAIRING cap");
}

ZTEST(control, test_unpair_cap_set_when_wired)
{
	setup_all();
	up_ret = 0;
	remappr_control_set_unpair(&ctrl, tl_unpair, NULL);

	uint8_t resp[32];
	req(REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp, sizeof(resp));
	zassert_true(resp_u32(resp) & REMAPPR_CTRL_VERB_CAP_PAIRING, "PAIRING cap set");
}

#ifdef CONFIG_REMAPPR_DIAGNOSTICS
/* ---- diagnostics (§20, Phase H) ---------------------------------------- */

static int diag_fill_ok(void *user, struct remappr_diagnostics *out)
{
	ARG_UNUSED(user);
	memset(out, 0, sizeof(*out));
	out->role            = 2;
	out->personality     = 1;
	out->safe_mode       = true;
	out->boot_attempts   = 0x0102;
	out->reset_cause     = 0x00000008; /* RESET_POR */
	out->config_version  = 0x11223344;
	out->module_count    = 3;
	out->enabled_modules = 0x0000000A;
	out->stack_min_free  = 0x0240;
	out->reset_cause_valid = true;
	out->stack_valid     = true;
	return 0;
}

static int diag_fill_fail(void *user, struct remappr_diagnostics *out)
{
	ARG_UNUSED(user);
	ARG_UNUSED(out);
	return -1;
}

ZTEST(control, test_diagnostics_disabled_when_unwired)
{
	setup_all(); /* no diag source */

	uint8_t resp[80];

	req(REMAPPR_CMD_GET_DIAGNOSTICS, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD, "diag w/o source");

	req(REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp, sizeof(resp));
	zassert_false(resp_u32(resp) & REMAPPR_CTRL_VERB_CAP_DIAGNOSTICS, "no DIAG cap");
}

ZTEST(control, test_diagnostics_returns_frame)
{
	setup_all();
	remappr_control_set_diag_source(&ctrl, diag_fill_ok, NULL);

	uint8_t resp[80];
	size_t n = req(REMAPPR_CMD_GET_DIAGNOSTICS, NULL, 0, resp, sizeof(resp));

	zassert_equal(resp[2], REMAPPR_CTRL_OK);
	zassert_equal(n, REMAPPR_CONTROL_RESP_HDR_LEN + REMAPPR_DIAG_WIRE_LEN,
		      "full diagnostics frame");

	struct remappr_diagnostics got;

	zassert_equal(remappr_diagnostics_decode(
			      &resp[REMAPPR_CONTROL_RESP_HDR_LEN],
			      REMAPPR_DIAG_WIRE_LEN, &got),
		      REMAPPR_DIAG_OK);
	zassert_equal(got.role, 2);
	zassert_equal(got.personality, 1);
	zassert_true(got.safe_mode);
	zassert_equal(got.config_version, 0x11223344);
	zassert_equal(got.module_count, 3);
	zassert_equal(got.enabled_modules, 0x0000000A);
	zassert_true(got.reset_cause_valid);

	/* capability bit now reflects the wired source */
	req(REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp, sizeof(resp));
	zassert_true(resp_u32(resp) & REMAPPR_CTRL_VERB_CAP_DIAGNOSTICS, "DIAG cap set");
}

ZTEST(control, test_diagnostics_source_error_is_state)
{
	setup_all();
	remappr_control_set_diag_source(&ctrl, diag_fill_fail, NULL);

	uint8_t resp[80];

	req(REMAPPR_CMD_GET_DIAGNOSTICS, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_STATE, "source failure -> STATE");
}
#endif /* CONFIG_REMAPPR_DIAGNOSTICS */

/* ---- Universal (RUCP) request-response — Phase 1, direct-attach (§13.5) ----
 * tests/control has no CONFIG_REMAPPR_CONTROL_AUTH, so these exercise the
 * plaintext 0xE2/UCH path; the sealed round-trip lives in tests/control_auth. */

/* A universal response is [0xE2][UCH:8][inner resp]. */
#define URESP_INNER (1 + REMAPPR_UCH_LEN)
#define URESP_DATA  (URESP_INNER + REMAPPR_CONTROL_RESP_HDR_LEN)
#define uni_status(resp) ((resp)[URESP_INNER + 2])
#define uni_data(resp)   (&(resp)[URESP_DATA])

static uint16_t rd16(const uint8_t *p)
{ return (uint16_t)(p[0] | (p[1] << 8)); }

static uint32_t rd32(const uint8_t *p)
{ return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
	 ((uint32_t)p[3] << 24); }

/* Build [0xE2][UCH ns,rid,flags=0,target=0,reserved=0][inner cmd|seq|arglen|arg]
 * and dispatch it through the universal router. */
static size_t req_uch(uint8_t ns, uint8_t request_id, uint8_t cmd,
		      const uint8_t *arg, uint16_t arg_len, uint8_t *resp,
		      size_t cap)
{
	uint8_t buf[1024];

	buf[0] = REMAPPR_CONTROL_UNIVERSAL_TAG;
	buf[1] = REMAPPR_UCH_VERSION;
	buf[2] = ns;
	buf[3] = 0;            /* flags */
	buf[4] = request_id;
	buf[5] = 0; buf[6] = 0; /* target_node = 0 (direct attach)        */
	buf[7] = 0; buf[8] = 0; /* reserved = 0                           */
	buf[9] = cmd;
	buf[10] = 0x42;        /* inner seq */
	buf[11] = (uint8_t)(arg_len & 0xFF);
	buf[12] = (uint8_t)(arg_len >> 8);
	if (arg_len != 0U && arg != NULL) { /* NULL too: GCC's constprop clone */
		memcpy(&buf[13], arg, arg_len);
	}
	return remappr_control_dispatch_universal(&ctrl, buf, 13U + arg_len, resp,
						  cap);
}

ZTEST(control, test_uch_peel_and_namespace_routing)
{
	setup_all();
	uint8_t resp[128];
	size_t n = req_uch(REMAPPR_NS_COMMON, 0x17, REMAPPR_CMD_GET_DEVICE_INFO,
			   NULL, 0, resp, sizeof(resp));

	zassert_true(n >= URESP_DATA + 16, "device-info payload present");
	zassert_equal(resp[0], REMAPPR_CONTROL_UNIVERSAL_TAG, "0xE2 tag");
	zassert_equal(resp[1], REMAPPR_UCH_VERSION, "UCH version");
	zassert_equal(resp[2], REMAPPR_NS_COMMON, "namespace echoed");
	zassert_true(resp[3] & REMAPPR_UCH_FLAG_RESP, "RESP flag set");
	zassert_equal(resp[4], 0x17, "request_id echoed");
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK, "inner status OK");
	zassert_equal(rd16(&uni_data(resp)[2]), REMAPPR_CONTROL_PROTO_MAX,
		      "proto_max == 2 in device-info");
}

/* N2b: a plaintext universal frame with target_node != 0 is REJECTED on the
 * direct entry (the Phase-1 direct-attach invariant) but ACCEPTED on the relayed
 * entry — the dongle routed it here on our short-id over the authenticated radio
 * session, so the relay leg authenticates the target. This replaces the app-side
 * outer-target rewrite (radio_normalize_relayed_target). */
ZTEST(control, test_relayed_target_accepted_direct_rejected)
{
	setup_all();
	uint8_t buf[64];
	uint8_t resp[128];

	buf[0] = REMAPPR_CONTROL_UNIVERSAL_TAG;
	buf[1] = REMAPPR_UCH_VERSION;
	buf[2] = REMAPPR_NS_COMMON;
	buf[3] = 0;                /* flags = 0 */
	buf[4] = 0x21;             /* request_id (not NONE, so errors reply) */
	buf[5] = 0x05; buf[6] = 0; /* target_node = 5 (a dongle-routed short-id) */
	buf[7] = 0; buf[8] = 0;    /* reserved = 0 */
	buf[9] = REMAPPR_CMD_GET_DEVICE_INFO;
	buf[10] = 0x42;            /* inner seq */
	buf[11] = 0; buf[12] = 0;  /* arg_len = 0 */

	/* Direct entry: target != 0 violates the direct-attach invariant -> ERR_CMD. */
	size_t nd = remappr_control_dispatch_universal(&ctrl, buf, 13U, resp,
						       sizeof(resp));
	zassert_true(nd > 0, "direct dispatch replies (request_id != NONE)");
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD,
		      "direct entry must reject a non-zero target");

	/* Relayed entry: the same frame is accepted and the verb runs. */
	size_t nr = remappr_control_dispatch_universal_relayed(&ctrl, buf, 13U, resp,
							       sizeof(resp));
	zassert_true(nr >= URESP_DATA + 16, "relayed device-info payload present");
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK,
		      "relayed entry accepts the dongle-routed target");
}

ZTEST(control, test_unknown_namespace_returns_err_cmd)
{
	setup_all();
	uint8_t resp[64];

	req_uch(0x7F, 0x01, REMAPPR_CMD_GET_DEVICE_INFO, NULL, 0, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD,
		      "unknown namespace -> ERR_CMD (§5.1)");
}

ZTEST(control, test_unknown_opcode_in_known_namespace_returns_err_cmd)
{
	setup_all();
	uint8_t resp[64];

	req_uch(REMAPPR_NS_COMMON, 0x01, 0x99, NULL, 0, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD,
		      "unknown opcode in COMMON -> ERR_CMD (default-deny)");
}

/* ---- GET_CLUSTER_DIAG + RUCP events (§N4b-3) ---------------------------- */

static struct remappr_control_cluster_diag cd_snapshot;
static int cd_ret;

static int cd_source(void *user, struct remappr_control_cluster_diag *out)
{
	ARG_UNUSED(user);
	*out = cd_snapshot;
	return cd_ret;
}

ZTEST(control, test_cluster_diag_verb)
{
	setup_all(); /* no source wired yet */

	uint8_t resp[64];

	req(REMAPPR_CMD_GET_CLUSTER_DIAG, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD, "verb without a source");

	/* Wired: local coordinator + two peers (one ready+seen follower, one unseen
	 * coordinator with a term + BUSY flag). */
	cd_snapshot = (struct remappr_control_cluster_diag){
		.local_role = 1, .local_flags = 0, .local_term = 0, .peer_count = 2,
	};
	cd_snapshot.peers[0] = (struct remappr_control_cluster_peer){
		.role = 0, .ready = true, .seen = true,
	};
	cd_snapshot.peers[1] = (struct remappr_control_cluster_peer){
		.role = 1, .term = 5, .hb_flags = 0x01,
	};
	cd_ret = 0;
	remappr_control_set_cluster_diag_source(&ctrl, cd_source, NULL);

	size_t n = req(REMAPPR_CMD_GET_CLUSTER_DIAG, NULL, 0, resp, sizeof(resp));
	/* A mode-A build appends the drop-counter tail after the peers. */
	size_t tail = IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD) ?
			      REMAPPR_CONTROL_CLUSTER_DIAG_TAIL_LEN : 0U;

	zassert_equal(n, REMAPPR_CONTROL_RESP_HDR_LEN +
			      REMAPPR_CONTROL_CLUSTER_DIAG_HDR_LEN +
			      2 * REMAPPR_CONTROL_CLUSTER_DIAG_PEER_LEN + tail,
		      "reply length");
	zassert_equal(resp[2], REMAPPR_CTRL_OK);

	const uint8_t *d = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];

	zassert_equal(d[0], 1, "reply format version");
	zassert_equal(d[1], 1, "local role coordinator");
	zassert_equal(d[2], 0, "local flags reserved");
	zassert_equal(d[3] | (d[4] << 8), 0, "local term reserved");
	zassert_equal(d[5], 2, "peer count");

	const uint8_t *p0 = &d[REMAPPR_CONTROL_CLUSTER_DIAG_HDR_LEN];

	zassert_equal(p0[0], REMAPPR_CONTROL_CLUSTER_PEER_F_READY |
			     REMAPPR_CONTROL_CLUSTER_PEER_F_SEEN, "peer0 ready+seen");
	zassert_equal(p0[1], 0, "peer0 role follower");

	const uint8_t *p1 = p0 + REMAPPR_CONTROL_CLUSTER_DIAG_PEER_LEN;

	zassert_equal(p1[0], 0, "peer1 not ready, not seen");
	zassert_equal(p1[1], 1, "peer1 role coordinator");
	zassert_equal(p1[2] | (p1[3] << 8), 5, "peer1 term LE");
	zassert_equal(p1[4], 0x01, "peer1 hb_flags");

	/* A failing source maps to ERR_STATE; the peer cap clamps an over-count. */
	cd_ret = -1;
	req(REMAPPR_CMD_GET_CLUSTER_DIAG, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_STATE, "source failure");
}

ZTEST(control, test_subscribe_events_and_role_event)
{
	setup_all();

	uint8_t resp[64];
	uint8_t frame[64];
	uint8_t payload[REMAPPR_CONTROL_EVENT_ROLE_LEN] = {1, 0, 0, 0};

	/* Before any subscription, the encoder emits nothing. */
	zassert_equal(remappr_control_encode_event(&ctrl, REMAPPR_NS_COMMON,
			REMAPPR_CONTROL_EVT_CLASS_ROLE, REMAPPR_CONTROL_EVENT_ROLE,
			payload, sizeof(payload), frame, sizeof(frame)),
		      0, "no emit before subscribe");

	/* SUBSCRIBE_EVENTS(ROLE) via the universal router; reply echoes the active
	 * mask (AND-ed to the supported classes). */
	uint8_t sub[4] = {REMAPPR_CONTROL_EVT_CLASS_ROLE, 0, 0, 0};

	req_uch(REMAPPR_NS_COMMON, 0x11, REMAPPR_CMD_SUBSCRIBE_EVENTS, sub,
		sizeof(sub), resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK, "subscribe OK");

	const uint8_t *sd = uni_data(resp);

	zassert_equal((uint32_t)sd[0] | ((uint32_t)sd[1] << 8) |
			      ((uint32_t)sd[2] << 16) | ((uint32_t)sd[3] << 24),
		      REMAPPR_CONTROL_EVT_CLASS_ROLE, "active mask == ROLE");

	/* Now the encoder frames a UCH(EVENT) with the ROLE payload. */
	size_t fn = remappr_control_encode_event(&ctrl, REMAPPR_NS_COMMON,
			REMAPPR_CONTROL_EVT_CLASS_ROLE, REMAPPR_CONTROL_EVENT_ROLE,
			payload, sizeof(payload), frame, sizeof(frame));

	zassert_equal(fn, 1U + REMAPPR_UCH_LEN + REMAPPR_CONTROL_EVENT_HDR_LEN +
			      REMAPPR_CONTROL_EVENT_ROLE_LEN, "event frame length");
	zassert_equal(frame[0], REMAPPR_CONTROL_UNIVERSAL_TAG, "0xE2 tag");
	zassert_equal(frame[1], REMAPPR_UCH_VERSION, "UCH version");
	zassert_equal(frame[2], REMAPPR_NS_COMMON, "namespace");
	zassert_true(frame[3] & REMAPPR_UCH_FLAG_EVENT, "EVENT flag set");
	zassert_false(frame[3] & REMAPPR_UCH_FLAG_RESP, "not a RESP");

	const uint8_t *ev = &frame[1 + REMAPPR_UCH_LEN];

	zassert_equal(ev[0], REMAPPR_CONTROL_EVENT_ROLE, "event id");
	zassert_equal(ev[2] | (ev[3] << 8), REMAPPR_CONTROL_EVENT_ROLE_LEN, "len");
	zassert_equal(ev[REMAPPR_CONTROL_EVENT_HDR_LEN], 1, "role payload byte");

	/* An unsupported class is dropped from the accepted mask. */
	uint8_t bogus[4] = {0, 0, 0, 0x80};

	req_uch(REMAPPR_NS_COMMON, 0x12, REMAPPR_CMD_SUBSCRIBE_EVENTS, bogus,
		sizeof(bogus), resp, sizeof(resp));
	sd = uni_data(resp);
	zassert_equal(sd[3], 0, "unsupported class not accepted");

	/* UNSUBSCRIBE(ROLE) clears it; the encoder goes quiet again. */
	uint8_t un[4] = {REMAPPR_CONTROL_EVT_CLASS_ROLE, 0, 0, 0};

	req_uch(REMAPPR_NS_COMMON, 0x13, REMAPPR_CMD_UNSUBSCRIBE, un, sizeof(un),
		resp, sizeof(resp));
	zassert_equal(remappr_control_encode_event(&ctrl, REMAPPR_NS_COMMON,
			REMAPPR_CONTROL_EVT_CLASS_ROLE, REMAPPR_CONTROL_EVENT_ROLE,
			payload, sizeof(payload), frame, sizeof(frame)),
		      0, "no emit after unsubscribe");
}

ZTEST(control, test_get_personality_map_common_0x04)
{
	setup_all();
	uint8_t resp[128];
	size_t n = req_uch(REMAPPR_NS_COMMON, 0x05, REMAPPR_CMD_GET_PERSONALITY_MAP,
			   NULL, 0, resp, sizeof(resp));

	zassert_true(n >= URESP_DATA + 8, "personality-map payload present");
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	const uint8_t *d = uni_data(resp);

	zassert_equal(d[2], REMAPPR_UCH_VERSION, "proto_major == 2");
	zassert_true(d[3] >= 1, "at least one namespace served");
	zassert_equal(d[4], REMAPPR_NS_COMMON, "first served namespace is COMMON");
}

/* §3.4: the function_bits, cluster_id and uid tails follow hw_caps, so a v1
 * client that stops at hw_caps reads the same bytes as before. */
ZTEST(control, test_personality_map_function_bits_tail)
{
	setup_all();
	uint8_t resp[128];

	req_uch(REMAPPR_NS_COMMON, 0x05, REMAPPR_CMD_GET_PERSONALITY_MAP, NULL, 0, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);

	const uint8_t *d = uni_data(resp);
	const size_t hw_caps_at = 4U + 3U * d[3];
	const uint16_t dlen = rd16(&resp[URESP_INNER + 4]);

	const size_t tail = hw_caps_at + 4U + 4U; /* after function_bits */
	uint8_t uid[REMAPPR_NODE_UID_LEN];

	zassert_ok(remappr_node_uid(uid), "native_sim has a chip id");
	zassert_equal(dlen, tail + 8U + 1U + REMAPPR_NODE_UID_LEN,
		      "hw_caps, function_bits, cluster_id, uid_len, uid");
	zassert_equal(sys_get_le32(&d[hw_caps_at + 4U]), REMAPPR_FUNCTION_BITS,
		      "function_bits");
	zassert_equal(sys_get_le64(&d[tail]), 0U, "no cluster runtime: id 0");
	zassert_equal(d[tail + 8U], REMAPPR_NODE_UID_LEN, "uid_len");
	zassert_mem_equal(&d[tail + 9U], uid, REMAPPR_NODE_UID_LEN, "uid");
}

/* The bit values are a wire ABI (mirrored in remappr_proto.py and protocol.ts). */
ZTEST(control, test_function_bits_are_frozen)
{
	zassert_equal(REMAPPR_FN_KBD, 0x01U);
	zassert_equal(REMAPPR_FN_CONSUMER, 0x02U);
	zassert_equal(REMAPPR_FN_SYSCTRL, 0x04U);
	zassert_equal(REMAPPR_FN_POINTER, 0x08U);
	zassert_equal(REMAPPR_FN_GAMEPAD, 0x10U);
}

ZTEST(control, test_get_manifest_common_0x05)
{
	setup_all();
	uint8_t resp[256];
	size_t n = req_uch(REMAPPR_NS_COMMON, 0x06, REMAPPR_CMD_GET_MANIFEST, NULL,
			   0, resp, sizeof(resp));

	zassert_true(n >= URESP_DATA + 8, "manifest TLV present");
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	const uint8_t *d = uni_data(resp);

	zassert_equal(rd16(&d[0]), 1, "first TLV is NS_DESC (type 1)");
	zassert_equal(d[4], REMAPPR_NS_COMMON, "first NS_DESC is COMMON");
}

ZTEST(control, test_get_limits_common_0x06)
{
	setup_all();
	uint8_t resp[64];
	size_t n = req_uch(REMAPPR_NS_COMMON, 0x07, REMAPPR_CMD_GET_LIMITS, NULL, 0,
			   resp, sizeof(resp));

	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(rd16(&resp[URESP_INNER + 4]), 16, "limits payload is 16 bytes");
	const uint8_t *d = uni_data(resp);

	zassert_true(rd16(&d[0]) >= 48, "max_unsealed_chunk >= 48");
	zassert_equal(rd16(&d[2]), 16, "max_sealed_chunk == 16 (universal row)");
	zassert_equal(rd16(&d[4]), 64, "transport_frame_cap == 64");
	zassert_equal(rd16(&d[6]), 16, "blob_align == 16");
	/* The real inbound-queue depth (control_inq.h), not the provisional 16: a
	 * host pipelining past what the queue holds would lose requests. */
	zassert_equal(d[10], REMAPPR_CONTROL_MAX_OUTSTANDING,
		      "max_outstanding_requests == the inbound queue depth");
	zassert_equal(d[10], 4, "max_outstanding_requests == 4");
	zassert_equal(d[11], 1, "supports_fragmentation == 1 (§9.2 FRAG emit)");
	/* No KEYBOARD namespace wired: no behavior engine, so none of its
	 * features (a mouse, joystick or dongle; audit 2026-11 E #32). */
	zassert_equal(rd32(&d[12]) & REMAPPR_CONTROL_FEATURES, 0U,
		      "no engine features without the KEYBOARD namespace");
	zassert_equal(rd32(&d[12]) & REMAPPR_FEAT_FAMILY_MASK, 0U,
		      "no behavior-family bits without the KEYBOARD namespace");
	/* Keys past 0x77 reach the host (intl-keys): an engine feature, so set
	 * only beside the KEYBOARD namespace. */
	zassert_equal(REMAPPR_FEAT_KBD_EXT, 1U << 12, "KBD_EXT is bit 12");
	zassert_true(REMAPPR_CONTROL_FEATURES & REMAPPR_FEAT_KBD_EXT,
		     "KBD_EXT is one of the engine features");
	(void)n;
}

static uint32_t limits_features(void)
{
	uint8_t resp[64];

	(void)req_uch(REMAPPR_NS_COMMON, 0x07, REMAPPR_CMD_GET_LIMITS, NULL, 0, resp,
		      sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	return rd32(&uni_data(resp)[12]);
}

ZTEST(control, test_get_limits_engine_features_follow_keyboard_ns)
{
	setup_layers(); /* the KEYBOARD namespace: the engine runs here */
	uint32_t f = limits_features();

	zassert_equal(f & REMAPPR_CONTROL_FEATURES, REMAPPR_CONTROL_FEATURES,
		      "feature bitmask (§7.4) advertises the behavior features");
	zassert_true(f & REMAPPR_FEAT_HOLD_ON_RELEASE, "hold-trigger-on-release");
	zassert_true(f & REMAPPR_FEAT_MATRIX_POLL, "matrix poll period");
	/* Neither the screen, power nor part services are in this build. */
	zassert_equal(f & (REMAPPR_FEAT_TBL_DISPLAY | REMAPPR_FEAT_TBL_POWER |
			   REMAPPR_FEAT_TBL_SENSOR_V2), 0U,
		      "a table bit only where its consumer is built");
	/* TBL_SLIDER follows the slider service, not the local slider driver: a
	 * mode-A coordinator with no slider of its own still applies it to its
	 * followers' sliders (the coordinator_sliders variant). */
	zassert_equal((f & REMAPPR_FEAT_TBL_SLIDER) != 0U,
		      IS_ENABLED(CONFIG_REMAPPR_SLIDER_SVC),
		      "TBL_SLIDER bit iff the slider service is built");
}

/* Bits 13-20: the behavior families this build has (lib/behavior/Kconfig),
 * behind the bit that makes them valid (all on by default; the families_off
 * scenario builds every one out). */
ZTEST(control, test_get_limits_behavior_families_follow_the_build)
{
	static const struct {
		uint32_t bit;
		bool built;
	} fam[] = {
		{REMAPPR_FEAT_TAP_HOLD, IS_ENABLED(CONFIG_REMAPPR_BEHAVIOR_TAP_HOLD)},
		{REMAPPR_FEAT_COMBOS, IS_ENABLED(CONFIG_REMAPPR_BEHAVIOR_COMBOS)},
		{REMAPPR_FEAT_MACROS, IS_ENABLED(CONFIG_REMAPPR_BEHAVIOR_MACROS)},
		{REMAPPR_FEAT_SEQUENCES, IS_ENABLED(CONFIG_REMAPPR_BEHAVIOR_SEQUENCES)},
		{REMAPPR_FEAT_UNICODE, IS_ENABLED(CONFIG_REMAPPR_BEHAVIOR_UNICODE)},
		{REMAPPR_FEAT_CONDITIONALS, IS_ENABLED(CONFIG_REMAPPR_BEHAVIOR_CONDITIONALS)},
		{REMAPPR_FEAT_KEY_OVERRIDES, IS_ENABLED(CONFIG_REMAPPR_BEHAVIOR_KEY_OVERRIDES)},
	};

	zassert_equal(REMAPPR_FEAT_BEHAVIOR_FAMILIES, 1U << 13, "the group bit is bit 13");
	zassert_equal(REMAPPR_FEAT_FAMILY_MASK, 0xFFU << 13, "the group is bits 13-20");
	setup_layers(); /* the KEYBOARD namespace: the engine runs here */
	const uint32_t f = limits_features();

	zassert_true(f & REMAPPR_FEAT_BEHAVIOR_FAMILIES, "the family bits are valid");
	for (size_t i = 0; i < ARRAY_SIZE(fam); i++) {
		zassert_equal(fam[i].bit, 1U << (14U + i), "family %u is bit %u", i, 14U + i);
		zassert_equal((f & fam[i].bit) != 0U, fam[i].built,
			      "family bit %u iff the family is built", 14U + i);
	}
}

#if defined(CONFIG_REMAPPR_SLIDER_SVC) && !defined(CONFIG_REMAPPR_SLIDER)
ZTEST(control, test_get_limits_slider_bit_on_coordinator_without_slider)
{
	setup_all();
	zassert_true(limits_features() & REMAPPR_FEAT_TBL_SLIDER,
		     "a coordinator binds followers' sliders: TBL_SLIDER reported");
}
#endif

static int feat_unpair(void *u)
{
	ARG_UNUSED(u);
	return 0;
}

ZTEST(control, test_get_limits_image_and_unpair_features)
{
	setup_all();
	zassert_equal(limits_features() &
			      (REMAPPR_FEAT_TBL_MOUSE_V3 | REMAPPR_FEAT_UNPAIR_ACTION),
		      0U, "neither before it is wired");

	remappr_control_add_features(&ctrl, REMAPPR_FEAT_TBL_MOUSE_V3);
	remappr_control_set_unpair(&ctrl, feat_unpair, NULL);
	uint32_t f = limits_features();

	zassert_true(f & REMAPPR_FEAT_TBL_MOUSE_V3, "the image's own bit");
	zassert_true(f & REMAPPR_FEAT_UNPAIR_ACTION, "unpair rides the unpair hook");
	zassert_equal(f & REMAPPR_CONTROL_FEATURES, 0U, "still no engine");
	zassert_equal(f & REMAPPR_FEAT_FAMILY_MASK, 0U, "nor its families");
}

/* GET_LINK_LIMITS (§8, N6): the exported knob ranges must byte-match the
 * compiled-in constraint table (lib/config_blob/link_profile.c) for EVERY knob,
 * at the right wire offset. */
ZTEST(control, test_get_link_limits_common_0x09)
{
	setup_all();
	uint8_t resp[128];
	size_t n = req_uch(REMAPPR_NS_COMMON, 0x08, REMAPPR_CMD_GET_LINK_LIMITS,
			   NULL, 0, resp, sizeof(resp));

	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK, "GET_LINK_LIMITS ok");
	zassert_equal(rd16(&resp[URESP_INNER + 4]), 1 + REMAPPR_LPK_COUNT * 8,
		      "payload = count byte + {u32 min,u32 max} per knob");

	const uint8_t *d = uni_data(resp);

	zassert_equal(d[0], REMAPPR_LPK_COUNT, "knob_count == REMAPPR_LPK_COUNT");
	for (uint8_t k = 0; k < REMAPPR_LPK_COUNT; k++) {
		struct remappr_link_profile_limit lim;

		zassert_equal(remappr_link_profile_limit(k, &lim),
			      REMAPPR_LINK_PROFILE_OK, "knob %u has a limit", k);
		zassert_equal(rd32(&d[1 + k * 8]), lim.min, "knob %u min matches table", k);
		zassert_equal(rd32(&d[1 + k * 8 + 4]), lim.max, "knob %u max matches table", k);
	}
	(void)n;
}

/* ---- GET_KEY_LAYOUT (KEYBOARD §5.3) ----------------------------------- */

static struct remappr_keymap_pos test_km[8];
static uint16_t test_km_n;

static uint16_t km_count(void *user)
{ ARG_UNUSED(user); return test_km_n; }

static int km_get(void *user, uint16_t idx, struct remappr_keymap_pos *out)
{
	ARG_UNUSED(user);
	if (idx >= test_km_n) {
		return -1;
	}
	*out = test_km[idx];
	return 0;
}

static uint8_t test_km_max_layers = 4;
static uint8_t test_km_active_layers = 2;

static void km_bounds(void *user, uint8_t *max_layers, uint8_t *active_layers,
		      uint16_t *num_positions)
{
	ARG_UNUSED(user);
	*max_layers = test_km_max_layers;
	*active_layers = test_km_active_layers;
	*num_positions = test_km_n;
}

static const struct remappr_control_keymap_ops test_keymap_ops = {
	.count = km_count, .get = km_get, .bounds = km_bounds,
};

/* Wire an @p n-position synthetic layout: position i = {keycode 0x100+i,
 * x i*10, y i*20, w i*5, h i*7, rot i, rotx i*2, roty i*3} — distinct values
 * per 16-B field so a parse error in any one is caught. */
static void setup_keymap(uint16_t n)
{
	setup_all();
	test_km_n = n;
	for (uint16_t i = 0; i < n; i++) {
		test_km[i] = (struct remappr_keymap_pos){
			.keycode = (uint16_t)(0x100 + i),
			.x = (uint16_t)(i * 10),
			.y = (uint16_t)(i * 20),
			.w = (uint16_t)(i * 5),
			.h = (uint16_t)(i * 7),
			.rotation = i,
			.rotx = (uint16_t)(i * 2),
			.roty = (uint16_t)(i * 3),
		};
	}
	remappr_control_set_keymap_ops(&ctrl, &test_keymap_ops, NULL);
}

ZTEST(control, test_get_key_layout_returns_positions)
{
	setup_keymap(2); /* 2 x 16-B entries fit one frame (chunk cap is 2) */
	uint8_t resp[128];
	uint8_t arg[2] = {0, 0}; /* start = 0 */
	size_t n = req_uch(REMAPPR_NS_KEYBOARD, 0x10, REMAPPR_CMD_GET_KEY_LAYOUT,
			   arg, 2, resp, sizeof(resp));

	zassert_true(n > URESP_DATA, "layout payload present");
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	const uint8_t *d = uni_data(resp);

	zassert_equal(rd16(&d[0]), 2, "total positions");
	zassert_equal(rd16(&d[2]), 0, "chunk start echoed");
	zassert_equal(d[4], 2, "both fit one frame");

	/* position 1: keycode 0x101, x 10, y 20, w 5, h 7, rot 1, rotx 2, roty 3 */
	const uint8_t *e = &d[REMAPPR_CONTROL_KEY_LAYOUT_HDR_LEN +
			     REMAPPR_CONTROL_KEY_LAYOUT_ENTRY_LEN];
	zassert_equal(rd16(&e[0]), 0x101, "keycode");
	zassert_equal(rd16(&e[2]), 10, "x");
	zassert_equal(rd16(&e[4]), 20, "y");
	zassert_equal(rd16(&e[6]), 5, "w");
	zassert_equal(rd16(&e[8]), 7, "h");
	zassert_equal(rd16(&e[10]), 1, "rotation");
	zassert_equal(rd16(&e[12]), 2, "rotx");
	zassert_equal(rd16(&e[14]), 3, "roty");
}

ZTEST(control, test_get_key_layout_plaintext_packs_all)
{
	setup_keymap(5); /* 5 x 16-B entries — more than one 64-B on-air frame holds */
	uint8_t resp[128];

	/* Plaintext GET_KEY_LAYOUT now packs the WHOLE matrix into one reply (a §9.2
	 * FRAG chain the transport splits and the dongle relays intact), rather than
	 * 2 entries/frame — so a behind-dongle read is ONE host round-trip, not
	 * ceil(total/2). The host loop ends immediately (count == total). */
	uint8_t a0[2] = {0, 0};
	req_uch(REMAPPR_NS_KEYBOARD, 0x11, REMAPPR_CMD_GET_KEY_LAYOUT, a0, 2,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	const uint8_t *d = uni_data(resp);

	zassert_equal(rd16(&d[0]), 5, "total");
	zassert_equal(rd16(&d[2]), 0, "start 0");
	zassert_equal(d[4], 5, "all 5 entries in one reply (host loop ends at once)");

	/* The assembled reply exceeds one on-air frame — proof the old 2/frame cap is
	 * gone on the plaintext path and the reply will §9.2-fragment in transport. */
	size_t reply = URESP_DATA + REMAPPR_CONTROL_KEY_LAYOUT_HDR_LEN +
		       5 * REMAPPR_CONTROL_KEY_LAYOUT_ENTRY_LEN;
	zassert_true(reply > REMAPPR_CONTROL_FRAME_CAP,
		     "5-key reply spans multiple frames -> a FRAG chain");

	/* Entry 2 is intact after the header + first two entries. */
	const uint8_t *e = &d[REMAPPR_CONTROL_KEY_LAYOUT_HDR_LEN +
			     2 * REMAPPR_CONTROL_KEY_LAYOUT_ENTRY_LEN];
	zassert_equal(rd16(&e[0]), 0x102, "position 2 keycode");
}

/* When the reply buffer cannot hold the whole matrix, the layout still chunks and
 * the host loops start += count — the fallback for a board with more keys than one
 * dispatch buffer holds. A tight response buffer stands in for that bound here. */
ZTEST(control, test_get_key_layout_chunks_when_buffer_bound)
{
	setup_keymap(5);
	uint8_t resp[64]; /* dcap here fits only 2 x 16-B entries */

	uint8_t a0[2] = {0, 0};
	req_uch(REMAPPR_NS_KEYBOARD, 0x11, REMAPPR_CMD_GET_KEY_LAYOUT, a0, 2,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	const uint8_t *d = uni_data(resp);

	zassert_equal(rd16(&d[0]), 5, "total");
	zassert_equal(rd16(&d[2]), 0, "start 0");
	uint8_t first = d[4];

	zassert_true(first >= 1U && first < 5U,
		     "a tight buffer returns a partial chunk, not all 5");

	/* Second chunk resumes at start = first (host loop). */
	uint8_t a2[2] = {first, 0};
	req_uch(REMAPPR_NS_KEYBOARD, 0x12, REMAPPR_CMD_GET_KEY_LAYOUT, a2, 2,
		resp, sizeof(resp));
	d = uni_data(resp);
	zassert_equal(rd16(&d[2]), first, "start echoes the resume offset");

	const uint8_t *e = &d[REMAPPR_CONTROL_KEY_LAYOUT_HDR_LEN];
	zassert_equal(rd16(&e[0]), (uint16_t)(0x100 + first),
		      "resumes at the right position");
}

ZTEST(control, test_get_key_layout_start_at_or_past_end_is_empty)
{
	setup_keymap(3);
	uint8_t resp[64];
	uint8_t arg[2] = {3, 0}; /* start == total */

	req_uch(REMAPPR_NS_KEYBOARD, 0x13, REMAPPR_CMD_GET_KEY_LAYOUT, arg, 2,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	const uint8_t *d = uni_data(resp);

	zassert_equal(rd16(&d[0]), 3, "total");
	zassert_equal(d[4], 0, "no entries past the end (host stops)");
}

ZTEST(control, test_get_key_layout_disabled_when_unwired)
{
	setup_all(); /* no keymap ops */
	uint8_t resp[64];
	uint8_t arg[2] = {0, 0};

	req_uch(REMAPPR_NS_KEYBOARD, 0x01, REMAPPR_CMD_GET_KEY_LAYOUT, arg, 2,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD,
		      "GET_KEY_LAYOUT w/o keymap ops -> ERR_CMD");
}

/* ---- GET_KEYMAP_BOUNDS (KEYBOARD §5.4) -------------------------------- */

ZTEST(control, test_get_keymap_bounds_returns_values)
{
	setup_keymap(3);
	test_km_max_layers = 4;
	test_km_active_layers = 2;
	uint8_t resp[64];
	uint8_t none = 0;

	size_t n = req_uch(REMAPPR_NS_KEYBOARD, 0x20,
			   REMAPPR_CMD_GET_KEYMAP_BOUNDS, &none, 0, resp,
			   sizeof(resp));

	zassert_true(n > URESP_DATA, "bounds payload present");
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	const uint8_t *d = uni_data(resp);

	zassert_equal(d[0], 4, "max_layers");
	zassert_equal(d[1], 2, "active_layers");
	zassert_equal(rd16(&d[2]), 3, "num_positions");
}

ZTEST(control, test_get_keymap_bounds_disabled_when_unwired)
{
	setup_all(); /* no keymap ops */
	uint8_t resp[64];
	uint8_t none = 0;

	req_uch(REMAPPR_NS_KEYBOARD, 0x21, REMAPPR_CMD_GET_KEYMAP_BOUNDS, &none, 0,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD,
		      "GET_KEYMAP_BOUNDS w/o keymap ops -> ERR_CMD");
}

/* ---- GET_BEHAVIORS (KEYBOARD) ------------------------------------------ */

static bool manifest_has(const uint8_t *d, size_t len, uint8_t ns, uint8_t verb);
static size_t manifest(uint8_t *resp, size_t cap);

static uint8_t test_bh_start;
static size_t test_bh_cap;

static int km_behaviors(void *user, uint8_t start, uint8_t *buf, size_t cap)
{
	static const uint8_t page[] = {9, 0, 1, 2, 0, /* id */ 2, 1, 0, 3, 'k', 'e', 'y'};

	ARG_UNUSED(user);
	test_bh_start = start;
	test_bh_cap = cap;
	if (cap < sizeof(page)) {
		return -1;
	}
	memcpy(buf, page, sizeof(page));
	buf[1] = start;
	return (int)sizeof(page);
}

static const struct remappr_control_keymap_ops test_keymap_ops_bh = {
	.count = km_count, .get = km_get, .bounds = km_bounds, .behaviors = km_behaviors,
};

ZTEST(control, test_get_behaviors_returns_the_page)
{
	setup_keymap(2);
	remappr_control_set_keymap_ops(&ctrl, &test_keymap_ops_bh, NULL);
	uint8_t resp[128];
	uint8_t start = 7;
	size_t n = req_uch(REMAPPR_NS_KEYBOARD, 0x22, REMAPPR_CMD_GET_BEHAVIORS, &start, 1,
			   resp, sizeof(resp));

	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(n, URESP_DATA + 12U, "the op's page, whole");
	zassert_equal(test_bh_start, 7U, "arg start reaches the op");
	zassert_mem_equal(&uni_data(resp)[5], "\x02\x01\x00\x03key", 7);

	req_uch(REMAPPR_NS_KEYBOARD, 0x23, REMAPPR_CMD_GET_BEHAVIORS, NULL, 0, resp,
		sizeof(resp));
	zassert_equal(test_bh_start, 0U, "no arg: from the first entry");
}

ZTEST(control, test_get_behaviors_disabled_when_unwired)
{
	setup_keymap(2); /* keymap ops without behaviors() */
	uint8_t resp[64];

	req_uch(REMAPPR_NS_KEYBOARD, 0x24, REMAPPR_CMD_GET_BEHAVIORS, NULL, 0, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD);

	uint8_t man[320];
	size_t n = manifest(man, sizeof(man));

	zassert_false(manifest_has(uni_data(man), n, REMAPPR_NS_KEYBOARD,
				   REMAPPR_CMD_GET_BEHAVIORS));
	remappr_control_set_keymap_ops(&ctrl, &test_keymap_ops_bh, NULL);
	n = manifest(man, sizeof(man));
	zassert_true(manifest_has(uni_data(man), n, REMAPPR_NS_KEYBOARD,
				  REMAPPR_CMD_GET_BEHAVIORS));
}

/* ---- GET_TABLE_LIMITS / GET_OP_SUPPORT (KEYBOARD) ---------------------- */

static uint16_t test_page_start;
static size_t test_page_cap;

static int km_limits(void *user, uint16_t start, uint8_t *buf, size_t cap)
{
	static const uint8_t page[] = {1, 1, 0, 0, 0, 1, 0, /* v, total, start, count */
				       8, 6, 3, 2, 2, 4, 0, 0, 0};

	ARG_UNUSED(user);
	test_page_start = start;
	test_page_cap = cap;
	if (cap < sizeof(page)) {
		return -1;
	}
	memcpy(buf, page, sizeof(page));
	return (int)sizeof(page);
}

static const struct remappr_control_keymap_ops test_keymap_ops_limits = {
	.count = km_count, .get = km_get, .bounds = km_bounds,
	.table_limits = km_limits, .op_support = km_limits,
};

ZTEST(control, test_table_limits_and_op_support_reach_their_callbacks)
{
	setup_keymap(2);
	remappr_control_set_keymap_ops(&ctrl, &test_keymap_ops_limits, NULL);
	uint8_t resp[128];
	const uint8_t start[] = {0x34, 0x12};
	const uint8_t verbs[] = {REMAPPR_CMD_GET_TABLE_LIMITS, REMAPPR_CMD_GET_OP_SUPPORT};

	for (size_t i = 0; i < ARRAY_SIZE(verbs); i++) {
		test_page_start = 0xFFFF;
		size_t n = req_uch(REMAPPR_NS_KEYBOARD, (uint8_t)(0x30 + i), verbs[i], start,
				   sizeof(start), resp, sizeof(resp));

		zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
		zassert_equal(n, URESP_DATA + 16U, "the callback's page, whole");
		zassert_equal(test_page_start, 0x1234U, "arg u16 start reaches the op");
		zassert_equal(uni_data(resp)[0], 1U);

		req_uch(REMAPPR_NS_KEYBOARD, (uint8_t)(0x38 + i), verbs[i], NULL, 0, resp,
			sizeof(resp));
		zassert_equal(test_page_start, 0U, "no arg: from the first record");
		req_uch(REMAPPR_NS_KEYBOARD, (uint8_t)(0x3A + i), verbs[i], start, 1, resp,
			sizeof(resp));
		zassert_equal(test_page_start, 0U, "a one-byte arg is short: from the first");
	}
}

ZTEST(control, test_table_limits_page_too_small_reports_arg)
{
	setup_keymap(2);
	remappr_control_set_keymap_ops(&ctrl, &test_keymap_ops_limits, NULL);
	uint8_t resp[URESP_DATA + 8U]; /* 8 B of data room: not the callback's 16-byte page */

	memset(resp, 0xFF, sizeof(resp));
	req_uch(REMAPPR_NS_KEYBOARD, 0x3C, REMAPPR_CMD_GET_TABLE_LIMITS, NULL, 0, resp,
		sizeof(resp));
	zassert_not_equal(uni_status(resp), REMAPPR_CTRL_OK);
}

ZTEST(control, test_table_limits_and_op_support_disabled_when_unwired)
{
	setup_keymap(2); /* keymap ops without the two callbacks */
	uint8_t resp[64];
	uint8_t man[320];
	const uint8_t verbs[] = {REMAPPR_CMD_GET_TABLE_LIMITS, REMAPPR_CMD_GET_OP_SUPPORT};

	for (size_t i = 0; i < ARRAY_SIZE(verbs); i++) {
		req_uch(REMAPPR_NS_KEYBOARD, (uint8_t)(0x3D + i), verbs[i], NULL, 0, resp,
			sizeof(resp));
		zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD);
		size_t n = manifest(man, sizeof(man));

		zassert_false(manifest_has(uni_data(man), n, REMAPPR_NS_KEYBOARD, verbs[i]));
	}
	remappr_control_set_keymap_ops(&ctrl, &test_keymap_ops_limits, NULL);
	size_t n = manifest(man, sizeof(man));

	for (size_t i = 0; i < ARRAY_SIZE(verbs); i++) {
		zassert_true(manifest_has(uni_data(man), n, REMAPPR_NS_KEYBOARD, verbs[i]));
	}
}

ZTEST(control, test_keymap_cap_set_when_wired)
{
	setup_keymap(2);
	uint8_t resp[32];

	req(REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp, sizeof(resp));
	zassert_true(resp_u32(resp) & REMAPPR_CTRL_VERB_CAP_KEYMAP, "KEYMAP cap set");
}

ZTEST(control, test_get_config_metadata_active_slot_no_config)
{
	setup_all();
	uint8_t resp[64];

	req_uch(REMAPPR_NS_COMMON, 0x01, REMAPPR_CMD_GET_CONFIG_METADATA,
		(uint8_t[]){0}, 1, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_STATE,
		      "active metadata with no active config -> ERR_STATE (§7.6)");
}

ZTEST(control, test_get_config_metadata_active_slot_with_config)
{
	setup_all();
	zassert_equal(push_config(1), REMAPPR_CTRL_OK);

	uint8_t resp[64];

	req_uch(REMAPPR_NS_COMMON, 0x01, REMAPPR_CMD_GET_CONFIG_METADATA,
		(uint8_t[]){0}, 1, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(rd16(&resp[URESP_INNER + 4]), 20, "RMBC header is 20 bytes");
	zassert_equal(rd32(uni_data(resp)), 0x43424D52U, "RMBC magic");
}

ZTEST(control, test_get_config_metadata_staged_slot_no_stage)
{
	setup_all();
	uint8_t resp[64];

	req_uch(REMAPPR_NS_COMMON, 0x01, REMAPPR_CMD_GET_CONFIG_METADATA,
		(uint8_t[]){1}, 1, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_STATE,
		      "staged metadata with no open stage -> ERR_STATE (§7.6)");
}

ZTEST(control, test_get_config_metadata_staged_slot_mid_write)
{
	setup_all();

	struct bb b;
	uint8_t resp[64];

	build_blob(&b, 1);
	req(REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0, resp, sizeof(resp));
	req(REMAPPR_CMD_WRITE_CONFIG_CHUNK, b.buf, (uint16_t)b.len, resp,
	    sizeof(resp));

	req_uch(REMAPPR_NS_COMMON, 0x01, REMAPPR_CMD_GET_CONFIG_METADATA,
		(uint8_t[]){1}, 1, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(rd32(uni_data(resp)), 0x43424D52U, "staged RMBC magic");
}

ZTEST(control, test_query_stage_offset_common_0x16)
{
	setup_all();

	struct bb b;
	uint8_t resp[64];

	/* Not staging yet -> ERR_STATE. */
	req_uch(REMAPPR_NS_COMMON, 0x01, REMAPPR_CMD_QUERY_STAGE_OFFSET, NULL, 0,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_STATE, "no stage open");

	/* Stage a known number of bytes, then the offset must equal them. */
	build_blob(&b, 1);
	req(REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0, resp, sizeof(resp));
	req(REMAPPR_CMD_WRITE_CONFIG_CHUNK, b.buf, (uint16_t)b.len, resp,
	    sizeof(resp));

	req_uch(REMAPPR_NS_COMMON, 0x01, REMAPPR_CMD_QUERY_STAGE_OFFSET, NULL, 0,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(rd32(uni_data(resp)), (uint32_t)b.len, "stage_off == bytes staged");

	/* The same verb on the LEGACY flat path is rejected (0xE2-only, §5.2). */
	req(REMAPPR_CMD_QUERY_STAGE_OFFSET, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD, "0x16 on legacy path -> ERR_CMD");
}

ZTEST(control, test_proto_max_negotiation_via_legacy_device_info)
{
	setup_all();
	uint8_t resp[64];

	req(REMAPPR_CMD_GET_DEVICE_INFO, NULL, 0, resp, sizeof(resp));
	const uint8_t *d = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];

	zassert_equal(rd16(&d[0]), 1, "proto_min == 1 (bootstrap floor, §7.1)");
	zassert_equal(rd16(&d[2]), 2, "proto_max == 2 (universal-capable)");
}

ZTEST(control, test_new_verbs_on_legacy_flat_path_return_err_cmd)
{
	setup_all();
	uint8_t resp[32];

	/* Every new universal verb must ERR_CMD on the legacy (no-0xE2) path. */
	const uint8_t newv[] = {
		REMAPPR_CMD_GET_PERSONALITY_MAP, REMAPPR_CMD_GET_MANIFEST,
		REMAPPR_CMD_GET_LIMITS, REMAPPR_CMD_QUERY_STAGE_OFFSET,
		REMAPPR_CMD_GET_CONFIG_METADATA,
	};

	for (size_t i = 0; i < sizeof(newv); i++) {
		req(newv[i], NULL, 0, resp, sizeof(resp));
		zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD,
			      "new verb on legacy flat path -> ERR_CMD (§5.2)");
	}
}

ZTEST(control, test_target_node_mismatch_on_direct_attach_is_err_cmd)
{
	setup_all();
	uint8_t resp[64];
	uint8_t buf[16];

	buf[0] = REMAPPR_CONTROL_UNIVERSAL_TAG;
	buf[1] = REMAPPR_UCH_VERSION;
	buf[2] = REMAPPR_NS_COMMON;
	buf[3] = 0;            /* flags */
	buf[4] = 0x01;         /* request_id */
	buf[5] = 1; buf[6] = 0; /* target_node = 0x0001 (a relay target) */
	buf[7] = 0; buf[8] = 0; /* reserved = 0 */
	buf[9] = REMAPPR_CMD_GET_DEVICE_INFO;
	buf[10] = 0x42;
	buf[11] = 0; buf[12] = 0;

	size_t n = remappr_control_dispatch_universal(&ctrl, buf, 13, resp,
						      sizeof(resp));

	zassert_true(n >= URESP_INNER + REMAPPR_CONTROL_RESP_HDR_LEN);
	zassert_equal(resp[4], 0x01, "request_id echoed on the error reply");
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD,
		      "Phase-1 direct-attach rejects target_node != 0");
}

ZTEST(control, test_keyboard_namespace_layer_verb_routes)
{
	setup_layers(); /* wires layer ops -> KEYBOARD namespace served */

	uint8_t resp[64];

	/* GET_LAYER_STATE is an open read; routes under the KEYBOARD namespace. */
	size_t n = req_uch(REMAPPR_NS_KEYBOARD, 0x09, REMAPPR_CMD_GET_LAYER_STATE,
			   NULL, 0, resp, sizeof(resp));

	zassert_true(n >= URESP_DATA + REMAPPR_CONTROL_LAYER_STATE_LEN);
	zassert_equal(resp[2], REMAPPR_NS_KEYBOARD, "namespace echoed");
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(uni_data(resp)[2], 3, "layer count via KEYBOARD namespace");

	/* The same opcode under MOUSE (unserved) namespace -> ERR_CMD. */
	req_uch(REMAPPR_NS_MOUSE, 0x0A, REMAPPR_CMD_GET_LAYER_STATE, NULL, 0, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD,
		      "verb under the wrong namespace -> ERR_CMD");
}

ZTEST(control, test_fire_and_forget_request_id_suppresses_reply)
{
	setup_all();
	uint8_t resp[64];
	size_t n = req_uch(REMAPPR_NS_COMMON, REMAPPR_UCH_REQUEST_ID_NONE,
			   REMAPPR_CMD_GET_DEVICE_INFO, NULL, 0, resp, sizeof(resp));

	zassert_equal(n, 0, "request_id 0xFF is fire-and-forget: no reply (§4.2)");
}

/* ---- report-rate verbs (§7.4): GET_RATE_LIMITS + SET_REPORT_RATE --------- */
// pattern-check: skip fake wired-ops + ztest cases mirroring the rgb/mouse verb tests, no abstraction

static uint16_t rate_usb_cap, rate_radio_cap, rate_current;
static uint16_t rate_applied_arg;
static int rate_apply_calls;
static int rate_apply_rc;

static void fake_get_caps(void *user, uint16_t *usb, uint16_t *radio,
			  uint16_t *current)
{
	ARG_UNUSED(user);
	*usb = rate_usb_cap;
	*radio = rate_radio_cap;
	*current = rate_current;
}

static int fake_apply_rate(void *user, uint16_t applied_hz)
{
	ARG_UNUSED(user);
	rate_applied_arg = applied_hz;
	rate_apply_calls++;
	return rate_apply_rc;
}

static const struct remappr_control_rate_ops fake_rate_ops = {
	.get_caps = fake_get_caps,
	.apply_rate = fake_apply_rate,
};

static void wire_rate(uint16_t usb, uint16_t radio, uint16_t current)
{
	rate_usb_cap = usb;
	rate_radio_cap = radio;
	rate_current = current;
	rate_applied_arg = 0;
	rate_apply_calls = 0;
	rate_apply_rc = 0;
	remappr_control_set_rate_ops(&ctrl, &fake_rate_ops, NULL);
}

ZTEST(control, test_rate_limits_disabled_when_unwired)
{
	uint8_t resp[64];
	size_t n;

	setup_all(); /* no remappr_control_set_rate_ops */
	n = req(REMAPPR_CMD_GET_RATE_LIMITS, NULL, 0, resp, sizeof(resp));
	zassert_equal(n, REMAPPR_CONTROL_RESP_HDR_LEN);
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD);
}

ZTEST(control, test_rate_limits_reports_caps_and_mask)
{
	uint8_t resp[64];
	const uint8_t *d;
	size_t n;

	setup_all();
	wire_rate(1000, 0, 500); /* USB-FS keyboard: 1000 cap, no radio, at 500 */
	n = req(REMAPPR_CMD_GET_RATE_LIMITS, NULL, 0, resp, sizeof(resp));

	zassert_equal(resp[2], REMAPPR_CTRL_OK);
	zassert_equal(n, REMAPPR_CONTROL_RESP_HDR_LEN +
			     REMAPPR_CONTROL_RATE_LIMITS_LEN);
	d = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];
	zassert_equal(d[0], 1U);            /* reply version */
	zassert_equal(d[1], 0x0FU);         /* 125/250/500/1000 deliverable */
	zassert_equal(rd16(&d[2]), 1000U);  /* usb cap */
	zassert_equal(rd16(&d[4]), 0U);     /* radio cap (absent) */
	zassert_equal(rd16(&d[6]), 500U);   /* current */
}

ZTEST(control, test_set_report_rate_clamps_and_applies)
{
	uint8_t resp[64];
	uint8_t arg[2] = {(uint8_t)(4000 & 0xFF), (uint8_t)(4000 >> 8)};
	const uint8_t *d;
	size_t n;

	setup_all();
	wire_rate(1000, 0, 250);              /* USB 1000 cap */
	n = req(REMAPPR_CMD_SET_REPORT_RATE, arg, 2, resp, sizeof(resp)); /* want 4000 */

	zassert_equal(resp[2], REMAPPR_CTRL_OK);
	zassert_equal(n, REMAPPR_CONTROL_RESP_HDR_LEN + 2U);
	d = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];
	zassert_equal(rd16(d), 1000U);        /* echoed applied = clamped */
	zassert_equal(rate_apply_calls, 1);
	zassert_equal(rate_applied_arg, 1000U); /* glue got the clamped rate */
}

ZTEST(control, test_set_report_rate_below_lowest_is_arg_error)
{
	uint8_t resp[64];
	uint8_t arg[2] = {(uint8_t)(100 & 0xFF), (uint8_t)(100 >> 8)}; /* < 125 */

	setup_all();
	wire_rate(1000, 0, 250);
	req(REMAPPR_CMD_SET_REPORT_RATE, arg, 2, resp, sizeof(resp));

	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG);
	zassert_equal(rate_apply_calls, 0); /* never applied */
}

ZTEST(control, test_set_report_rate_short_arg_is_arg_error)
{
	uint8_t resp[64];
	uint8_t arg[1] = {0};

	setup_all();
	wire_rate(1000, 0, 250);
	req(REMAPPR_CMD_SET_REPORT_RATE, arg, 1, resp, sizeof(resp));

	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG);
	zassert_equal(rate_apply_calls, 0);
}

ZTEST(control, test_set_report_rate_glue_error_is_state)
{
	uint8_t resp[64];
	uint8_t arg[2] = {(uint8_t)(1000 & 0xFF), (uint8_t)(1000 >> 8)};

	setup_all();
	wire_rate(1000, 0, 250);
	rate_apply_rc = -1; /* glue rejects the apply */
	req(REMAPPR_CMD_SET_REPORT_RATE, arg, 2, resp, sizeof(resp));

	zassert_equal(resp[2], REMAPPR_CTRL_ERR_STATE);
	zassert_equal(rate_apply_calls, 1);
}

/* ---- INPUT namespace: GET_INPUT_LAYOUT (input-layout plan §2) ---------- */

/* Walk the GET_MANIFEST NS_DESC TLVs: true iff namespace @p ns is described
 * and lists @p verb. */
static bool manifest_has(const uint8_t *d, size_t len, uint8_t ns, uint8_t verb)
{
	size_t o = 0;

	while (o + 4U <= len) {
		uint16_t type = rd16(&d[o]);
		uint16_t vlen = rd16(&d[o + 2]);
		const uint8_t *v = &d[o + 4];

		o += 4U + vlen;
		if (type != 1U || v[0] != ns) {
			continue;
		}
		for (uint16_t i = 0; i < rd16(&v[2]); i++) {
			if (v[4 + i * 4] == verb) {
				return true;
			}
		}
	}
	return false;
}

static size_t manifest(uint8_t *resp, size_t cap)
{
	size_t n = req_uch(REMAPPR_NS_COMMON, 0x30, REMAPPR_CMD_GET_MANIFEST, NULL,
			   0, resp, cap);

	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK, "manifest ok");
	return n - URESP_DATA;
}

static const struct remappr_input_def test_inputs[] = {
	{ .cls = REMAPPR_INPUT_CLASS_BUTTON, .shape = REMAPPR_INPUT_SHAPE_MOUSE_LEFT,
	  .position = 0, .w = 150, .h = 300, .rotx = 75, .roty = 150 },
	{ .cls = REMAPPR_INPUT_CLASS_BUTTON, .shape = REMAPPR_INPUT_SHAPE_MOUSE_RIGHT,
	  .position = 1, .x = 250, .w = 150, .h = 300, .rotx = 325, .roty = 150 },
	{ .cls = REMAPPR_INPUT_CLASS_WHEEL, .shape = REMAPPR_INPUT_SHAPE_WHEEL,
	  .position = REMAPPR_INPUT_POSITION_NONE, .x = 175, .y = 50, .w = 50,
	  .h = 100, .rotx = 200, .roty = 100 },
};

static const struct remappr_input_table test_input_table = {
	.form = REMAPPR_INPUT_FORM_MOUSE,
	.defs = test_inputs,
	.def_count = ARRAY_SIZE(test_inputs),
};

static void setup_inputs(void)
{
	setup_all();
	remappr_control_set_input_ops(&ctrl, &remappr_input_table_ops,
				      (void *)&test_input_table);
}

ZTEST(control, test_get_input_layout_returns_every_input)
{
	setup_inputs();
	uint8_t resp[160];
	uint8_t arg[2] = {0, 0};

	req_uch(REMAPPR_NS_INPUT, 0x31, REMAPPR_INPUT_GET_INPUT_LAYOUT, arg, 2,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	const uint8_t *d = uni_data(resp);

	zassert_equal(d[0], REMAPPR_INPUT_LAYOUT_VERSION, "version");
	zassert_equal(d[1], REMAPPR_INPUT_FORM_MOUSE, "form");
	zassert_equal(rd16(&d[2]), 3, "total");
	zassert_equal(rd16(&d[4]), 0, "start");
	zassert_equal(d[6], 3, "plaintext packs all three");

	const uint8_t *wheel = &d[REMAPPR_INPUT_LAYOUT_HDR_LEN +
				  2 * REMAPPR_INPUT_LAYOUT_ENTRY_LEN];

	zassert_equal(wheel[0], REMAPPR_INPUT_CLASS_WHEEL, "class");
	zassert_equal(rd16(&wheel[2]), 0x0300, "input_id");
	zassert_equal(rd16(&wheel[4]), REMAPPR_INPUT_POSITION_NONE, "position");
	zassert_equal(rd16(&wheel[6]), 175, "x");
}

ZTEST(control, test_get_input_layout_without_arg_starts_at_zero)
{
	setup_inputs();
	uint8_t resp[160];

	req_uch(REMAPPR_NS_INPUT, 0x32, REMAPPR_INPUT_GET_INPUT_LAYOUT, NULL, 0,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(rd16(&uni_data(resp)[4]), 0, "start 0");
}

ZTEST(control, test_get_input_layout_pages_when_buffer_bound)
{
	setup_inputs();
	uint8_t resp[URESP_DATA + REMAPPR_INPUT_LAYOUT_HDR_LEN +
		     2 * REMAPPR_INPUT_LAYOUT_ENTRY_LEN];
	uint8_t arg[2] = {1, 0};

	req_uch(REMAPPR_NS_INPUT, 0x33, REMAPPR_INPUT_GET_INPUT_LAYOUT, arg, 2,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	const uint8_t *d = uni_data(resp);

	zassert_equal(rd16(&d[4]), 1, "start echoed");
	zassert_equal(d[6], 2, "two fit");
	zassert_equal(d[REMAPPR_INPUT_LAYOUT_HDR_LEN + 1],
		      REMAPPR_INPUT_SHAPE_MOUSE_RIGHT, "resumes at entry 1");
}

ZTEST(control, test_input_ns_absent_until_wired)
{
	setup_all();
	uint8_t resp[320];
	uint8_t arg[2] = {0, 0};

	req_uch(REMAPPR_NS_INPUT, 0x34, REMAPPR_INPUT_GET_INPUT_LAYOUT, arg, 2,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD, "unwired -> ERR_CMD");

	size_t n = manifest(resp, sizeof(resp));

	zassert_false(manifest_has(uni_data(resp), n, REMAPPR_NS_INPUT,
				   REMAPPR_INPUT_GET_INPUT_LAYOUT),
		      "no INPUT in the manifest");
}

ZTEST(control, test_input_ns_in_manifest_and_personality_map)
{
	setup_inputs();
	uint8_t resp[320];
	size_t n = manifest(resp, sizeof(resp));

	zassert_true(manifest_has(uni_data(resp), n, REMAPPR_NS_INPUT,
				  REMAPPR_INPUT_GET_INPUT_LAYOUT),
		     "INPUT lists GET_INPUT_LAYOUT");

	req_uch(REMAPPR_NS_COMMON, 0x35, REMAPPR_CMD_GET_PERSONALITY_MAP, NULL, 0,
		resp, sizeof(resp));
	const uint8_t *d = uni_data(resp);
	bool found = false;

	for (uint8_t i = 0; i < d[3]; i++) {
		found = found || d[4 + i * 3] == REMAPPR_NS_INPUT;
	}
	zassert_true(found, "INPUT in the personality map");
}

ZTEST(control, test_input_ns_unknown_verb_is_err_cmd)
{
	setup_inputs();
	uint8_t resp[64];

	req_uch(REMAPPR_NS_INPUT, 0x36, 0x02, NULL, 0, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD);
}

ZTEST(control, test_manifest_lists_keymap_bounds)
{
	setup_keymap(2);
	uint8_t resp[320];
	size_t n = manifest(resp, sizeof(resp));

	zassert_true(manifest_has(uni_data(resp), n, REMAPPR_NS_KEYBOARD,
				  REMAPPR_CMD_GET_KEYMAP_BOUNDS),
		     "GET_KEYMAP_BOUNDS is in the manifest");
	zassert_true(manifest_has(uni_data(resp), n, REMAPPR_NS_KEYBOARD,
				  REMAPPR_CMD_GET_KEY_LAYOUT),
		     "GET_KEY_LAYOUT still is");
}

/* Audit 2026-11 #70: a COMMIT whose activation fails must not stay active.
 * The store reverts to the previous config, the device runs it again, and the
 * next boot loads it too (not the config that failed, and no reseed). */
ZTEST(control, test_failed_activation_reverts_commit)
{
	struct remappr_config_store s2;

	setup_all();
	zassert_equal(push_config(5), REMAPPR_CTRL_OK);
	zassert_equal(activate_calls, 1);

	activate_fail_version = 6U;
	zassert_equal(push_config(6), REMAPPR_CTRL_ERR_ACTIVATE);
	zassert_equal(store.active_version, 5, "store back on the previous config");
	zassert_equal(activate_calls, 2, "the previous config is activated again");

	zassert_equal(remappr_config_store_init(&s2, &be, scratch, SLOT_SZ),
		      REMAPPR_STORE_OK);
	zassert_equal(s2.active_version, 5, "next boot loads the previous config");
}

ZTEST(control, test_failed_first_activation_leaves_store_empty)
{
	setup_all();
	activate_fail_version = 5U;
	zassert_equal(push_config(5), REMAPPR_CTRL_ERR_ACTIVATE);
	zassert_false(remappr_config_store_has_active(&store));
	zassert_false(remappr_config_store_has_stored_blob(&store));
}

/* ---- control contributors -------------------------------------------- */

/* Two services that serve verbs: whoever owns a core asks every contributor
 * to wire it, without naming them. */
static struct remappr_control *contrib_a_core, *contrib_b_core;
static int contrib_a_calls, contrib_b_calls;

static void contrib_a_wire(struct remappr_control *c)
{
	contrib_a_core = c;
	contrib_a_calls++;
}

static void contrib_b_wire(struct remappr_control *c)
{
	contrib_b_core = c;
	contrib_b_calls++;
}

REMAPPR_CONTROL_CONTRIBUTOR_DEFINE(test_contrib_a, contrib_a_wire);
REMAPPR_CONTROL_CONTRIBUTOR_DEFINE(test_contrib_b, contrib_b_wire);

ZTEST(control, test_every_contributor_wires_the_core)
{
	static struct remappr_control core;

	contrib_a_calls = contrib_b_calls = 0;
	remappr_control_contributors_wire(&core);

	zassert_equal(contrib_a_calls, 1, "the first contributor ran once");
	zassert_equal(contrib_b_calls, 1, "the second one too");
	zassert_equal_ptr(contrib_a_core, &core, "with the core it was asked to wire");
	zassert_equal_ptr(contrib_b_core, &core, "the same core");

	/* A second core (another image, or the same one set up again). */
	remappr_control_contributors_wire(&ctrl);
	zassert_equal(contrib_a_calls, 2);
	zassert_equal_ptr(contrib_b_core, &ctrl, "each walk wires the core it is given");
}

/* The value of identity field @p type, or NULL (sets *len). */
static const uint8_t *id_field(const uint8_t *b, uint8_t type, uint8_t *len)
{
	for (size_t o = REMAPPR_WIRE_ID_HDR_LEN; o + 2U <= REMAPPR_WIRE_ID_HDR_LEN + b[6];
	     o += 2U + b[o + 1U]) {
		if (b[o] == type) {
			*len = b[o + 1U];
			return &b[o + 2U];
		}
	}
	return NULL;
}

static uint32_t id_flags(const uint8_t *b)
{
	uint8_t n = 0;
	const uint8_t *v = id_field(b, REMAPPR_WIRE_ID_FLAGS, &n);
	uint32_t f = 0;

	for (uint8_t i = 0; v != NULL && i < n && i < 4U; i++) {
		f |= (uint32_t)v[i] << (8U * i);
	}
	return f;
}

ZTEST(control, test_identity_flags_and_versions)
{
	setup_all();
	uint8_t b[REMAPPR_IDENTITY_MAX_LEN];
	uint8_t n;
	remappr_control_set_identity_flags(&ctrl, BIT(REMAPPR_WIRE_IDF_SAFE_MODE));
	int len = remappr_control_identity(&ctrl, b, sizeof(b), false);

	zassert_true(len > 0, "len %d", len);
	zassert_mem_equal(b, "RMPR", 4);
	zassert_equal(id_flags(b),
		      BIT(REMAPPR_WIRE_IDF_SAFE_MODE) | BIT(REMAPPR_WIRE_IDF_FACTORY_CONFIG),
		      "no config yet + the image's own flag, flags 0x%x", id_flags(b));
	zassert_is_null(id_field(b, REMAPPR_WIRE_ID_CONFIG_VERSION, &n), "no config version");
	zassert_not_null(id_field(b, REMAPPR_WIRE_ID_UID, &n), "native_sim has a chip id");
	zassert_equal(n, REMAPPR_NODE_UID_LEN);
	const uint8_t *fw = id_field(b, REMAPPR_WIRE_ID_FW_VERSION, &n);

	zassert_not_null(fw);
	zassert_equal(fw[1], 1, "fw minor from device info");

	zassert_equal(push_config(7), REMAPPR_CTRL_OK);
	remappr_control_set_identity_flags(&ctrl, 0U);
	len = remappr_control_identity(&ctrl, b, sizeof(b), false);
	zassert_true(len > 0);
	zassert_equal(id_flags(b), 0U, "a stored config clears factory-config");
	const uint8_t *cv = id_field(b, REMAPPR_WIRE_ID_CONFIG_VERSION, &n);

	zassert_not_null(cv);
	zassert_equal(sys_get_le32(cv), 7U, "config version");

	ctrl.info.role = REMAPPR_ROLE_DONGLE;
	len = remappr_control_identity(&ctrl, b, sizeof(b), false);
	zassert_true(len > 0);
	zassert_equal(id_flags(b), BIT(REMAPPR_WIRE_IDF_RELAYS), "a dongle relays");

	len = remappr_control_identity(&ctrl, b, sizeof(b), true);
	zassert_true(len > 0);
	zassert_equal(id_flags(b), BIT(REMAPPR_WIRE_IDF_RELAYS) | BIT(REMAPPR_WIRE_IDF_LINK_BUSY),
		      "another transport holds the session");
}

/* GET_IDENTITY answers the same bytes as the USB Feature report, on any
 * transport, and is listed where hosts look for verbs. */
ZTEST(control, test_get_identity_verb)
{
	setup_all();
	remappr_control_set_identity_flags(&ctrl, BIT(REMAPPR_WIRE_IDF_SAFE_MODE));
	uint8_t want[REMAPPR_IDENTITY_MAX_LEN];
	const int n = remappr_control_identity(&ctrl, want, sizeof(want), false);
	uint8_t resp[128];

	zassert_true(n > 0);
	req_uch(REMAPPR_NS_COMMON, 0x31, REMAPPR_CMD_GET_IDENTITY, NULL, 0, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(rd16(&resp[URESP_INNER + 4]), (uint16_t)n, "length");
	zassert_mem_equal(uni_data(resp), want, (size_t)n, "same block as the Feature report");

	/* The dispatch glue marks a request from a transport that does not hold
	 * the session; GET_IDENTITY reports it. */
	ctrl.link_busy = true;
	req_uch(REMAPPR_NS_COMMON, 0x33, REMAPPR_CMD_GET_IDENTITY, NULL, 0, resp, sizeof(resp));
	ctrl.link_busy = false;
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(id_flags(uni_data(resp)),
		      BIT(REMAPPR_WIRE_IDF_SAFE_MODE) | BIT(REMAPPR_WIRE_IDF_FACTORY_CONFIG) |
			      BIT(REMAPPR_WIRE_IDF_LINK_BUSY),
		      "link busy");

	req_uch(REMAPPR_NS_COMMON, 0x32, REMAPPR_CMD_GET_PERSONALITY_MAP, NULL, 0, resp,
		sizeof(resp));
	const uint8_t *d = uni_data(resp);

	zassert_equal(d[4], REMAPPR_NS_COMMON);
	zassert_true(rd16(&d[5]) & BIT(REMAPPR_CMD_GET_IDENTITY), "in the COMMON verb mask");

	/* Universal-only: the legacy flat path refuses it. */
	req(REMAPPR_CMD_GET_IDENTITY, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD);
}

ZTEST_SUITE(control, NULL, NULL, NULL, NULL, NULL);

/* ---- universal routing of the 2026-07-12 verb batch (regression) ----------
 * The host CLI/TS client and the dongle relay drive HAPTIC_PULSE / SET_DISPLAY
 * (LIGHTING) and GET_ERROR_COUNTERS (COMMON) through the 0xE2/UCH router, not
 * the flat legacy path — uni_legacy_pair must admit them or every real
 * transport gets ERR_CMD while the flat-path tests stay green. */

ZTEST(control, test_uch_routes_haptic_and_display)
{
	setup_all();
	haptic_calls = 0;
	haptic_ret = 0;
	display_calls = 0;
	display_ret = 0;
	remappr_control_set_haptic_handler(&ctrl, haptic_handler, NULL);
	remappr_control_set_display_handler(&ctrl, display_handler, NULL);

	uint8_t resp[64];
	uint8_t harg[4] = { 2, 200, 0x2C, 0x01 }; /* effect 2, 200, 300 ms */

	req_uch(REMAPPR_NS_LIGHTING, 0x31, REMAPPR_CMD_HAPTIC_PULSE, harg,
		sizeof(harg), resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK,
		      "HAPTIC_PULSE must be reachable via 0xE2/LIGHTING");
	zassert_equal(haptic_calls, 1, "handler fired via the universal path");
	zassert_equal(haptic_effect, 2);

	uint8_t darg[5] = { 0, 0, 2, 'h', 'i' }; /* slot 0, no flags, "hi" */

	req_uch(REMAPPR_NS_LIGHTING, 0x32, REMAPPR_CMD_SET_DISPLAY, darg,
		sizeof(darg), resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK,
		      "SET_DISPLAY must be reachable via 0xE2/LIGHTING");

	/* Namespace law still holds: the same verbs under COMMON are ERR_CMD. */
	req_uch(REMAPPR_NS_COMMON, 0x33, REMAPPR_CMD_HAPTIC_PULSE, harg,
		sizeof(harg), resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD,
		      "HAPTIC_PULSE under COMMON must stay ERR_CMD");
}

ZTEST(control, test_uch_routes_error_counters)
{
	setup_all();
	ec_snapshot = (struct remappr_control_err_counters){
		.radio_valid = true,
		.mic_fail = 7,
		.tx_chan_fail = 3,
		.link_resync = 1,
	};
	ec_ret = 0;
	remappr_control_set_err_counters_source(&ctrl, ec_source, NULL);

	uint8_t resp[64];
	size_t n = req_uch(REMAPPR_NS_COMMON, 0x34,
			   REMAPPR_CMD_GET_ERROR_COUNTERS, NULL, 0, resp,
			   sizeof(resp));

	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK,
		      "GET_ERROR_COUNTERS must be reachable via 0xE2/COMMON");
	zassert_equal(n, URESP_DATA + REMAPPR_CONTROL_ERR_COUNTERS_LEN);
	zassert_equal(uni_data(resp)[0], 1, "reply version");
	zassert_equal(rd32(&uni_data(resp)[2]), 7, "mic_fail");
	zassert_equal(rd16(&uni_data(resp)[6]), 3, "tx_chan_fail");
}

/* ---- MOUSE namespace (§5.4) ------------------------------------------------ */

static struct remappr_control_motion_config mouse_cfg_snapshot;
static uint16_t mouse_dpi_set;
static uint8_t mouse_accel_set, mouse_scroll_set;
static int mouse_ret;

static int fake_get_motion_config(void *user,
				  struct remappr_control_motion_config *out)
{
	ARG_UNUSED(user);
	*out = mouse_cfg_snapshot;
	return mouse_ret;
}

static int fake_set_dpi(void *user, uint16_t dpi)
{
	ARG_UNUSED(user);
	mouse_dpi_set = dpi;
	return mouse_ret;
}

static int fake_set_accel(void *user, uint8_t profile)
{
	ARG_UNUSED(user);
	mouse_accel_set = profile;
	return mouse_ret;
}

static int fake_set_scroll(void *user, uint8_t mode)
{
	ARG_UNUSED(user);
	mouse_scroll_set = mode;
	return mouse_ret;
}

static const struct remappr_control_mouse_ops fake_mouse_ops = {
	.get_motion_config = fake_get_motion_config,
	.set_dpi = fake_set_dpi,
	.set_accel_profile = fake_set_accel,
	.set_scroll_mode = fake_set_scroll,
};

ZTEST(control, test_mouse_ns_err_cmd_when_unwired)
{
	setup_all(); /* no mouse ops */
	uint8_t resp[64];

	req_uch(REMAPPR_NS_MOUSE, 0x40, REMAPPR_MOUSE_GET_MOTION_CONFIG, NULL,
		0, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD,
		      "MOUSE verbs must ERR_CMD without wired ops");

	/* And the personality map must not list the namespace. */
	size_t n = req_uch(REMAPPR_NS_COMMON, 0x41,
			   REMAPPR_CMD_GET_PERSONALITY_MAP, NULL, 0, resp,
			   sizeof(resp));
	const uint8_t *d = uni_data(resp);
	uint8_t nscount = d[3];

	zassert_true(n > URESP_DATA + 4);
	for (uint8_t i = 0; i < nscount; i++) {
		zassert_not_equal(d[4 + i * 3], REMAPPR_NS_MOUSE,
				  "unwired MOUSE ns leaked into the map");
	}
}

ZTEST(control, test_mouse_motion_config_roundtrip)
{
	setup_all();
	mouse_ret = 0;
	mouse_cfg_snapshot = (struct remappr_control_motion_config){
		.dpi_min = 400,
		.dpi_max = 3200,
		.dpi_step = 100,
		.dpi = 800,
		.accel_profile = 2,
		.scroll_mode = 1,
	};
	remappr_control_set_mouse_ops(&ctrl, &fake_mouse_ops, NULL);

	uint8_t resp[64];
	size_t n = req_uch(REMAPPR_NS_MOUSE, 0x42,
			   REMAPPR_MOUSE_GET_MOTION_CONFIG, NULL, 0, resp,
			   sizeof(resp));

	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(n, URESP_DATA + REMAPPR_CONTROL_MOTION_CONFIG_LEN);

	const uint8_t *d = uni_data(resp);

	zassert_equal(d[0], 1, "reply version");
	zassert_equal(rd16(&d[2]), 400, "dpi_min");
	zassert_equal(rd16(&d[4]), 3200, "dpi_max");
	zassert_equal(rd16(&d[6]), 100, "dpi_step");
	zassert_equal(rd16(&d[8]), 800, "dpi");
	zassert_equal(d[10], 2, "accel profile");
	zassert_equal(d[11], 1, "scroll mode");

	/* Wiring the ops also raises the capability bit + map entry. */
	req_uch(REMAPPR_NS_COMMON, 0x43, REMAPPR_CMD_GET_CAPABILITIES, NULL, 0,
		resp, sizeof(resp));
	zassert_true(rd32(&uni_data(resp)[0]) & REMAPPR_CTRL_VERB_CAP_MOUSE,
		     "CAP_MOUSE set when ops wired");
}

ZTEST(control, test_mouse_setters_validate_and_forward)
{
	setup_all();
	mouse_ret = 0;
	mouse_dpi_set = 0;
	mouse_accel_set = 0;
	mouse_scroll_set = 0;
	remappr_control_set_mouse_ops(&ctrl, &fake_mouse_ops, NULL);

	uint8_t resp[64];
	uint8_t dpi[2] = { 0x20, 0x03 }; /* 800 LE */

	req_uch(REMAPPR_NS_MOUSE, 0x44, REMAPPR_MOUSE_SET_DPI, dpi, 2, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(mouse_dpi_set, 800, "dpi forwarded LE-decoded");

	uint8_t one = 3;

	req_uch(REMAPPR_NS_MOUSE, 0x45, REMAPPR_MOUSE_SET_ACCEL_PROFILE, &one,
		1, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(mouse_accel_set, 3);

	req_uch(REMAPPR_NS_MOUSE, 0x46, REMAPPR_MOUSE_SET_SCROLL_MODE, &one, 1,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(mouse_scroll_set, 3);

	/* Short arg is ERR_ARG before the op runs. */
	mouse_dpi_set = 0;
	req_uch(REMAPPR_NS_MOUSE, 0x47, REMAPPR_MOUSE_SET_DPI, dpi, 1, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG, "short arg");
	zassert_equal(mouse_dpi_set, 0, "op not called on a short arg");

	/* An op rejection (out-of-range) maps to ERR_ARG. */
	mouse_ret = -1;
	req_uch(REMAPPR_NS_MOUSE, 0x48, REMAPPR_MOUSE_SET_DPI, dpi, 2, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG, "op reject");
	mouse_ret = 0;

	/* Unknown MOUSE opcode stays ERR_CMD (forward-compat law). */
	req_uch(REMAPPR_NS_MOUSE, 0x49, 0x60, NULL, 0, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD);

	/* Namespace scoping: the same opcode number under COMMON stays COMMON's
	 * verb (0x02 = GET_SCHEMA_VERSION answers with its own 4-byte reply,
	 * never the mouse op) — dispatch is on the (ns, opcode) pair. */
	mouse_dpi_set = 0;
	size_t cn = req_uch(REMAPPR_NS_COMMON, 0x4A, 0x02, NULL, 0, resp,
			    sizeof(resp));

	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_true(cn > URESP_DATA, "schema-version reply, not mouse");
	zassert_equal(mouse_dpi_set, 0, "mouse op untouched");
}

/* ---- JOYSTICK namespace (input-layout plan §4) ----------------------------- */

static struct remappr_control_joy_state joy_state_snapshot;
static struct remappr_control_joy_config joy_config_snapshot;
static uint8_t joy_last[3];
static int joy_ret;

static int fake_joy_state(void *user, struct remappr_control_joy_state *out)
{
	ARG_UNUSED(user);
	*out = joy_state_snapshot;
	return joy_ret;
}

static int fake_joy_config(void *user, struct remappr_control_joy_config *out)
{
	ARG_UNUSED(user);
	*out = joy_config_snapshot;
	return joy_ret;
}

static int fake_joy_three(uint8_t a, uint8_t b, uint8_t c)
{
	joy_last[0] = a;
	joy_last[1] = b;
	joy_last[2] = c;
	return joy_ret;
}

static int fake_joy_map(void *user, uint8_t axis, uint8_t out_axis, uint8_t flags)
{
	ARG_UNUSED(user);
	return fake_joy_three(axis, out_axis, flags);
}

static int fake_joy_deadzone(void *user, uint8_t axis, uint8_t inner, uint8_t outer)
{
	ARG_UNUSED(user);
	return fake_joy_three(axis, inner, outer);
}

static int fake_joy_calibrate(void *user, uint8_t axis, uint8_t step)
{
	ARG_UNUSED(user);
	return fake_joy_three(axis, step, 0);
}

static const struct remappr_control_joystick_ops fake_joy_ops = {
	.get_axis_state = fake_joy_state,
	.set_axis_map = fake_joy_map,
	.set_deadzone = fake_joy_deadzone,
	.calibrate = fake_joy_calibrate,
	.get_axis_config = fake_joy_config,
};

static void setup_joystick(void)
{
	setup_all();
	joy_ret = 0;
	memset(joy_last, 0, sizeof(joy_last));
	remappr_control_set_joystick_ops(&ctrl, &fake_joy_ops, NULL);
}

ZTEST(control, test_joystick_ns_err_cmd_when_unwired)
{
	setup_all();
	uint8_t resp[64];

	req_uch(REMAPPR_NS_JOYSTICK, 0x50, REMAPPR_JOYSTICK_GET_AXIS_STATE, NULL,
		0, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD);

	req_uch(REMAPPR_NS_COMMON, 0x51, REMAPPR_CMD_GET_PERSONALITY_MAP, NULL, 0,
		resp, sizeof(resp));
	const uint8_t *d = uni_data(resp);

	for (uint8_t i = 0; i < d[3]; i++) {
		zassert_not_equal(d[4 + i * 3], REMAPPR_NS_JOYSTICK,
				  "unwired JOYSTICK ns leaked into the map");
	}
}

/* The byte-locked GET_AXIS_STATE golden the app mirrors: two inputs (rest,
 * full right), buttons 1 and 5, hat right. */
ZTEST(control, test_joystick_axis_state_golden)
{
	static const uint8_t golden[] = {
		0x01, 0x02,
		0x00, 0x08, 0x00, 0x00,
		0xA0, 0x0F, 0xFF, 0x7F,
		0x11, 0x00, 0x00, 0x00,
		0x02,
	};
	uint8_t resp[64];

	setup_joystick();
	joy_state_snapshot = (struct remappr_control_joy_state){
		.count = 2,
		.axis = {{2048, 0}, {4000, 32767}},
		.buttons = 0x11,
		.hat = 2,
	};
	size_t n = req_uch(REMAPPR_NS_JOYSTICK, 0x52,
			   REMAPPR_JOYSTICK_GET_AXIS_STATE, NULL, 0, resp,
			   sizeof(resp));

	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(n, URESP_DATA + sizeof(golden));
	zassert_mem_equal(uni_data(resp), golden, sizeof(golden));

	joy_ret = -1;
	req_uch(REMAPPR_NS_JOYSTICK, 0x53, REMAPPR_JOYSTICK_GET_AXIS_STATE, NULL,
		0, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_STATE, "source failed");
}

/* The byte-locked GET_AXIS_CONFIG golden the app mirrors: the entries, then
 * each input's noise filter (capped at 255) and calibration flags. */
ZTEST(control, test_joystick_axis_config_golden)
{
	static const uint8_t golden[] = {
		0x01, 0x08, 0x02,
		0x00, 0x00, 0x01, 0x08, 0x05, 0x64, 0x00, 0x00, 0x08, 0xA0, 0x0F,
		0x01, 0x03, 0x00, 0x08, 0x05, 0x00, 0x00, 0xD0, 0x07, 0xFF, 0x0F,
		0x0C, 0x01,
		0xFF, 0x00,
	};
	uint8_t resp[64];

	setup_joystick();
	joy_config_snapshot = (struct remappr_control_joy_config){
		.hat_ways = 8,
		.count = 2,
		.axis = {
			{0, 0, 1, 8, 5, 100, 2048, 4000, 12, REMAPPR_JOY_CAL_FLAG_UNDO},
			{1, REMAPPR_JOY_AXIS_FLAG_INVERT | REMAPPR_JOY_AXIS_FLAG_RADIAL,
			 0, 8, 5, 0, 2000, 4095, 300, 0},
		},
	};
	size_t n = req_uch(REMAPPR_NS_JOYSTICK, 0x54,
			   REMAPPR_JOYSTICK_GET_AXIS_CONFIG, NULL, 0, resp,
			   sizeof(resp));

	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(n, URESP_DATA + sizeof(golden));
	zassert_mem_equal(uni_data(resp), golden, sizeof(golden));
}

ZTEST(control, test_joystick_setters_forward)
{
	uint8_t resp[64];
	uint8_t map[3] = {1, 4, 1};
	uint8_t dz[3] = {0, 10, 5};

	setup_joystick();
	req_uch(REMAPPR_NS_JOYSTICK, 0x55, REMAPPR_JOYSTICK_SET_AXIS_MAP, map, 3,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_mem_equal(joy_last, map, 3);

	req_uch(REMAPPR_NS_JOYSTICK, 0x56, REMAPPR_JOYSTICK_SET_DEADZONE, dz, 3,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_mem_equal(joy_last, dz, 3);

	memset(joy_last, 0, sizeof(joy_last));
	req_uch(REMAPPR_NS_JOYSTICK, 0x57, REMAPPR_JOYSTICK_SET_DEADZONE, dz, 2,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG, "short arg");
	zassert_equal(joy_last[1], 0, "op not called on a short arg");

	joy_ret = -1;
	req_uch(REMAPPR_NS_JOYSTICK, 0x58, REMAPPR_JOYSTICK_SET_AXIS_MAP, map, 3,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG, "op reject");

	req_uch(REMAPPR_NS_JOYSTICK, 0x59, 0x60, NULL, 0, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD, "unknown opcode");
}

ZTEST(control, test_joystick_calibrate_statuses)
{
	uint8_t resp[64];
	uint8_t arg[2] = {REMAPPR_JOY_CAL_ALL_AXES, REMAPPR_JOY_CAL_FINISH};

	setup_joystick();
	req_uch(REMAPPR_NS_JOYSTICK, 0x5A, REMAPPR_JOYSTICK_CALIBRATE, arg, 2,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(joy_last[0], REMAPPR_JOY_CAL_ALL_AXES);
	zassert_equal(joy_last[1], REMAPPR_JOY_CAL_FINISH);

	joy_ret = -EINVAL;
	req_uch(REMAPPR_NS_JOYSTICK, 0x5B, REMAPPR_JOYSTICK_CALIBRATE, arg, 2,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG, "bad input or step");

	joy_ret = -EALREADY;
	req_uch(REMAPPR_NS_JOYSTICK, 0x5C, REMAPPR_JOYSTICK_CALIBRATE, arg, 2,
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_STATE, "step out of turn");
}

static int fake_joy_suggest(void *user, struct remappr_control_joy_suggest *out)
{
	ARG_UNUSED(user);
	*out = (struct remappr_control_joy_suggest){
		.count = 2,
		.inner_pct = {4, 0xFF},
		.outer_pct = {6, 0xFF},
	};
	return joy_ret;
}

static const struct remappr_control_joystick_ops fake_joy_suggest_ops = {
	.get_axis_state = fake_joy_state,
	.calibrate = fake_joy_calibrate,
	.cal_suggest = fake_joy_suggest,
};

ZTEST(control, test_joystick_finish_replies_the_suggestion)
{
	static const uint8_t golden[] = {0x01, 0x02, 0x04, 0x06, 0xFF, 0xFF};
	uint8_t resp[64];
	uint8_t arg[2] = {REMAPPR_JOY_CAL_ALL_AXES, REMAPPR_JOY_CAL_FINISH};

	setup_joystick();
	remappr_control_set_joystick_ops(&ctrl, &fake_joy_suggest_ops, NULL);
	size_t n = req_uch(REMAPPR_NS_JOYSTICK, 0x5D, REMAPPR_JOYSTICK_CALIBRATE,
			   arg, 2, resp, sizeof(resp));

	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(n, URESP_DATA + sizeof(golden));
	zassert_mem_equal(uni_data(resp), golden, sizeof(golden));

	/* Only FINISH carries it. */
	arg[1] = REMAPPR_JOY_CAL_CENTRE;
	n = req_uch(REMAPPR_NS_JOYSTICK, 0x5E, REMAPPR_JOYSTICK_CALIBRATE, arg, 2,
		    resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(n, URESP_DATA, "no data on CENTRE");
}

ZTEST(control, test_joystick_finish_without_suggest_op_is_empty)
{
	uint8_t resp[64];
	uint8_t arg[2] = {REMAPPR_JOY_CAL_ALL_AXES, REMAPPR_JOY_CAL_FINISH};

	setup_joystick();
	size_t n = req_uch(REMAPPR_NS_JOYSTICK, 0x5F, REMAPPR_JOYSTICK_CALIBRATE,
			   arg, 2, resp, sizeof(resp));

	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(n, URESP_DATA, "an app without the op replies as before");
}

ZTEST(control, test_joystick_manifest_map_and_cap)
{
	uint8_t resp[400];

	setup_joystick();
	size_t len = manifest(resp, sizeof(resp));
	const uint8_t *d = uni_data(resp);

	zassert_true(manifest_has(d, len, REMAPPR_NS_JOYSTICK,
				  REMAPPR_JOYSTICK_GET_AXIS_STATE));
	zassert_true(manifest_has(d, len, REMAPPR_NS_JOYSTICK,
				  REMAPPR_JOYSTICK_CALIBRATE));
	zassert_true(manifest_has(d, len, REMAPPR_NS_JOYSTICK,
				  REMAPPR_JOYSTICK_GET_AXIS_CONFIG));

	/* Provisional: the JOYSTICK NS_DESC carries ns_version 0. */
	bool seen = false;

	for (size_t o = 0; o + 4U <= len; o += 4U + rd16(&d[o + 2])) {
		if (rd16(&d[o]) == 1U && d[o + 4] == REMAPPR_NS_JOYSTICK) {
			zassert_equal(d[o + 5], REMAPPR_JOYSTICK_NS_VERSION);
			zassert_equal(rd16(&d[o + 6]), 5, "five verbs");
			seen = true;
		}
	}
	zassert_true(seen, "JOYSTICK described");

	req_uch(REMAPPR_NS_COMMON, 0x5D, REMAPPR_CMD_GET_CAPABILITIES, NULL, 0,
		resp, sizeof(resp));
	zassert_true(rd32(&uni_data(resp)[0]) & REMAPPR_CTRL_VERB_CAP_JOYSTICK);
}

/* ---- SENSOR namespace (sensor-settings plan §3) ----------------------------- */

#include <errno.h>

#include <remappr/part.h>

static const struct remappr_part_setting fake_sensor_settings[] = {
	{.id = REMAPPR_SENSOR_ANGLE_TUNE, .type = REMAPPR_PART_TYPE_INT,
	 .unit = REMAPPR_PART_UNIT_DEG, .min = -30, .max = 30, .step = 1, .name = "Tune"},
};
static const struct remappr_part_procedure fake_sensor_procs[] = {
	{.id = REMAPPR_SENSOR_PROC_LIFT_CALIBRATION, .phases = 2,
	 .flags = REMAPPR_PART_PROC_HAS_RESULT, .name = "Lift cal"},
};
static const struct remappr_part_metric fake_sensor_metrics[] = {
	{.id = REMAPPR_SENSOR_METRIC_SURFACE_QUALITY, .max = 182},
};
static const struct remappr_part_desc fake_sensor = {
	.name = "FAKE", .cls = REMAPPR_SENSOR_CLASS_POINTER, .model_id = 0x3395,
	.settings = fake_sensor_settings, .setting_count = 1,
	.procedures = fake_sensor_procs, .procedure_count = 1,
	.metrics = fake_sensor_metrics, .metric_count = 1,
};

static int sens_ret;
static int32_t sens_last[4];
static struct remappr_part_status sens_status;

static uint8_t fake_sensor_count(void *user)
{
	ARG_UNUSED(user);
	return 1U;
}

static const struct remappr_part_desc *fake_sensor_desc(void *user, uint8_t sensor)
{
	ARG_UNUSED(user);
	return (sensor == 0U) ? &fake_sensor : NULL;
}

static int fake_sensor_get(void *user, uint8_t sensor, uint8_t ch, uint8_t id,
			   int32_t *value, int32_t *dflt)
{
	ARG_UNUSED(user);
	sens_last[0] = sensor;
	sens_last[1] = id;
	sens_last[3] = ch;
	*value = -5;
	*dflt = 0;
	return sens_ret;
}

static int fake_sensor_set(void *user, uint8_t sensor, uint8_t ch, uint8_t id,
			   int32_t value, int32_t *applied)
{
	ARG_UNUSED(user);
	sens_last[0] = sensor;
	sens_last[1] = id;
	sens_last[2] = value;
	sens_last[3] = ch;
	*applied = value;
	return sens_ret;
}

static int fake_sensor_run(void *user, uint8_t sensor, uint8_t ch, uint8_t proc,
			   uint8_t step, struct remappr_part_status *st)
{
	ARG_UNUSED(user);
	sens_last[0] = sensor;
	sens_last[1] = proc;
	sens_last[2] = step;
	sens_last[3] = ch;
	*st = sens_status;
	return sens_ret;
}

static int fake_sensor_status(void *user, uint8_t sensor, uint8_t ch, uint8_t proc,
			      struct remappr_part_status *st)
{
	ARG_UNUSED(user);
	ARG_UNUSED(sensor);
	sens_last[3] = ch;
	ARG_UNUSED(proc);
	*st = sens_status;
	return sens_ret;
}

static int fake_sensor_metrics_fn(void *user, uint8_t sensor, uint8_t ch, int32_t *values)
{
	ARG_UNUSED(user);
	ARG_UNUSED(sensor);
	sens_last[3] = ch;
	values[0] = 150;
	return sens_ret;
}

static int fake_sensor_suggest(void *user, uint8_t sensor, uint8_t ch, uint8_t proc,
			       struct remappr_part_suggestion *out, uint8_t max)
{
	ARG_UNUSED(user);
	ARG_UNUSED(sensor);
	ARG_UNUSED(max);
	sens_last[1] = proc;
	sens_last[3] = ch;
	out[0] = (struct remappr_part_suggestion){REMAPPR_SENSOR_DEADZONE_INNER, 7};
	return (sens_ret != 0) ? sens_ret : 1;
}

static const struct remappr_control_sensor_ops fake_sensor_ops = {
	.count = fake_sensor_count,
	.desc = fake_sensor_desc,
	.get = fake_sensor_get,
	.set = fake_sensor_set,
	.run = fake_sensor_run,
	.status = fake_sensor_status,
	.metrics = fake_sensor_metrics_fn,
	.suggest = fake_sensor_suggest,
};

static void setup_sensor(void)
{
	setup_all();
	sens_ret = 0;
	memset(sens_last, 0, sizeof(sens_last));
	sens_status = (struct remappr_part_status){0};
	remappr_control_set_sensor_ops(&ctrl, &fake_sensor_ops, NULL);
}

ZTEST(control, test_sensor_ns_err_cmd_when_unwired)
{
	uint8_t resp[400];

	setup_all();
	req_uch(REMAPPR_NS_SENSOR, 0x60, REMAPPR_SENSOR_GET_SENSORS, NULL, 0, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD);

	size_t len = manifest(resp, sizeof(resp));

	zassert_false(manifest_has(uni_data(resp), len, REMAPPR_NS_SENSOR,
				   REMAPPR_SENSOR_GET_SENSORS));
}

ZTEST(control, test_sensor_manifest_map_and_cap)
{
	uint8_t resp[400];

	setup_sensor();
	size_t len = manifest(resp, sizeof(resp));
	const uint8_t *d = uni_data(resp);
	bool seen = false;

	zassert_true(manifest_has(d, len, REMAPPR_NS_SENSOR, REMAPPR_SENSOR_SET_SETTING));
	zassert_true(manifest_has(d, len, REMAPPR_NS_SENSOR, REMAPPR_SENSOR_GET_METRICS));
	for (size_t o = 0; o + 4U <= len; o += 4U + rd16(&d[o + 2])) {
		if (rd16(&d[o]) == 1U && d[o + 4] == REMAPPR_NS_SENSOR) {
			zassert_equal(d[o + 5], 1, "frozen at ns_version 1");
			zassert_equal(rd16(&d[o + 6]), 9, "nine verbs");
			seen = true;
		}
	}
	zassert_true(seen, "SENSOR described");

	req_uch(REMAPPR_NS_COMMON, 0x61, REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp,
		sizeof(resp));
	zassert_true(rd32(&uni_data(resp)[0]) & REMAPPR_CTRL_VERB_CAP_SENSOR);
}

ZTEST(control, test_sensor_list_and_setting_golden)
{
	static const uint8_t sensors[] = {
		0x02, 0x01, 0x01,
		0x00, 0x01, 0x95, 0x33, 0x01, 0x01, 0x01, 0x01, 0x00, 0x04, 'F', 'A', 'K', 'E',
	};
	static const uint8_t setting[] = {
		0x02, 0x12, 0x02, 0x00, 0x03, 0x00,
		0xFB, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
		0xE2, 0xFF, 0xFF, 0xFF, 0x1E, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
		0x04, 'T', 'u', 'n', 'e',
	};
	const uint8_t pos0[] = {0, 0};
	const uint8_t pos1[] = {0, 1};
	const uint8_t sensor1[] = {1, 0};
	uint8_t resp[64];

	setup_sensor();
	size_t n = req_uch(REMAPPR_NS_SENSOR, 0x62, REMAPPR_SENSOR_GET_SENSORS, NULL, 0,
			   resp, sizeof(resp));

	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(n, URESP_DATA + sizeof(sensors));
	zassert_mem_equal(uni_data(resp), sensors, sizeof(sensors));

	n = req_uch(REMAPPR_NS_SENSOR, 0x63, REMAPPR_SENSOR_GET_SETTING, pos0, 2, resp,
		    sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(n, URESP_DATA + sizeof(setting));
	zassert_mem_equal(uni_data(resp), setting, sizeof(setting));
	zassert_equal(sens_last[1], REMAPPR_SENSOR_ANGLE_TUNE, "read by its id");

	req_uch(REMAPPR_NS_SENSOR, 0x64, REMAPPR_SENSOR_GET_SETTING, pos1, 2, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG, "no second setting");
	req_uch(REMAPPR_NS_SENSOR, 0x65, REMAPPR_SENSOR_GET_SETTING, sensor1, 2, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG, "no second sensor");
	sens_ret = -EAGAIN;
	req_uch(REMAPPR_NS_SENSOR, 0x66, REMAPPR_SENSOR_GET_SETTING, pos0, 2, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_STATE, "not ready");
}

ZTEST(control, test_sensor_set_setting)
{
	const uint8_t arg[] = {0, REMAPPR_SENSOR_ANGLE_TUNE, 2, 0xF6, 0xFF, 0xFF, 0xFF};
	uint8_t resp[64];

	setup_sensor();
	size_t n = req_uch(REMAPPR_NS_SENSOR, 0x67, REMAPPR_SENSOR_SET_SETTING, arg,
			   sizeof(arg), resp, sizeof(resp));

	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(n, URESP_DATA + 4U);
	zassert_equal((int32_t)rd32(uni_data(resp)), -10, "applied");
	zassert_equal(sens_last[2], -10);
	zassert_equal(sens_last[3], 2, "the channel");

	req_uch(REMAPPR_NS_SENSOR, 0x68, REMAPPR_SENSOR_SET_SETTING, arg, 6, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG, "short arg");
	sens_ret = -EINVAL;
	req_uch(REMAPPR_NS_SENSOR, 0x69, REMAPPR_SENSOR_SET_SETTING, arg, sizeof(arg),
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG, "out of range");
	sens_ret = -EPERM;
	req_uch(REMAPPR_NS_SENSOR, 0x6A, REMAPPR_SENSOR_SET_SETTING, arg, sizeof(arg),
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_STATE, "gated option");
}

ZTEST(control, test_sensor_procedure_and_metrics_golden)
{
	static const uint8_t proc[] = {0x01, 0x01, 0x02, 0x01,
				       0x08, 'L', 'i', 'f', 't', ' ', 'c', 'a', 'l'};
	static const uint8_t status[] = {0x01, 0x01, 0x02, 0xB0, 0x04, 0xB8, 0x0B, 0x00, 0x00};
	static const uint8_t stored[] = {0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01};
	static const uint8_t metrics[] = {0x01, 0x01,
					  0x01, 0x96, 0x00, 0x00, 0x00, 0xB6, 0x00, 0x00, 0x00};
	const uint8_t pos0[] = {0, 0};
	const uint8_t run[] = {0, REMAPPR_SENSOR_PROC_LIFT_CALIBRATION,
			       REMAPPR_PART_STEP_NEXT, REMAPPR_PART_CH_ALL};
	const uint8_t which[] = {0, REMAPPR_SENSOR_PROC_LIFT_CALIBRATION};
	const uint8_t sensor0[] = {0};
	uint8_t resp[64];

	setup_sensor();
	size_t n = req_uch(REMAPPR_NS_SENSOR, 0x6B, REMAPPR_SENSOR_GET_PROCEDURE, pos0, 2,
			   resp, sizeof(resp));

	zassert_equal(n, URESP_DATA + sizeof(proc));
	zassert_mem_equal(uni_data(resp), proc, sizeof(proc));

	sens_status = (struct remappr_part_status){
		.state = REMAPPR_PART_STATE_RUNNING, .phase = 2, .progress = 1200,
		.total = 3000,
	};
	n = req_uch(REMAPPR_NS_SENSOR, 0x6C, REMAPPR_SENSOR_RUN_PROCEDURE, run, 3, resp,
		    sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG, "the channel is required");
	n = req_uch(REMAPPR_NS_SENSOR, 0x6C, REMAPPR_SENSOR_RUN_PROCEDURE, run, 4, resp,
		    sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_mem_equal(uni_data(resp), status, sizeof(status));
	zassert_equal(sens_last[2], REMAPPR_PART_STEP_NEXT);
	zassert_equal(sens_last[3], REMAPPR_PART_CH_ALL);

	n = req_uch(REMAPPR_NS_SENSOR, 0x6D, REMAPPR_SENSOR_GET_PROCEDURE_STATUS, which, 2,
		    resp, sizeof(resp));
	zassert_equal(n, URESP_DATA + sizeof(status));
	zassert_mem_equal(uni_data(resp), status, sizeof(status));

	/* Idle with a stored result (restored at boot): the flag says so. */
	sens_status = (struct remappr_part_status){.flags = REMAPPR_PART_STATUS_HAS_RESULT};
	n = req_uch(REMAPPR_NS_SENSOR, 0x6F, REMAPPR_SENSOR_GET_PROCEDURE_STATUS, which, 2,
		    resp, sizeof(resp));
	zassert_equal(n, URESP_DATA + sizeof(stored));
	zassert_mem_equal(uni_data(resp), stored, sizeof(stored));

	n = req_uch(REMAPPR_NS_SENSOR, 0x6E, REMAPPR_SENSOR_GET_METRICS, sensor0, 1, resp,
		    sizeof(resp));
	zassert_equal(n, URESP_DATA + sizeof(metrics));
	zassert_mem_equal(uni_data(resp), metrics, sizeof(metrics));
}

ZTEST(control, test_part_channel_io_and_result)
{
	static const uint8_t suggestion[] = {0x01, 0x01, 0x43, 0x07, 0x00, 0x00, 0x00};
	const uint8_t get_ch[] = {0, 0, 3};
	const uint8_t metrics_ch[] = {0, 5};
	const uint8_t io[] = {0};
	const uint8_t result[] = {0, REMAPPR_SENSOR_PROC_LIFT_CALIBRATION, 1};
	uint8_t resp[64];

	setup_sensor();
	req_uch(REMAPPR_NS_SENSOR, 0x70, REMAPPR_SENSOR_GET_SETTING, get_ch, sizeof(get_ch),
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(sens_last[3], 3, "asked for channel 3");
	zassert_equal(uni_data(resp)[5], 0, "not PER_CHANNEL: answers for channel 0");

	req_uch(REMAPPR_NS_SENSOR, 0x71, REMAPPR_SENSOR_GET_METRICS, metrics_ch,
		sizeof(metrics_ch), resp, sizeof(resp));
	zassert_equal(sens_last[3], 5);

	size_t n = req_uch(REMAPPR_NS_SENSOR, 0x72, REMAPPR_SENSOR_GET_IO, io, sizeof(io), resp,
			   sizeof(resp));

	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(n, URESP_DATA + 3U, "no IO listed: empty page");

	n = req_uch(REMAPPR_NS_SENSOR, 0x73, REMAPPR_SENSOR_GET_PROCEDURE_RESULT, result,
		    sizeof(result), resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(n, URESP_DATA + sizeof(suggestion));
	zassert_mem_equal(uni_data(resp), suggestion, sizeof(suggestion));
	zassert_equal(sens_last[3], 1);
	req_uch(REMAPPR_NS_SENSOR, 0x74, REMAPPR_SENSOR_GET_PROCEDURE_RESULT, result, 2, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG, "short arg");
}

/* ---- manifest: COMMON lists GET_LINK_LIMITS, ns_version per namespace ---- */

/* The ns_version of namespace @p ns in a manifest, or -1 when absent. */
static int manifest_ns_version(const uint8_t *d, size_t len, uint8_t ns)
{
	size_t o = 0;

	while (o + 4U <= len) {
		uint16_t type = rd16(&d[o]);
		uint16_t vlen = rd16(&d[o + 2]);
		const uint8_t *v = &d[o + 4];

		o += 4U + vlen;
		if (type == 1U && v[0] == ns) {
			return v[1];
		}
	}
	return -1;
}

ZTEST(control, test_manifest_common_lists_link_limits)
{
	uint8_t resp[512];

	setup_all();
	size_t n = manifest(resp, sizeof(resp));

	zassert_true(manifest_has(uni_data(resp), n, REMAPPR_NS_COMMON,
				  REMAPPR_CMD_GET_LINK_LIMITS),
		     "GET_LINK_LIMITS is served, so the manifest lists it");
}

ZTEST(control, test_manifest_ns_versions_come_from_each_namespace)
{
	uint8_t resp[512];

	setup_layers();
	size_t n = manifest(resp, sizeof(resp));

	zassert_equal(manifest_ns_version(uni_data(resp), n, REMAPPR_NS_COMMON),
		      REMAPPR_COMMON_NS_VERSION);
	zassert_equal(manifest_ns_version(uni_data(resp), n, REMAPPR_NS_KEYBOARD),
		      REMAPPR_KEYBOARD_NS_VERSION);
}

ZTEST(control, test_personality_map_mask_covers_served_low_verbs)
{
	uint8_t resp[128];

	setup_all();
	(void)req_uch(REMAPPR_NS_COMMON, 0x05, REMAPPR_CMD_GET_PERSONALITY_MAP, NULL, 0,
		      resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);

	const uint8_t *d = uni_data(resp);
	uint16_t mask = rd16(&d[5]); /* first record: COMMON */

	zassert_equal(d[4], REMAPPR_NS_COMMON);
	zassert_true(mask & BIT(REMAPPR_CMD_SUBSCRIBE_EVENTS));
	zassert_true(mask & BIT(REMAPPR_CMD_UNSUBSCRIBE));
	zassert_true(mask & BIT(REMAPPR_CMD_GET_LINK_LIMITS));
}

/* ---- CLUSTER namespace (universal device model §7.1) ------------------------ */
#include <remappr/cluster_ns.h>

static int cl_ret;
static uint64_t cl_last_id;
static uint16_t cl_last_short;
static uint8_t cl_last_side;

static void fake_cl_info(void *user, struct remappr_cluster_info *out)
{
	ARG_UNUSED(user);
	*out = (struct remappr_cluster_info){
		.id = 0x1122334455667788ULL, .id_source = 3, .mode = 0, .fwd_mode = 1,
		.coordinator = 0x0102, .member_count = 3, .my_short_id = 2, .my_side = 1,
		.flags = REMAPPR_CLUSTER_FLAG_LOCKED | REMAPPR_CLUSTER_FLAG_SIDE_CONFLICT,
		.my_side_source = 1, /* inferred */
	};
}

/* Three members; member i has short_id i + 1 and uid byte 0 = 0xA0 + i. */
static uint8_t fake_cl_members(void *user, uint8_t start, struct remappr_cluster_member *out,
			       uint8_t cap, uint8_t *total)
{
	uint8_t n = 0;

	ARG_UNUSED(user);
	*total = 3;
	for (uint8_t i = start; i < 3 && n < cap; i++) {
		out[n++] = (struct remappr_cluster_member){
			.short_id = (uint16_t)(i + 1U), .uid = {(uint8_t)(0xA0 + i)},
			.side = i, .function_bits = 0x0F, .link = 1, .role = 4,
			.battery_soc = 0xFF, .fw_major = 1, .fw_minor = 2, .fw_patch = 3,
			.position_base = 0xFFFF,
		};
	}
	return n;
}

static int fake_cl_set_id(void *user, uint64_t id)
{
	ARG_UNUSED(user);
	cl_last_id = id;
	return cl_ret;
}

static int fake_cl_set_side(void *user, uint16_t short_id, uint8_t side)
{
	ARG_UNUSED(user);
	cl_last_short = short_id;
	cl_last_side = side;
	return cl_ret;
}

static int fake_cl_split(void *user, uint16_t short_id)
{
	ARG_UNUSED(user);
	cl_last_short = short_id;
	return cl_ret;
}

static const struct remappr_control_cluster_ops fake_cluster_ops = {
	.info = fake_cl_info,
	.members = fake_cl_members,
	.set_id = fake_cl_set_id,
	.set_side = fake_cl_set_side,
	.split = fake_cl_split,
};

static void setup_cluster(void)
{
	setup_all();
	cl_ret = 0;
	cl_last_id = 0;
	cl_last_short = 0xFFFF;
	cl_last_side = 0;
	remappr_control_set_cluster_ops(&ctrl, &fake_cluster_ops, NULL);
}

ZTEST(control, test_cluster_ns_err_cmd_when_unwired)
{
	uint8_t resp[400];

	setup_all();
	req_uch(REMAPPR_NS_CLUSTER, 0x70, REMAPPR_CLUSTER_GET_INFO, NULL, 0, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD);

	size_t len = manifest(resp, sizeof(resp));

	zassert_false(manifest_has(uni_data(resp), len, REMAPPR_NS_CLUSTER,
				   REMAPPR_CLUSTER_GET_INFO));
}

ZTEST(control, test_cluster_manifest_and_map)
{
	uint8_t resp[400];
	bool seen = false;

	setup_cluster();
	size_t len = manifest(resp, sizeof(resp));
	const uint8_t *d = uni_data(resp);

	zassert_true(manifest_has(d, len, REMAPPR_NS_CLUSTER, REMAPPR_CLUSTER_SPLIT));
	zassert_false(manifest_has(d, len, REMAPPR_NS_CLUSTER, REMAPPR_CLUSTER_MERGE),
		      "MERGE lands with the relay (part 4)");
	for (size_t o = 0; o + 4U <= len; o += 4U + rd16(&d[o + 2])) {
		if (rd16(&d[o]) == 1U && d[o + 4] == REMAPPR_NS_CLUSTER) {
			zassert_equal(d[o + 5], REMAPPR_CLUSTER_NS_VERSION, "ns_version 1");
			zassert_equal(rd16(&d[o + 6]), 5, "five verbs");
			seen = true;
		}
	}
	zassert_true(seen, "CLUSTER described");

	req_uch(REMAPPR_NS_COMMON, 0x71, REMAPPR_CMD_GET_PERSONALITY_MAP, NULL, 0, resp,
		sizeof(resp));
	const uint8_t *pm = uni_data(resp);
	bool listed = false;

	for (uint8_t i = 0; i < pm[3]; i++) {
		listed |= pm[4 + i * 3] == REMAPPR_NS_CLUSTER;
	}
	zassert_true(listed, "the personality map lists CLUSTER");
}

ZTEST(control, test_cluster_info_golden)
{
	static const uint8_t golden[REMAPPR_CLUSTER_INFO_LEN] = {
		0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, /* id */
		3, 0, 1,                                        /* source, mode, fwd_mode */
		0x02, 0x01,                                     /* coordinator */
		3, 2, 1, 0x05,                                  /* count, me, side, flags */
		1,                                              /* side source: inferred (D7) */
	};
	uint8_t resp[128];

	setup_cluster();
	req_uch(REMAPPR_NS_CLUSTER, 0x72, REMAPPR_CLUSTER_GET_INFO, NULL, 0, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(rd16(&resp[URESP_INNER + 4]), sizeof(golden));
	zassert_mem_equal(uni_data(resp), golden, sizeof(golden));
}

ZTEST(control, test_cluster_members_paged)
{
	static const uint8_t first[REMAPPR_CLUSTER_MEMBER_LEN] = {
		0x01, 0x00,                                     /* short_id */
		0xA0, 0, 0, 0, 0, 0, 0, 0,                      /* uid */
		0,                                              /* side */
		0x0F, 0, 0, 0,                                  /* function_bits */
		1, 4, 0xFF, 1, 2, 3,                            /* link role soc fw */
		0xFF, 0xFF,                                     /* position_base */
	};
	uint8_t resp[128];
	uint8_t start = 0;

	setup_cluster();
	req_uch(REMAPPR_NS_CLUSTER, 0x73, REMAPPR_CLUSTER_GET_MEMBERS, &start, 1, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	const uint8_t *d = uni_data(resp);

	zassert_equal(d[0], 3, "total");
	zassert_equal(d[1], REMAPPR_CLUSTER_MEMBERS_PER_PAGE, "a page of two");
	zassert_equal(rd16(&resp[URESP_INNER + 4]),
		      REMAPPR_CLUSTER_MEMBERS_HDR_LEN + 2 * REMAPPR_CLUSTER_MEMBER_LEN,
		      "48 bytes: fits the unsealed chunk");
	zassert_mem_equal(&d[2], first, sizeof(first));

	start = 2;
	req_uch(REMAPPR_NS_CLUSTER, 0x74, REMAPPR_CLUSTER_GET_MEMBERS, &start, 1, resp,
		sizeof(resp));
	d = uni_data(resp);
	zassert_equal(d[0], 3);
	zassert_equal(d[1], 1, "the last page");
	zassert_equal(rd16(&d[2]), 3, "member 3");

	/* No start byte is a malformed request. */
	req_uch(REMAPPR_NS_CLUSTER, 0x75, REMAPPR_CLUSTER_GET_MEMBERS, NULL, 0, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG);
}

/* §11.1 GET_LATENCY: member 2 has 5 samples < 512 µs and 1 past the top. */
static bool cl_lat_cleared;

static int fake_cl_latency(void *user, uint16_t short_id, bool clear,
			   struct remappr_lat_hist *out, uint8_t *link)
{
	ARG_UNUSED(user);
	if (short_id != 2U) {
		return -EINVAL;
	}
	*out = (struct remappr_lat_hist){.n = {[2] = 5, [REMAPPR_LAT_BUCKETS - 1U] = 1}};
	*link = 1;
	cl_lat_cleared = clear;
	return 0;
}

static const struct remappr_control_cluster_ops fake_cluster_lat_ops = {
	.info = fake_cl_info,
	.members = fake_cl_members,
	.set_id = fake_cl_set_id,
	.set_side = fake_cl_set_side,
	.split = fake_cl_split,
	.latency = fake_cl_latency,
};

ZTEST(control, test_cluster_latency_verb)
{
	uint8_t resp[400];
	const uint8_t arg[3] = {2, 0, REMAPPR_CLUSTER_LATENCY_FLAG_CLEAR};
	const uint8_t bad[3] = {9, 0, 0};

	setup_cluster();
	zassert_false(manifest_has(uni_data(resp), manifest(resp, sizeof(resp)),
				   REMAPPR_NS_CLUSTER, REMAPPR_CLUSTER_GET_LATENCY),
		      "no histograms, no verb");
	req_uch(REMAPPR_NS_CLUSTER, 0x7C, REMAPPR_CLUSTER_GET_LATENCY, arg, sizeof(arg), resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD);

	remappr_control_set_cluster_ops(&ctrl, &fake_cluster_lat_ops, NULL);
	zassert_true(manifest_has(uni_data(resp), manifest(resp, sizeof(resp)),
				  REMAPPR_NS_CLUSTER, REMAPPR_CLUSTER_GET_LATENCY));
	req_uch(REMAPPR_NS_CLUSTER, 0x7D, REMAPPR_CLUSTER_GET_LATENCY, arg, sizeof(arg), resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(rd16(&resp[URESP_INNER + 4]),
		      REMAPPR_CLUSTER_LATENCY_HDR_LEN + 2 * REMAPPR_LAT_BUCKETS);

	const uint8_t *d = uni_data(resp);

	zassert_equal(d[0], REMAPPR_CLUSTER_LATENCY_VERSION);
	zassert_equal(rd16(&d[1]), 2, "short_id");
	zassert_equal(d[3], 1, "link");
	zassert_equal(d[4], REMAPPR_LAT_BUCKETS);
	zassert_equal(d[5], REMAPPR_LAT_FIRST_LOG2);
	zassert_equal(rd16(&d[6 + 2 * 2]), 5, "bucket 2");
	zassert_equal(rd16(&d[6 + 2 * (REMAPPR_LAT_BUCKETS - 1)]), 1, "the top bucket");
	zassert_true(cl_lat_cleared, "the clear flag reached the op");

	req_uch(REMAPPR_NS_CLUSTER, 0x7E, REMAPPR_CLUSTER_GET_LATENCY, bad, sizeof(bad), resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG, "unknown member");
	req_uch(REMAPPR_NS_CLUSTER, 0x7F, REMAPPR_CLUSTER_GET_LATENCY, arg, 2, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG, "short arg");
}

/* §8.4 PEER_PAIR: only an image with a peer link offers it; seconds reach the op. */
static int cl_peer_secs = -1;

static int fake_cl_peer_pair(void *user, uint8_t seconds)
{
	ARG_UNUSED(user);
	cl_peer_secs = seconds;
	return cl_ret;
}

static const struct remappr_control_cluster_ops fake_cluster_peer_ops = {
	.info = fake_cl_info,
	.members = fake_cl_members,
	.set_id = fake_cl_set_id,
	.set_side = fake_cl_set_side,
	.split = fake_cl_split,
	.peer_pair = fake_cl_peer_pair,
};

ZTEST(control, test_cluster_peer_pair_verb)
{
	uint8_t resp[400];
	const uint8_t secs = 30;

	setup_cluster();
	zassert_false(manifest_has(uni_data(resp), manifest(resp, sizeof(resp)),
				   REMAPPR_NS_CLUSTER, REMAPPR_CLUSTER_PEER_PAIR),
		      "no peer link, no verb");
	req_uch(REMAPPR_NS_CLUSTER, 0x60, REMAPPR_CLUSTER_PEER_PAIR, &secs, 1, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD);

	remappr_control_set_cluster_ops(&ctrl, &fake_cluster_peer_ops, NULL);
	zassert_true(manifest_has(uni_data(resp), manifest(resp, sizeof(resp)),
				  REMAPPR_NS_CLUSTER, REMAPPR_CLUSTER_PEER_PAIR));
	req_uch(REMAPPR_NS_CLUSTER, 0x61, REMAPPR_CLUSTER_PEER_PAIR, &secs, 1, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(cl_peer_secs, 30);

	req_uch(REMAPPR_NS_CLUSTER, 0x62, REMAPPR_CLUSTER_PEER_PAIR, NULL, 0, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG, "no seconds byte");
	cl_ret = -ENODEV; /* the radio has no role */
	req_uch(REMAPPR_NS_CLUSTER, 0x63, REMAPPR_CLUSTER_PEER_PAIR, &secs, 1, resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_STATE);
}

/* F7-Q7 REKEY: only an image whose key the device makes offers it. */
static int cl_rekeys;

static int fake_cl_rekey(void *user)
{
	ARG_UNUSED(user);
	cl_rekeys++;
	return cl_ret;
}

static const struct remappr_control_cluster_ops fake_cluster_rekey_ops = {
	.info = fake_cl_info,
	.members = fake_cl_members,
	.set_id = fake_cl_set_id,
	.set_side = fake_cl_set_side,
	.split = fake_cl_split,
	.rekey = fake_cl_rekey,
};

ZTEST(control, test_cluster_rekey_verb)
{
	uint8_t resp[400];

	setup_cluster();
	zassert_false(manifest_has(uni_data(resp), manifest(resp, sizeof(resp)),
				   REMAPPR_NS_CLUSTER, REMAPPR_CLUSTER_REKEY),
		      "no device key, no verb");
	req_uch(REMAPPR_NS_CLUSTER, 0x64, REMAPPR_CLUSTER_REKEY, NULL, 0, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD);

	remappr_control_set_cluster_ops(&ctrl, &fake_cluster_rekey_ops, NULL);
	zassert_true(manifest_has(uni_data(resp), manifest(resp, sizeof(resp)),
				  REMAPPR_NS_CLUSTER, REMAPPR_CLUSTER_REKEY));
	req_uch(REMAPPR_NS_CLUSTER, 0x65, REMAPPR_CLUSTER_REKEY, NULL, 0, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(cl_rekeys, 1);
	cl_ret = -EPERM; /* not the coordinator */
	req_uch(REMAPPR_NS_CLUSTER, 0x66, REMAPPR_CLUSTER_REKEY, NULL, 0, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_STATE);
}

/* F7 FORGET: only an image with a peer link offers it; u16 short-id. */
static int cl_forgets;
static uint16_t cl_forget_id;

static int fake_cl_forget(void *user, uint16_t short_id)
{
	ARG_UNUSED(user);
	cl_forgets++;
	cl_forget_id = short_id;
	return cl_ret;
}

static const struct remappr_control_cluster_ops fake_cluster_forget_ops = {
	.info = fake_cl_info,
	.members = fake_cl_members,
	.set_id = fake_cl_set_id,
	.set_side = fake_cl_set_side,
	.split = fake_cl_split,
	.forget = fake_cl_forget,
};

ZTEST(control, test_cluster_forget_verb)
{
	const uint8_t sid[2] = {0x21, 0x00};
	uint8_t resp[400];

	setup_cluster();
	zassert_false(manifest_has(uni_data(resp), manifest(resp, sizeof(resp)),
				   REMAPPR_NS_CLUSTER, REMAPPR_CLUSTER_FORGET),
		      "no peer link, no verb");
	req_uch(REMAPPR_NS_CLUSTER, 0x67, REMAPPR_CLUSTER_FORGET, sid, 2, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD);

	remappr_control_set_cluster_ops(&ctrl, &fake_cluster_forget_ops, NULL);
	zassert_true(manifest_has(uni_data(resp), manifest(resp, sizeof(resp)),
				  REMAPPR_NS_CLUSTER, REMAPPR_CLUSTER_FORGET));
	cl_ret = 0;
	cl_forgets = 0;
	req_uch(REMAPPR_NS_CLUSTER, 0x68, REMAPPR_CLUSTER_FORGET, sid, 1, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG, "u16 short-id");
	req_uch(REMAPPR_NS_CLUSTER, 0x69, REMAPPR_CLUSTER_FORGET, sid, 2, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(cl_forgets, 1);
	zassert_equal(cl_forget_id, 0x0021);
	cl_ret = -EBUSY; /* a wired member still online */
	req_uch(REMAPPR_NS_CLUSTER, 0x6A, REMAPPR_CLUSTER_FORGET, sid, 2, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_STATE);
	cl_ret = -EINVAL; /* no such member */
	req_uch(REMAPPR_NS_CLUSTER, 0x6B, REMAPPR_CLUSTER_FORGET, sid, 2, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG);
	cl_ret = 0;
}

ZTEST(control, test_cluster_identity_verbs)
{
	const uint8_t id[8] = {0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01};
	const uint8_t side[3] = {0x00, 0x00, 0x01};
	const uint8_t split[2] = {0x02, 0x00};
	uint8_t resp[128];

	setup_cluster();
	req_uch(REMAPPR_NS_CLUSTER, 0x76, REMAPPR_CLUSTER_SET_ID, id, sizeof(id), resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(cl_last_id, 0x0102030405060708ULL);

	req_uch(REMAPPR_NS_CLUSTER, 0x77, REMAPPR_CLUSTER_SET_SIDE, side, sizeof(side), resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(cl_last_short, REMAPPR_CLUSTER_SELF);
	zassert_equal(cl_last_side, 1);

	req_uch(REMAPPR_NS_CLUSTER, 0x78, REMAPPR_CLUSTER_SPLIT, split, sizeof(split), resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(cl_last_short, 2);

	/* The service's refusals map onto RUCP statuses. */
	cl_ret = -EPERM; /* locked / strapped */
	req_uch(REMAPPR_NS_CLUSTER, 0x79, REMAPPR_CLUSTER_SET_ID, id, sizeof(id), resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_STATE);
	cl_ret = -EBUSY; /* split while wired */
	req_uch(REMAPPR_NS_CLUSTER, 0x7A, REMAPPR_CLUSTER_SPLIT, split, sizeof(split), resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_STATE);
	cl_ret = -EINVAL; /* another member: that goes through the relay */
	req_uch(REMAPPR_NS_CLUSTER, 0x7B, REMAPPR_CLUSTER_SET_SIDE, side, sizeof(side), resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG);

	/* Short arguments and the verbs of part 4. */
	req_uch(REMAPPR_NS_CLUSTER, 0x7C, REMAPPR_CLUSTER_SET_ID, id, 7, resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG);
	req_uch(REMAPPR_NS_CLUSTER, 0x7D, REMAPPR_CLUSTER_MERGE, id, sizeof(id), resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD);
}

/* ---- CLUSTER.RELAY and the cluster relay endpoint (§7.3) ------------------- */

static int relay_ret;
static size_t relay_len;

static int fake_cl_relay(void *user, const uint8_t *frame, size_t len)
{
	ARG_UNUSED(user);
	ARG_UNUSED(frame);
	relay_len = len;
	return relay_ret;
}

static const struct remappr_control_cluster_ops fake_cluster_relay_ops = {
	.info = fake_cl_info,
	.members = fake_cl_members,
	.set_id = fake_cl_set_id,
	.set_side = fake_cl_set_side,
	.split = fake_cl_split,
	.relay = fake_cl_relay,
};

/* A frame as the cluster relay hands it to a member: target_node = its id. */
static size_t req_cluster(uint8_t ns, uint8_t cmd, const uint8_t *arg, uint16_t arg_len,
			  uint8_t *resp, size_t cap)
{
	uint8_t buf[64] = {REMAPPR_CONTROL_UNIVERSAL_TAG, REMAPPR_UCH_VERSION, ns, 0, 0x51,
			   0x02, 0x00, 0, 0, cmd, 0x42, (uint8_t)arg_len, 0};

	if (arg_len) {
		memcpy(&buf[13], arg, arg_len);
	}
	return remappr_control_dispatch_universal_relayed(&ctrl, buf, 13U + arg_len, resp, cap);
}

ZTEST(control, test_cluster_relay_endpoint_follows_auth)
{
	const uint8_t id[8] = {1};
	const uint8_t start = 0;
	uint8_t resp[256];

	setup_cluster();
	/* A read in plaintext is served, the relayed target_node accepted. */
	zassert_true(req_cluster(REMAPPR_NS_COMMON, REMAPPR_CMD_GET_DEVICE_INFO, NULL, 0, resp,
				 sizeof(resp)) > 0);
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	req_cluster(REMAPPR_NS_CLUSTER, REMAPPR_CLUSTER_GET_MEMBERS, &start, 1, resp,
		    sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);

	/* A write follows the member's own auth (ruling 2026-12-16): this build
	 * has none, so it is served as on the member's USB. */
	cl_last_id = 0;
	req_cluster(REMAPPR_NS_CLUSTER, REMAPPR_CLUSTER_SET_ID, id, sizeof(id), resp,
		    sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK);
	zassert_equal(cl_last_id, 1U, "the write ran");
}

ZTEST(control, test_cluster_relay_verb)
{
	uint8_t frame[20] = {REMAPPR_CONTROL_UNIVERSAL_TAG};
	uint8_t resp[256];

	setup_cluster();
	size_t len = manifest(resp, sizeof(resp));

	zassert_false(manifest_has(uni_data(resp), len, REMAPPR_NS_CLUSTER,
				   REMAPPR_CLUSTER_RELAY), "no relay op: not listed");
	req_uch(REMAPPR_NS_CLUSTER, 0x60, REMAPPR_CLUSTER_RELAY, frame, sizeof(frame), resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_CMD);

	remappr_control_set_cluster_ops(&ctrl, &fake_cluster_relay_ops, NULL);
	len = manifest(resp, sizeof(resp));
	zassert_true(manifest_has(uni_data(resp), len, REMAPPR_NS_CLUSTER,
				  REMAPPR_CLUSTER_RELAY));

	/* Sent: the reply comes later, so nothing goes back now. */
	relay_ret = 0;
	zassert_equal(req_uch(REMAPPR_NS_CLUSTER, 0x61, REMAPPR_CLUSTER_RELAY, frame,
			      sizeof(frame), resp, sizeof(resp)), 0);
	zassert_equal(relay_len, sizeof(frame));

	relay_ret = -EBUSY; /* one relay outstanding */
	req_uch(REMAPPR_NS_CLUSTER, 0x62, REMAPPR_CLUSTER_RELAY, frame, sizeof(frame), resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_STATE);
	relay_ret = -EINVAL; /* malformed, or addressed to this node */
	req_uch(REMAPPR_NS_CLUSTER, 0x63, REMAPPR_CLUSTER_RELAY, frame, sizeof(frame), resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG);
}

/* ---- GET_RELAY_TIMING (link speed plan S3) -------------------------------- */

#include <remappr/relay_timing.h>

ZTEST(control, test_relay_timing_verb)
{
	setup_all();

	struct remappr_relay_timing t;

	(void)remappr_relay_timing_get(REMAPPR_RELAY_LEG_DISPATCH, &t, true);
	remappr_relay_timing_add(REMAPPR_RELAY_LEG_DISPATCH, 300);
	remappr_relay_timing_add(REMAPPR_RELAY_LEG_DISPATCH, 100);
	remappr_relay_timing_add(REMAPPR_RELAY_LEG_DISPATCH, 20000);
	remappr_relay_timing_add(0, 5);                          /* ignored */
	remappr_relay_timing_add(REMAPPR_RELAY_LEG_COUNT, 5);    /* ignored */

	uint8_t arg[REMAPPR_RELAY_TIMING_ARG_LEN] = {REMAPPR_RELAY_LEG_DISPATCH, 0};
	uint8_t resp[96];
	size_t n = req(REMAPPR_CMD_GET_RELAY_TIMING, arg, sizeof(arg), resp, sizeof(resp));

	zassert_equal(resp[2], REMAPPR_CTRL_OK);
	zassert_equal(n, REMAPPR_CONTROL_RESP_HDR_LEN + REMAPPR_RELAY_TIMING_LEN);

	const uint8_t *d = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];

	zassert_equal(d[0], REMAPPR_RELAY_TIMING_VERSION);
	zassert_equal(d[1], REMAPPR_RELAY_LEG_DISPATCH);
	zassert_equal(sys_get_le16(&d[2]), 3, "n");
	zassert_equal(sys_get_le32(&d[4]), 100, "min");
	zassert_equal(sys_get_le32(&d[8]), 6800, "mean");
	zassert_equal(sys_get_le32(&d[12]), 20000, "max");
	zassert_equal(sys_get_le16(&d[16]), 1, "bucket 0 (< 128 us)");
	zassert_equal(sys_get_le16(&d[16 + 2 * 2]), 1, "bucket 2 (< 512 us)");
	zassert_equal(sys_get_le16(&d[16 + 2 * 8]), 1, "bucket 8 (< 32768 us)");

	/* Served on the universal (relayed) path too, and the clear flag zeroes it. */
	arg[1] = REMAPPR_RELAY_TIMING_FLAG_CLEAR;
	req_uch(REMAPPR_NS_COMMON, 0x21, REMAPPR_CMD_GET_RELAY_TIMING, arg, sizeof(arg),
		resp, sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_OK, "universal route");
	zassert_equal(sys_get_le16(&uni_data(resp)[2]), 3, "read before the clear");
	(void)remappr_relay_timing_get(REMAPPR_RELAY_LEG_DISPATCH, &t, false);
	zassert_equal(t.n, 0, "cleared");
	zassert_equal(t.min_us, 0, "cleared");

	/* Short arg and an out-of-range leg are ERR_ARG. */
	req(REMAPPR_CMD_GET_RELAY_TIMING, arg, 1, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG, "short arg");
	arg[0] = REMAPPR_RELAY_LEG_COUNT;
	req(REMAPPR_CMD_GET_RELAY_TIMING, arg, sizeof(arg), resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG, "leg out of range");
}

/* ---- firmware update routes (firmware update plan, phase 1a) ------------- */

#include <stdio.h>
#include <zephyr/drivers/hwinfo.h>
#include <remappr/bootloader.h>

/* FW_GET_INFO: the record list, read in pages; app.overlay declares one route
 * a person enters by hand (nordic-open-dfu with no entry properties). */
ZTEST(control, test_fw_get_info_lists_identity_and_routes)
{
	setup_all();
	if (remappr_bootloader_route_count() == 0U) {
		ztest_test_skip(); /* a scenario with its own overlay */
	}
	uint8_t resp[160];
	uint8_t all[REMAPPR_FW_INFO_MAX];
	size_t got = 0;
	uint16_t total = 0;

	do {
		const uint8_t arg[2] = {(uint8_t)got, (uint8_t)(got >> 8)};

		req_uch(REMAPPR_NS_COMMON, 0x09, REMAPPR_CMD_FW_GET_INFO, arg, sizeof(arg),
			resp, sizeof(resp));
		zassert_equal(uni_status(resp), REMAPPR_CTRL_OK, "page at %u", (unsigned)got);
		const uint8_t *d = uni_data(resp);
		const uint16_t dlen = rd16(&resp[URESP_INNER + 4]);

		total = sys_get_le16(d);
		zassert_true(dlen > 2U || got == total, "page carries data");
		memcpy(&all[got], &d[2], dlen - 2U);
		got += dlen - 2U;
	} while (got < total);
	zassert_equal(got, total, "pages add up");

	/* Walk the records: class first, then the identity and the route. */
	bool route_seen = false;
	bool hash_seen = false;
	bool source_seen = false;
	bool serial_seen = false;
	bool hw_id_seen = false;
	uint8_t uid[8];
	char hex[17];
	const ssize_t uid_len = hwinfo_get_device_id(uid, sizeof(uid));

	for (ssize_t i = 0; i < uid_len; i++) {
		snprintf(&hex[2 * i], 3, "%02X", uid[i]);
	}
	zassert_equal(all[0], REMAPPR_FW_INFO_CLASS, "class record first");
	for (size_t o = 0; o + 2U <= total; o += 2U + all[o + 1]) {
		if (all[o] == REMAPPR_FW_INFO_BOOT_SERIAL) {
			zassert_equal(all[o + 2], 0, "the serial of route 0");
			zassert_equal(all[o + 1], 1 + 2 * uid_len, "hwinfo in hex");
			zassert_mem_equal(&all[o + 3], hex, 2 * uid_len, "uppercase hex of hwinfo");
			serial_seen = true;
			continue;
		}
		if (all[o] == REMAPPR_FW_INFO_HW_HASH) {
			zassert_equal(all[o + 1], 32, "hash record is 32 bytes");
			zassert_equal(all[o + 2], 0x00, "hash byte 0");
			zassert_equal(all[o + 2 + 31], 0x1f, "hash byte 31");
			hash_seen = true;
			continue;
		}
		if (all[o] == REMAPPR_FW_INFO_HW_ID) {
			zassert_equal(all[o + 1], strlen(CONFIG_REMAPPR_HW_ID), "hw_id length");
			zassert_mem_equal(&all[o + 2], CONFIG_REMAPPR_HW_ID, all[o + 1], "hw_id");
			hw_id_seen = true;
			continue;
		}
		if (all[o] == REMAPPR_FW_INFO_SOURCE) {
			zassert_equal(all[o + 1], 5, "source length");
			zassert_mem_equal(&all[o + 2], "local", 5, "source");
			source_seen = true;
			continue;
		}
		if (all[o] != REMAPPR_FW_INFO_ROUTE) {
			continue;
		}
		const uint8_t *r = &all[o + 2];

		zassert_equal(all[o + 1], 8, "route record is 8 bytes");
		zassert_equal(r[0], 0, "route index");
		zassert_equal(r[1], REMAPPR_FW_ROUTE_NORDIC_DFU, "kind");
		zassert_equal(r[2], REMAPPR_FW_ROUTE_F_MANUAL | REMAPPR_FW_ROUTE_F_USB_ID,
			      "manual + usb id, no software entry");
		zassert_equal(r[3], 2, "manual-entry reset-button (enum index 1 + 1)");
		zassert_equal(sys_get_le16(&r[4]), 0x1915, "vid");
		zassert_equal(sys_get_le16(&r[6]), 0x521f, "pid");
		route_seen = true;
	}
	zassert_true(route_seen, "the overlay's route is listed");
	zassert_true(hash_seen && source_seen, "the build identity is listed");
	zassert_true(serial_seen, "the route's bootloader serial is listed");
	zassert_true(hw_id_seen, "the hardware identity is listed");

	/* Past the end: refused. */
	const uint8_t past[2] = {(uint8_t)(total + 1U), (uint8_t)((total + 1U) >> 8)};

	req_uch(REMAPPR_NS_COMMON, 0x0A, REMAPPR_CMD_FW_GET_INFO, past, sizeof(past), resp,
		sizeof(resp));
	zassert_equal(uni_status(resp), REMAPPR_CTRL_ERR_ARG, "offset past the end");
}

/* ENTER_BOOTLOADER: the guard and the index are checked, and a route with no
 * software entry is refused rather than rebooting into the app. */
ZTEST(control, test_enter_bootloader_refusals)
{
	setup_all();
	if (remappr_bootloader_route_count() == 0U) {
		ztest_test_skip(); /* a scenario with its own overlay */
	}
	uint8_t resp[32];
	uint8_t arg[REMAPPR_FW_ENTER_ARG_LEN] = {0, 'D', 'F', 'U', '!'};

	req(REMAPPR_CMD_ENTER_BOOTLOADER, arg, sizeof(arg), resp, sizeof(resp));
	zassert_equal(resp[0], 0x0B, "wire opcode 0x0B");
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_STATE, "manual-only route");

	arg[4] = '?';
	req(REMAPPR_CMD_ENTER_BOOTLOADER, arg, sizeof(arg), resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG, "bad guard");

	arg[4] = '!';
	arg[0] = 7;
	req(REMAPPR_CMD_ENTER_BOOTLOADER, arg, sizeof(arg), resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG, "no such route");

	req(REMAPPR_CMD_ENTER_BOOTLOADER, arg, 1, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG, "short arg");
	zassert_false(remappr_bootloader_available(), "nothing software can enter");
}
