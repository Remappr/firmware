/*
 * Remappr joystick — settings from a pushed config (TBL_JOYSTICK,
 * TBL_ACTION_BINDING) and the JOYSTICK verbs (input-layout plan §4).
 *
 * What an analog input does is the config's entry, with any live tweak of the
 * app on top (SET_AXIS_MAP, SET_DEADZONE). A live tweak is for trying a
 * setting out: it is not stored and the next COMMIT drops it. A button bound
 * to an action (TBL_ACTION_BINDING, position = its gpio-keys place) does that
 * instead of its default (remappr_joy_default_action). The calibration is the
 * unit's own (joystick_cal.c).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Pattern check: no GoF pattern (-) — rejected — device-config glue mirroring app/mouse/src/mouse_config.c; check/apply plus a Zephyr-style ops struct

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/config_blob.h>

#include "joystick_app.h"

LOG_MODULE_REGISTER(remappr_joystick_cfg, LOG_LEVEL_INF);

static struct remappr_joystick_config cfg;
/* What each input does now: the config's entry with the live tweaks. */
static struct remappr_joy_axis_cfg axis[REMAPPR_JOY_INPUTS_MAX];
static struct remappr_action_binding binds[JOYSTICK_POSITIONS_MAX];
static uint16_t bind_count;
static uint32_t generation;
static uint32_t applied;

const struct remappr_joy_axis_cfg *joystick_axis_cfg(uint8_t input)
{
	return &axis[input < REMAPPR_JOY_INPUTS_MAX ? input : 0];
}

uint8_t joystick_hat_ways(void)
{
	return cfg.hat_ways;
}

const struct remappr_action *joystick_binding(uint16_t position)
{
	for (uint16_t i = 0; i < bind_count; i++) {
		if (binds[i].position == position) {
			return &binds[i].action;
		}
	}
	return NULL;
}

uint32_t joystick_config_generation(void)
{
	return generation;
}

uint32_t joystick_config_applied(void)
{
	return applied;
}

void joystick_config_touch(void)
{
	generation++;
}

/* The config in force, live tweaks dropped. */
static void take(const struct remappr_joystick_config *c)
{
	cfg = *c;
	memcpy(axis, cfg.axis, sizeof(axis));
	applied++;
	generation++;
}

#if defined(CONFIG_REMAPPR_DEVICE_CONFIG)

#include <app_version.h>

#include <remappr/board_caps.h>
#include <remappr/byte_order.h>
#include <remappr/device_config.h>
#if defined(CONFIG_REMAPPR_INPUT_LAYOUT_DT)
#include <remappr/input_layout_dt.h> /* GET_INPUT_LAYOUT (input-layout plan §2) */
#endif

/* TBL_ACTION_BINDING: at most one action per position, inside the positions a
 * joystick has. Kinds and codes this firmware does not know pass (a config
 * for newer firmware); the default then covers that button. */
static int binds_decode(const uint8_t *blob, size_t len,
			struct remappr_action_binding *out, uint16_t *count)
{
	uint16_t positions = 0;
	int rc = remappr_config_decode_actions(blob, len, out, JOYSTICK_POSITIONS_MAX,
					       count, &positions);

	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	for (uint16_t i = 0; i < *count; i++) {
		if (out[i].position >= JOYSTICK_POSITIONS_MAX) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
	}
	return REMAPPR_CONFIG_OK;
}

static int check(const uint8_t *blob, size_t len)
{
	struct remappr_joystick_config c;
	struct remappr_action_binding b[JOYSTICK_POSITIONS_MAX];
	uint16_t n = 0;
	int rc = remappr_config_decode_joystick(blob, len, &c);

	return (rc != REMAPPR_CONFIG_OK) ? rc : binds_decode(blob, len, b, &n);
}

static int apply(const uint8_t *blob, size_t len)
{
	struct remappr_joystick_config c;
	struct remappr_action_binding b[JOYSTICK_POSITIONS_MAX];
	uint16_t n = 0;
	/* NULL decodes as an empty blob: every table absent, the defaults. */
	int rc = remappr_config_decode_joystick(blob, len, &c);

	rc = (rc != REMAPPR_CONFIG_OK || blob == NULL) ? rc
						       : binds_decode(blob, len, b, &n);
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	memcpy(binds, b, n * sizeof(b[0]));
	bind_count = n;
	take(&c);
	LOG_INF("Joystick: %u-way hat, %u axes configured, %u button actions",
		cfg.hat_ways, (unsigned int)__builtin_popcount(cfg.axis_set), bind_count);
	return 0;
}

/* ---- JOYSTICK verbs (input-layout plan §4) ------------------------------- */

static int get_axis_state(void *user, struct remappr_control_joy_state *out)
{
	ARG_UNUSED(user);
	joystick_state(out);
	return 0;
}

/* Try @p next as input @p input's config: refused out of range. */
static int live_set(uint8_t input, const struct remappr_joy_axis_cfg *next)
{
	if (input >= joystick_input_count() || !remappr_joy_axis_cfg_ok(next)) {
		return -EINVAL;
	}
	axis[input] = *next;
	generation++;
	return 0;
}

static int set_axis_map(void *user, uint8_t input, uint8_t out_axis, uint8_t flags)
{
	struct remappr_joy_axis_cfg next = *joystick_axis_cfg(input);

	ARG_UNUSED(user);
	next.out_axis = out_axis;
	next.flags = flags & REMAPPR_JOY_AXIS_FLAGS_KNOWN;
	return live_set(input, &next);
}

static int set_deadzone(void *user, uint8_t input, uint8_t inner, uint8_t outer)
{
	struct remappr_joy_axis_cfg next = *joystick_axis_cfg(input);

	ARG_UNUSED(user);
	next.inner_pct = inner;
	next.outer_pct = outer;
	return live_set(input, &next);
}

static int calibrate(void *user, uint8_t input, uint8_t step)
{
	ARG_UNUSED(user);
	return joystick_cal_step(input, step);
}

static int cal_suggest(void *user, struct remappr_control_joy_suggest *out)
{
	ARG_UNUSED(user);
	joystick_cal_suggest(out);
	return 0;
}

static int get_axis_config(void *user, struct remappr_control_joy_config *out)
{
	ARG_UNUSED(user);
	out->hat_ways = cfg.hat_ways;
	out->count = joystick_input_count();
	for (uint8_t i = 0; i < out->count; i++) {
		const struct remappr_joy_cal *c = joystick_cal(i);

		out->axis[i] = (struct remappr_control_joy_axis_config){
			.out_axis = axis[i].out_axis,
			.flags = axis[i].flags,
			.curve = axis[i].curve,
			.inner_pct = axis[i].inner_pct,
			.outer_pct = axis[i].outer_pct,
			.min = c->min,
			.centre = c->centre,
			.max = c->max,
		};
	}
	return 0;
}

static const struct remappr_control_joystick_ops joystick_ops = {
	.get_axis_state = get_axis_state,
	.set_axis_map = set_axis_map,
	.set_deadzone = set_deadzone,
	.calibrate = calibrate,
	.cal_suggest = cal_suggest,
	.get_axis_config = get_axis_config,
};

int joystick_config_init(void)
{
	static struct remappr_device_config_desc desc = {
		.info = {
			.schema_version = REMAPPR_BLOB_READER_VERSION,
			.fw_major = APP_VERSION_MAJOR,
			.fw_minor = APP_VERSION_MINOR,
			.fw_patch = APP_PATCHLEVEL,
			.role = REMAPPR_ROLE_NODE,
			.personality = REMAPPR_PERSONALITY_JOYSTICK_NODE,
		},
		.personality = REMAPPR_PERSONALITY_JOYSTICK_NODE,
		.check = check,
		.apply = apply,
	};

	/* The hardware this joystick reports to the host (input-layout plan §1). */
	desc.info.hw_caps = remappr_caps_runtime();
	joystick_cal_init();
	int rc = remappr_device_config_init(&desc);

	remappr_control_set_joystick_ops(remappr_device_config_control(),
					 &joystick_ops, NULL);
#if defined(CONFIG_REMAPPR_INPUT_LAYOUT_DT)
	/* Where the stick, the d-pad and the buttons sit, when the board says. */
	static struct remappr_input_table inputs;

	if (remappr_input_layout_dt(&inputs)) {
		remappr_control_set_input_ops(remappr_device_config_control(),
					      &remappr_input_table_ops, &inputs);
	}
#endif
	return rc;
}

#else /* !CONFIG_REMAPPR_DEVICE_CONFIG */

int joystick_config_init(void)
{
	struct remappr_joystick_config c;

	joystick_cal_init();
	(void)remappr_config_decode_joystick(NULL, 0, &c);
	take(&c);
	return 0;
}

#endif /* CONFIG_REMAPPR_DEVICE_CONFIG */
