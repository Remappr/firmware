/*
 * Remappr Firmware — keyboard_node entry point.
 *
 * M1: hand-wired matrix (remappr_proto_matrix shield) -> Zephyr input subsystem
 * -> config-driven keymap -> USB keyboard. "It types."
 *
 * M2: the behavior engine (lib/behavior) now sits between the input callback
 * and the HID report builder. Raw key events are posted by physical position
 * into the engine; the engine applies the §28 pipeline (debounce, combos,
 * tap-hold, sticky, layers, keymap) and emits settled HID keyboard states,
 * which this file forwards to the HID interface. The keymap is config-driven,
 * not hardcoded: geometry + layers come from the board's `remappr,keymap`
 * devicetree node (keymap-dsl, per-board overlay), and a stored RMBC config
 * blob overrides them at boot (load_stored_config) — there is no fixed keymap
 * baked into this file.
 *
 * On boards without the HID path (e.g. native_sim, which has no USB controller
 * and no shield), this compiles down to the boot log only — keeping the CI
 * smoke build/run green.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(remappr_node, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_HID)

#include <remappr/hid.h>
#include <remappr/status_led.h> /* LINK LED follows the radio link (devicetree-declared) */

#if defined(CONFIG_REMAPPR_BLE)
#include <remappr/ble.h>
#if defined(CONFIG_REMAPPR_BATTERY)
#include <remappr/battery.h> /* gauge source for the BLE Battery Service (P2) */
#endif
#endif

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif

#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
#include <remappr/personality_adapter.h>
#endif

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
#include <remappr/safe_mode.h>
#include <remappr/safe_blob.h>
/* Recovery verdict, set by the boot path's pipelines phase (§G): read by
 * load_stored_config() to load the compiled-in safe blob instead of the suspect
 * stored config, and by the run loop to keep recovery sticky (no auto mark-good
 * until a host commits a new config or the device is power-cycled). */
bool kb_safe_mode; /* owned here (boot resolves it); read by kb_config + run loop */
#endif

#include <zephyr/input/input.h>
#include <zephyr/input/input_hid.h>
#include <zephyr/usb/class/hid.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/byteorder.h>
#include <dt-bindings/remappr/layout.h>   /* REMAPPR_PLACE_* token discriminators */
#include <dt-bindings/remappr/behavior.h> /* RBH_* action behavior-type mirrors */
#include <dt-bindings/remappr/actions.h>  /* RO_ RMS_ RL_ RMAC_ value mirrors */
#include <remappr/keymap_parse.h>         /* pure parser: layout/actions/composites */

#include "kb_internal.h"                  /* keymap[], code_to_position, DT geometry macros */

#if defined(CONFIG_REMAPPR_BEHAVIOR)

#include <remappr/behavior.h>
#include <remappr/capabilities.h> /* kb_caps_bits(): boot caps + control map */
#if defined(CONFIG_REMAPPR_HAPTIC_SVC)
#include <remappr/haptic_svc.h> /* self-apply sink for HAPTIC_PULSE / §7 floods */
#endif
#if defined(CONFIG_REMAPPR_OLED)
#include <remappr/oled.h> /* self-apply sink for SET_DISPLAY / §7 floods */
#endif
#if defined(CONFIG_REMAPPR_RGB_LED)
#include <remappr/rgb_led.h> /* run-loop active-layer follow + kb_rgb_boot_seed effect */
#endif
#if defined(CONFIG_REMAPPR_HID_STATE)
#include <remappr/hid_state.h> /* §5.4 downstream host-state: boot-init + layer source */
#if defined(CONFIG_REMAPPR_NODE_BUS)
#include <remappr/node_bus.h>  /* remappr_node_bus_is_main: only the coordinator sources */
#endif
#endif
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c mode-A follower emit: the run loop forwards raw positions upstream when the
 * link negotiated position mode (node_bus.h has include guards — safe if also
 * pulled above). */
#include <remappr/node_bus.h>
#endif

/* Built-in fallback keymap: position -> plain KEY behavior. Used when no valid
 * stored config is present — the keyboard always types (§24). */
struct remappr_behavior eng_cells[KB_MAX_LAYERS * KB_NUM_POSITIONS]; /* shared: control_keymap_get reads layer-0 labels */
struct remappr_engine engine; /* shared: kb_sinks register/report, control, run loop */

#if defined(CONFIG_REMAPPR_DIAGNOSTICS_SVC) && defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
#include <remappr/boot.h>
/* Captured boot verdict (role/personality/config flags) so GET_DIAGNOSTICS can
 * report what the spine resolved at boot (§20). */
struct remappr_boot_state kb_boot_state; /* shared: kb_control kb_diag_fill reads it */
#define KB_BOOT_STATE_OUT (&kb_boot_state)
#else
#define KB_BOOT_STATE_OUT NULL
#endif

#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)

#include <remappr/config_store.h>
#include <remappr/config_blob.h>

#endif /* CONFIG_REMAPPR_CONFIG_STORE_FLASH */

/* Poll cadence so tap-hold / debounce deadlines fire without a new key. */
#define KB_TICK_MS CONFIG_REMAPPR_KB_TICK_MS

/* Free-running u32 µs: wraps every ~71.6 min (like the node-bus cluster clock),
 * so every age/deadline derived from it is a modular difference, never `a > b`. */
uint32_t now_us(void) /* shared: kb_control control_emit_input timestamps */
{
	return (uint32_t)k_uptime_get_32() * 1000U;
}

/* Hardware-capability bitmask from the compiled feature set — the one source
 * for the boot path's caps (module gating) and the control plane's universal
 * GET_PERSONALITY_MAP (RUCP §7.2), so the two cannot drift. */
uint32_t kb_caps_bits(void)
{
	uint32_t bits = REMAPPR_CAP_BUTTONS | REMAPPR_CAP_MATRIX;

#if defined(CONFIG_REMAPPR_HID)
	bits |= REMAPPR_CAP_USB | REMAPPR_CAP_USB_HID;
#endif
#if defined(CONFIG_REMAPPR_BLE)
	bits |= REMAPPR_CAP_BLE;
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	bits |= REMAPPR_CAP_RADIO_2G4;
#endif
#if defined(CONFIG_REMAPPR_RGB_LED)
	bits |= REMAPPR_CAP_RGB;
#endif
#if defined(CONFIG_REMAPPR_HAPTIC_SVC)
	bits |= REMAPPR_CAP_HAPTIC;
#endif
#if defined(CONFIG_REMAPPR_OLED)
	bits |= REMAPPR_CAP_DISPLAY;
#endif
#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
	bits |= REMAPPR_CAP_FLASH_STORAGE;
#endif
	return bits;
}

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)
/* The input pump thread lives in kb_input.c and the bench fader poll in
 * kb_bench.c; the boot-time service init below (kb_input_start) still calls the
 * shared UI input service directly. */
#include <remappr/ui_input_svc.h>
#endif

/* Route one queued raw event into the engine and its additive sinks: a key
 * position, a §4a encoder detent, or a follower's forwarded §F pointer edge. */
static void kb_handle_event(const struct kb_event *kb_evt)
{
	/* §F pointer edge forwarded by a follower (node-bus RX marshals it here so
	 * the pointer state has one owner, this thread). Checked before the encoder
	 * range, which its reserved code sits in. */
	if (kb_evt->code == REMAPPR_KB_POINTER_CODE) {
		kb_pointer_action(KB_POINTER_EVT_OP(kb_evt->value),
				  KB_POINTER_EVT_CODE(kb_evt->value),
				  KB_POINTER_EVT_PRESSED(kb_evt->value), 0U);
		return;
	}

	/* §4a encoder detent: its own code space, resolved against the keymap's
	 * encoder table rather than a key position. */
	if (kb_evt->code >= REMAPPR_KB_ENCODER_BASE) {
		uint8_t idx = (uint8_t)(kb_evt->code - REMAPPR_KB_ENCODER_BASE);

		/* The binding is chosen by the active layer NOW, so let the engine
		 * settle every key queued ahead of this detent first (a held layer
		 * key earlier in the same burst must already be in effect). */
		remappr_engine_pump(&engine, now_us());
		remappr_engine_encoder(&engine, idx,
				       (enum remappr_encoder_dir)kb_evt->value);
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
		/* Mode A: a follower ALSO forwards the raw detent upstream — the
		 * coordinator fires the whole-cluster encoder table. Direction rides
		 * the pressed bit (1 = CW), the only two senses a detent has; the
		 * encoder SWITCH is an ordinary key and travels the position path.
		 * A detent the bus refuses (link not READY) is dropped: it carries
		 * no held state, so nothing is left stuck. */
		if (remappr_node_bus_position_mode_active()) {
			struct remappr_input_event eev = {
				.kind = REMAPPR_INPUT_ENCODER,
				.pressed = kb_evt->value == REMAPPR_ENCODER_DIR_CW,
				.input_id = idx,
			};

			(void)remappr_node_bus_submit_input(&eev);
		}
#endif
		return;
	}

	int pos = code_to_position(kb_evt->code);

	if (pos < 0) {
		LOG_DBG("Unmapped input code %u", kb_evt->code);
		return;
	}

	struct remappr_key_event ev = {
		.position = (uint16_t)pos,
		.pressed = kb_evt->value != 0,
		/* Local and forwarded mode-A events carry their capture time (see
		 * struct kb_event); only an unstamped one uses the arrival time. */
		.time_us = kb_evt->time_us != 0U ? kb_evt->time_us : now_us(),
	};
	(void)remappr_engine_post(&engine, &ev);
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c mode-A: a follower on a negotiated position link ALSO forwards the
	 * RAW position upstream — the coordinator resolves the whole-cluster keymap.
	 * Additive: the engine_post above keeps this node ready to fall back to its
	 * own keymap on parent-loss (§5.2). No-op for a coordinator / mode-B link. */
	if (remappr_node_bus_position_mode_active()) {
		kb_node_bus_forward_position((uint16_t)pos, kb_evt->value != 0,
					     kb_evt->time_us);
	}
#endif
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
	/* §F additive overlay: also feed the raw edge to the semantic action
	 * bindings. Fires ALONGSIDE the engine (spec row 17 "ln additive path") — a
	 * position with a §F binding emits its pointer/consumer/system action on
	 * top of any keymap behavior; unbound positions no-op. */
	bool bound = remappr_personality_adapter_key((uint16_t)pos, kb_evt->value != 0);
#if defined(BENCH_INPUTS)
	if (bound) {
		LOG_INF("§F binding fired @pos %d (%s)", pos,
			kb_evt->value ? "press" : "release");
	}
#else
	(void)bound;
#endif
#endif
#if defined(REMAPPR_HAVE_LOCAL_CONTROL_TX)
	/* Mirror the physical press to the app's live view. */
	control_emit_input((uint16_t)pos, kb_evt->value != 0);
#endif
}

/* The settled-event loop: pull queued key events into the engine, fire due
 * deadlines, follow the active layer for per-key RGB, and service control +
 * bench inputs. Shared verbatim by the legacy and unified-boot entry points. */
static void kb_run_loop(void)
{
	while (true) {
		struct kb_event kb_evt;
		int ret = k_msgq_get(&kb_msgq, &kb_evt, K_MSEC(KB_TICK_MS));

		/* Drain every event already queued before pumping: a chord settling in
		 * one scan pass (or a forwarded cluster burst) arrives together, and
		 * taking one per iteration let the producers overrun kb_msgq. The engine
		 * replays them in timestamp order. Bounded by the engine's own input
		 * ring so a long burst still pumps between batches. */
		for (uint32_t i = 1U; ret == 0; i++) {
			kb_handle_event(&kb_evt);
			if (i >= REMAPPR_BEHAVIOR_EVENT_QUEUE) {
				break;
			}
			ret = k_msgq_get(&kb_msgq, &kb_evt, K_NO_WAIT);
		}

		/* Drain the engine queue and fire any due deadlines. */
		remappr_engine_pump(&engine, now_us());

		/* Re-drive a report no host took (all links down or refusing) so a
		 * dropped release cannot stay held on the host. No-op when idle. */
		kb_report_retry();

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
		/* A `link` status LED (if the board declares one) shows the 2.4 GHz
		 * link: solid while up, blinking while down. */
		remappr_status_led_link(remappr_radio_ready());
#endif

#if defined(CONFIG_REMAPPR_NODE_BUS)
		/* Follower: re-send forward edges the bus refused while the upstream
		 * link was (re)joining. No-op when nothing is pending. */
		kb_node_bus_forward_retry();
#endif

		/* §F pointer: a held mouse-move / scroll key produces motion per tick,
		 * not per press. No-op while nothing pointer-ish is held. */
		kb_pointer_tick();

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
		/* Mark this boot good once it has run stably for a while — but NEVER in
		 * recovery (recovery stays sticky until a host commits a new config or
		 * the device is power-cycled), so a persistently bad config cannot
		 * auto-clear its own trip. "Stable" is a delayed uptime milestone, not
		 * "transports came up", so a config that faults seconds after boot is
		 * still caught by the counter on the next reboot. */
		{
			static bool kb_marked_good;

			if (!kb_safe_mode && !kb_marked_good &&
			    k_uptime_get_32() >= CONFIG_REMAPPR_SAFE_MODE_MARK_GOOD_MS) {
#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
				uint32_t good_ver = cfg_store.active_version;
#else
				uint32_t good_ver = 0U;
#endif
				(void)remappr_safe_mode_mark_good(
					remappr_safe_mode_retained_backend(),
					good_ver);
				kb_marked_good = true;
			}
		}
#endif

#if defined(CONFIG_REMAPPR_RGB_LED)
		/* Follow the engine's active layer so per-key colors track layer
		 * changes (momentary holds, app SET_BASE_LAYER, etc.). */
		{
			uint8_t al = remappr_engine_active_layer(&engine);

			if (al != rgb_last_layer) {
				rgb_last_layer = al;
				remappr_rgb_led_set_layer(al);
			}
		}
#endif

#if defined(CONFIG_REMAPPR_HID_STATE)
		/* §5.4: source the active-layer mask downstream so followers can
		 * indicate the layer. Only the coordinator (or a standalone node)
		 * publishes — a follower receives the coordinator's state via the sink,
		 * so it must not flood its own layer back. */
#if defined(CONFIG_REMAPPR_NODE_BUS)
		if (remappr_node_bus_is_main())
#endif
		{
			static uint8_t hs_last_layer = 0xFF;
			uint8_t al = remappr_engine_active_layer(&engine);

			if (al != hs_last_layer) {
				hs_last_layer = al;
				/* Single top layer as a mask; multi-layer stacking is a
				 * later refinement (no engine layer-mask accessor yet). A
				 * pushed keymap may have more layers than the 32-bit mask
				 * can name: those publish as no bit rather than as UB. */
				(void)remappr_hid_state_publish_layers(
					(al < 32U) ? (1u << al) : 0U);
			}
		}
#endif

#if defined(KB_BENCH_FADER_POLL)
		/* Sample the bench slide fader at ~20 Hz on THIS (engine) thread,
		 * decoupled from the key tick, so the brightness sink stays
		 * serialized with engine lighting (kb_bench.c; inert without a
		 * fader). */
		kb_bench_fader_poll();
#endif

#if defined(REMAPPR_HAVE_CONTROL)
		/* Service any app control request between events (same thread as
		 * the engine, so a COMMIT can activate a keymap safely). */
		control_poll();
#endif

#if defined(CONFIG_REMAPPR_BLE) && defined(CONFIG_REMAPPR_BATTERY)
		/* P2: keep the BLE Battery Service current. The glue seeds a
		 * placeholder level when it comes up and has no gauge of its own, so
		 * without this a direct-BLE host reads that placeholder forever — the
		 * 2.4 GHz path reports the same charge on its own timer (§5.9), but a
		 * BLE-only node has no dongle to report to. Slow on purpose: charge
		 * moves over minutes and BAS notifies only on a change. An unknown
		 * reading (0xFF) is rejected by the setter rather than reported as a
		 * bogus charge, and a board with no gauge never gets past the read. */
		{
			static uint32_t bas_next_ms;
			uint32_t ms = k_uptime_get_32();

			/* Wrap-safe (uptime ms wraps at ~49.7 days). */
			if ((int32_t)(ms - bas_next_ms) >= 0) {
				struct remappr_battery_reading br;

				bas_next_ms = ms + (uint32_t)
					CONFIG_REMAPPR_BLE_BATTERY_REPORT_S * 1000U;
				if (remappr_battery_read(&br) == 0) {
					(void)remappr_ble_set_battery(br.soc_percent);
				}
			}
		}
#endif

#if defined(CONFIG_REMAPPR_BEHAVIOR_PROFILE)
		/* §G3: every ~2 s, report the engine hot-path cost so a real
		 * typing session quantifies combo / key-override / layer-resolve
		 * (bench-only; default off). */
		{
			static uint32_t prof_next_ms;
			uint32_t ms = k_uptime_get_32();

			if ((int32_t)(ms - prof_next_ms) >= 0) {
				struct remappr_engine_profile p =
					remappr_engine_get_profile(&engine);

				uint32_t hz = remappr_engine_profile_hz();

				prof_next_ms = ms + 2000U;
				if (p.pump_calls > 0U && hz > 0U) {
					uint32_t avg = (uint32_t)(p.pump_cycles /
								  p.pump_calls);

					LOG_INF("eng G3: %u pumps, avg %u cyc "
						"(%u ns), max %u cyc (%u ns)",
						p.pump_calls, avg,
						(uint32_t)((uint64_t)avg *
							1000000000ULL / hz),
						p.pump_cycles_max,
						(uint32_t)((uint64_t)
							p.pump_cycles_max *
							1000000000ULL / hz));
				}
			}
		}
#endif
	}
}

#if defined(CONFIG_REMAPPR_HID_STATE)
/* §5.4 host-state indicator hook: the coordinator floods the host LED bitmap and
 * active-layer mask downstream; every node latches them (hid_state.c) and calls
 * this on a change. Runs on the node_bus RX context (or the publisher's) — keep it
 * short. The physical indicator (a Caps-Lock LED, an RGB tint) is board-specific
 * and wired per board; surfacing the latched state here keeps the plane live and
 * observable regardless of board. */
static void kb_hid_state_changed(void *user)
{
	ARG_UNUSED(user);
	LOG_DBG("host-state update: LEDs 0x%02x, layer-mask 0x%08x",
		remappr_hid_state_leds(), remappr_hid_state_layers());
}
#endif

/* Bring up the control plane + output transports in the order the shared usbd
 * device requires: the control vendor-HID interface must register BEFORE
 * remappr_hid_init() enables the device. BLE/radio are non-fatal (the wired USB
 * path still types). The node bus comes up last here — before the RGB boot seed,
 * whose effect is flooded over it — together with the §7 services whose verbs
 * the control plane drives. Shared by both entry points. */
static int kb_start_transports(void)
{
#if defined(REMAPPR_HAVE_CONTROL)
	control_setup();
#endif

	/* Bring the board's switched peripheral rail up before anything that may
	 * sit behind it (no-op where the board declares no ext_power node). */
	extpower_init();

	int err = remappr_hid_init();

	if (err) {
		LOG_ERR("HID init failed (%d)", err);
		/* Non-fatal, like the BLE and radio legs below. A follower has no
		 * host USB to fail into, and returning here aborted the whole
		 * transports phase — node-bus included — so a board that merely
		 * cannot fit its USB descriptors came up with no transport at all
		 * rather than losing only the wired one. */
	}

#if defined(CONFIG_REMAPPR_BLE)
	err = remappr_ble_init();
	if (err) {
		LOG_ERR("BLE init failed (%d)", err);
		/* Non-fatal: the wired (USB) path still types. */
	}
#if defined(REMAPPR_HAVE_CONTROL)
	else {
		/* Only now does the glue own a profile manager, so the §13 profile
		 * verbs can be wired (control_setup() ran before BLE came up). */
		control_wire_profiles();
	}
#endif
#endif

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	err = remappr_radio_init();
	if (err) {
		LOG_ERR("Radio link init failed (%d)", err);
		/* Non-fatal: the wired (USB) path still types. */
	}
#endif

#if defined(CONFIG_REMAPPR_HID_STATE)
	/* §5.4 downstream host-state plane: register the LED/LAYER sinks (idempotent)
	 * so a follower latches what the coordinator floods, and hook the indicator
	 * callback. Without this the sinks are never registered and the plane is
	 * dormant. Shared by both entry points via this function. */
	(void)remappr_hid_state_init();
	remappr_hid_state_set_cb(kb_hid_state_changed, NULL);
#endif

#if defined(CONFIG_REMAPPR_NODE_BUS)
	/* P7 universal node: bring the node-bus link up and arm the role's HID
	 * forwarding (follower forwards upstream; master merges followers in). Here,
	 * not in one boot path, so the legacy entry point gets a bus too. */
	(void)kb_node_bus_start();
#if defined(CONFIG_REMAPPR_HAPTIC_SVC)
	/* Register the HAPTIC_TRIGGER self-apply sink: HAPTIC_PULSE (and any §7
	 * flood) is otherwise sent to the cluster but never felt on this node. A
	 * board with no `remappr,haptic` actuator runs envelope-only. */
	(void)remappr_haptic_init();
#endif
#if defined(CONFIG_REMAPPR_OLED)
	/* Same for DISPLAY_DATA; state-only without a chosen zephyr,display. */
	(void)remappr_oled_init();
#endif
#endif

	return 0;
}

#if defined(CONFIG_REMAPPR_RGB_LED)
/* Start the LED render loop, apply the per-key map from the stored config, and
 * seed a visible boot effect. Must run after the engine is up (reads the active
 * layer) and after cfg_store is initialized (read by rgb_apply_from_store).
 * remappr_rgb_led_init() is idempotent, so a prior module-manager init is fine.
 * Shared by both entry points. */
static void kb_rgb_boot_seed(void)
{
	(void)remappr_rgb_led_init();
	rgb_apply_from_store();
	rgb_last_layer = remappr_engine_active_layer(&engine);
	remappr_rgb_led_set_layer(rgb_last_layer);

	/* Seed a default effect so the strip is visibly alive on boot even with
	 * no pushed config. A per-key map (when present) takes render priority,
	 * so this only shows on a fresh / config-less node. Skipped when a state is
	 * already latched (a cluster RGB_SYNC that arrived once the node bus came
	 * up), which must not be overridden and re-flooded by this default. */
	if (!remappr_rgb_led_current(NULL)) {
		const struct remappr_rgb_sync boot_fx = {
			.effect = REMAPPR_RGB_RAINBOW,
			.hue = 0U,
			.sat = 255U,
			.val = 24U, /* dim default — 14 WS2812 at full are bright/draw a lot */
			.speed = 2U, /* ~5 s per full hue cycle (phase = dt*(speed+1)>>6) */
		};

		(void)remappr_rgb_led_set(&boot_fx);
	}
}
#endif

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)
/* Phase E svc mode: purge the shared input ingress and, when this board has a
 * fader channel + RGB, start the shared ADC slider poller feeding the
 * brightness sink. The input pump thread is already live (K_THREAD_DEFINE).
 * Shared by both entry points; idempotent. */
static void kb_input_start(void)
{
	(void)remappr_ui_input_svc_init();
#if defined(CONFIG_REMAPPR_RGB_LED)
	(void)remappr_ui_input_adc_init();
#endif
}
#endif

#if defined(CONFIG_REMAPPR_BOOT_SEQUENCE)

/* ---- Phase D: unified boot path (opt-in) --------------------------------
 *
 * keyboard_node is the reference migration to remappr_boot_run(): the same init
 * steps as the legacy path, but sequenced by the boot core (HAL -> caps ->
 * config -> role -> modules -> pipelines -> transports). The personality is the
 * app's KEYBOARD_NODE default (a stored config may declare it explicitly once
 * config_load is wired into boot). Enabled with CONFIG_REMAPPR_BOOT_SEQUENCE=y.
 */

#include <remappr/boot.h>

static int kb_boot_hal(void)
{
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* Latch a forced recovery before the boot path reads the counter, so holding
	 * the safe-boot button at power-on always lands in recovery. */
	if (remappr_safe_boot_button_pressed()) {
		(void)remappr_safe_mode_force_recovery(
			remappr_safe_mode_retained_backend());
	}
#endif
#if defined(KB_BENCH_FADER_INIT)
	kb_bench_fader_init();
#endif
	return 0;
}

/* Capabilities derived from the compiled feature set (kb_caps_bits(), shared
 * with the control plane), until a board declares a remappr,capabilities
 * devicetree node (CONFIG_REMAPPR_CAPABILITIES_DT). */
static const struct remappr_capabilities *kb_boot_caps(void)
{
	static struct remappr_capabilities caps;

	caps.bits = kb_caps_bits();
	return &caps;
}

static int kb_boot_pipelines(const struct remappr_role_output *role)
{
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* The boot path resolved RECOVERY iff the safe-mode counter tripped (or a
	 * forced request latched); record it before engine_setup() so the engine
	 * loads the safe blob. */
	kb_safe_mode = (role->personality == REMAPPR_PERSONALITY_RECOVERY);
#endif
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
	/* Label the output adapter with the personality the boot path resolved
	 * (RECOVERY in a recovery boot), so its action gate matches the keymap. */
	kb_adapter_personality = role->personality;
#endif
#if !defined(CONFIG_REMAPPR_SAFE_MODE_SVC) && !defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
	ARG_UNUSED(role);
#endif
	engine_setup();
	return 0;
}

static int kb_boot_transports(const struct remappr_role_output *role)
{
	ARG_UNUSED(role);

	int err = kb_start_transports();

	if (err) {
		return err;
	}
#if defined(CONFIG_REMAPPR_RGB_LED)
	/* The module manager already brought rgb_led's core up in the modules
	 * phase; this adds the app-specific per-key map + boot effect. */
	kb_rgb_boot_seed();
#endif
#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)
	kb_input_start();
#endif
	return 0;
}

static const struct remappr_boot_ops kb_boot_ops = {
	.hal_init = kb_boot_hal,
	.board_caps = kb_boot_caps,
	.pipelines_start = kb_boot_pipelines,
	.transports_start = kb_boot_transports,
	.default_personality = REMAPPR_PERSONALITY_KEYBOARD_NODE,
};

int main(void)
{
	LOG_INF("Remappr keyboard_node boot (unified)");

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* Wire the retained-RAM boot counter at runtime (the backend pointer is not
	 * a compile-time constant). boot_run then counts this attempt and resolves
	 * RECOVERY on a trip. */
	struct remappr_boot_ops ops = kb_boot_ops;

	ops.safe_mode_backend = remappr_safe_mode_retained_backend();
	(void)remappr_boot_run(&ops, KB_BOOT_STATE_OUT);
#else
	(void)remappr_boot_run(&kb_boot_ops, KB_BOOT_STATE_OUT);
#endif
	kb_run_loop();
	return 0;
}

#else /* legacy hand-rolled boot (default) */

int main(void)
{
	int err;

	LOG_INF("Remappr keyboard_node boot");

	/* Engine first: it initializes cfg_store (load_stored_config), which the
	 * control core needs, and must precede the control transport. */
	engine_setup();

	err = kb_start_transports();
	if (err) {
		return err;
	}

#if defined(CONFIG_REMAPPR_RGB_LED)
	kb_rgb_boot_seed();
#endif

#if defined(KB_BENCH_FADER_INIT)
	kb_bench_fader_init();
#endif
#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)
	kb_input_start();
#endif

	kb_run_loop();
	return 0;
}

#endif /* CONFIG_REMAPPR_BOOT_SEQUENCE */

#else /* !CONFIG_REMAPPR_BEHAVIOR — direct M1 path */

int main(void)
{
	int err;

	LOG_INF("Remappr keyboard_node boot");

	err = remappr_hid_init();
	if (err) {
		LOG_ERR("HID init failed (%d)", err);
		return err;
	}

	while (true) {
		struct kb_event kb_evt;
		int pos;

		k_msgq_get(&kb_msgq, &kb_evt, K_FOREVER);

		pos = code_to_position(kb_evt.code);
		if (pos < 0) {
			LOG_DBG("Unmapped input code %u", kb_evt.code);
			continue;
		}

		int16_t hid = input_to_hid_code(keymap[pos].input_code);

		remappr_hid_set_key((hid > 0) ? (uint8_t)hid : 0U, kb_evt.value != 0);

		err = remappr_hid_submit();
		if (err == -EAGAIN) {
			continue; /* host not ready yet */
		} else if (err) {
			LOG_WRN("HID report submit failed (%d)", err);
		}
	}

	return 0;
}

#endif /* CONFIG_REMAPPR_BEHAVIOR */

#else /* !CONFIG_REMAPPR_HID */

int main(void)
{
	LOG_INF("Remappr keyboard_node boot");
	return 0;
}

#endif /* CONFIG_REMAPPR_HID */
