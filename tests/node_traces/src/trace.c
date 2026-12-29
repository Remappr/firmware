/*
 * The recorder (see trace.h and README.md).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <posix_board_if.h>
#include <zephyr/drivers/adc/adc_emul.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/reboot.h>

#include <dt-bindings/remappr/layout.h>
#include <remappr/behavior_table.h> /* REMAPPR_MOUSE_KEY */
#include <remappr/ble.h>
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
#include <remappr/cluster_ns.h>
#endif
#include <remappr/control.h>
#include <remappr/control_usb.h>
#include <remappr/device_config.h>
#include <remappr/hid.h>
#if defined(CONFIG_REMAPPR_HID_GAMEPAD)
#include <remappr/hid_gamepad.h>
#endif
#include <remappr/hid_mouse.h>
#include <remappr/input_layout.h>
#include <remappr/node_proto.h>
#include <remappr/safe_mode.h>
#include <remappr/usbd.h>

#include "host.h"
#include "node_run.h"
#include "trace.h"
#include "trace_internal.h"

BUILD_ASSERT(CONFIG_SYS_CLOCK_TICKS_PER_SEC == 1000000, "host.c relies on ticks of 1 us");

/* ---- the recording --------------------------------------------------------- */

static int64_t origin;   /* time 0, uptime ms */
static int64_t clock_ms; /* the script's clock, uptime ms */
static uint32_t grain = 1U;
static bool started; /* the script runs, the node has booted */
static bool by_parts;
static bool view;
static bool leds;

/* A held mouse key moves the pointer once per loop tick. Which millisecond a
 * tick falls on, and whether one more fits before the release, is the loop's
 * affair. So reports of one step are one line: the step, how often, how long. */
static struct {
	uint32_t n;
	int64_t first;
	int64_t last;
	bool fresh; /* nothing moved just before: the first report is exact */
	struct remappr_radio_mouse step;
} run = {.last = INT64_MIN / 2};
static uint8_t buttons;

static void line_at(int64_t at, const char *text, const char *mark)
{
	char line[256];

	if (!started) {
		/* Sent while the node boots. A script on one config meets a push here in
		 * some runs and not in others, so only the others keep it. */
		if (by_parts) {
			(void)snprintf(line, sizeof(line), "   boot  %s", text);
			host_line(line);
		}
		return;
	}
	at -= origin;
	if (grain > 1U) {
		at = DIV_ROUND_UP(at, grain) * grain;
	}
	(void)snprintf(line, sizeof(line), "%7lld%-2s%s", (long long)at, mark, text);
	host_line(line);
}

static void run_flush(void)
{
	const int64_t ms = run.last - run.first + 1;
	const int64_t about = (ms < 100) ? 10 : 100;
	char text[128];
	size_t n;

	if (run.n == 0U) {
		return;
	}
	n = snprintf(text, sizeof(text), "mouse %d %d wheel %d %d", run.step.dx, run.step.dy,
		     run.step.wheel, run.step.hwheel);
	if (run.n > 2U) {
		n += snprintf(&text[n], sizeof(text) - n, " every %lld ms",
			      (long long)DIV_ROUND_CLOSEST(ms - 1, run.n - 1U));
	}
	(void)snprintf(&text[n], sizeof(text) - n, ", up to %lld ms",
		       (long long)(DIV_ROUND_UP(ms, about) * about));
	run.n = 0U;
	if (run.fresh) {
		line_at(run.first, text, "");
	} else {
		line_at(run.first - (run.first - origin) % 10, text, "~");
	}
}

void trace_rec(const char *fmt, ...)
{
	char text[200];
	va_list ap;

	run_flush();
	va_start(ap, fmt);
	(void)vsnprintf(text, sizeof(text), fmt, ap);
	va_end(ap);
	line_at(k_uptime_get(), text, "");
}

/* ---- the USB keyboard, media, system control and mouse --------------------- */

static bool usb_ready = true;
static bool nkro;
static struct remappr_kbd_state kbd;

int remappr_hid_init(void)
{
	return 0;
}

bool remappr_hid_ready(void)
{
	return usb_ready;
}

bool remappr_usbd_suspended(void)
{
	return false;
}

void remappr_hid_set_key(uint8_t usage, bool pressed)
{
	remappr_kbd_set_key(&kbd, usage, pressed);
}

void remappr_hid_set_modifiers(uint8_t modifiers)
{
	kbd.modifiers = modifiers;
}

void remappr_hid_set_state(const struct remappr_kbd_state *state)
{
	kbd = *state;
}

int remappr_hid_submit(void)
{
	char keys[160] = "";
	size_t n = 0U;

	if (!usb_ready) {
		return -ENODEV;
	}
	for (unsigned int u = 0U; u <= REMAPPR_KBD_USAGE_MAX && n < sizeof(keys) - 8U; u++) {
		if ((kbd.bitmap[u / 8U] & BIT(u % 8U)) == 0U) {
			continue;
		}
		if (u >= 0x04U && u <= 0x1dU) {
			n += snprintf(&keys[n], sizeof(keys) - n, " %c", 'a' + u - 0x04U);
		} else if (u >= 0x1eU && u <= 0x27U) {
			n += snprintf(&keys[n], sizeof(keys) - n, " %u", (u - 0x1dU) % 10U);
		} else {
			n += snprintf(&keys[n], sizeof(keys) - n, " x%02x", u);
		}
	}
	trace_rec("keys mods %02x%s%s", kbd.modifiers, (keys[0] != '\0') ? " :" : "", keys);
	return 0;
}

void remappr_hid_set_nkro(bool enabled)
{
	nkro = enabled;
	trace_rec("nkro %d", enabled);
}

bool remappr_hid_nkro_enabled(void)
{
	return nkro;
}

int remappr_hid_consumer(uint16_t usage)
{
	trace_rec("media %03x", usage);
	return 0;
}

int remappr_hid_sysctrl(uint16_t usage)
{
	trace_rec("system control %02x", usage);
	return 0;
}

bool remappr_hid_mouse_ready(void)
{
	return usb_ready;
}

int remappr_hid_mouse_submit(const struct remappr_radio_mouse *m)
{
	const int64_t now = k_uptime_get();

	if (!usb_ready) {
		return -ENODEV;
	}
	if (m->buttons != buttons) {
		buttons = m->buttons;
		trace_rec("mouse buttons %02x", buttons);
		if (m->dx == 0 && m->dy == 0 && m->wheel == 0 && m->hwheel == 0) {
			return 0;
		}
	}
	if (run.n != 0U && (m->dx != run.step.dx || m->dy != run.step.dy ||
			    m->wheel != run.step.wheel || m->hwheel != run.step.hwheel)) {
		run_flush();
	}
	if (run.n++ == 0U) {
		run.fresh = now - run.last > 10;
		run.first = now;
		run.step = *m;
	}
	run.last = now;
	return 0;
}

#if defined(CONFIG_REMAPPR_HID_GAMEPAD)
bool remappr_hid_gamepad_ready(void)
{
	return usb_ready;
}

int remappr_hid_gamepad_submit(const uint8_t r[REMAPPR_JOY_REPORT_LEN])
{
	if (!usb_ready) {
		return -EAGAIN;
	}
	trace_rec("gamepad buttons %x hat %u axes %d %d %d", sys_get_le32(r), r[4],
	    (int16_t)sys_get_le16(&r[5]), (int16_t)sys_get_le16(&r[7]),
	    (int16_t)sys_get_le16(&r[9]));
	return 0;
}

#if defined(CONFIG_REMAPPR_NODE_JOYSTICK)
void stick(uint8_t x, uint8_t y)
{
	const struct device *const adc = DEVICE_DT_GET(DT_NODELABEL(adc_stick));

	trace_rec("> stick at %u %% %u %%", x, y);
	(void)adc_emul_const_value_set(adc, 0, 33U * x);
	(void)adc_emul_const_value_set(adc, 1, 33U * y);
}

/* At rest from power-on. */
static int stick_rest(void)
{
	const struct device *const adc = DEVICE_DT_GET(DT_NODELABEL(adc_stick));

	(void)adc_emul_const_value_set(adc, 0, 1650);
	return adc_emul_const_value_set(adc, 1, 1650);
}

SYS_INIT(stick_rest, POST_KERNEL, 99);
#endif
#endif

/* ---- the USB control interface (requests and replies: node_run.c) ---------- */

void remappr_control_usb_set_identity(remappr_control_usb_identity_fn fn)
{
	ARG_UNUSED(fn);
}

int remappr_control_usb_send_event(uint8_t event_id, const uint8_t *payload, size_t len)
{
	struct remappr_input_event ev;

	if (view && event_id == REMAPPR_CONTROL_USB_EVT_INPUT && len >= REMAPPR_INPUT_EVENT_LEN &&
	    remappr_input_event_decode(payload, &ev) == REMAPPR_NP_OK) {
		trace_rec("view kind %u input %u %s", ev.kind, ev.input_id, ev.pressed ? "down" : "up");
	}
	return 0;
}

int remappr_control_usb_send_frame(const uint8_t *frame, size_t len)
{
	ARG_UNUSED(frame);
	trace_rec("control event, %u bytes", (unsigned int)len);
	return 0;
}

/* ---- BLE: no host is connected, so only the host choice shows -------------- */

int remappr_ble_init(void)
{
	return 0;
}

bool remappr_ble_ready(void)
{
	return false;
}

void remappr_ble_set_key(uint8_t usage, bool pressed)
{
	ARG_UNUSED(usage);
	ARG_UNUSED(pressed);
}

void remappr_ble_set_modifiers(uint8_t modifiers)
{
	ARG_UNUSED(modifiers);
}

void remappr_ble_set_state(const struct remappr_kbd_state *state)
{
	ARG_UNUSED(state);
}

int remappr_ble_submit(void)
{
	return 0;
}

struct remappr_profile_mgr *remappr_ble_profiles(void)
{
	return NULL;
}

void remappr_ble_apply_action(void *user, uint32_t action)
{
	ARG_UNUSED(user);
	ARG_UNUSED(action);
}

int remappr_ble_select_profile(uint8_t idx)
{
	trace_rec("ble host %u", idx);
	return 0;
}

int remappr_ble_next_profile(void)
{
	trace_rec("ble next host");
	return 0;
}

int remappr_ble_prev_profile(void)
{
	trace_rec("ble previous host");
	return 0;
}

int remappr_ble_clear_profile(uint8_t idx)
{
	trace_rec("ble clear host %u", idx);
	return 0;
}

void remappr_ble_set_host_fast(bool fast)
{
	ARG_UNUSED(fast);
}

/* ---- the LED strip and the haptic motor ------------------------------------ */

#define LEDS DT_PROP(DT_NODELABEL(count_strip), chain_length)

static struct led_rgb shown[LEDS];

static void leds_rec(void)
{
	char text[LEDS * 8 + 1];

	for (size_t i = 0U; i < LEDS; i++) {
		(void)snprintf(&text[i * 7U], 8, " %02x%02x%02x", shown[i].r, shown[i].g,
			       shown[i].b);
	}
	trace_rec("leds%s", text);
}

static int strip_update(const struct device *dev, struct led_rgb *px, size_t n)
{
	bool changed = false;

	ARG_UNUSED(dev);
	for (size_t i = 0U; i < MIN(n, LEDS); i++) {
		changed |= shown[i].r != px[i].r || shown[i].g != px[i].g || shown[i].b != px[i].b;
		shown[i] = px[i];
	}
	if (changed && leds) {
		leds_rec();
	}
	return 0;
}

static size_t strip_length(const struct device *dev)
{
	ARG_UNUSED(dev);
	return LEDS;
}

static DEVICE_API(led_strip, strip_api) = {
	.update_rgb = strip_update,
	.length = strip_length,
};

DEVICE_DT_DEFINE(DT_NODELABEL(count_strip), NULL, NULL, NULL, NULL, POST_KERNEL,
		 CONFIG_KERNEL_INIT_PRIORITY_DEVICE, &strip_api);

static int motor_set(const struct device *dev, uint32_t channel, uint32_t period, uint32_t pulse,
		     pwm_flags_t flags)
{
	static bool on;

	ARG_UNUSED(dev);
	ARG_UNUSED(channel);
	ARG_UNUSED(period);
	ARG_UNUSED(flags);
	if ((pulse != 0U) != on) {
		on = !on;
		trace_rec("motor %s", on ? "on" : "off");
	}
	return 0;
}

static int motor_rate(const struct device *dev, uint32_t channel, uint64_t *cycles)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(channel);
	*cycles = NSEC_PER_SEC;
	return 0;
}

static DEVICE_API(pwm, motor_api) = {
	.set_cycles = motor_set,
	.get_cycles_per_sec = motor_rate,
};

DEVICE_DT_DEFINE(DT_NODELABEL(test_pwm), NULL, NULL, NULL, NULL, POST_KERNEL,
		 CONFIG_KERNEL_INIT_PRIORITY_DEVICE, &motor_api);

/* ---- steps ----------------------------------------------------------------- */

/* The device resets: this power-on ends here. */
void sys_arch_reboot(int type)
{
	ARG_UNUSED(type);
	trace_rec("reboot");
	posix_exit(0);
}

static void until(int64_t at)
{
	clock_ms = at;
	k_sleep(K_TIMEOUT_ABS_MS(at));
}

/* Each step is at its own part of a millisecond, 50 us apart: an input never
 * meets a deadline that an earlier input started, so which goes first is not
 * left to the loop. The recording shows the millisecond. */
void wait(uint32_t ms)
{
	static unsigned int phase;

	if (ms == 0U) {
		return;
	}
	clock_ms += ms;
	phase = (phase + 1U) % 19U;
	k_sleep(K_TIMEOUT_ABS_US(clock_ms * 1000 + phase * 50U));
}

void trace_settle(void)
{
	until(DIV_ROUND_UP(k_uptime_get() + 500, 1000) * 1000);
}

static void start(void)
{
	trace_settle();
	origin = clock_ms;
	started = true;
}

void boot(void)
{
	node_boot_for(GOOD_MS);
	start();
}

void boot_recovery(void)
{
	(void)remappr_safe_mode_force_recovery(remappr_safe_mode_retained_backend());
	boot();
}

static const struct bb *build(void (*config)(struct bb *b))
{
	static struct bb b;
	static uint32_t version;

	if (version == 0U) { /* above any that an earlier power-on stored */
		version = 1U + 100U * atoi(host_env("TRACE_PART"));
	}
	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_PERSONALITY, 1);
	bb_put8(&b, REMAPPR_PERSONALITY_KEYBOARD_NODE);
	if (IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)) {
		bb_put8(&b, 0U); /* no role */
		bb_put8(&b, REMAPPR_FWD_MODE_PHYSICAL);
	}
	bb_table_end(&b);
	config(&b);
	node_blob_end(&b, ++version);
	return &b;
}

static void push_quiet(void (*config)(struct bb *b), uint8_t *status)
{
	*status = node_push(build(config));
}

void store(void (*config)(struct bb *b))
{
	node_store(build(config), REMAPPR_PERSONALITY_KEYBOARD_NODE);
}

void push(void (*config)(struct bb *b))
{
	uint8_t status;

	trace_rec("> push a config");
	push_quiet(config, &status);
	trace_settle();
	trace_rec("> config answered %u", status);
}

static void ask(const char *what, uint8_t cmd, uint8_t arg)
{
	trace_rec("> set %s %u", what, arg);
	(void)node_control(cmd, &arg, 1U);
	until(k_uptime_get() + 1);
}

void set_layer(uint8_t layer)
{
	ask("base layer", REMAPPR_CMD_SET_BASE_LAYER, layer);
}

void set_unicode(uint8_t mode)
{
	ask("unicode mode", REMAPPR_CMD_SET_UNICODE_MODE, mode);
}

void set_rate(uint16_t hz)
{
	uint8_t arg[2];

	trace_rec("> set report rate %u", hz);
	sys_put_le16(hz, arg);
	(void)node_control(REMAPPR_CMD_SET_REPORT_RATE, arg, sizeof(arg));
	until(k_uptime_get() + 1);
}

/* One universal request, asked of the node's control core. @return its data. */
static const uint8_t *ask_node_with(uint8_t ns, uint8_t cmd, const uint8_t *arg, uint8_t len)
{
	static uint8_t resp[1024];
	uint8_t req[13 + 8] = {REMAPPR_CONTROL_UNIVERSAL_TAG, REMAPPR_UCH_VERSION, ns, 0, 1,
			       0, 0, 0, 0, cmd, 0, len};
	const uint8_t *const inner = &resp[1 + REMAPPR_UCH_LEN];
	size_t n;

	zassert_true(len <= 8U);
	if (len != 0U) {
		memcpy(&req[13], arg, len);
	}
	n = remappr_control_dispatch_universal(remappr_device_config_control(), req,
							    13U + len, resp, sizeof(resp));

	zassert_true(n >= 1U + REMAPPR_UCH_LEN + REMAPPR_CONTROL_RESP_HDR_LEN);
	zassert_equal(inner[2], REMAPPR_CTRL_OK);
	return &inner[REMAPPR_CONTROL_RESP_HDR_LEN];
}

static const uint8_t *ask_node(uint8_t ns, uint8_t cmd)
{
	return ask_node_with(ns, cmd, NULL, 0U);
}

#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
void set_side(uint8_t side)
{
	const uint8_t arg[3] = {0U, 0U, side}; /* this node */

	trace_rec("> set side %u", side);
	(void)ask_node_with(REMAPPR_NS_CLUSTER, REMAPPR_CLUSTER_SET_SIDE, arg, sizeof(arg));
	until(k_uptime_get() + 1);
}

void show_places(void)
{
	const uint8_t *d;
	uint8_t total = 1U;

	for (uint8_t i = 0U; i < total; i++) {
		d = ask_node_with(REMAPPR_NS_CLUSTER, REMAPPR_CLUSTER_GET_MEMBERS, &i, 1U);
		total = d[0];
		d += REMAPPR_CLUSTER_MEMBERS_HDR_LEN;
		trace_rec("%s %u side %u from %d", i == 0U ? "node" : "member",
			  i == 0U ? 0U : d[2 + 3], d[10], (int16_t)sys_get_le16(&d[21]));
	}
	d = ask_node(REMAPPR_NS_COMMON, REMAPPR_CMD_GET_CLUSTER_DIAG);
	d += REMAPPR_CONTROL_CLUSTER_DIAG_HDR_LEN + d[5] * REMAPPR_CONTROL_CLUSTER_DIAG_PEER_LEN;
	trace_rec("inputs dropped: %u of no place, %u out of range", sys_get_le32(&d[0]),
		  sys_get_le32(&d[4]));
}
#endif

void show_node(void)
{
	const uint8_t *d = ask_node(REMAPPR_NS_COMMON, REMAPPR_CMD_GET_PERSONALITY_MAP);

	trace_rec("personality %u", d[1]); /* its functions follow the stubbed interfaces */

	d = ask_node(REMAPPR_NS_INPUT, REMAPPR_INPUT_GET_INPUT_LAYOUT);
	zassert_equal(sys_get_le16(&d[2]), d[6], "more than one page");
	for (size_t i = 0U; i < d[6]; i++) {
		const uint8_t *e = &d[REMAPPR_INPUT_LAYOUT_HDR_LEN +
				      i * REMAPPR_INPUT_LAYOUT_ENTRY_LEN];

		trace_rec("input %04x class %u position %d", sys_get_le16(&e[2]), e[0],
		    (int16_t)sys_get_le16(&e[4]));
	}
}

/* The keys outside the matrix, by position. */
static const uint16_t off_matrix[] = {
	INPUT_KEY_F13,
#if defined(CONFIG_REMAPPR_NODE_MOUSE)
	INPUT_BTN_LEFT, INPUT_BTN_RIGHT, INPUT_BTN_MIDDLE, INPUT_BTN_BACK, INPUT_BTN_FORWARD,
	INPUT_BTN_SIDE, INPUT_BTN_EXTRA, INPUT_BTN_TASK, INPUT_KEY_F14,
#endif
#if defined(CONFIG_REMAPPR_NODE_JOYSTICK)
	INPUT_BTN_SOUTH, INPUT_BTN_EAST, INPUT_BTN_DPAD_UP, INPUT_BTN_DPAD_DOWN,
	INPUT_BTN_DPAD_LEFT, INPUT_BTN_DPAD_RIGHT,
#endif
};

static void key(uint16_t pos, bool pressed)
{
	const uint16_t code = (pos >= 16U) ? off_matrix[pos - 16U] : REMAPPR_KB_POS_BASE + pos;

	trace_rec("> key %u %s", pos, pressed ? "down" : "up");
	(void)input_report_key(NULL, code, pressed ? 1 : 0, true, K_FOREVER);
}

void down(uint16_t pos)
{
	key(pos, true);
}

void up(uint16_t pos)
{
	key(pos, false);
}

void tap(uint16_t pos, uint32_t ms)
{
	down(pos);
	wait(ms);
	up(pos);
	wait(ms);
}

void turn(unsigned int encoder, int steps)
{
	const struct device *const enc[] = {DEVICE_DT_GET(DT_NODELABEL(enc_a)),
					    DEVICE_DT_GET(DT_NODELABEL(enc_b))};

	trace_rec("> encoder %u turns %d", encoder, steps);
	(void)input_report_rel(enc[encoder], INPUT_REL_WHEEL, steps, true, K_FOREVER);
}

void slide(uint8_t percent)
{
	trace_rec("> slider at %u %%", percent);
	(void)adc_emul_const_value_set(DEVICE_DT_GET(DT_NODELABEL(adc_slider)), 0, 33U * percent);
}

void motion(int dx, int dy)
{
	trace_rec("> motion %d %d", dx, dy);
	(void)input_report_rel(NULL, INPUT_REL_X, dx, false, K_FOREVER);
	(void)input_report_rel(NULL, INPUT_REL_Y, dy, true, K_FOREVER);
}

#if defined(CONFIG_REMAPPR_NODE_BUS)
void member_key(unsigned int member, uint8_t usage, bool pressed)
{
	trace_rec("> member %u key %02x %s", member, usage, pressed ? "down" : "up");
	member_sends(member, REMAPPR_INPUT_KEY, usage, pressed, 0U);
}

void member_media(unsigned int member, uint16_t usage)
{
	trace_rec("> member %u media %03x", member, usage);
	member_sends(member, REMAPPR_INPUT_CONSUMER, usage, usage != 0U, 0U);
}

void member_system(unsigned int member, uint16_t usage)
{
	trace_rec("> member %u system control %02x", member, usage);
	member_sends(member, REMAPPR_INPUT_SYSCTRL, usage, usage != 0U, 0U);
}

void member_pointer(unsigned int member, uint8_t op, uint8_t code, bool pressed)
{
	trace_rec("> member %u pointer op %u code %u %s", member, op, code,
		  pressed ? "down" : "up");
	member_sends(member, REMAPPR_INPUT_POINTER, (uint16_t)((op << 8) | code), pressed, 0U);
}

void member_button(uint8_t button, bool pressed)
{
	trace_rec("> member button %u %s", button, pressed ? "down" : "up");
	member_sends(0U, REMAPPR_INPUT_POINTER, (uint16_t)((REMAPPR_MOUSE_KEY << 8) | button),
		     pressed, 0U);
}

static void member_pair(uint8_t kind, int32_t hi, int32_t lo)
{
	struct remappr_input_event ev;

	zassert_ok(remappr_input_pair_pack(kind, &hi, &lo, &ev));
	member_sends(0U, kind, ev.input_id, false, 0U);
}

void member_motion(int8_t dx, int8_t dy)
{
	trace_rec("> member motion %d %d", dx, dy);
	member_pair(REMAPPR_INPUT_MOTION, dx, dy);
}

void member_scroll(int8_t wheel, int8_t hwheel)
{
	trace_rec("> member scroll %d %d", wheel, hwheel);
	member_pair(REMAPPR_INPUT_SCROLL, wheel, hwheel);
}

#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
void member_late(unsigned int member, uint16_t pos, bool pressed, uint32_t age_ms)
{
	trace_rec("> member %u position %u %s, %u ms ago", member, pos, pressed ? "down" : "up",
		  age_ms);
	member_sends(member, REMAPPR_INPUT_KEY, pos, pressed, age_ms);
}

void member_position(unsigned int member, uint16_t pos, bool pressed)
{
	trace_rec("> member %u position %u %s", member, pos, pressed ? "down" : "up");
	member_sends(member, REMAPPR_INPUT_KEY, pos, pressed, 0U);
}

void member_turns(unsigned int member, uint8_t encoder, bool clockwise)
{
	trace_rec("> member %u encoder %u turns %d", member, encoder, clockwise ? 1 : -1);
	member_sends(member, REMAPPR_INPUT_ENCODER, encoder, clockwise, 0U);
}

void member_slides(unsigned int member, uint8_t slider, uint8_t to)
{
	trace_rec("> member %u slider %u at %u", member, slider, to);
	member_sends(member, REMAPPR_INPUT_SLIDER, (uint16_t)((to << 8) | slider), false, 0U);
}
#endif

void boot_with_members(unsigned int count)
{
	node_boot_for(GOOD_MS);
	for (unsigned int i = 0U; i < count; i++) {
		member_join_quietly(i);
	}
	start();
}
#endif

void host_ready(bool ready)
{
	trace_rec("> host %s", ready ? "back" : "gone");
	usb_ready = ready;
}

void show_view(void)
{
	view = true;
}

void show_leds(void)
{
	leds = true;
	leds_rec();
}

void show_rail(void)
{
	const struct gpio_dt_spec rail = GPIO_DT_SPEC_GET(DT_NODELABEL(ext_power), gpios);

	trace_rec("rail %d", gpio_emul_output_get(rail.port, rail.pin));
}

void coarse_time(uint32_t ms, const char *why)
{
	trace_rec("# times from here round up to %u ms: %s", ms, why);
	grain = ms;
}

void note(const char *text)
{
	trace_rec("# %s", text);
}

/* ---- one power-on, in its own process -------------------------------------- */

static void power_on(const struct trace *t, int part)
{
	const bool stored = atoi(host_env("TRACE_STORED")) != 0;

	host_open(host_env("TRACE_OUT"));
	by_parts = (t->config == NULL);
	if (t->num_parts > 1) {
		char text[32];

		(void)snprintf(text, sizeof(text), "== power-on %d ==", part + 1);
		host_line(text);
	}
	if (t->config != NULL) {
		uint8_t status = REMAPPR_CTRL_OK;

		node_boot_for(GOOD_MS);
		if (!stored) {
			push_quiet(t->config, &status);
		}
		zassert_equal(status, REMAPPR_CTRL_OK, "the config is refused: %u", status);
		start();
		show_leds();
	}
	t->parts[part]();
	wait(1000); /* what is still due */
	trace_rec("end");
	posix_exit(0);
}

/* ---- the comparison --------------------------------------------------------- */

static void record(const struct trace *t, const char *path, bool stored)
{
	host_remove(path);
	for (int part = 0; part < t->num_parts; part++) {
		zassert_ok(host_power_on(t->name, path, part, stored), "see %s.log", path);
	}
}

void trace_play(const struct trace *t)
{
	char first[96];
	char again[96];
	char golden[512];

	if (host_env("TRACE_OUT") != NULL) {
		power_on(t, atoi(host_env("TRACE_PART")));
	}
	(void)snprintf(first, sizeof(first), "%s.txt", t->name);
	(void)snprintf(again, sizeof(again), "%s.again.txt", t->name);
	(void)snprintf(golden, sizeof(golden), "%s/%s.txt", TRACE_GOLDEN_DIR, t->name);

	record(t, first, false);
	record(t, again, false);
	zassert_true(host_same(first, again), "two runs of one script differ");
	if (t->config != NULL) {
		/* The flash of the second run: a first boot on a stored config. */
		record(t, again, true);
		zassert_true(host_same(first, again), "a boot on the stored config differs");
	}
	if (host_env("TRACES_UPDATE") != NULL) {
		zassert_ok(host_copy(first, golden));
	}
	zassert_true(host_same(golden, first), "not what the golden file says");
}

ZTEST_SUITE(node_traces, NULL, NULL, NULL, NULL, NULL);
ZTEST_SUITE(node_positions, NULL, NULL, NULL, NULL, NULL); /* test_positions.c */
