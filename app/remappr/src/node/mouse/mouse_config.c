/*
 * Remappr mouse — settings from a pushed config (TBL_MOUSE, TBL_ACTION_BINDING,
 * TBL_RADIO) and the MOUSE verbs (device-config plan, step 3).
 *
 * The motion settings in force are the config's values with the live overrides
 * on top. A live verb (SET_DPI, SET_ACCEL_PROFILE, SET_SCROLL_MODE) is a quick
 * tweak: it is remembered together with the config_version it was made under,
 * survives a reboot, and is dropped when a different config becomes active.
 *
 * A button bound to an action (TBL_ACTION_BINDING, position = HID button
 * index; input-layout plan §3) does that instead of what the button map says.
 * DEVICE actions step through the config's DPI stages (TBL_MOUSE v3), set a
 * DPI or hold a sniper DPI; a button's choice stands over the base DPI (the
 * config's or a live SET_DPI) until the base changes. Nothing a button chooses
 * is persisted.
 *
 * A sensor that takes the DPI in hardware (mouse_sensor.c, the generic sensor
 * registry) gives the DPI range; otherwise the sensor's own resolution and the
 * range come from the board's `remappr,mouse` node, and without one the mouse
 * does not scale and refuses SET_DPI. Without CONFIG_REMAPPR_DEVICE_CONFIG the
 * mouse runs on defaults.
 *
 * In a node that is a keyboard too, the keyboard owns the one config descriptor
 * and the direct actions of every position (kb_config.c). This file then takes its
 * table as a config consumer, and its verbs reach the one control core as a
 * contributor, as they do on a mouse.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/action.h>
#include <remappr/config_blob.h>
#include <remappr/control.h> /* REMAPPR_MOUSE_ACCEL_* / _SCROLL_* ids */
#include <remappr/mouse.h>

#include "mouse_config.h"
#include "mouse_sensor.h"
#include "node_safe_mode.h"
#include "node_tables.h"
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
#include "engine/node_engine.h"
#endif

LOG_MODULE_REGISTER(remappr_mouse_cfg, LOG_LEVEL_INF);

#define SENSOR_NODE DT_COMPAT_GET_ANY_STATUS_OKAY(remappr_mouse)
#if DT_NODE_EXISTS(SENSOR_NODE)
#define NATIVE_CPI DT_PROP(SENSOR_NODE, native_cpi)
#define CPI_MIN    DT_PROP(SENSOR_NODE, cpi_min)
#define CPI_MAX    DT_PROP(SENSOR_NODE, cpi_max)
#define CPI_STEP   DT_PROP(SENSOR_NODE, cpi_step)
#else
#define NATIVE_CPI 0
#define CPI_MIN    0
#define CPI_MAX    0
#define CPI_STEP   0
#endif

#define ACCEL_POINTS_MAX 8U

/* Live overrides, persisted as one record. `set` says which fields hold. */
#define LIVE_DPI    BIT(0)
#define LIVE_ACCEL  BIT(1)
#define LIVE_SCROLL BIT(2)

struct live_overrides {
	uint32_t config_version; /* the config they were made under (0 = none) */
	uint16_t dpi;
	uint8_t  accel_profile;  /* REMAPPR_MOUSE_ACCEL_* */
	uint8_t  scroll_mode;    /* REMAPPR_MOUSE_SCROLL_* */
	uint8_t  set;
	uint8_t  reserved[3];
};

static struct remappr_mouse_config cfg;
static struct live_overrides live;
static struct remappr_mouse_motion motion;
static struct remappr_mouse_dpi dpi;
static uint32_t generation;

/* The configs applied, so the loop can release buttons held under the old one. */
static uint32_t applied;
#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD)
/* The active config's button actions (TBL_ACTION_BINDING). */
static struct remappr_action_binding binds[REMAPPR_MOUSE_BUTTONS];
static uint16_t bind_count;
#endif

const struct remappr_mouse_motion *mouse_config_motion(void)
{
	return &motion;
}

uint16_t mouse_config_auto_layer_ms(void)
{
	return cfg.auto_layer_timeout_ms;
}

uint32_t mouse_config_generation(void)
{
	return generation;
}

uint32_t mouse_config_applied(void)
{
	return applied;
}

#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD)
const struct remappr_action *mouse_config_binding(uint8_t button)
{
	for (uint16_t i = 0; i < bind_count; i++) {
		if (binds[i].position == button) {
			return &binds[i].action;
		}
	}
	return NULL;
}
#endif

/* What no config means: no scaling request, flat, 1:1, buttons unchanged. */
static void cfg_identity(struct remappr_mouse_config *c)
{
	memset(c, 0, sizeof(*c));
	for (uint8_t i = 0; i < REMAPPR_MOUSE_BUTTONS; i++) {
		c->button_map[i] = i;
	}
}

/* The DPI the config starts on: its starting stage, else its cpi. */
static uint16_t config_dpi(void)
{
	return (cfg.dpi_stage_count > 0U) ? cfg.dpi_stages[cfg.dpi_stage] : cfg.cpi;
}

/* The config's values, then the live overrides on top, then what a button
 * chose. */
static void rebuild(void)
{
	bool curve_on = !(live.set & LIVE_ACCEL) ||
			live.accel_profile == REMAPPR_MOUSE_ACCEL_CURVE;

	remappr_mouse_motion_defaults(&motion);
	motion.native_cpi = NATIVE_CPI;
	motion.cpi = remappr_mouse_dpi_in_force(
		&dpi, (live.set & LIVE_DPI) ? live.dpi : config_dpi());
	/* A sensor that takes the DPI in hardware is read 1:1. */
	const uint16_t want = (motion.cpi != 0U) ? motion.cpi : NATIVE_CPI;

	if (want != 0U && mouse_sensor_set_cpi(want)) {
		motion.native_cpi = want;
		motion.cpi = want;
	}
	motion.flags = cfg.flags;
	motion.scroll_divisor = cfg.scroll_divisor;
	motion.accel = curve_on ? cfg.accel : NULL;
	motion.accel_point_count = curve_on ? cfg.accel_point_count : 0U;
	memcpy(motion.button_map, cfg.button_map, sizeof(motion.button_map));
	if (live.set & LIVE_SCROLL) {
		motion.flags &= (uint8_t)~REMAPPR_MOUSE_FLAG_INVERT_WHEEL;
		if (live.scroll_mode == REMAPPR_MOUSE_SCROLL_INVERTED) {
			motion.flags |= REMAPPR_MOUSE_FLAG_INVERT_WHEEL;
		}
	}
	generation++;
}

void mouse_config_device_action(uint8_t action, uint16_t value, bool pressed)
{
	if (remappr_mouse_dpi_action(&dpi, action, value, pressed)) {
		rebuild();
		LOG_INF("DPI %u (button)", motion.cpi);
	}
}

#if defined(CONFIG_REMAPPR_DEVICE_CONFIG)

/* Backing for the active config's curve (cfg.accel points here). */
static struct remappr_mouse_accel_point curve[ACCEL_POINTS_MAX];
static uint32_t cfg_version; /* the active config's, 0 = none */

/* The DPI range: the sensor's own when it takes the DPI in hardware, else the
 * board's remappr,mouse node (software scaling; 0..0 = none). */
static struct mouse_dpi_range dpi_range(void)
{
	struct mouse_dpi_range r = {.min = CPI_MIN, .max = CPI_MAX, .step = CPI_STEP};

	(void)mouse_sensor_dpi_range(&r);
	return r;
}

/* The DPI a config or SET_DPI may select: 0 (the sensor's own), or inside the
 * range. */
static bool cpi_ok(uint16_t cpi)
{
	const struct mouse_dpi_range r = dpi_range();

	return cpi == 0U || (r.max != 0U && cpi >= r.min && cpi <= r.max);
}

#if defined(CONFIG_SETTINGS)
#include <zephyr/settings/settings.h>

#define LIVE_KEY "remappr/mouse/live"

/* What flash holds, and the latest overrides waiting for live_store(). */
static struct k_spinlock live_lock;
static struct live_overrides live_pending;
static struct live_overrides live_saved;

static int live_load_cb(const char *key, size_t len, settings_read_cb read_cb,
			void *cb_arg, void *param)
{
	ARG_UNUSED(param);

	if (strcmp(key, "live") != 0 || len != sizeof(live)) {
		return 0;
	}
	if (read_cb(cb_arg, &live, sizeof(live)) != (ssize_t)sizeof(live)) {
		memset(&live, 0, sizeof(live));
	}
	live_saved = live;
	return 0;
}

static void live_load(void)
{
	int err = settings_subsys_init();

	if (err == 0) {
		err = settings_load_subtree_direct("remappr/mouse", live_load_cb, NULL);
	}
	if (err) {
		LOG_WRN("Live settings not loaded (%d)", err);
	}
}

/* An app slider sends SET_DPI tens of times a second; writing each one would
 * wear the flash and stall the control thread. The latest overrides are saved
 * once the changes stop for a moment, and only when they differ from what flash
 * holds. The control thread hands a snapshot to the work item under the lock. */

static void live_save_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	struct live_overrides snap;
	k_spinlock_key_t key = k_spin_lock(&live_lock);

	snap = live_pending;
	k_spin_unlock(&live_lock, key);
	if (memcmp(&snap, &live_saved, sizeof(snap)) == 0) {
		return;
	}

	int err = (snap.set != 0U) ? settings_save_one(LIVE_KEY, &snap, sizeof(snap))
				   : settings_delete(LIVE_KEY);

	if (err) {
		LOG_WRN("Live settings not saved (%d)", err);
		return;
	}
	live_saved = snap;
}

static K_WORK_DELAYABLE_DEFINE(live_save_work, live_save_work_fn);

static void live_store(void)
{
	k_spinlock_key_t key = k_spin_lock(&live_lock);

	live_pending = live;
	k_spin_unlock(&live_lock, key);
	(void)k_work_reschedule(&live_save_work,
				K_MSEC(CONFIG_REMAPPR_MOUSE_LIVE_SAVE_DELAY_MS));
}
#else
static void live_load(void)
{
}

static void live_store(void)
{
}
#endif /* CONFIG_SETTINGS */

#include <app_version.h>

#include <remappr/board_caps.h>
#include <remappr/byte_order.h>
#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
#include <remappr/config_consumer.h>
#endif
#include <remappr/control_contributor.h>
#include <remappr/device_config.h>
#include <remappr/device_runtime.h>
#if defined(CONFIG_REMAPPR_INPUT_LAYOUT_DT)
#include <remappr/input_layout_dt.h> /* GET_INPUT_LAYOUT (input-layout plan §2) */
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif

static int decode(const uint8_t *blob, size_t len, struct remappr_mouse_config *out,
		  struct remappr_mouse_accel_point *pts)
{
	int rc = remappr_config_decode_mouse(blob, len, pts, ACCEL_POINTS_MAX, out);

	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	for (uint8_t i = 0; i < out->dpi_stage_count; i++) {
		if (!cpi_ok(out->dpi_stages[i])) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
	}
	return cpi_ok(out->cpi) ? REMAPPR_CONFIG_OK : REMAPPR_CONFIG_ERR_BOUNDS;
}

/* A DEVICE action with a DPI out of the range. */
static bool action_bad(uint8_t kind, uint16_t code, uint16_t dpi_arg)
{
	const bool takes_dpi = code == REMAPPR_DEV_DPI_SET || code == REMAPPR_DEV_SNIPER;

	return kind == REMAPPR_ACT_DEVICE && takes_dpi && (dpi_arg == 0U || !cpi_ok(dpi_arg));
}

/* The pointer's part of a config takes effect: @p c, its TBL_MOUSE (the identity
 * without one), of @p blob (NULL: no config). */
static void settings_apply(const struct remappr_mouse_config *c, const uint8_t *blob)
{
	cfg = *c;
	applied++;
	remappr_mouse_dpi_init(&dpi, cfg.dpi_stages, cfg.dpi_stage_count,
			       cfg.dpi_stage);
	cfg_version = (blob != NULL) ? rd_u32(&blob[8]) : 0U;
	/* Live tweaks belong to the config they were made under. */
	if (live.set != 0U && live.config_version != cfg_version) {
		memset(&live, 0, sizeof(live));
		live_store();
	}
	mouse_rate_config(cfg.report_rate_hz);
	rebuild();
	LOG_INF("Motion: %u cpi (sensor %u), flags 0x%02x, %u curve points, "
		"wheel /%u, %u DPI stages", motion.cpi, motion.native_cpi, motion.flags,
		motion.accel_point_count, MAX(motion.scroll_divisor, 1U), cfg.dpi_stage_count);
}

#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
/* What the keyboard's own check (its shared tables) leaves: the DPIs, of TBL_MOUSE
 * and of any position's direct action. */
static int table_check(const uint8_t *blob, size_t len)
{
	struct remappr_mouse_accel_point pts[ACCEL_POINTS_MAX];
	struct remappr_mouse_config c;
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;
	const int rc = decode(blob, len, &c, pts);

	if (rc != REMAPPR_CONFIG_OK ||
	    !remappr_blob_find_table(blob, len, REMAPPR_TBL_ACTION_BINDING, &ver, &data, &dlen)) {
		return rc;
	}
	/* Record by record: one decoded table per position would not fit the stack. */
	for (uint32_t at = REMAPPR_ACTION_TBL_HDR_LEN, n = rd_u16(data); n > 0U;
	     n--, at += REMAPPR_ACTION_TBL_REC_LEN) {
		if (action_bad(data[at + 2U], rd_u16(&data[at + 4U]), rd_u16(&data[at + 6U]))) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
	}
	return REMAPPR_CONFIG_OK;
}

static void table_apply(const uint8_t *blob, size_t len)
{
	struct remappr_mouse_config c;

	cfg_identity(&c);
	if (blob != NULL && decode(blob, len, &c, curve) != REMAPPR_CONFIG_OK) {
		cfg_identity(&c); /* never: the gate passed it */
	}
	settings_apply(&c, blob);
}

REMAPPR_CONFIG_CONSUMER_DEFINE(mouse_tbl, table_check, table_apply);
#else
/* A binding this mouse refuses: past its eight buttons, or a DEVICE DPI out of
 * its range. Kinds and codes it does not know pass (a config for newer
 * firmware); the button map then covers that button. */
static bool binding_bad(const struct remappr_action_binding *b)
{
	return b->position >= REMAPPR_MOUSE_BUTTONS ||
	       action_bad(b->action.kind, b->action.code, b->action.arg0);
}

/* TBL_ACTION_BINDING: at most one action per button. */
static int binds_decode(const uint8_t *blob, size_t len,
			struct remappr_action_binding *out, uint16_t *count)
{
	uint16_t positions = 0;
	int rc = remappr_config_decode_actions(blob, len, out, REMAPPR_MOUSE_BUTTONS,
					       count, &positions);

	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	for (uint16_t i = 0; i < *count; i++) {
		if (binding_bad(&out[i])) {
			return REMAPPR_CONFIG_ERR_BOUNDS;
		}
	}
	return REMAPPR_CONFIG_OK;
}

static int radio_decode(const uint8_t *blob, size_t len,
			struct remappr_radio_settings *rs)
{
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	return remappr_config_decode_radio(blob, len, rs);
#else
	ARG_UNUSED(blob);
	ARG_UNUSED(len);
	ARG_UNUSED(rs);
	return REMAPPR_CONFIG_OK; /* no radio: the table is not ours to read */
#endif
}

/* The shared tables this mouse reads, checked by the same rules the keyboard
 * and the joystick use (audit 2026-11 E #30); the sensor's CPI range and the
 * DPI bindings are this mouse's own checks, on top. */
static const struct remappr_config_shared_rules shared_rules = {
	.tables = REMAPPR_SHARED_TBL_MOUSE | REMAPPR_SHARED_TBL_ACTIONS |
		  (IS_ENABLED(CONFIG_REMAPPR_RADIO_LINK_SVC) ? REMAPPR_SHARED_TBL_RADIO : 0U),
	.accel_points = ACCEL_POINTS_MAX,
	.action_cap = REMAPPR_MOUSE_BUTTONS,
	.action_positions = REMAPPR_MOUSE_BUTTONS,
};

static int check(const uint8_t *blob, size_t len)
{
	struct remappr_mouse_accel_point pts[ACCEL_POINTS_MAX];
	struct remappr_action_binding b[REMAPPR_MOUSE_BUTTONS];
	struct remappr_mouse_config c;
	uint16_t n = 0;
	int rc = remappr_config_check_shared(blob, len, &shared_rules);

	rc = (rc != REMAPPR_CONFIG_OK) ? rc : decode(blob, len, &c, pts);
	rc = (rc != REMAPPR_CONFIG_OK) ? rc : binds_decode(blob, len, b, &n);
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	/* The keymap, if the config has one (behavior-editing plan §1). */
	rc = (rc != REMAPPR_CONFIG_OK) ? rc : node_engine_check(blob, len, b, n);
#endif
	return rc;
}

static int apply(const uint8_t *blob, size_t len)
{
	struct remappr_radio_settings rs = {0};
	struct remappr_action_binding b[REMAPPR_MOUSE_BUTTONS];
	struct remappr_mouse_config c;
	uint16_t n = 0;

	cfg_identity(&c);
	if (blob != NULL) {
		int rc = decode(blob, len, &c, curve);

		rc = (rc != REMAPPR_CONFIG_OK) ? rc : binds_decode(blob, len, b, &n);
		rc = (rc != REMAPPR_CONFIG_OK) ? rc : radio_decode(blob, len, &rs);
		if (rc != REMAPPR_CONFIG_OK) {
			return rc;
		}
	}
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	/* Before the new button map: the engine releases what it holds through
	 * the native control it pressed with. */
	int erc = node_engine_apply(blob, len);

	if (erc != REMAPPR_CONFIG_OK) {
		return erc;
	}
#endif
	memcpy(binds, b, n * sizeof(b[0]));
	bind_count = n;
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	(void)remappr_radio_apply_settings(&rs);
#endif
	settings_apply(&c, blob);
	return 0;
}
#endif /* CONFIG_REMAPPR_NODE_KEYBOARD */

/* ---- MOUSE verbs (RUCP §5.4) ---------------------------------------------- */

static int get_motion_config(void *user, struct remappr_control_motion_config *out)
{
	const struct mouse_dpi_range r = dpi_range();

	ARG_UNUSED(user);
	out->dpi_min = r.min;
	out->dpi_max = r.max;
	out->dpi_step = r.step;
	out->dpi = (motion.cpi != 0U) ? motion.cpi : NATIVE_CPI;
	out->accel_profile = (live.set & LIVE_ACCEL) ? live.accel_profile
						     : REMAPPR_MOUSE_ACCEL_CURVE;
	out->scroll_mode = (motion.flags & REMAPPR_MOUSE_FLAG_INVERT_WHEEL)
				   ? REMAPPR_MOUSE_SCROLL_INVERTED
				   : REMAPPR_MOUSE_SCROLL_NORMAL;
	return 0;
}

/* Drop stored overrides this build would not accept from the app: a record
 * from another firmware version, or a DPI the sensor no longer supports, must
 * not reach the sensor. */
static void live_validate(void)
{
	uint8_t keep = live.set;

	if ((keep & LIVE_DPI) && (live.dpi == 0U || !cpi_ok(live.dpi))) {
		keep &= (uint8_t)~LIVE_DPI;
	}
	if ((keep & LIVE_ACCEL) && live.accel_profile > REMAPPR_MOUSE_ACCEL_CURVE) {
		keep &= (uint8_t)~LIVE_ACCEL;
	}
	if ((keep & LIVE_SCROLL) && live.scroll_mode > REMAPPR_MOUSE_SCROLL_INVERTED) {
		keep &= (uint8_t)~LIVE_SCROLL;
	}
	keep &= (uint8_t)(LIVE_DPI | LIVE_ACCEL | LIVE_SCROLL);
	if (keep == live.set) {
		return;
	}
	LOG_WRN("Stored live overrides 0x%02x not valid here; keeping 0x%02x",
		live.set, keep);
	live.set = keep;
	live_store();
}

/* Record one live override under the active config and apply it. */
static void live_set(uint8_t bit)
{
	live.set |= bit;
	live.config_version = cfg_version;
	live_store();
	rebuild();
}

static int set_dpi(void *user, uint16_t value)
{
	ARG_UNUSED(user);
	if (value == 0U || !cpi_ok(value)) {
		return -EINVAL;
	}
	live.dpi = value;
	remappr_mouse_dpi_forget(&dpi); /* the app's DPI stands over a button's */
	live_set(LIVE_DPI);
	LOG_INF("Live DPI %u", value);
	return 0;
}

static int set_accel_profile(void *user, uint8_t profile)
{
	ARG_UNUSED(user);
	if (profile > REMAPPR_MOUSE_ACCEL_CURVE) {
		return -EINVAL;
	}
	live.accel_profile = profile;
	live_set(LIVE_ACCEL);
	return 0;
}

static int set_scroll_mode(void *user, uint8_t mode)
{
	ARG_UNUSED(user);
	if (mode > REMAPPR_MOUSE_SCROLL_INVERTED) {
		return -EINVAL;
	}
	live.scroll_mode = mode;
	live_set(LIVE_SCROLL);
	return 0;
}

static const struct remappr_control_mouse_ops mouse_ops = {
	.get_motion_config = get_motion_config,
	.set_dpi = set_dpi,
	.set_accel_profile = set_accel_profile,
	.set_scroll_mode = set_scroll_mode,
};

/* Into the node's one control core, before a config is applied. */
static void control_wire(struct remappr_control *c)
{
	remappr_control_set_mouse_ops(c, &mouse_ops, NULL);
	/* It runs TBL_MOUSE v3's DPI stages (cycle / set / sniper). */
	remappr_control_add_features(c, REMAPPR_FEAT_TBL_MOUSE_V3);
#if defined(CONFIG_REMAPPR_REPORT_RATE)
	mouse_rate_init(c);
#endif
}

REMAPPR_CONTROL_CONTRIBUTOR_DEFINE(mouse_control, control_wire);

/* The overrides must be in place before the stored config is applied, so that
 * settings_apply() can tell whether they still belong to it. */
static void live_open(void)
{
	live_load();
	live_validate();
}

/* In recovery they do not run, like the config they belong to, but stay in flash
 * with it. */
static void live_recovery(void)
{
	if (node_recovery()) {
		memset(&live, 0, sizeof(live));
	}
}

#if defined(CONFIG_REMAPPR_NODE_KEYBOARD)
int mouse_config_init(void)
{
	live_open();
	live_recovery();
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
		.personality = REMAPPR_PERSONALITY_MOUSE_NODE,
	},
	.personality = REMAPPR_PERSONALITY_MOUSE_NODE,
	.check = check,
	.tables = NODE_TABLES,
	.positions = REMAPPR_MOUSE_BUTTONS,
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	.check_push = node_engine_check_push,
#endif
	.apply = apply,
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	.link_up = remappr_radio_ready,
#endif
};
static bool opened;

/* Open the store (once): what must be in place before it is read. */
static int config_open(void)
{
	if (opened) {
		return 0;
	}
	opened = true;
	/* The hardware this mouse reports to the host (input-layout plan §1). */
	desc.info.hw_caps = remappr_caps_runtime();
	live_open();
	return remappr_device_config_open(&desc);
}

int mouse_config_boot_load(const uint8_t **blob, size_t *len)
{
	int rc = config_open();

	return rc ? rc : remappr_device_config_load(blob, len);
}

int mouse_config_init(void)
{
	(void)config_open();

	/* In recovery the mouse runs its defaults and says so, so the app offers a
	 * re-flash. */
	desc.recovery = node_recovery();
	desc.info.personality = desc.recovery ? REMAPPR_PERSONALITY_RECOVERY
					      : REMAPPR_PERSONALITY_MOUSE_NODE;
	live_recovery();

	int rc = remappr_device_config_init(&desc);

	/* The runtime serves the control transports (USB, the dongle relay) into
	 * this core. A held safe-boot button is the presence a new host needs;
	 * without one only a mouse with no bonded host takes a new one. */
	remappr_device_runtime_control_attach(remappr_device_config_control(), node_presence());
#if defined(CONFIG_REMAPPR_NODE_ENGINE)
	/* The KEYBOARD keymap verbs over the buttons' keymap (plan §2). */
	node_engine_control_wire(remappr_device_config_control());
#endif
#if defined(CONFIG_REMAPPR_INPUT_LAYOUT_DT)
	/* Where the buttons, wheel and sensor sit, when the board says (§2);
	 * without the node the app draws its generic mouse. */
	static struct remappr_input_table inputs;

	if (remappr_input_layout_dt(&inputs)) {
		remappr_control_set_input_ops(remappr_device_config_control(),
					      &remappr_input_table_ops, &inputs);
	}
#endif
	return rc;
}
#endif /* !CONFIG_REMAPPR_NODE_KEYBOARD */

#else /* !CONFIG_REMAPPR_DEVICE_CONFIG */

#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD)
int mouse_config_boot_load(const uint8_t **blob, size_t *len)
{
	ARG_UNUSED(blob);
	ARG_UNUSED(len);
	return -ENOENT; /* no store: the image runs on its built-in settings */
}
#endif

int mouse_config_init(void)
{
	cfg_identity(&cfg);
	rebuild();
	return 0;
}

#endif /* CONFIG_REMAPPR_DEVICE_CONFIG */
