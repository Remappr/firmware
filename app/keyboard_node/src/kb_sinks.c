/*
 * Remappr keyboard_node — behavior action sinks + output fan-out.
 *
 * Split from main.c (see kb_internal.h). The engine is platform-pure: non-HID
 * behaviors (system / output / lighting-effect / unicode / consumer / sysctrl /
 * ...) report through callbacks and this file maps each onto a real op, and the
 * settled keyboard state fans out to every compiled transport (USB HID / BLE
 * HOGP / 2.4 GHz radio) in engine_report(). engine_register_sinks() wires them to
 * the engine; under CONFIG_REMAPPR_PERSONALITY_ADAPTER the resolver routes the
 * same handlers through adapter_route() instead. The switched ext-power rail and
 * the runtime debug-log toggle (both driven by the §5.2-I system verbs) live here
 * too. The per-key RGB *map* path is kb_rgb.c; this owns the effect sink.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/drivers/gpio.h>

#include "kb_internal.h"

#if defined(CONFIG_REMAPPR_HID) && defined(CONFIG_REMAPPR_BEHAVIOR)

#include <remappr/behavior.h>
#include <remappr/hid.h>
#if defined(CONFIG_REMAPPR_BLE)
#include <remappr/ble.h>
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
#include <remappr/personality_adapter.h>
#endif
#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
#include <remappr/config_store.h>
#endif

LOG_MODULE_DECLARE(remappr_node, LOG_LEVEL_INF);

/* ---- §44.3 behavior action sinks ----------------------------------------
 *
 * The engine is platform-pure: non-HID behaviors (system / output / lighting)
 * report through callbacks and the app maps them onto real ops. Each sink is
 * compiled only where its transport exists; until registered the behavior is a
 * no-op (engine contract). Mouse is intentionally NOT wired here — keyboard_node
 * carries no mouse HID interface on any board; that needs a composite USB
 * descriptor + per-board hid_mouse node + an app motion-repeat timer (follow-up).
 */

#include <zephyr/sys/reboot.h>
#include <zephyr/logging/log_ctrl.h> /* runtime log level for the &debug verb */
#if defined(CONFIG_POWEROFF)
#include <zephyr/sys/poweroff.h>
#endif
#if defined(CONFIG_RETENTION_BOOT_MODE)
#include <zephyr/retention/bootmode.h>
#endif

/* §5.2-I &extpower: toggle a board-declared peripheral-power rail. The GPIO is
 * config-driven — a devicetree node labelled `ext_power` with a `gpios` phandle,
 * per the universal-config mandate (no hardcoded pins). Boards with no switched
 * rail omit the node and the verb is a logged no-op. */
#if DT_NODE_EXISTS(DT_NODELABEL(ext_power)) &&                                  \
	DT_NODE_HAS_PROP(DT_NODELABEL(ext_power), gpios)
#define KB_HAVE_EXT_POWER 1
static const struct gpio_dt_spec kb_ext_power =
	GPIO_DT_SPEC_GET(DT_NODELABEL(ext_power), gpios);
static bool kb_ext_power_on;
#endif

/* Configure the peripheral-power rail as an output driven ON, so peripherals
 * power up at boot. No-op where the board declares no rail. */
void extpower_init(void)
{
#if defined(KB_HAVE_EXT_POWER)
	if (!gpio_is_ready_dt(&kb_ext_power)) {
		LOG_WRN("ext-power GPIO not ready");
		return;
	}
	if (gpio_pin_configure_dt(&kb_ext_power, GPIO_OUTPUT_ACTIVE) == 0) {
		kb_ext_power_on = true;
	}
#endif
}

/* §5.2-I &debug: flip verbose logging at runtime. The level change needs
 * CONFIG_LOG_RUNTIME_FILTERING (off by default to save RAM); the flag is tracked
 * regardless so a build that opts in — or future tooling — can read it. */
static atomic_t kb_debug_on;

static void engine_debug_toggle(void)
{
	bool on = atomic_get(&kb_debug_on) == 0;

	atomic_set(&kb_debug_on, on ? 1 : 0);
#if defined(CONFIG_LOG_RUNTIME_FILTERING)
	uint32_t n = log_src_cnt_get(Z_LOG_LOCAL_DOMAIN_ID);

	for (uint32_t i = 0; i < n; i++) {
		(void)log_filter_set(NULL, Z_LOG_LOCAL_DOMAIN_ID, (int16_t)i,
				     on ? LOG_LEVEL_DBG : LOG_LEVEL_INF);
	}
#endif
	LOG_INF("Debug logging %s", on ? "on" : "off");
}

/* REMAPPR_BH_SYSTEM: reset / bootloader / soft-off. */
static void engine_system_action(void *user, enum remappr_system_action action)
{
	ARG_UNUSED(user);

	switch (action) {
	case REMAPPR_SYS_RESET:
		LOG_INF("System behavior: reset");
		sys_reboot(SYS_REBOOT_COLD);
		break;
	case REMAPPR_SYS_BOOTLOADER:
		LOG_INF("System behavior: bootloader");
#if defined(CONFIG_RETENTION_BOOT_MODE)
		(void)bootmode_set(BOOT_MODE_TYPE_BOOTLOADER);
#endif
		sys_reboot(SYS_REBOOT_COLD);
		break;
	case REMAPPR_SYS_SOFT_OFF:
		LOG_INF("System behavior: soft-off");
#if defined(CONFIG_POWEROFF)
		sys_poweroff(); /* does not return */
#else
		LOG_WRN("soft-off: CONFIG_POWEROFF disabled — ignoring");
#endif
		break;
	/* §5.2-I device verbs — dispatched here; the platform op is board-specific
	 * and wired incrementally (the behavior + callback path is complete). */
	case REMAPPR_SYS_EXT_POWER_TOGGLE:
#if defined(KB_HAVE_EXT_POWER)
		kb_ext_power_on = !kb_ext_power_on;
		(void)gpio_pin_set_dt(&kb_ext_power, kb_ext_power_on ? 1 : 0);
		LOG_INF("System behavior: ext-power -> %s",
			kb_ext_power_on ? "on" : "off");
#else
		LOG_INF("System behavior: ext-power toggle — no ext_power rail "
			"in devicetree; no-op");
#endif
		break;
	case REMAPPR_SYS_EXT_POWER_ON:
	case REMAPPR_SYS_EXT_POWER_OFF:
		/* Absolute on/off — like the toggle above but the target state is
		 * fixed by the action, not the previous rail state. */
#if defined(KB_HAVE_EXT_POWER)
		kb_ext_power_on = (action == REMAPPR_SYS_EXT_POWER_ON);
		(void)gpio_pin_set_dt(&kb_ext_power, kb_ext_power_on ? 1 : 0);
		LOG_INF("System behavior: ext-power -> %s (absolute)",
			kb_ext_power_on ? "on" : "off");
#else
		LOG_INF("System behavior: ext-power on/off — no ext_power rail "
			"in devicetree; no-op");
#endif
		break;
	case REMAPPR_SYS_CLEAR_STORAGE: {
#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
		int rc = remappr_config_store_wipe(&cfg_store);

		LOG_INF("System behavior: clear storage (%s; built-in defaults "
			"apply on next boot)",
			rc == REMAPPR_STORE_OK ? "ok" : "io-error");
#else
		LOG_INF("System behavior: clear storage — no persistent store; "
			"no-op");
#endif
		break;
	}
	case REMAPPR_SYS_DEBUG_TOGGLE:
		engine_debug_toggle();
		break;
	case REMAPPR_SYS_NKRO_TOGGLE:
		remappr_hid_set_nkro(!remappr_hid_nkro_enabled());
		break;
	case REMAPPR_SYS_SWAP_KEYS:
		/* Runtime key-position swaps need an app-provided swap table in
		 * the config blob (not yet emitted by the compiler); surfaced,
		 * not silently dropped. */
		LOG_INF("System behavior: swap keys — no swap table in config; "
			"no-op");
		break;
	case REMAPPR_SYS_UNPAIR:
		/* &unpair (P1): forget the bonded dongle and re-arm for a fresh
		 * pair, so the node can move to a replacement dongle with no
		 * debugger. On a split tier the glue relays it to the radio
		 * coprocessor over SPI; a wired-only node has no radio link. */
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
		LOG_INF("System behavior: unpair — forgetting dongle, re-pairing");
		(void)remappr_radio_unpair();
#else
		LOG_INF("System behavior: unpair — no radio link; no-op");
#endif
		break;
	default:
		break;
	}
}

#if defined(CONFIG_REMAPPR_BLE)
/* REMAPPR_BH_OUTPUT: host/transport select. The keyboard report fans to every
 * compiled transport in engine_report(), so USB/BLE muxing is mostly a host-
 * pick on the BLE side; the BT_* verbs drive the profile-slot manager. */
static void engine_output_action(void *user, enum remappr_output_action action,
				 uint8_t profile)
{
	ARG_UNUSED(user);

	switch (action) {
	case REMAPPR_OUT_BLE:
		if (profile != REMAPPR_OUTPUT_NO_PROFILE) {
			(void)remappr_ble_select_profile(profile);
		}
		break;
	case REMAPPR_OUT_BT_NEXT:
		(void)remappr_ble_next_profile();
		break;
	case REMAPPR_OUT_BT_PREV:
		(void)remappr_ble_prev_profile();
		break;
	case REMAPPR_OUT_BT_CLEAR:
		(void)remappr_ble_clear_profile(
			profile == REMAPPR_OUTPUT_NO_PROFILE ? 0U : profile);
		break;
	case REMAPPR_OUT_USB:
	case REMAPPR_OUT_TOGGLE:
	case REMAPPR_OUT_NONE:
	case REMAPPR_OUT_BT_DISCONNECT:
	default:
		/* No explicit USB/BLE output mux yet (both fan in engine_report);
		 * no host-disconnect API exposed. Surfaced, not silently dropped. */
		LOG_INF("Output behavior %d (profile %u): unhandled — no-op",
			(int)action, profile);
		break;
	}
}
#endif /* CONFIG_REMAPPR_BLE */

#if defined(CONFIG_REMAPPR_RGB_LED)
#include <remappr/rgb_led.h>

/* Step size for the relative lighting verbs (hue/sat/val/speed nudges). */
#define RGB_STEP 16U

static uint8_t rgb_add_sat(uint8_t v, uint8_t step)
{
	return (v > (uint8_t)(255U - step)) ? 255U : (uint8_t)(v + step);
}

static uint8_t rgb_sub_sat(uint8_t v, uint8_t step)
{
	return (v < step) ? 0U : (uint8_t)(v - step);
}

/* REMAPPR_BH_LIGHTING: drive the §7 RGB effect state. A per-key static map (when
 * present) takes render priority over effects, so effect verbs may not be
 * visible on a per-key-mapped node — the verb still latches. `target` is logged
 * but not yet honored (single strip). */
static void engine_lighting_action(void *user,
				   const struct remappr_lighting_event *ev)
{
	struct remappr_rgb_sync s;

	ARG_UNUSED(user);

	if (!remappr_rgb_led_current(&s)) {
		s = (struct remappr_rgb_sync){ .effect = REMAPPR_RGB_SOLID,
					       .hue = 0U, .sat = 255U,
					       .val = 128U, .speed = 2U };
	}

	switch (ev->action) {
	case REMAPPR_LIGHT_OFF:
		s.effect = REMAPPR_RGB_OFF;
		break;
	case REMAPPR_LIGHT_ON:
		if (s.effect == REMAPPR_RGB_OFF) {
			s.effect = REMAPPR_RGB_SOLID;
		}
		break;
	case REMAPPR_LIGHT_TOGGLE:
		s.effect = (s.effect == REMAPPR_RGB_OFF) ? REMAPPR_RGB_SOLID
							 : REMAPPR_RGB_OFF;
		break;
	case REMAPPR_LIGHT_BRI_UP:
		s.val = rgb_add_sat(s.val, RGB_STEP);
		break;
	case REMAPPR_LIGHT_BRI_DOWN:
		s.val = rgb_sub_sat(s.val, RGB_STEP);
		break;
	case REMAPPR_LIGHT_HUE_UP:
		s.hue = (uint8_t)(s.hue + RGB_STEP); /* hue wraps the circle */
		break;
	case REMAPPR_LIGHT_HUE_DOWN:
		s.hue = (uint8_t)(s.hue - RGB_STEP);
		break;
	case REMAPPR_LIGHT_SAT_UP:
		s.sat = rgb_add_sat(s.sat, RGB_STEP);
		break;
	case REMAPPR_LIGHT_SAT_DOWN:
		s.sat = rgb_sub_sat(s.sat, RGB_STEP);
		break;
	case REMAPPR_LIGHT_SPEED_UP:
		s.speed = rgb_add_sat(s.speed, RGB_STEP);
		break;
	case REMAPPR_LIGHT_SPEED_DOWN:
		s.speed = rgb_sub_sat(s.speed, RGB_STEP);
		break;
	case REMAPPR_LIGHT_EFFECT_NEXT:
		s.effect = (uint8_t)((s.effect + 1U) % REMAPPR_RGB_EFFECT_COUNT);
		break;
	case REMAPPR_LIGHT_EFFECT_PREV:
		s.effect = (s.effect == 0U)
				   ? (uint8_t)(REMAPPR_RGB_EFFECT_COUNT - 1U)
				   : (uint8_t)(s.effect - 1U);
		break;
	case REMAPPR_LIGHT_CYCLE:
		s.effect = REMAPPR_RGB_CYCLE;
		break;
	case REMAPPR_LIGHT_COLOR:
		/* canonical hue 0..360, sat/val 0..100 -> 0..255 */
		s.effect = REMAPPR_RGB_SOLID;
		s.hue = (uint8_t)(((uint32_t)ev->hue * 255U) / 360U);
		s.sat = (uint8_t)(((uint32_t)ev->sat * 255U) / 100U);
		s.val = (uint8_t)(((uint32_t)ev->val * 255U) / 100U);
		break;
	case REMAPPR_LIGHT_SET:
		s.val = (uint8_t)(((uint32_t)ev->val * 255U) / 100U);
		break;
	default:
		break;
	}

	if (ev->target != REMAPPR_LIGHT_UNDERGLOW) {
		LOG_DBG("Lighting target %u not yet routed (single strip)",
			ev->target);
	}

	LOG_INF("Lighting sink: action=%u -> effect=%u hue=%u sat=%u val=%u",
		ev->action, s.effect, s.hue, s.sat, s.val);

	(void)remappr_rgb_led_set(&s);
}
#endif /* CONFIG_REMAPPR_RGB_LED */

#if !defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
/* Register the §44.3 action sinks against the engine. Call after engine init.
 * The §F personality adapter replaces this (it registers the same engine
 * callbacks through the action resolver), so it is compiled out when the adapter
 * owns the discrete sinks — avoiding an unused-function warning. */
/* REMAPPR_BH_UNICODE: emit a codepoint per the host's Unicode input method. The
 * per-OS sequence is wired incrementally; the behavior + callback are complete. */
static void engine_unicode_action(void *user, uint32_t codepoint)
{
	ARG_UNUSED(user);
	LOG_INF("Unicode behavior: U+%04X (TODO: host input-method sequence)",
		(unsigned int)codepoint);
}

/* REMAPPR_BH_AUTOCORRECT: the on-device corrector toggled on/off (the corrector
 * module itself is a separate feature). */
static void engine_autocorrect_action(void *user, bool enabled)
{
	ARG_UNUSED(user);
	LOG_INF("Autocorrect behavior: %s", enabled ? "on" : "off");
}

/* REMAPPR_BH_PERIPHERAL (§5.2-J): forward to the device driver. Most peripherals
 * are HW-gated / app-side; this logs the dispatch so the path is observable. */
static void engine_peripheral_action(void *user, enum remappr_peripheral_kind kind,
				     uint16_t code)
{
	ARG_UNUSED(user);
	LOG_INF("Peripheral behavior: kind=%u code=%u (TODO: drive the device)",
		(unsigned int)kind, (unsigned int)code);
}

/* REMAPPR_BH_CONSUMER: forward the Consumer-page usage (0 on release) to the USB
 * consumer-control interface. Returns -ENODEV on a board with no such interface,
 * where the media key is simply a no-op. */
static void engine_consumer_action(void *user, uint16_t usage)
{
	ARG_UNUSED(user);
	(void)remappr_hid_consumer(usage);
}

/* REMAPPR_BH_SYS_CTRL: forward the GD System Control usage (0 on release) to the
 * USB system-control interface. Returns -ENODEV on a board with no such
 * interface, where the power/sleep/wake key is simply a no-op. */
static void engine_sysctrl_action(void *user, uint16_t usage)
{
	ARG_UNUSED(user);
	(void)remappr_hid_sysctrl(usage);
}

void engine_register_sinks(void)
{
	remappr_engine_set_system_cb(&engine, engine_system_action, NULL);
	remappr_engine_set_unicode_cb(&engine, engine_unicode_action, NULL);
	remappr_engine_set_autocorrect_cb(&engine, engine_autocorrect_action, NULL);
	remappr_engine_set_peripheral_cb(&engine, engine_peripheral_action, NULL);
	remappr_engine_set_consumer_cb(&engine, engine_consumer_action, NULL);
	remappr_engine_set_sysctrl_cb(&engine, engine_sysctrl_action, NULL);
#if defined(CONFIG_REMAPPR_BLE)
	remappr_engine_set_output_cb(&engine, engine_output_action, NULL);
#endif
#if defined(CONFIG_REMAPPR_RGB_LED)
	remappr_engine_set_lighting_cb(&engine, engine_lighting_action, NULL);
#endif
}
#endif /* !CONFIG_REMAPPR_PERSONALITY_ADAPTER */

/*
 * Host-link arbitration: exactly ONE transport carries the keyboard report,
 * picked by priority — USB, then the 2.4 GHz dongle, then BLE. A node plugged
 * into a host by USB while still paired to a dongle would otherwise type twice
 * on that host (once per path). Presence predicates: remappr_hid_ready() =
 * USB configured AND bus not suspended (a cable pull on a controller with no
 * VBUS sensing only reads as suspend), remappr_radio_ready() = dongle session
 * live,
 * remappr_ble_ready() = HOGP peer subscribed.
 */
/* Local host-link routing is compiled out on a satellite: it has no local host
 * — engine_report forwards its resolved report upstream instead (see the top of
 * engine_report). Guarding the picker/releaser here keeps -Werror=unused-function
 * happy on that build. */
#if !defined(CONFIG_REMAPPR_NODE_BUS) || defined(CONFIG_REMAPPR_NODE_BUS_MAIN)
enum kb_host_link {
	KB_LINK_NONE,
	KB_LINK_USB,
	KB_LINK_RADIO,
	KB_LINK_BLE,
};

static enum kb_host_link kb_host_link_pick(void)
{
	if (remappr_hid_ready()) {
		return KB_LINK_USB;
	}
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	if (remappr_radio_ready()) {
		return KB_LINK_RADIO;
	}
#endif
#if defined(CONFIG_REMAPPR_BLE)
	if (remappr_ble_ready()) {
		return KB_LINK_BLE;
	}
#endif
	return KB_LINK_NONE;
}

/* Release every key on the transport we are leaving so a switch cannot strand
 * a held key there (the radio module also keeps its last state across a link
 * drop and replays it at link-up — scrub it too). */
static void kb_host_link_release(enum kb_host_link link)
{
	switch (link) {
	case KB_LINK_USB:
		remappr_hid_set_modifiers(0);
		for (uint8_t usage = 1; usage <= REMAPPR_HID_USAGE_MAX; usage++) {
			remappr_hid_set_key(usage, false);
		}
		(void)remappr_hid_submit();
		break;
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	case KB_LINK_RADIO:
		remappr_radio_set_modifiers(0);
		for (uint8_t usage = 1; usage <= REMAPPR_HID_USAGE_MAX; usage++) {
			remappr_radio_set_key(usage, false);
		}
		(void)remappr_radio_submit();
		break;
#endif
#if defined(CONFIG_REMAPPR_BLE)
	case KB_LINK_BLE:
		remappr_ble_set_modifiers(0);
		for (uint8_t usage = 1; usage <= REMAPPR_HID_USAGE_MAX; usage++) {
			remappr_ble_set_key(usage, false);
		}
		(void)remappr_ble_submit();
		break;
#endif
	default:
		break;
	}
}

/* Route a Consumer-page usage (0 = release) out the ONE active host link, so a
 * media key follows the same USB -> 2.4 GHz -> BLE arbitration as the keyboard
 * report instead of a hardwired USB submit. Drives both this node's own consumer
 * keys (adapter_route) and a satellite's forwarded ones (kb_master_apply_remote_
 * consumer). BLE has no consumer transport yet, so it is a no-op there. Defined
 * only for its callers (the §F adapter or a node-bus master) so a plain
 * direct-sink build does not trip -Werror=unused-function. */
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER) || \
	defined(CONFIG_REMAPPR_NODE_BUS_MAIN)
static void kb_consumer_route(uint16_t usage)
{
	switch (kb_host_link_pick()) {
	case KB_LINK_USB:
		(void)remappr_hid_consumer(usage);
		break;
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	case KB_LINK_RADIO:
		(void)remappr_radio_input_consumer(usage);
		break;
#endif
	default:
		break;
	}
}
#endif /* PERSONALITY_ADAPTER || NODE_BUS_MAIN (kb_consumer_route callers) */
#endif /* local host-link routing (compiled out on a satellite) */

#if defined(CONFIG_REMAPPR_NODE_BUS_MAIN)
#include <remappr/hid_report.h> /* remappr_kbd_set_key on the remote union */

/* Satellite-forwarded keys accumulate here and are OR-merged into every report,
 * so an aggregated node's keys ride whatever host link is active (USB, else the
 * 2.4 GHz dongle, else BLE) — NOT a hardwired USB submit. kb_local_state caches
 * this node's own last report so a remote-only change can re-drive the active
 * link. The recursive mutex serializes engine_report (engine thread) against
 * kb_master_apply_remote (node_bus RX thread). */
static struct remappr_kbd_state kb_remote_state;
static struct remappr_kbd_state kb_local_state;
K_MUTEX_DEFINE(kb_report_lock);

static void kb_sinks_remote_merge(struct remappr_kbd_state *dst)
{
	dst->modifiers |= kb_remote_state.modifiers;
	for (size_t i = 0; i < sizeof(dst->bitmap); i++) {
		dst->bitmap[i] |= kb_remote_state.bitmap[i];
	}
}

void kb_master_apply_remote(uint8_t usage, bool pressed)
{
	k_mutex_lock(&kb_report_lock, K_FOREVER);
	remappr_kbd_set_key(&kb_remote_state, usage, pressed);
	engine_report(NULL, &kb_local_state);
	k_mutex_unlock(&kb_report_lock);
}

/* A satellite forwarded a Consumer-page media key. It rides its own consumer
 * transport (not the keyboard report), so route it straight out the active host
 * link — no report union / re-drive needed. */
void kb_master_apply_remote_consumer(uint16_t usage)
{
	kb_consumer_route(usage);
}
#endif /* CONFIG_REMAPPR_NODE_BUS_MAIN */

/* Engine output sink: hand the settled keyboard state to the single active
 * host link (see kb_host_link_pick). With no host anywhere the report is
 * dropped — there is nobody to type to. */
void engine_report(void *user, const struct remappr_kbd_state *state)
{
#if defined(CONFIG_REMAPPR_NODE_BUS) && !defined(CONFIG_REMAPPR_NODE_BUS_MAIN)
	/* Satellite: no local host — forward the resolved report UPSTREAM to the
	 * master over node_bus instead of driving a local USB/BLE/radio link. */
	ARG_UNUSED(user);
	kb_node_bus_forward(state);
#else
	static enum kb_host_link active = KB_LINK_NONE;
	enum kb_host_link link = kb_host_link_pick();
	int err = 0;
#if defined(CONFIG_REMAPPR_NODE_BUS_MAIN)
	struct remappr_kbd_state merged = *state;

	ARG_UNUSED(user);

	/* Aggregate this node's local report with every satellite's forwarded keys
	 * and drive the union out the one active link, so a wired satellite's keys
	 * fall back to radio/BLE with ours when USB goes away. */
	k_mutex_lock(&kb_report_lock, K_FOREVER);
	kb_local_state = *state;
	kb_sinks_remote_merge(&merged);
	state = &merged;
#else
	ARG_UNUSED(user);
#endif

	if (link != active) {
		kb_host_link_release(active);
		if (link != KB_LINK_NONE) {
			LOG_INF("Host link -> %s",
				link == KB_LINK_USB	? "USB" :
				link == KB_LINK_RADIO	? "2.4 GHz dongle" :
							  "BLE");
		}
		active = link;
	}

	switch (link) {
	case KB_LINK_USB:
		remappr_hid_set_modifiers(state->modifiers);
		for (uint8_t usage = 1; usage <= REMAPPR_HID_USAGE_MAX; usage++) {
			remappr_hid_set_key(usage,
					    (state->bitmap[usage >> 3] &
					     (1U << (usage & 0x7))) != 0);
		}
		err = remappr_hid_submit();
		break;
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	case KB_LINK_RADIO:
		remappr_radio_set_modifiers(state->modifiers);
		for (uint8_t usage = 1; usage <= REMAPPR_HID_USAGE_MAX; usage++) {
			remappr_radio_set_key(usage,
					      (state->bitmap[usage >> 3] &
					       (1U << (usage & 0x7))) != 0);
		}
		err = remappr_radio_submit();
		break;
#endif
#if defined(CONFIG_REMAPPR_BLE)
	case KB_LINK_BLE:
		remappr_ble_set_modifiers(state->modifiers);
		for (uint8_t usage = 1; usage <= REMAPPR_HID_USAGE_MAX; usage++) {
			remappr_ble_set_key(usage,
					    (state->bitmap[usage >> 3] &
					     (1U << (usage & 0x7))) != 0);
		}
		err = remappr_ble_submit();
		break;
#endif
	default:
		break;
	}

	if (err && err != -EAGAIN) {
		LOG_WRN("Report submit failed on active link (%d)", err);
	}
#if defined(CONFIG_REMAPPR_NODE_BUS_MAIN)
	k_mutex_unlock(&kb_report_lock);
#endif
#endif /* satellite forward vs local host link */
}

#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
/* Route sink for the §F personality adapter: a RESOLVED descriptor demuxed back
 * to the same per-kind transport handlers used by the direct path — no transport
 * code is duplicated. The adapter has already personality-gated and validated the
 * action, so this only dispatches. keyboard_node has no pointer interface yet
 * (§F OQ2), so that kind is surfaced and dropped. */
void adapter_route(void *user,
			  const struct remappr_output_descriptor *desc)
{
	ARG_UNUSED(user);

	/* The §F action-binding path (adapter_key) delivers BOTH the press and the
	 * release edge; the engine discrete-callback path only ever presses. So the
	 * edge (desc->pressed) must be honored here: a CONSUMER media key holds, and
	 * the trigger verbs (system/output/lighting) fire once on press. Without this
	 * a §F consumer key never releases (host auto-repeats) and the trigger verbs
	 * double-fire on release. */
	switch (desc->kind) {
	case REMAPPR_ACT_CONSUMER: {
		/* Media key: 16-bit usage on press, 0 (release) on the release edge. */
		uint16_t usage = desc->pressed ? desc->u.consumer.usage : 0U;
#if defined(CONFIG_REMAPPR_NODE_BUS) && !defined(CONFIG_REMAPPR_NODE_BUS_MAIN)
		/* Satellite: no local host — forward upstream to the master. */
		kb_node_bus_forward_consumer(usage);
#else
		/* Master / standalone: out the one active host link (USB/2.4G/BLE). */
		kb_consumer_route(usage);
#endif
		break;
	}
	case REMAPPR_ACT_SYSTEM:
		if (desc->pressed) {
			engine_system_action(
				NULL,
				(enum remappr_system_action)desc->u.system.action);
		}
		break;
#if defined(CONFIG_REMAPPR_BLE)
	case REMAPPR_ACT_OUTPUT:
		if (desc->pressed) {
			engine_output_action(
				NULL,
				(enum remappr_output_action)desc->u.output.action,
				desc->u.output.profile);
		}
		break;
#endif
#if defined(CONFIG_REMAPPR_RGB_LED)
	case REMAPPR_ACT_LIGHTING:
		if (desc->pressed) {
			engine_lighting_action(NULL, &desc->u.lighting);
		}
		break;
#endif
	default:
		LOG_DBG("adapter: unrouted descriptor kind %u", desc->kind);
		break;
	}
}
#endif /* CONFIG_REMAPPR_PERSONALITY_ADAPTER */

#endif /* CONFIG_REMAPPR_HID && CONFIG_REMAPPR_BEHAVIOR */
