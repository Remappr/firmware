/*
 * Remappr Firmware — joystick_node entry point (input-layout plan §4).
 *
 * Zephyr input events — gpio-keys buttons and analog-axis samples — feed the
 * joystick model (lib/joystick). A button runs its bound action
 * (TBL_ACTION_BINDING) or its default: a d-pad direction moves the hat, any
 * other button reports position + 1. An analog sample goes through the unit's
 * noise filter and calibration and the config's deadzone, curve and invert
 * onto its report axis; a radial stick's two inputs are shaped together.
 * Whenever the queue drains, the 17-byte report goes out if it changed: over
 * USB, or with the host-link arbiter over the one active link — USB, else the
 * 2.4 GHz dongle (input-layout plan §7).
 *
 * Between events the loop serves the control plane (USB control interface,
 * and frames the dongle relays), so a COMMIT, a live JOYSTICK verb or a
 * calibration step changes the settings on this same thread.
 *
 * On boards without the HID path (e.g. native_sim, which has no USB
 * controller), this compiles down to the boot log only.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Pattern check: Dispatch Map (Tier 0) — applied — resolved gamepad action kinds index a const route table (button, hat, axis hold), as app/mouse does

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(remappr_joystick, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_HID_GAMEPAD)

#include <string.h>

#include <zephyr/input/input.h>

#include <remappr/hid_gamepad.h>
#include <remappr/joystick.h>
#if defined(CONFIG_REMAPPR_CONTROL_USB)
#include <remappr/control_usb.h>
#endif
#if defined(CONFIG_REMAPPR_HOST_LINK)
#include <remappr/host_link.h> /* single-active-transport arbiter */
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif

#include "joystick_app.h"

/* With a control plane the loop wakes this often to serve it; without one it
 * sleeps until the next input event. */
#if defined(CONFIG_REMAPPR_DEVICE_CONFIG)
#define LOOP_WAIT K_MSEC(CONFIG_REMAPPR_JOYSTICK_CONTROL_POLL_MS)
#else
#define LOOP_WAIT K_FOREVER
#endif

/* One input event handed from the input callback to the report loop. */
struct joy_evt {
	const struct device *dev;
	int32_t value;
	uint16_t code;
	uint8_t type;
};

K_MSGQ_DEFINE(joy_msgq, sizeof(struct joy_evt), 32, 4);

static struct remappr_joy_state st;
static int16_t raw[REMAPPR_JOY_INPUTS_MAX];
static int16_t held[REMAPPR_JOY_INPUTS_MAX]; /* raw through the noise filter */
static int16_t value[REMAPPR_JOY_INPUTS_MAX];
static uint8_t last_sent[REMAPPR_JOY_REPORT_LEN];
static bool dirty = true; /* the first report goes out once the host is ready */
static uint32_t seen_generation;
static uint32_t seen_applied;

int16_t joystick_raw(uint8_t input)
{
	return (input < REMAPPR_JOY_INPUTS_MAX) ? raw[input] : 0;
}

void joystick_state(struct remappr_control_joy_state *out)
{
	struct remappr_joy_report r;

	remappr_joy_snapshot(&st, &r);
	out->count = joystick_input_count();
	for (uint8_t i = 0; i < out->count; i++) {
		out->axis[i].raw = raw[i];
		out->axis[i].value = value[i];
	}
	out->buttons = r.buttons;
	out->hat = r.hat;
}

/* ---- analog inputs ---------------------------------------------------------- */

static void axis_put(uint8_t input, int16_t v)
{
	const struct remappr_joy_axis_cfg *c = joystick_axis_cfg(input);

	value[input] = v;
	if (c->out_axis != REMAPPR_JOY_AXIS_OFF) {
		remappr_joy_set_axis(&st, c->out_axis, v);
	}
	dirty = true;
}

/* A radial stick's two inputs (from @p x) onto their report axes, shaped on
 * the stick's distance from centre. */
static void stick_update(uint8_t x)
{
	int16_t n[2];
	int16_t out[2];
	const struct remappr_joy_axis_cfg *cfg[2];

	for (uint8_t k = 0; k < 2U; k++) {
		n[k] = remappr_joy_normalize(held[x + k], joystick_cal(x + k));
		cfg[k] = joystick_axis_cfg(x + k);
	}
	remappr_joy_shape_stick(n, cfg, out);
	axis_put(x, out[0]);
	axis_put(x + 1U, out[1]);
}

/* Input @p input through its calibration and config onto its report axis. */
static void axis_update(uint8_t input)
{
	if (joystick_radial_pair(input)) {
		stick_update((uint8_t)(input & ~1U));
		return;
	}
	axis_put(input, remappr_joy_axis_value(held[input], joystick_cal(input),
					       joystick_axis_cfg(input)));
}

/* Every input again: a mapping may have moved, so the axes start centred. */
static void axes_rebuild(void)
{
	for (uint8_t a = 0; a < REMAPPR_GAMEPAD_AXES; a++) {
		remappr_joy_set_axis(&st, a, 0);
	}
	for (uint8_t i = 0; i < joystick_input_count(); i++) {
		axis_update(i);
	}
}

static void abs_edge(const struct device *dev, uint16_t code, int32_t v)
{
	int input = joystick_axis_input(dev, code);

	if (input < 0) {
		return;
	}
	raw[input] = (int16_t)CLAMP(v, INT16_MIN, INT16_MAX);
	held[input] = remappr_joy_defuzz(held[input], raw[input],
					 joystick_cal(input)->fuzz);
	joystick_cal_sample((uint8_t)input, raw[input]);
	axis_update((uint8_t)input);
}

/* ---- buttons ---------------------------------------------------------------- */

static void route_button(const struct remappr_output_descriptor *d)
{
	remappr_joy_button(&st, d->u.gamepad.index, d->pressed);
}

static void route_hat(const struct remappr_output_descriptor *d)
{
	remappr_joy_hat_dir(&st, d->u.gamepad.index, d->pressed);
}

static void route_axis(const struct remappr_output_descriptor *d)
{
	remappr_joy_axis_hold(&st, d->u.gamepad.index, d->u.gamepad.value, d->pressed);
}

typedef void (*route_fn)(const struct remappr_output_descriptor *d);

/* Where a resolved gamepad action goes. NONE, OUTPUT and DEVICE (nothing a
 * joystick switches yet) go nowhere. */
static const route_fn routes[] = {
	[REMAPPR_ACT_GAMEPAD_BUTTON - REMAPPR_ACT_GAMEPAD_BUTTON] = route_button,
	[REMAPPR_ACT_GAMEPAD_HAT - REMAPPR_ACT_GAMEPAD_BUTTON] = route_hat,
	[REMAPPR_ACT_GAMEPAD_AXIS - REMAPPR_ACT_GAMEPAD_BUTTON] = route_axis,
};

static bool emit(const struct remappr_action *a, bool pressed)
{
	struct remappr_output_descriptor d;
	unsigned int slot;

	if (remappr_action_resolve(REMAPPR_PERSONALITY_JOYSTICK_NODE, a, pressed,
				   &d) != REMAPPR_ACTION_OK) {
		return false;
	}
	slot = (unsigned int)d.kind - REMAPPR_ACT_GAMEPAD_BUTTON;
	if (slot < ARRAY_SIZE(routes)) {
		routes[slot](&d);
	}
	return true;
}

/* A button edge: its bound action, else (none, or one a joystick cannot do)
 * its default. */
static void key_edge(uint16_t code, bool pressed)
{
	int pos = joystick_key_position(code);

	if (pos < 0) {
		return;
	}

	const struct remappr_action *bound = joystick_binding((uint16_t)pos);
	struct remappr_action fallback =
		remappr_joy_default_action((uint16_t)pos, joystick_dpad_dir(code));

	if (bound == NULL || !emit(bound, pressed)) {
		(void)emit(&fallback, pressed);
	}
	dirty = true;
}

/* ---- the report ------------------------------------------------------------- */

/* With the arbiter, the report rides the one active link (USB, else the
 * dongle); without it, USB only. Non-zero = not taken, try again. */
static int submit(const uint8_t *buf)
{
#if defined(CONFIG_REMAPPR_HOST_LINK)
	return remappr_host_link_gamepad(buf);
#else
	return remappr_hid_gamepad_submit(buf);
#endif
}

/* Send the report if it changed; a busy or absent host keeps it pending. */
static void flush(void)
{
	struct remappr_joy_report r;
	uint8_t buf[REMAPPR_JOY_REPORT_LEN];

	if (!dirty) {
		return;
	}
	remappr_joy_snapshot(&st, &r);
	remappr_joy_report_encode(&r, buf);
	if (memcmp(buf, last_sent, sizeof(buf)) == 0) {
		dirty = false;
		return;
	}

	int err = submit(buf);

	if (err == 0) {
		memcpy(last_sent, buf, sizeof(buf));
		dirty = false;
	} else if (err != -EAGAIN) {
		LOG_WRN("Gamepad submit failed (%d)", err);
	}
}

/* The settings changed. A new config may rebind the buttons, so every hold is
 * released (a button held under the old binding would never see its release);
 * any change re-reads every axis. */
static void follow_settings(void)
{
	uint32_t gen = joystick_config_generation();

	if (joystick_config_applied() != seen_applied) {
		seen_applied = joystick_config_applied();
		seen_generation = gen;
		remappr_joy_reset(&st, joystick_hat_ways());
		axes_rebuild();
		return;
	}
	if (gen != seen_generation) {
		seen_generation = gen;
		axes_rebuild();
	}
}

/* ---- input ingress ---------------------------------------------------------- */

static void input_cb(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);

	if (evt->type != INPUT_EV_ABS && evt->type != INPUT_EV_KEY) {
		return;
	}

	struct joy_evt je = {
		.dev = evt->dev,
		.value = evt->value,
		.code = evt->code,
		.type = evt->type,
	};
	/* A dropped axis sample is replaced by the next one, but a dropped button
	 * RELEASE is a button stuck down on the host: a release that finds the
	 * queue full waits (bounded), unless reported from an ISR. */
	k_timeout_t wait = K_NO_WAIT;

	if (evt->type == INPUT_EV_KEY && evt->value == 0 && !k_is_in_isr()) {
		wait = K_MSEC(CONFIG_REMAPPR_JOYSTICK_RELEASE_WAIT_MS);
	}
	if (k_msgq_put(&joy_msgq, &je, wait) != 0 && evt->type == INPUT_EV_KEY) {
		LOG_WRN("Input queue full, dropping a button event");
	}
}

INPUT_CALLBACK_DEFINE(NULL, input_cb, NULL);

static void apply_event(const struct joy_evt *je)
{
	if (je->type == INPUT_EV_ABS) {
		abs_edge(je->dev, je->code, je->value);
		return;
	}
	key_edge(je->code, je->value != 0);
}

int main(void)
{
	int err;

	LOG_INF("Remappr joystick_node boot");

#if defined(CONFIG_REMAPPR_CONTROL_USB)
	/* Registered before the gamepad starts the shared USB device, so the
	 * control interface enumerates alongside it. */
	err = remappr_control_usb_init();
	if (err) {
		LOG_ERR("USB control init failed (%d)", err);
	}
#endif

	err = remappr_hid_gamepad_init();
	if (err) {
		LOG_ERR("HID gamepad init failed (%d)", err);
		return err;
	}

	err = joystick_config_init();
	if (err) {
		LOG_WRN("Joystick config init (%d); running on defaults", err);
	}

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	err = remappr_radio_init();
	if (err) {
		LOG_ERR("Radio link init failed (%d)", err);
		/* Non-fatal: the wired (USB) path still reports. */
	}
#endif
#if defined(CONFIG_REMAPPR_HOST_LINK)
	/* The USB (+ 2.4 GHz) gamepad sinks, now that their transports are up. */
	remappr_host_link_register_builtins();
#endif
	for (uint8_t i = 0; i < joystick_input_count(); i++) {
		raw[i] = joystick_cal(i)->centre;
		held[i] = raw[i];
	}
	seen_applied = joystick_config_applied();
	seen_generation = joystick_config_generation();
	remappr_joy_reset(&st, joystick_hat_ways());
	axes_rebuild();

	while (true) {
		struct joy_evt je;

		if (k_msgq_get(&joy_msgq, &je, LOOP_WAIT) == 0) {
			apply_event(&je);
		}
		joystick_cal_tick();
		joystick_control_poll();
		follow_settings();
		if (k_msgq_num_used_get(&joy_msgq) == 0U) {
			flush();
		}
	}

	return 0;
}

#else /* !CONFIG_REMAPPR_HID_GAMEPAD */

int main(void)
{
	LOG_INF("Remappr joystick boot");
	return 0;
}

#endif /* CONFIG_REMAPPR_HID_GAMEPAD */
