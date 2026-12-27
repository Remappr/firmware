/*
 * Remappr joystick — settings from a pushed config (TBL_JOYSTICK,
 * TBL_ACTION_BINDING) and the JOYSTICK verbs (input-layout plan §4).
 *
 * Which report axis an analog input drives is the config's entry, with any
 * live SET_AXIS_MAP on top; how the input is read (calibration, invert,
 * radial, curve, deadzones) is the AXES part's. A live tweak is for trying a
 * setting out: it is not stored and the next COMMIT drops it. A button bound
 * to an action (TBL_ACTION_BINDING, position = its gpio-keys place) does that
 * instead of its default (remappr_joy_default_action).
 *
 * A v1 TBL_JOYSTICK still carries shaping: it is handed to the part as its
 * lowest config layer (remappr_part_legacy_set), and SET_AXIS_MAP's flags and
 * SET_DEADZONE set the part's settings live. Kept for one release.
 *
 * In a node that is a keyboard too, the keyboard owns the one config descriptor
 * and the direct actions of every position (kb_config.c). This file then takes its
 * table as a config consumer, and its verbs reach the one control core as a
 * contributor. A v1 table is refused there: the part's lowest config layer has one
 * owner, the keyboard's matrix timing.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: no GoF pattern (-) — rejected — device-config glue mirroring app/mouse/src/mouse_config.c; check/apply plus a Zephyr-style ops struct

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/config_blob.h>
#include <remappr/part_registry.h>
#include <remappr/radio_settings.h>
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h> /* TBL_RADIO -> remappr_radio_apply_settings */
#endif

#include "joystick_app.h"
#include "node_safe_mode.h"
#include "node_tables.h"
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
#include "engine/node_engine.h"
#endif

LOG_MODULE_REGISTER(remappr_joystick_cfg, LOG_LEVEL_INF);

static struct remappr_joystick_config cfg;
/* The report axis each input drives now: the config's, with a live tweak. */
static uint8_t out_axis[REMAPPR_JOY_INPUTS_MAX];
#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD)
static struct remappr_action_binding binds[JOYSTICK_POSITIONS_MAX];
static uint16_t bind_count;
#endif
static uint32_t generation;
static uint32_t applied;

uint8_t joystick_out_axis(uint8_t input)
{
	return (input < REMAPPR_JOY_INPUTS_MAX) ? out_axis[input] : REMAPPR_JOY_AXIS_OFF;
}

uint8_t joystick_hat_ways(void)
{
	return cfg.hat_ways;
}

#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD)
const struct remappr_action *joystick_binding(uint16_t position)
{
	for (uint16_t i = 0; i < bind_count; i++) {
		if (binds[i].position == position) {
			return &binds[i].action;
		}
	}
	return NULL;
}
#endif

uint32_t joystick_config_generation(void)
{
	return generation + remappr_axes_generation();
}

uint32_t joystick_config_applied(void)
{
	return applied;
}

#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD)
/* The shaping of input @p input a v1 entry @p a names, as part entries at
 * @p out. @return how many. */
static uint16_t legacy_of(uint8_t input, const struct remappr_joy_axis_cfg *a,
			  struct remappr_part_entry *out)
{
	uint8_t part = 0U;
	uint8_t ch = 0U;

	if (remappr_axes_locate(input, &part, &ch) != 0) {
		return 0U;
	}

	const struct {
		uint8_t id;
		int32_t value;
	} fields[] = {
		{REMAPPR_SENSOR_AXIS_INVERT, (a->flags & REMAPPR_JOY_AXIS_FLAG_INVERT) ? 1 : 0},
		{REMAPPR_SENSOR_AXIS_RADIAL, (a->flags & REMAPPR_JOY_AXIS_FLAG_RADIAL) ? 1 : 0},
		{REMAPPR_SENSOR_AXIS_CURVE, a->curve},
		{REMAPPR_SENSOR_DEADZONE_INNER, a->inner_pct},
		{REMAPPR_SENSOR_DEADZONE_OUTER, a->outer_pct},
	};

	for (size_t k = 0; k < ARRAY_SIZE(fields); k++) {
		out[k] = (struct remappr_part_entry){
			.sensor = part, .id = fields[k].id, .ch = ch, .value = fields[k].value,
		};
	}
	return ARRAY_SIZE(fields);
}

/* A v1 table's shaping to the AXES part, under its TBL_PART; none for v2. */
static void hand_legacy(const struct remappr_joystick_config *c)
{
	struct remappr_part_entry e[REMAPPR_JOY_INPUTS_MAX * 5U];
	uint16_t n = 0U;

	for (uint8_t i = 0; c->version == 1U && i < REMAPPR_JOY_INPUTS_MAX; i++) {
		if (c->axis_set & BIT(i)) {
			n += legacy_of(i, &c->axis[i], &e[n]);
		}
	}
	remappr_part_legacy_set(e, n);
}
#endif /* !CONFIG_REMAPPR_NODE_KEYBOARD */

/* The config in force, live tweaks dropped. */
static void take(const struct remappr_joystick_config *c)
{
	cfg = *c;
	for (uint8_t i = 0; i < REMAPPR_JOY_INPUTS_MAX; i++) {
		out_axis[i] = cfg.axis[i].out_axis;
	}
#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD)
	hand_legacy(c);
#endif
	applied++;
	generation++;
}

#if defined(CONFIG_REMAPPR_DEVICE_CONFIG)

#include <app_version.h>

#include <remappr/board_caps.h>
#include <remappr/byte_order.h>
#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
#include <remappr/config_consumer.h>
#include <remappr/control_contributor.h>
#endif
#include <remappr/device_config.h>
#include <remappr/device_runtime.h>
#if defined(CONFIG_REMAPPR_INPUT_LAYOUT_DT)
#include <remappr/input_layout_dt.h> /* GET_INPUT_LAYOUT (input-layout plan §2) */
#endif

#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
static int table_check(const uint8_t *blob, size_t len)
{
	struct remappr_joystick_config c;
	const int rc = remappr_config_decode_joystick(blob, len, &c);

	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	return (c.version == 1U) ? REMAPPR_CONFIG_ERR_TABLE_VER : REMAPPR_CONFIG_OK;
}

static void table_apply(const uint8_t *blob, size_t len)
{
	struct remappr_joystick_config c;

	/* A NULL blob, or one the gate never passed, leaves the defaults. */
	(void)remappr_config_decode_joystick(blob, len, &c);
	take(&c);
}

REMAPPR_CONFIG_CONSUMER_DEFINE(joystick_tbl, table_check, table_apply);
#else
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

/* The shared tables this joystick reads, checked by the same rules the
 * keyboard and the mouse use (audit 2026-11 E #30). */
static const struct remappr_config_shared_rules shared_rules = {
	.tables = REMAPPR_SHARED_TBL_ACTIONS |
		  (IS_ENABLED(CONFIG_REMAPPR_RADIO_LINK_SVC) ? REMAPPR_SHARED_TBL_RADIO : 0U),
	.action_cap = JOYSTICK_POSITIONS_MAX,
	.action_positions = JOYSTICK_POSITIONS_MAX,
};

static int check(const uint8_t *blob, size_t len)
{
	struct remappr_joystick_config c;
	struct remappr_action_binding b[JOYSTICK_POSITIONS_MAX];
	uint16_t n = 0;
	int rc = remappr_config_check_shared(blob, len, &shared_rules);

	rc = (rc != REMAPPR_CONFIG_OK) ? rc : remappr_config_decode_joystick(blob, len, &c);
	rc = (rc != REMAPPR_CONFIG_OK) ? rc : binds_decode(blob, len, b, &n);
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	/* The keymap, if the config has one (behavior-editing plan §1). */
	rc = (rc != REMAPPR_CONFIG_OK) ? rc : node_engine_check(blob, len, b, n);
#endif
	return rc;
}

/* TBL_RADIO, the link settings of this joystick's own 2.4 GHz link (audit
 * 2026-11 E #29): an absent table, or a NULL blob, is the build defaults. The
 * radio service keeps them, so this may run before remappr_radio_init(). */
static int radio_decode(const uint8_t *blob, size_t len,
			struct remappr_radio_settings *rs)
{
	*rs = (struct remappr_radio_settings){0};
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	return (blob != NULL) ? remappr_config_decode_radio(blob, len, rs)
			      : REMAPPR_CONFIG_OK;
#else
	ARG_UNUSED(blob);
	ARG_UNUSED(len);
	return REMAPPR_CONFIG_OK; /* no radio: the table is not ours to read */
#endif
}

static void radio_apply(const struct remappr_radio_settings *rs)
{
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	int err = remappr_radio_apply_settings(rs);

	if (err != 0) {
		LOG_WRN("Radio settings not applied (%d)", err);
	}
#else
	ARG_UNUSED(rs);
#endif
}

static int apply(const uint8_t *blob, size_t len)
{
	struct remappr_joystick_config c;
	struct remappr_action_binding b[JOYSTICK_POSITIONS_MAX];
	struct remappr_radio_settings rs;
	uint16_t n = 0;
	/* NULL decodes as an empty blob: every table absent, the defaults. */
	int rc = remappr_config_decode_joystick(blob, len, &c);

	rc = (rc != REMAPPR_CONFIG_OK || blob == NULL) ? rc
						       : binds_decode(blob, len, b, &n);
	rc = (rc != REMAPPR_CONFIG_OK) ? rc : radio_decode(blob, len, &rs);
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	/* Before the new bindings: the engine releases what it holds. */
	rc = (rc != REMAPPR_CONFIG_OK) ? rc : node_engine_apply(blob, len);
#endif
	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	memcpy(binds, b, n * sizeof(b[0]));
	bind_count = n;
	radio_apply(&rs);
	take(&c);
	LOG_INF("Joystick: %u-way hat, %u axes configured, %u button actions",
		cfg.hat_ways, (unsigned int)__builtin_popcount(cfg.axis_set), bind_count);
	return 0;
}
#endif /* CONFIG_REMAPPR_NODE_KEYBOARD */

/* ---- JOYSTICK verbs (input-layout plan §4) ------------------------------- */

static int get_axis_state(void *user, struct remappr_control_joy_state *out)
{
	ARG_UNUSED(user);
	joystick_state(out);
	return 0;
}

/* A live value of the AXES part's setting @p id on input @p input. */
static int part_live(uint8_t input, uint8_t id, int32_t value)
{
	int32_t applied_value = 0;
	uint8_t part = 0U;
	uint8_t ch = 0U;

	if (remappr_axes_locate(input, &part, &ch) != 0) {
		return -EINVAL;
	}
	return remappr_part_live_set(part, ch, id, value, &applied_value);
}

static int set_axis_map(void *user, uint8_t input, uint8_t axis, uint8_t flags)
{
	ARG_UNUSED(user);
	if (input >= joystick_input_count() ||
	    (axis >= REMAPPR_GAMEPAD_AXES && axis != REMAPPR_JOY_AXIS_OFF)) {
		return -EINVAL;
	}

	int err = part_live(input, REMAPPR_SENSOR_AXIS_INVERT,
			    (flags & REMAPPR_JOY_AXIS_FLAG_INVERT) ? 1 : 0);

	err = (err != 0) ? err
			 : part_live(input, REMAPPR_SENSOR_AXIS_RADIAL,
				     (flags & REMAPPR_JOY_AXIS_FLAG_RADIAL) ? 1 : 0);
	if (err == 0) {
		out_axis[input] = axis;
		generation++;
	}
	return err;
}

/* Both deadzones, the shrinking one first, so the pair never sums to 100. */
static int set_deadzone(void *user, uint8_t input, uint8_t inner, uint8_t outer)
{
	const bool inner_first = inner + remappr_axes_shape(input)->outer_pct < 100U;
	const uint8_t first_id = inner_first ? REMAPPR_SENSOR_DEADZONE_INNER
					     : REMAPPR_SENSOR_DEADZONE_OUTER;
	const uint8_t second_id = inner_first ? REMAPPR_SENSOR_DEADZONE_OUTER
					      : REMAPPR_SENSOR_DEADZONE_INNER;

	ARG_UNUSED(user);
	if (input >= joystick_input_count() || inner + outer >= 100U) {
		return -EINVAL;
	}

	const int err = part_live(input, first_id, inner_first ? inner : outer);

	return (err != 0) ? err : part_live(input, second_id, inner_first ? outer : inner);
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
		const struct remappr_joy_cal *c = remappr_axes_cal(i);
		const struct remappr_joy_axis_cfg *a = remappr_axes_shape(i);

		out->axis[i] = (struct remappr_control_joy_axis_config){
			.out_axis = out_axis[i],
			.flags = a->flags,
			.curve = a->curve,
			.inner_pct = a->inner_pct,
			.outer_pct = a->outer_pct,
			.min = c->min,
			.centre = c->centre,
			.max = c->max,
			.fuzz = c->fuzz,
			.cal_flags = remappr_axes_can_undo(i) ? REMAPPR_JOY_CAL_FLAG_UNDO : 0U,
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

#if defined(CONFIG_REMAPPR_INPUT_LAYOUT_DT)
/* Two analog inputs per stick the board declares: they start radial, so that
 * is their default (before the parts settle). */
static void sticks_radial(const struct remappr_input_table *t)
{
	uint8_t n = 0U;

	for (uint16_t i = 0; i < t->def_count; i++) {
		n += (t->defs[i].cls == REMAPPR_INPUT_CLASS_STICK) ? 2U : 0U;
	}
	for (uint8_t i = 0; i < n && i < joystick_input_count(); i++) {
		(void)remappr_axes_preset(i, REMAPPR_SENSOR_AXIS_RADIAL, 1);
	}
}
#endif

#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
/* Into the node's one control core. */
static void control_wire(struct remappr_control *c)
{
	remappr_control_set_joystick_ops(c, &joystick_ops, NULL);
}

REMAPPR_CONTROL_CONTRIBUTOR_DEFINE(joystick_control, control_wire);

int joystick_config_init(void)
{
#if defined(CONFIG_REMAPPR_INPUT_LAYOUT_DT)
	struct remappr_input_table t = {0};

	if (remappr_input_layout_dt(&t)) {
		sticks_radial(&t);
	}
#endif
	return 0;
}
#else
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
	.tables = NODE_TABLES,
	.positions = JOYSTICK_KEY_COUNT,
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	.check_push = node_engine_check_push,
#endif
	.apply = apply,
};
static bool opened;
#if defined(CONFIG_REMAPPR_INPUT_LAYOUT_DT)
static struct remappr_input_table inputs;
static bool has_layout;
#endif

/* Open the store (once): what must be in place before it is read. */
static int config_open(void)
{
	if (opened) {
		return 0;
	}
	opened = true;
#if defined(CONFIG_REMAPPR_INPUT_LAYOUT_DT)
	/* Where the stick, the d-pad and the buttons sit, when the board says;
	 * its sticks' inputs are radial by default, so this comes before the
	 * parts settle (opening the store starts them). */
	has_layout = remappr_input_layout_dt(&inputs);
	if (has_layout) {
		sticks_radial(&inputs);
	}
#endif
	/* The hardware this joystick reports to the host (input-layout plan §1). */
	desc.info.hw_caps = remappr_caps_runtime();
	return remappr_device_config_open(&desc);
}

int joystick_config_boot_load(const uint8_t **blob, size_t *len)
{
	int rc = config_open();

	return rc ? rc : remappr_device_config_load(blob, len);
}

int joystick_config_init(void)
{
	(void)config_open();

	/* In recovery the joystick runs its defaults and says so, so the app offers
	 * a re-flash. */
	desc.recovery = node_recovery();
	desc.info.personality = desc.recovery ? REMAPPR_PERSONALITY_RECOVERY
					      : REMAPPR_PERSONALITY_JOYSTICK_NODE;

	int rc = remappr_device_config_init(&desc);

	/* The runtime serves the control transports (USB, the dongle relay) into
	 * this core. A held safe-boot button is the presence a new host needs;
	 * without one only a joystick with no bonded host takes a new one. */
	remappr_device_runtime_control_attach(remappr_device_config_control(), node_presence());
	joystick_cal_migrate();

	remappr_control_set_joystick_ops(remappr_device_config_control(),
					 &joystick_ops, NULL);
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	/* The KEYBOARD keymap verbs over the buttons' keymap (plan §2). */
	node_engine_control_wire(remappr_device_config_control());
#endif
#if defined(CONFIG_REMAPPR_INPUT_LAYOUT_DT)
	if (has_layout) {
		remappr_control_set_input_ops(remappr_device_config_control(),
					      &remappr_input_table_ops, &inputs);
	}
#endif
	return rc;
}
#endif /* CONFIG_REMAPPR_NODE_KEYBOARD */

#else /* !CONFIG_REMAPPR_DEVICE_CONFIG */

#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD)
int joystick_config_boot_load(const uint8_t **blob, size_t *len)
{
	ARG_UNUSED(blob);
	ARG_UNUSED(len);
	return -ENOENT; /* no store: the image runs on its built-in settings */
}
#endif

int joystick_config_init(void)
{
	struct remappr_joystick_config c;

	(void)remappr_config_decode_joystick(NULL, 0, &c);
	take(&c);
	return 0;
}

#endif /* CONFIG_REMAPPR_DEVICE_CONFIG */
