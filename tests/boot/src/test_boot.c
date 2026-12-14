/*
 * Unified boot path test (§5/§29, Phase D): remappr_boot_run() orders the infra
 * phases (caps validate -> role resolve -> module enable/disable) around the
 * app's ops hooks, decoding the declared personality from a valid config and
 * falling back to a safe default otherwise. Exercises boot +
 * role_mgr + module_mgr + config_blob end-to-end on native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"

#include <remappr/boot.h>
#include <remappr/module_mgr.h>
#include <remappr/safe_mode.h>
#include <errno.h>
#include <zephyr/ztest.h>
#include <string.h>

/* ---- synthetic modules --------------------------------------------------- */

static int core_init, rgb_init, rgb_stop;

static int core_init_fn(void) { core_init++; return 0; }
static int rgb_init_fn(void)  { rgb_init++;  return 0; }
static int rgb_stop_fn(void)  { rgb_stop++;  return 0; }

REMAPPR_MODULE_DEFINE(bt_core, .name = "bt_core", .init = core_init_fn);
REMAPPR_MODULE_DEFINE(bt_rgb, .name = "bt_rgb",
		      .required_caps = REMAPPR_CAP_RGB,
		      .request_bits = REMAPPR_CAP_RGB,
		      .init = rgb_init_fn, .stop = rgb_stop_fn);

/* ---- ops hooks ----------------------------------------------------------- */

static int hal_calls, pipe_calls, xport_calls;
static struct remappr_role_output pipe_role, xport_role;

static const struct remappr_capabilities board_caps = {
	.bits = REMAPPR_CAP_USB_HID | REMAPPR_CAP_RGB,
};

static int hal_fn(void) { hal_calls++; return 0; }

static const struct remappr_capabilities *caps_fn(void) { return &board_caps; }

/* A config blob declaring the keyboard personality, built once. */
static struct bb cfg;
static bool cfg_built;

static int cfg_load_keyboard(const uint8_t **blob, size_t *len)
{
	if (!cfg_built) {
		bb_init(&cfg);
		bb_table_begin(&cfg, REMAPPR_TBL_PERSONALITY, 1);
		bb_put8(&cfg, REMAPPR_PERSONALITY_KEYBOARD_NODE);
		bb_put8(&cfg, 0);
		bb_put16(&cfg, 0);
		bb_table_end(&cfg);
		bb_finalize(&cfg, 1, 1, 1);
		cfg_built = true;
	}
	*blob = cfg.buf;
	*len = cfg.len;
	return 0;
}

static int pipe_fn(const struct remappr_role_output *r)
{
	pipe_calls++;
	pipe_role = *r;
	return 0;
}

static int xport_fn(const struct remappr_role_output *r)
{
	xport_calls++;
	xport_role = *r;
	return 0;
}

static int hal_fail_fn(void) { hal_calls++; return -5; }

static void reset(void)
{
	core_init = rgb_init = rgb_stop = 0;
	hal_calls = pipe_calls = xport_calls = 0;
}

/* ---- tests --------------------------------------------------------------- */

ZTEST(boot, test_full_boot_with_keyboard_config)
{
	const struct remappr_boot_ops ops = {
		.hal_init = hal_fn,
		.board_caps = caps_fn,
		.config_load = cfg_load_keyboard,
		.pipelines_start = pipe_fn,
		.transports_start = xport_fn,
	};
	struct remappr_boot_state st;

	reset();
	int rc = remappr_boot_run(&ops, &st);

	zassert_equal(rc, 0);
	zassert_equal(st.reached, REMAPPR_BOOT_PHASE_DONE);
	zassert_true(st.config_present);
	zassert_true(st.config_valid);
	zassert_equal(st.declared, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	zassert_equal(st.role.personality, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	zassert_false(st.role.fallback);
	zassert_true((st.role.enabled_modules & REMAPPR_CAP_RGB) != 0U);

	/* hooks ran once, in order, and saw the resolved role. */
	zassert_equal(hal_calls, 1);
	zassert_equal(pipe_calls, 1);
	zassert_equal(xport_calls, 1);
	zassert_equal(pipe_role.personality, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	zassert_equal(xport_role.personality, REMAPPR_PERSONALITY_KEYBOARD_NODE);

	/* modules driven per resolution. */
	zassert_equal(core_init, 1);
	zassert_equal(rgb_init, 1);
	zassert_equal(rgb_stop, 0);
}

ZTEST(boot, test_boot_without_config_uses_safe_default)
{
	const struct remappr_boot_ops ops = {
		.hal_init = hal_fn,
		.board_caps = caps_fn,
		/* no config_load */
		.pipelines_start = pipe_fn,
		.transports_start = xport_fn,
	};
	struct remappr_boot_state st;

	reset();
	int rc = remappr_boot_run(&ops, &st);

	zassert_equal(rc, 0);
	zassert_equal(st.reached, REMAPPR_BOOT_PHASE_DONE);
	zassert_false(st.config_present);
	zassert_equal(st.declared, REMAPPR_PERSONALITY_UNKNOWN);
	zassert_true(st.role.fallback);
	zassert_equal(st.role.enabled_modules, 0U);
	zassert_equal(core_init, 1); /* always-on still came up */
	zassert_equal(rgb_init, 0);  /* not requested */
	zassert_equal(rgb_stop, 1);
}

ZTEST(boot, test_default_personality_when_no_config)
{
	const struct remappr_boot_ops ops = {
		.hal_init = hal_fn,
		.board_caps = caps_fn,
		/* no config_load: identity comes from the app's baseline. */
		.pipelines_start = pipe_fn,
		.transports_start = xport_fn,
		.default_personality = REMAPPR_PERSONALITY_KEYBOARD_NODE,
	};
	struct remappr_boot_state st;

	reset();
	int rc = remappr_boot_run(&ops, &st);

	zassert_equal(rc, 0);
	zassert_false(st.config_present);
	zassert_equal(st.declared, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	zassert_equal(st.role.personality, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	zassert_false(st.role.fallback);
	zassert_true((st.role.enabled_modules & REMAPPR_CAP_RGB) != 0U);
	zassert_equal(rgb_init, 1); /* default personality requests RGB */
}

/* A stored config from before TBL_PERSONALITY (what shipped keyboards hold):
 * a valid config that declares no personality. */
static struct bb cfg_plain;

static int cfg_load_no_personality(const uint8_t **blob, size_t *len)
{
	bb_init(&cfg_plain);
	bb_layer(&cfg_plain, 1, 1, 200, 5);
	bb_finalize(&cfg_plain, 1, 1, 7);
	*blob = cfg_plain.buf;
	*len = cfg_plain.len;
	return 0;
}

/* The image's store handed boot a config that names no device: it is present
 * and valid, and the image's own personality stands in for the missing one. */
ZTEST(boot, test_config_without_personality_takes_the_default)
{
	const struct remappr_boot_ops ops = {
		.hal_init = hal_fn,
		.board_caps = caps_fn,
		.config_load = cfg_load_no_personality,
		.pipelines_start = pipe_fn,
		.transports_start = xport_fn,
		.default_personality = REMAPPR_PERSONALITY_KEYBOARD_NODE,
	};
	struct remappr_boot_state st;

	reset();
	zassert_equal(remappr_boot_run(&ops, &st), 0);
	zassert_true(st.config_present, "boot saw the stored config");
	zassert_true(st.config_valid, "and it passed the board check");
	zassert_equal(st.declared, REMAPPR_PERSONALITY_KEYBOARD_NODE, "the image's default");
	zassert_equal(st.role.personality, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	zassert_false(st.role.fallback);
}

/* A keymap that binds an encoder, on a board with none (the fixture's board
 * has USB HID and RGB only). */
static struct bb cfg_enc;

static int cfg_load_encoder(const uint8_t **blob, size_t *len)
{
	bb_init(&cfg_enc);
	bb_layer(&cfg_enc, 1, 1, 200, 5);
	bb_encoders_begin(&cfg_enc, 1);
	bb_encoder(&cfg_enc, 0, 0, 0xFFFF, 0xFFFF, 0xFFFF);
	bb_encoders_end(&cfg_enc);
	bb_finalize(&cfg_enc, 1, 1, 8);
	*blob = cfg_enc.buf;
	*len = cfg_enc.len;
	return 0;
}

/* A board with no encoder cannot honor an encoder binding, unless the image
 * binds encoders on other cluster members: then the config is valid, and the
 * module gating still sees only the board's own hardware. */
ZTEST(boot, test_config_may_bind_cluster_hardware)
{
	struct remappr_boot_ops ops = {
		.hal_init = hal_fn,
		.board_caps = caps_fn,
		.config_load = cfg_load_encoder,
		.pipelines_start = pipe_fn,
		.transports_start = xport_fn,
		.default_personality = REMAPPR_PERSONALITY_KEYBOARD_NODE,
	};
	struct remappr_boot_state st;

	reset();
	zassert_equal(remappr_boot_run(&ops, &st), 0);
	zassert_true(st.config_present);
	zassert_false(st.config_valid, "an encoder binding on a board with no encoder");

	const uint32_t alone = st.role.enabled_modules;

	ops.config_extra_caps = REMAPPR_CAP_ENCODERS;
	reset();
	zassert_equal(remappr_boot_run(&ops, &st), 0);
	zassert_true(st.config_valid, "the image binds its followers' encoders");
	zassert_equal(st.board.bits, board_caps.bits, "the board's caps are its own");
	zassert_equal(st.role.enabled_modules, alone, "module gating is unchanged");
}

static int cfg_load_none(const uint8_t **blob, size_t *len)
{
	ARG_UNUSED(blob);
	ARG_UNUSED(len);
	return -ENOENT; /* an empty store */
}

/* An image whose store is empty: no config, the default personality, and the
 * boot still completes. */
ZTEST(boot, test_empty_store_boots_on_the_default)
{
	const struct remappr_boot_ops ops = {
		.hal_init = hal_fn,
		.board_caps = caps_fn,
		.config_load = cfg_load_none,
		.pipelines_start = pipe_fn,
		.transports_start = xport_fn,
		.default_personality = REMAPPR_PERSONALITY_KEYBOARD_NODE,
	};
	struct remappr_boot_state st;

	reset();
	zassert_equal(remappr_boot_run(&ops, &st), 0);
	zassert_false(st.config_present);
	zassert_false(st.config_valid);
	zassert_equal(st.reached, REMAPPR_BOOT_PHASE_DONE);
	zassert_equal(st.role.personality, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	zassert_equal(pipe_calls, 1);
}

/* ---- safe mode (§G) ------------------------------------------------------ */

/* A controllable in-RAM safe-mode persisted-state backend for the boot path. */
static uint8_t sm_buf[sizeof(struct remappr_safe_mode_state)];
static bool sm_present;

static int sm_load(void *ctx, void *dst, size_t len)
{
	ARG_UNUSED(ctx);
	if (!sm_present || len > sizeof(sm_buf)) {
		return -1;
	}
	memcpy(dst, sm_buf, len);
	return 0;
}

static int sm_store(void *ctx, const void *src, size_t len)
{
	ARG_UNUSED(ctx);
	if (len > sizeof(sm_buf)) {
		return -1;
	}
	memcpy(sm_buf, src, len);
	sm_present = true;
	return 0;
}

static const struct remappr_safe_persist_backend sm_be = {
	.load = sm_load, .store = sm_store,
};

static void sm_seed(uint16_t attempts, uint16_t flags)
{
	struct remappr_safe_mode_state s = {
		.magic = REMAPPR_SAFE_MODE_MAGIC,
		.boot_attempts = attempts,
		.flags = flags,
	};
	memcpy(sm_buf, &s, sizeof(s));
	sm_present = true;
}

static void sm_clear(void)
{
	memset(sm_buf, 0, sizeof(sm_buf));
	sm_present = false;
}

ZTEST(boot, test_safe_mode_counter_trips_into_recovery)
{
	/* One short of the threshold: this boot's increment trips into recovery,
	 * which overrides the keyboard config's personality entirely. */
	sm_seed(CONFIG_REMAPPR_SAFE_MODE_THRESHOLD - 1, 0);

	const struct remappr_boot_ops ops = {
		.hal_init = hal_fn,
		.board_caps = caps_fn,
		.config_load = cfg_load_keyboard,
		.pipelines_start = pipe_fn,
		.transports_start = xport_fn,
		.safe_mode_backend = &sm_be,
	};
	struct remappr_boot_state st;

	reset();
	int rc = remappr_boot_run(&ops, &st);

	zassert_equal(rc, 0);
	zassert_true(st.safe_mode);
	zassert_equal(st.declared, REMAPPR_PERSONALITY_RECOVERY);
	zassert_equal(st.role.personality, REMAPPR_PERSONALITY_RECOVERY);
	zassert_false(st.role.fallback); /* deliberate, not a degraded fallback */
	zassert_equal(st.role.enabled_modules, 0U); /* only always-on core */
	zassert_equal(core_init, 1);
	zassert_equal(rgb_init, 0); /* optional modules stay off in recovery */
}

ZTEST(boot, test_safe_mode_forced_overrides_config)
{
	/* A latched forced request (safe-boot button) trips regardless of count. */
	sm_seed(0, REMAPPR_SAFE_FLAG_FORCED);

	const struct remappr_boot_ops ops = {
		.hal_init = hal_fn,
		.board_caps = caps_fn,
		.config_load = cfg_load_keyboard,
		.pipelines_start = pipe_fn,
		.transports_start = xport_fn,
		.safe_mode_backend = &sm_be,
	};
	struct remappr_boot_state st;

	reset();
	int rc = remappr_boot_run(&ops, &st);

	zassert_equal(rc, 0);
	zassert_true(st.safe_mode);
	zassert_equal(st.role.personality, REMAPPR_PERSONALITY_RECOVERY);
}

ZTEST(boot, test_below_threshold_boots_normally)
{
	/* A clean counter: the first boot is well under the threshold, so the stored
	 * keyboard config is honored and safe mode does not engage. */
	sm_clear();

	const struct remappr_boot_ops ops = {
		.hal_init = hal_fn,
		.board_caps = caps_fn,
		.config_load = cfg_load_keyboard,
		.pipelines_start = pipe_fn,
		.transports_start = xport_fn,
		.safe_mode_backend = &sm_be,
	};
	struct remappr_boot_state st;

	reset();
	int rc = remappr_boot_run(&ops, &st);

	zassert_equal(rc, 0);
	zassert_false(st.safe_mode);
	zassert_equal(st.role.personality, REMAPPR_PERSONALITY_KEYBOARD_NODE);
}

ZTEST(boot, test_null_ops_rejected)
{
	zassert_equal(remappr_boot_run(NULL, NULL), -EINVAL);
}

ZTEST(boot, test_hal_failure_aborts_boot)
{
	const struct remappr_boot_ops ops = {
		.hal_init = hal_fail_fn,
		.board_caps = caps_fn,
		.pipelines_start = pipe_fn,
	};
	struct remappr_boot_state st;

	reset();
	int rc = remappr_boot_run(&ops, &st);

	zassert_equal(rc, -5);
	zassert_equal(st.reached, REMAPPR_BOOT_PHASE_HAL);
	zassert_equal(hal_calls, 1);
	zassert_equal(pipe_calls, 0); /* never reached */
}

ZTEST_SUITE(boot, NULL, NULL, NULL, NULL, NULL);
