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
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/drivers/gpio.h>

#include "kb_internal.h"

#if defined(CONFIG_REMAPPR_HID) && defined(CONFIG_REMAPPR_BEHAVIOR)

#include <remappr/battery_svc.h>
#include <remappr/device_runtime.h>
#include <remappr/behavior.h>
#include <remappr/hid.h>
#if defined(CONFIG_REMAPPR_HAPTIC_SVC)
#include <remappr/haptic_svc.h> /* &haptic -> the haptic service (§5.2-J) */
#endif
#if defined(CONFIG_REMAPPR_BLE)
#include <remappr/ble.h>
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif
#include <remappr/host_link.h>
#if defined(CONFIG_REMAPPR_NODE_BUS)
/* remappr_node_bus_is_main — the runtime role, read by every sink that has to
 * pick "drive my own host link" vs "forward upstream" (sysctrl, consumer, the
 * settled report). Included here rather than beside the coordinator-merge block
 * below because the sinks above it need it too. */
#include <remappr/node_bus.h>
#endif
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
#include <remappr/personality_adapter.h>
#endif
#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
#include <remappr/config_store.h>
#include <remappr/device_config.h>
#endif

LOG_MODULE_DECLARE(remappr_node, LOG_LEVEL_INF);

/* ---- §44.3 behavior action sinks ----------------------------------------
 *
 * The engine is platform-pure: non-HID behaviors (system / output / lighting)
 * report through callbacks and the app maps them onto real ops. Each sink is
 * compiled only where its transport exists; until registered the behavior is a
 * no-op (engine contract). Pointer actions do NOT come through here: they are a
 * §F action kind handled by kb_pointer.c, which owns the hold-repeat state and
 * submits through the host-link arbiter (every board now carries the composite
 * mouse interface, CONFIG_REMAPPR_HID_MOUSE).
 */

#include <zephyr/sys/reboot.h>
#include <zephyr/logging/log_ctrl.h> /* runtime log level for the &debug verb */
#if defined(CONFIG_POWEROFF)
#include <zephyr/sys/poweroff.h>
#endif
#if defined(CONFIG_REMAPPR_POWER)
#include <remappr/power_svc.h>
#endif
#if defined(CONFIG_REMAPPR_BOOTLOADER)
#include <remappr/bootloader.h>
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
#if defined(CONFIG_REMAPPR_BOOTLOADER)
		/* The board's first update route that software can enter (firmware
		 * update plan, phase 1a); TBL_UPDATE picks another in phase 2. */
		if (remappr_bootloader_enter(0U) == 0) {
			break;
		}
#endif
#if defined(CONFIG_RETENTION_BOOT_MODE)
		(void)bootmode_set(BOOT_MODE_TYPE_BOOTLOADER);
#endif
		sys_reboot(SYS_REBOOT_COLD);
		break;
	case REMAPPR_SYS_SOFT_OFF:
		LOG_INF("System behavior: soft-off");
#if defined(CONFIG_REMAPPR_POWER)
		/* With its wake inputs armed, where the device can wake from off. */
		if (remappr_power_svc_off_now() == 0) {
			break;
		}
#endif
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
		int rc = remappr_config_store_wipe(remappr_device_config_store());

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
	case REMAPPR_SYS_BATTERY_SHOW:
	case REMAPPR_SYS_UNPAIR:
	case REMAPPR_SYS_PEER_PAIR:
	case REMAPPR_SYS_FACTORY_RESET:
		/* Shared with every node image (device runtime). &unpair (P1)
		 * forgets the bonded dongle and re-arms for a fresh pair, so the
		 * node can move to a replacement dongle with no debugger; a
		 * wired-only node has no radio link. */
		(void)remappr_device_runtime_system_action((uint8_t)action);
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
 * visible on a per-key-mapped node — the verb still latches. `target` selects
 * the board's LED zone for that lighting role (see remappr,led-zone); a board
 * declaring no zones drives its whole strip from every target. */
static void engine_lighting_action(void *user,
				   const struct remappr_lighting_event *ev)
{
	struct remappr_rgb_sync s;

	ARG_UNUSED(user);

	if (!remappr_rgb_led_current_target(ev->target, &s)) {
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

	LOG_INF("Lighting sink: target=%u action=%u -> effect=%u hue=%u sat=%u val=%u",
		ev->target, ev->action, s.effect, s.hue, s.sat, s.val);

	/* Routed per target: on a board that declares `remappr,led-zone` nodes the
	 * action lands on that role's slice of the strip; on a board that declares
	 * none, every target is the whole strip (the pre-zone behavior). A target
	 * with no zone on THIS board reports -ENODEV and is dropped rather than
	 * lighting another role's LEDs. */
	int rc = remappr_rgb_led_set_target(ev->target, &s);

	if (rc == -ENODEV) {
		LOG_DBG("No LED zone for lighting target %u on this board",
			ev->target);
	}
}
#endif /* CONFIG_REMAPPR_RGB_LED */

#if !defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
/* Register the §44.3 action sinks against the engine. Call after engine init.
 * The §F personality adapter replaces this (it registers the same engine
 * callbacks through the action resolver), so it is compiled out when the adapter
 * owns the discrete sinks — avoiding an unused-function warning. */
/* REMAPPR_BH_UNICODE observer. The engine itself types the codepoint with the
 * host input-method sequence selected over GET/SET_UNICODE_MODE (§5.2-E); this
 * callback only observes it. */
static void engine_unicode_action(void *user, uint32_t codepoint)
{
	ARG_UNUSED(user);
	LOG_DBG("Unicode behavior: U+%04X", (unsigned int)codepoint);
}

/* REMAPPR_BH_AUTOCORRECT observer: the engine's on-device corrector was toggled
 * (the matcher runs inside the engine against the bound TBL_AUTOCORRECT). */
static void engine_autocorrect_action(void *user, bool enabled)
{
	ARG_UNUSED(user);
	LOG_INF("Autocorrect behavior: %s", enabled ? "on" : "off");
}

/* REMAPPR_BH_CONSUMER: the Consumer-page usage (0 on release) goes out the one
 * active host link, as the personality adapter routes it. Calling the USB
 * interface directly meant a media key never reached the dongle or BLE, never
 * left a follower, and could fire on a host the node is not typing to. */
static void engine_consumer_action(void *user, uint16_t usage)
{
	ARG_UNUSED(user);
#if defined(CONFIG_REMAPPR_NODE_BUS)
	if (KB_FOLLOWER_FORWARDS()) {
		remappr_cluster_fwd_consumer(usage); /* follower: no local host */
		return;
	}
	kb_coordinator_apply_local_consumer(usage); /* merged with the followers' */
#else
	remappr_host_link_consumer(usage);
#endif
}

#if defined(CONFIG_REMAPPR_HID_MOUSE) || defined(CONFIG_REMAPPR_NODE_BUS)
/* REMAPPR_BH_MOUSE: a mouse button / move / scroll bound to a key, applied as
 * the personality adapter applies REMAPPR_ACT_POINTER. Without this sink the
 * engine dropped every mouse-key behavior. A follower forwards the edge upstream
 * even without a mouse interface of its own, as the adapter's path does. */
static void engine_mouse_action(void *user, enum remappr_mouse_op op, uint8_t code,
				bool pressed)
{
	ARG_UNUSED(user);
#if defined(CONFIG_REMAPPR_NODE_BUS)
	if (kb_pointer_forwards()) {
		remappr_cluster_fwd_pointer((uint8_t)op, code, pressed);
		return;
	}
#endif
	kb_pointer_action((uint8_t)op, code, pressed, 0U);
}
#endif

void engine_register_sinks(void)
{
	remappr_engine_set_system_cb(&engine, engine_system_action, NULL);
	remappr_engine_set_unicode_cb(&engine, engine_unicode_action, NULL);
	remappr_engine_set_autocorrect_cb(&engine, engine_autocorrect_action, NULL);
	remappr_engine_set_consumer_cb(&engine, engine_consumer_action, NULL);
#if defined(CONFIG_REMAPPR_HID_MOUSE) || defined(CONFIG_REMAPPR_NODE_BUS)
	remappr_engine_set_mouse_cb(&engine, engine_mouse_action, NULL);
#endif
#if defined(CONFIG_REMAPPR_BLE)
	remappr_engine_set_output_cb(&engine, engine_output_action, NULL);
#endif
#if defined(CONFIG_REMAPPR_RGB_LED)
	remappr_engine_set_lighting_cb(&engine, engine_lighting_action, NULL);
#endif
}
#endif /* !CONFIG_REMAPPR_PERSONALITY_ADAPTER */

/* REMAPPR_BH_SYS_CTRL: route the GD System Control usage (0 on release) out the
 * one active host link, exactly as a media key is routed — the arbiter picks the
 * transport and releases a held usage when the link changes, so a power key
 * cannot fire on a host the node is no longer typing to. A transport with no
 * system-control leg leaves the sink NULL and the key is a no-op there.
 *
 * Registered on BOTH sink paths (see kb_register_sysctrl_sink): the §F action
 * model has no system-control action kind — the kinds are wire-frozen and
 * appending one is a spec change — so this stays a direct engine callback rather
 * than going through the personality adapter's resolver. */
static void engine_sysctrl_action(void *user, uint16_t usage)
{
	ARG_UNUSED(user);
#if defined(CONFIG_REMAPPR_NODE_BUS)
	if (KB_FOLLOWER_FORWARDS()) {
		/* Follower: no local host — forward upstream, exactly as a media key
		 * is forwarded, so the coordinator routes it out the active link. */
		remappr_cluster_fwd_sysctrl(usage);
		return;
	}
	kb_coordinator_apply_local_sysctrl(usage); /* merged with the followers' */
#else
	remappr_host_link_sysctrl(usage);
#endif
}

void kb_register_sysctrl_sink(void)
{
	remappr_engine_set_sysctrl_cb(&engine, engine_sysctrl_action, NULL);
}

/* REMAPPR_BH_PERIPHERAL (§5.2-J; audit 2026-11 E #34): HAPTIC fires the haptic
 * service, the verb's code is the effect (enum remappr_haptic_effect) at full
 * intensity and the effect's own length, cluster-wide like HAPTIC_PULSE. Every
 * other kind has no driver, and the store gate refuses a config that binds one
 * (remappr_config_check_peripherals), so none reaches here from a stored config.
 *
 * Registered on BOTH sink paths, like the system-control sink: the personality
 * adapter has no peripheral action kind, so on an adapter build the behavior
 * had no sink at all. */
static void engine_peripheral_action(void *user, enum remappr_peripheral_kind kind,
				     uint16_t code)
{
	ARG_UNUSED(user);
#if defined(CONFIG_REMAPPR_HAPTIC_SVC)
	if (kind == REMAPPR_PERIPH_HAPTIC) {
		struct remappr_haptic_trigger t;
		int err = remappr_haptic_from_key(code, &t);

		err = (err != 0) ? err : remappr_haptic_fire(&t);

		if (err != 0) {
			LOG_WRN("Haptic effect %u not fired (%d)", (unsigned int)code, err);
		}
		return;
	}
#endif
	LOG_WRN("Peripheral kind %u has no driver on this build; ignored",
		(unsigned int)kind);
}

void kb_register_peripheral_sink(void)
{
	remappr_engine_set_peripheral_cb(&engine, engine_peripheral_action, NULL);
}

uint32_t kb_peripheral_kinds(void)
{
	return IS_ENABLED(CONFIG_REMAPPR_HAPTIC_SVC) ? BIT(REMAPPR_PERIPH_HAPTIC) : 0U;
}

/*
 * Host-link arbitration now lives in the reusable arbiter subsystem
 * (subsys/remappr/host_link): it picks the single highest-priority ready
 * transport (USB > 2.4 GHz dongle > BLE), releases every key on the link it
 * leaves so a switch cannot strand a held key, and fans the settled report out
 * through the remappr_hid_sink vtable. A node plugged into a host by USB while
 * still paired to a dongle would otherwise type twice on that host (once per
 * path). This app just hands the arbiter the settled state (engine_report) and
 * routes forwarded media keys (remappr_host_link_consumer); the built-in
 * USB/BLE/radio sinks are registered once at init (kb_engine.c).
 */

#if defined(CONFIG_REMAPPR_NODE_BUS)
#include <remappr/hid_report.h> /* remappr_kbd_set_key on the remote union */

/* The coordinator-merge machinery compiles in every node-bus build; whether it is
 * exercised is a runtime decision (remappr_node_bus_is_main), so one binary can
 * boot as coordinator or follower. Follower-forwarded keys accumulate here and are
 * OR-merged into every report,
 * so an aggregated node's keys ride whatever host link is active (USB, else the
 * 2.4 GHz dongle, else BLE) — NOT a hardwired USB submit. kb_local_state caches
 * this node's own last report so a remote-only change can re-drive the active
 * link. The recursive mutex serializes engine_report (engine thread) against
 * kb_coordinator_apply_remote (node_bus RX thread). */
/* Each follower's forwarded keys, kept apart and OR-merged into the report: with
 * one shared state, two followers holding the same usage lost it when either
 * released. A slot is free while it holds nothing, so a member that left (node_bus
 * released its keys) gives its slot back. A source past the table shares the last
 * slot (the old behavior).
 * shortcut: the roster allows 16 nodes, so with 9+ holding keys at once two can still
 * clear each other's, raise this if a cluster ever has more than 8 followers. */
#define KB_REMOTE_SOURCES 8U

/* Consumer and System Control reports carry one usage, and each source sends the
 * one it holds (0 on release). The last press owns the channel: only its owner's
 * 0 clears the host, and a new press from anyone replaces a usage whose release
 * was lost. An older hold is not re-sent, because that would fire a one-shot twice. */
enum kb_held_kind {
	KB_HELD_CONSUMER,
	KB_HELD_SYSCTRL,
	KB_HELD_KINDS,
};

#define KB_HELD_OWNER_LOCAL 0x100U /* above every 8-bit short-ID */

static struct {
	uint16_t owner;
	uint16_t usage; /* 0 = none */
} kb_held[KB_HELD_KINDS];

static struct {
	uint8_t src;  /* short-ID; meaningful while st holds something */
	struct remappr_kbd_state st;
} kb_remote[KB_REMOTE_SOURCES];
static struct remappr_kbd_state kb_local_state;
K_MUTEX_DEFINE(kb_report_lock);

static bool kb_remote_holds(size_t s)
{
	static const struct remappr_kbd_state none;

	return memcmp(&kb_remote[s].st, &none, sizeof(none)) != 0;
}

static void kb_sinks_remote_merge(struct remappr_kbd_state *dst)
{
	for (size_t s = 0; s < KB_REMOTE_SOURCES; s++) {
		dst->modifiers |= kb_remote[s].st.modifiers;
		for (size_t i = 0; i < sizeof(dst->bitmap); i++) {
			dst->bitmap[i] |= kb_remote[s].st.bitmap[i];
		}
	}
}

static struct remappr_kbd_state *kb_remote_slot(uint8_t src)
{
	size_t free_slot = KB_REMOTE_SOURCES;

	for (size_t s = 0; s < KB_REMOTE_SOURCES; s++) {
		if (!kb_remote_holds(s)) {
			if (free_slot == KB_REMOTE_SOURCES) {
				free_slot = s;
			}
		} else if (kb_remote[s].src == src) {
			return &kb_remote[s].st;
		}
	}
	if (free_slot == KB_REMOTE_SOURCES) {
		free_slot = KB_REMOTE_SOURCES - 1U; /* full: share the last slot */
	}
	kb_remote[free_slot].src = src;
	return &kb_remote[free_slot].st;
}

void kb_coordinator_apply_remote(uint8_t src, uint8_t usage, bool pressed)
{
	k_mutex_lock(&kb_report_lock, K_FOREVER);

	struct remappr_kbd_state *st = kb_remote_slot(src);

	/* A forwarded 0xE0..0xE7 usage is a modifier — fold it into the modifier
	 * byte; every other usage is an ordinary key. */
	if (!remappr_kbd_set_modifier_key(st, usage, pressed)) {
		remappr_kbd_set_key(st, usage, pressed);
	}
	engine_report(NULL, &kb_local_state);
	k_mutex_unlock(&kb_report_lock);
}

/* The arbiter owns the transport and the release-on-link-switch. */
static void kb_held_send(enum kb_held_kind kind, uint16_t usage)
{
	if (kind == KB_HELD_CONSUMER) {
		remappr_host_link_consumer(usage);
		return;
	}
	remappr_host_link_sysctrl(usage);
}

static void kb_held_apply(enum kb_held_kind kind, uint16_t owner, uint16_t usage)
{
	k_mutex_lock(&kb_report_lock, K_FOREVER);
	if (usage != 0U || (kb_held[kind].usage != 0U && kb_held[kind].owner == owner)) {
		kb_held[kind].owner = owner;
		kb_held[kind].usage = usage;
		kb_held_send(kind, usage);
	}
	k_mutex_unlock(&kb_report_lock);
}

void kb_coordinator_apply_remote_consumer(uint8_t src, uint16_t usage)
{
	kb_held_apply(KB_HELD_CONSUMER, src, usage);
}

void kb_coordinator_apply_remote_sysctrl(uint8_t src, uint16_t usage)
{
	kb_held_apply(KB_HELD_SYSCTRL, src, usage);
}

void kb_coordinator_apply_local_consumer(uint16_t usage)
{
	remappr_cluster_fwd_track_consumer(usage);
	kb_held_apply(KB_HELD_CONSUMER, KB_HELD_OWNER_LOCAL, usage);
}

void kb_coordinator_apply_local_sysctrl(uint16_t usage)
{
	remappr_cluster_fwd_track_sysctrl(usage);
	kb_held_apply(KB_HELD_SYSCTRL, KB_HELD_OWNER_LOCAL, usage);
}

/* §N5a: clear the accumulated follower keys on a runtime role change. On a
 * demote→follower this node stops merging; on a degrade→standalone it starts
 * from a clean local report (no stale remote keys leak into its own output).
 * A node that now forwards upstream drops its own held usages from this link
 * too: their release will go upstream and never reach this table. */
void kb_coordinator_reset_remote(void)
{
	k_mutex_lock(&kb_report_lock, K_FOREVER);
	memset(kb_remote, 0, sizeof(kb_remote));
	for (size_t kind = 0; kind < KB_HELD_KINDS; kind++) {
		if (kb_held[kind].usage == 0U ||
		    (kb_held[kind].owner == KB_HELD_OWNER_LOCAL && !KB_FOLLOWER_FORWARDS())) {
			continue;
		}
		kb_held[kind].usage = 0U;
		kb_held_send(kind, 0U);
	}
	k_mutex_unlock(&kb_report_lock);
}
#endif /* CONFIG_REMAPPR_NODE_BUS */

/* Engine output sink: hand the settled keyboard state to the host-link arbiter,
 * which drives it onto the single active transport (USB > 2.4 GHz > BLE). With
 * no host anywhere the arbiter drops the report — there is nobody to type to. */
void engine_report(void *user, const struct remappr_kbd_state *state)
{
	ARG_UNUSED(user);
#if defined(CONFIG_REMAPPR_NODE_BUS)
	if (KB_FOLLOWER_FORWARDS()) {
		/* Follower: no local host — forward the resolved report UPSTREAM to the
		 * coordinator over node_bus instead of driving a local link. */
		remappr_cluster_fwd_kbd(state);
		return;
	}
	if (!remappr_node_bus_is_main()) {
		/* §5.4 follower: the arbiter picks the cluster uplink while it is
		 * ready, else this node's own link (alone). */
		(void)remappr_host_link_submit(state);
		return;
	}
	/* Coordinator: aggregate this node's local report with every follower's
	 * forwarded keys and hand the union to the arbiter, so a wired follower's
	 * keys fall back to radio/BLE with ours when USB goes away. The recursive
	 * report lock serializes this against kb_coordinator_apply_remote (RX thread). */
	struct remappr_kbd_state merged = *state;

	k_mutex_lock(&kb_report_lock, K_FOREVER);
	kb_local_state = *state;
	kb_sinks_remote_merge(&merged);
	(void)remappr_host_link_submit(&merged);
	k_mutex_unlock(&kb_report_lock);
#else
	/* Standalone: drive the settled report straight onto the active link. */
	(void)remappr_host_link_submit(state);
#endif /* runtime coordinator merge / follower forward vs standalone */
}

void kb_report_retry(void)
{
	if (!remappr_host_link_replay_due()) {
		return;
	}
#if defined(CONFIG_REMAPPR_NODE_BUS)
	if (KB_FOLLOWER_FORWARDS()) {
		return; /* a follower has no host link; a re-promotion replays */
	}
#endif
	kb_report_redrive();
}

void kb_report_redrive(void)
{
	/* The engine never re-sends a state it already handed over, so re-drive
	 * its current one (engine_report merges live follower keys on a
	 * coordinator) rather than a copy that may have gone stale since. */
	engine_report(NULL, &engine.sent);
}

#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
/* Route sink for the §F personality adapter: a RESOLVED descriptor demuxed back
 * to the same per-kind transport handlers used by the direct path — no transport
 * code is duplicated. The adapter has already personality-gated and validated the
 * action, so this only dispatches — including POINTER, which now lands on the
 * board's composite mouse interface (§F OQ2 closed). */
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
#if defined(CONFIG_REMAPPR_NODE_BUS)
		if (KB_FOLLOWER_FORWARDS()) {
			/* Follower: no local host — forward upstream to the coordinator. */
			remappr_cluster_fwd_consumer(usage);
		} else {
			/* Coordinator: merged with the followers' held usages. */
			kb_coordinator_apply_local_consumer(usage);
		}
#else
		/* Standalone: out the one active host link (USB/2.4G/BLE). */
		remappr_host_link_consumer(usage);
#endif
		break;
	}
	case REMAPPR_ACT_POINTER:
		/* Mouse button / move / scroll bound to a key. On a follower the edge
		 * goes upstream (a pointer action is identical under mode A and B, so
		 * it needs no position semantics); a coordinator or standalone node
		 * applies it to its own pointer state. */
#if defined(CONFIG_REMAPPR_NODE_BUS)
		if (kb_pointer_forwards()) {
			remappr_cluster_fwd_pointer(desc->u.pointer.op,
						    desc->u.pointer.code,
						    desc->pressed);
			break;
		}
#endif
		kb_pointer_action(desc->u.pointer.op, desc->u.pointer.code,
				  desc->pressed, desc->u.pointer.magnitude);
		break;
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
