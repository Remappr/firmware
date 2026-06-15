/*
 * Control protocol suite (§18): device info, the full config push pipeline
 * (begin -> chunk -> validate -> commit -> activate) end-to-end with a RAM
 * config store and a real behavior engine, read-back, rollback, version guard,
 * and error paths. Proves runtime remap without reflash.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/control.h>
#include <remappr/config_blob.h>
#include <remappr/behavior.h>
#include "blob_builder.h" /* from tests/config_blob/src (see CMakeLists) */
#include <zephyr/ztest.h>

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
static struct remappr_engine eng;
static uint8_t last_report[REMAPPR_KBD_NKRO_LEN];
static int activate_calls;

static void report_cb(void *u, const struct remappr_kbd_state *st)
{ ARG_UNUSED(u); remappr_kbd_build_nkro(st, last_report); }

static int activate(void *user, const uint8_t *blob, size_t len)
{
	ARG_UNUSED(user);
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

ZTEST_SUITE(control, NULL, NULL, NULL, NULL, NULL);
