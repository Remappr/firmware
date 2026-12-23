/*
 * Unified boot on an image with no runtime modules (a mouse, a joystick):
 * remappr_boot_run() still loads and checks the config and resolves the role,
 * but the module manager is not built, so the image carries no module code
 * (invariant 1, docs/plans/universal-device-model.md; ruling Q16).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"

#include <remappr/boot.h>
#include <zephyr/ztest.h>

static const struct remappr_capabilities mouse_board = {
	.bits = REMAPPR_CAP_USB_HID | REMAPPR_CAP_POINTER,
};

static const struct remappr_capabilities *caps_fn(void)
{
	return &mouse_board;
}

static struct bb cfg;

/* A config declaring @p p (TBL_PERSONALITY). */
static int build_personality(enum remappr_personality p)
{
	bb_init(&cfg);
	bb_table_begin(&cfg, REMAPPR_TBL_PERSONALITY, 1);
	bb_put8(&cfg, p);
	bb_put8(&cfg, 0);
	bb_put16(&cfg, 0);
	bb_table_end(&cfg);
	bb_finalize(&cfg, 1, 1, 1);
	return 0;
}

static int cfg_load(const uint8_t **blob, size_t *len)
{
	*blob = cfg.buf;
	*len = cfg.len;
	return 0;
}

static struct remappr_role_output seen;
static int pipe_calls;

static int pipe_fn(const struct remappr_role_output *r)
{
	pipe_calls++;
	seen = *r;
	return 0;
}

/* The boot sequence alone no longer drags the module manager in. */
ZTEST(boot_no_modules, test_module_manager_not_built)
{
	zassert_false(IS_ENABLED(CONFIG_REMAPPR_MODULE_MGR),
		      "BOOT_SEQUENCE must not select the module manager");
	zassert_false(IS_ENABLED(CONFIG_REMAPPR_ROLE_MGR_SVC),
		      "BOOT_SEQUENCE must not select the role manager glue");
}

/* A mouse config resolves to the mouse personality and reaches the pipeline. */
ZTEST(boot_no_modules, test_boot_resolves_the_role)
{
	const struct remappr_boot_ops ops = {
		.board_caps = caps_fn,
		.config_load = cfg_load,
		.pipelines_start = pipe_fn,
		.default_personality = REMAPPR_PERSONALITY_MOUSE_NODE,
	};
	struct remappr_boot_state st;

	build_personality(REMAPPR_PERSONALITY_MOUSE_NODE);
	pipe_calls = 0;
	zassert_ok(remappr_boot_run(&ops, &st));
	zassert_equal(st.reached, REMAPPR_BOOT_PHASE_DONE);
	zassert_true(st.config_valid);
	zassert_equal(st.role.personality, REMAPPR_PERSONALITY_MOUSE_NODE);
	zassert_false(st.role.fallback);
	zassert_equal(pipe_calls, 1);
	zassert_equal(seen.personality, REMAPPR_PERSONALITY_MOUSE_NODE);
}

/* The image is what it is: a config that declares another node's personality
 * (the store gate took it) does not change the role it boots with. */
ZTEST(boot_no_modules, test_config_label_does_not_change_the_image)
{
	const struct remappr_boot_ops ops = {
		.board_caps = caps_fn,
		.config_load = cfg_load,
		.pipelines_start = pipe_fn,
		.default_personality = REMAPPR_PERSONALITY_MOUSE_NODE,
	};
	struct remappr_boot_state st;

	build_personality(REMAPPR_PERSONALITY_JOYSTICK_NODE); /* this board cannot be one */
	zassert_ok(remappr_boot_run(&ops, &st));
	zassert_true(st.config_valid);
	zassert_equal(st.role.personality, REMAPPR_PERSONALITY_MOUSE_NODE);
	zassert_false(st.role.fallback);
}

/* A personality the board cannot run still falls back to the safe default. */
ZTEST(boot_no_modules, test_unsupported_personality_falls_back)
{
	const struct remappr_boot_ops ops = {
		.board_caps = caps_fn,
		.config_load = cfg_load,
		.pipelines_start = pipe_fn,
	};
	struct remappr_boot_state st;

	build_personality(REMAPPR_PERSONALITY_JOYSTICK_NODE);
	zassert_ok(remappr_boot_run(&ops, &st));
	zassert_true(st.role.fallback);
	zassert_equal(st.reached, REMAPPR_BOOT_PHASE_DONE);
}

ZTEST_SUITE(boot_no_modules, NULL, NULL, NULL, NULL, NULL);
