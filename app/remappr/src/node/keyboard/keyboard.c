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
 * The node runtime (src/node/main.c) owns main(): it boots this function
 * through remappr_boot_run() with kb_boot_ops and runs kb_step() in its loop.
 * On boards without the HID path (e.g. native_sim, which has no USB controller
 * and no shield), the node logs its boot only — keeping the CI smoke build/run
 * green.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "node.h"

LOG_MODULE_REGISTER(remappr_node, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_HID)

#include <remappr/watchdog.h>
#include <remappr/device_runtime.h>
#include <remappr/hid.h>
#include <remappr/status_led.h> /* LINK LED follows the radio link (devicetree-declared) */
#include <remappr/slider.h> /* devicetree-declared analog sliders */

#if defined(CONFIG_REMAPPR_BLE)
#include <remappr/ble.h>
#endif

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif
#if defined(CONFIG_REMAPPR_POWER)
#include <remappr/power_svc.h>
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
#include <remappr/board_caps.h> /* kb_caps_bits(): boot caps + control map */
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
#include <remappr/config_blob.h> /* §5.3 own side range */
#endif
#if defined(CONFIG_REMAPPR_CLUSTER)
/* §5.10 late slack: whether this coordinator has a member. */
#include <remappr/cluster.h>
#include <remappr/node_bus.h>
#endif
#if defined(CONFIG_REMAPPR_NODE_BUS) && defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
/* The boot role push to the radio (end of kb_services_start): asks the node bus
 * whether this node is the main, in the election's role bits. Needed whatever
 * HID_STATE and POSITION_FWD are; before, a board with a node bus and a radio
 * link but neither of those did not compile. */
#include <remappr/node_bus.h>
#include <remappr/node_election.h>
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
#include <remappr/device_config.h>
#include <remappr/config_blob.h>

#endif /* CONFIG_REMAPPR_CONFIG_STORE_FLASH */

/* Step cadence while something steps per tick (a held pointer key, a forward
 * edge the bus refused). Engine deadlines are slept to exactly instead. */
#define KB_TICK_MS CONFIG_REMAPPR_KB_TICK_MS

/* Free-running u32 µs: wraps every ~71.6 min (like the node-bus cluster clock),
 * so every age/deadline derived from it is a modular difference, never `a > b`.
 * Real µs, not uptime ms × 1000: a forwarded edge's capture age (§5.10) is
 * sub-ms, and a ms clock read it as 0 or 1000 µs. */
uint32_t now_us(void) /* shared: kb_control control_emit_input timestamps */
{
	return (uint32_t)k_ticks_to_us_floor64(k_uptime_ticks());
}

/* Hardware-capability bitmask — the one source for the boot path's caps
 * (module gating) and the control plane's universal GET_PERSONALITY_MAP
 * (RUCP §7.2), so the two cannot drift. A keyboard always has its key matrix;
 * everything else (encoders, a pointer, USB HID, radio, RGB …) comes from the
 * board's devicetree and the build (input-layout plan §1). */
uint32_t kb_caps_bits(void)
{
	return REMAPPR_CAP_BUTTONS | REMAPPR_CAP_MATRIX | remappr_caps_runtime();
}

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)
/* The input pump thread lives in kb_input.c; the boot-time service init below
 * (kb_input_start) calls the shared UI input service directly. */
#include <remappr/ui_input_svc.h>
#endif

/* The slider service's binding hook (slider part design §4b): a slider move
 * resolved by the config's TBL_SLIDER for the layer active NOW, so the engine
 * first settles every key queued ahead of it (as for an encoder detent). A
 * follower's slider moves come through here too (remappr_slider_remote). */
static enum remappr_slider_result kb_slider_bind_engine(const struct remappr_slider_move *mv,
							struct remappr_slider_level *level)
{
	remappr_engine_pump(&engine, now_us());
	return remappr_engine_slider(&engine, mv, level);
}

/* One of THIS node's sliders moved: applied here, and on a mode-A link ALSO
 * forwarded upstream (slider cluster proposal A1) so the coordinator applies
 * it through the whole-cluster config. The local copy keeps this node right on
 * parent loss, as for keys; a move the bus refuses is dropped (the next one
 * carries the absolute position). */
static enum remappr_slider_result kb_slider_bind(const struct remappr_slider_move *mv,
						 struct remappr_slider_level *level)
{
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	if (remappr_node_bus_position_mode_active()) {
		const struct remappr_input_event sev = {
			.kind = REMAPPR_INPUT_SLIDER,
			.input_id = (uint16_t)(((uint16_t)mv->to << 8) | mv->slider),
		};

		(void)remappr_node_bus_submit_input(&sev);
	}
	/* §5.3: our sliders sit at our side's slice of the cluster slider space. */
	struct remappr_cluster_side_range own;
	struct remappr_slider_move at = *mv;

	kb_own_range(&own);
	at.slider = (uint8_t)(at.slider + own.slider_base);
	return kb_slider_bind_engine(&at, level);
#else
	return kb_slider_bind_engine(mv, level);
#endif
}

static void kb_handle_position(uint16_t pos, bool pressed, uint32_t time_us);
static void kb_engine_position(uint16_t pos, bool pressed, uint32_t time_us);

/* Route one queued raw event into the engine and its additive sinks: a key
 * position, a §4a encoder detent, or a follower's forwarded §F pointer edge. */
static void kb_handle_event(const struct kb_event *kb_evt)
{
	/* §F pointer edge forwarded by a follower (node-bus RX marshals it here so
	 * the pointer state has one owner, this thread). Checked before the encoder
	 * range, which its reserved code sits in. */
	if (kb_evt->code == REMAPPR_KB_POINTER_CODE) {
#if defined(CONFIG_REMAPPR_CLUSTER_MOTION)
		kb_pointer_remote_edge(KB_POINTER_EVT_SRC(kb_evt->value),
				       KB_POINTER_EVT_OP(kb_evt->value),
				       KB_POINTER_EVT_CODE(kb_evt->value),
				       KB_POINTER_EVT_PRESSED(kb_evt->value));
#else
		kb_pointer_action(KB_POINTER_EVT_OP(kb_evt->value),
				  KB_POINTER_EVT_CODE(kb_evt->value),
				  KB_POINTER_EVT_PRESSED(kb_evt->value), 0U);
#endif
		return;
	}

	/* A mode-A follower's slider move (slider cluster proposal A1), queued by
	 * the node-bus RX: its cluster slider index and position. Checked before
	 * the encoder range, which its codes sit above. */
	if (kb_evt->code >= REMAPPR_KB_SLIDER_BASE &&
	    kb_evt->code <= REMAPPR_KB_SLIDER_BASE + UINT8_MAX) {
		remappr_slider_remote((uint8_t)(kb_evt->code - REMAPPR_KB_SLIDER_BASE),
				      (uint8_t)kb_evt->value, kb_slider_bind_engine);
		return;
	}

	/* §4a encoder detent: its own code space, resolved against the keymap's
	 * encoder table rather than a key position. */
	if (kb_evt->code >= REMAPPR_KB_ENCODER_BASE) {
		uint8_t idx = (uint8_t)(kb_evt->code - REMAPPR_KB_ENCODER_BASE);
		/* A follower's detent comes resolved; ours shifts to our side (§5.3). */
		uint8_t at = (uint8_t)(kb_evt->code - REMAPPR_KB_CLUSTER_ENCODER_BASE);
		const bool own = kb_evt->code < REMAPPR_KB_CLUSTER_ENCODER_BASE;

		ARG_UNUSED(at); /* an image may neither bind nor forward a detent */
		ARG_UNUSED(own);
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
		if (own) {
			struct remappr_cluster_side_range r;

			kb_own_range(&r);
			at = (uint8_t)(idx + r.encoder_base);
		}
#else
		at = idx;
#endif
#if defined(CONFIG_REMAPPR_CONFIG_BLOB_ENCODERS)
		/* The binding is chosen by the active layer NOW, so let the engine
		 * settle every key queued ahead of this detent first (a held layer
		 * key earlier in the same burst must already be in effect). An
		 * image that decodes no encoder bindings has none to fire. */
		remappr_engine_pump(&engine, now_us());
		remappr_engine_encoder(&engine, at,
				       (enum remappr_encoder_dir)kb_evt->value);
#endif
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
		/* Mode A: a follower ALSO forwards the raw detent upstream — the
		 * coordinator fires the whole-cluster encoder table. Direction rides
		 * the pressed bit (1 = CW), the only two senses a detent has; the
		 * encoder SWITCH is an ordinary key and travels the position path.
		 * A detent the bus refuses (link not READY) is dropped: it carries
		 * no held state, so nothing is left stuck. */
		if (own && remappr_node_bus_position_mode_active()) {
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
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* A follower's key the coordinator already resolved to a cluster position. */
	if (kb_evt->code >= REMAPPR_KB_CLUSTER_POS_BASE) {
		kb_engine_position((uint16_t)pos, kb_evt->value != 0, kb_evt->time_us);
		return;
	}
#endif
	kb_handle_position((uint16_t)pos, kb_evt->value != 0, kb_evt->time_us);
}

/* One of THIS node's key edges, at its local position. */
static void kb_handle_position(uint16_t pos, bool pressed, uint32_t time_us)
{
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	struct remappr_cluster_side_range own;

	/* §5.3: our keys sit at our side's range of the cluster keymap. */
	kb_own_range(&own);
	kb_engine_position((uint16_t)(pos + own.position_base), pressed, time_us);
	/* §N4c mode-A: a follower on a negotiated position link ALSO forwards the
	 * RAW position upstream — the coordinator resolves the whole-cluster keymap.
	 * Additive: the engine above keeps this node ready to fall back to its
	 * own keymap on parent-loss (§5.2). No-op for a coordinator / mode-B link. */
	if (remappr_node_bus_position_mode_active() && kb_positions_forward()) {
		kb_node_bus_forward_position(pos, pressed, time_us);
	}
#else
	kb_engine_position(pos, pressed, time_us);
#endif
}

/* One key position edge into the engine and its additive sinks, at its
 * engine (cluster keymap) position. @p time_us is the capture time, 0 when
 * the edge carries none. */
static void kb_engine_position(uint16_t pos, bool pressed, uint32_t time_us)
{
	struct remappr_key_event ev = {
		.position = pos,
		.pressed = pressed,
		/* Local and forwarded mode-A events carry their capture time (see
		 * struct kb_event); only an unstamped one uses the arrival time. */
		.time_us = time_us != 0U ? time_us : now_us(),
	};
	(void)remappr_engine_post(&engine, &ev);
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
	/* §F additive overlay: also feed the raw edge to the semantic action
	 * bindings. Fires ALONGSIDE the engine (spec row 17 "ln additive path") — a
	 * position with a §F binding emits its pointer/consumer/system action on
	 * top of any keymap behavior; unbound positions no-op. */
	bool bound = remappr_personality_adapter_key(pos, pressed);
	(void)bound;
#endif
#if defined(REMAPPR_HAVE_LOCAL_CONTROL_TX)
	/* Mirror the physical press to the app's live view. */
	control_emit_input(pos, pressed);
#endif
}

/* Release the positions whose release found the input queue full. */
static void kb_release_lost(void)
{
	int pos;

	while ((pos = remappr_device_runtime_input_take_lost(&kb_input, KB_NUM_POSITIONS)) >= 0) {
		LOG_WRN("Position %d: release recovered from a full queue", pos);
		kb_handle_position((uint16_t)pos, false, 0U);
	}
}

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
static bool kb_marked_good;

/* Mark this boot good once it has run stably for a while — but NEVER in
 * recovery (recovery stays sticky until a host commits a new config or the
 * device is power-cycled), so a persistently bad config cannot auto-clear its
 * own trip. "Stable" is a delayed uptime milestone, not "transports came up",
 * so a config that faults seconds after boot is still caught by the counter on
 * the next reboot. */
static void kb_mark_good_poll(void)
{
	if (kb_safe_mode || kb_marked_good ||
	    k_uptime_get_32() < CONFIG_REMAPPR_SAFE_MODE_MARK_GOOD_MS) {
		return;
	}
	uint32_t good_ver = 0U;

#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
	(void)remappr_device_config_active(&good_ver); /* none active: 0 */
#endif
	(void)remappr_safe_mode_mark_good(remappr_safe_mode_retained_backend(),
					  good_ver);
	kb_marked_good = true;
}

/* µs until the boot is due to be marked good (FOREVER once done or never). */
static uint32_t kb_mark_good_wait_us(void)
{
	if (kb_safe_mode || kb_marked_good) {
		return REMAPPR_APP_LOOP_FOREVER_US;
	}
	return remappr_app_loop_until(now_us(),
				      CONFIG_REMAPPR_SAFE_MODE_MARK_GOOD_MS * 1000U);
}
#else
static inline void kb_mark_good_poll(void)
{
}

static inline uint32_t kb_mark_good_wait_us(void)
{
	return REMAPPR_APP_LOOP_FOREVER_US;
}
#endif /* CONFIG_REMAPPR_SAFE_MODE_SVC */

/* Something steps once per KB tick until it is done: a held move/scroll key,
 * a forward edge the bus refused, the bench profile report. */
static bool kb_loop_stepping(void)
{
#if defined(CONFIG_REMAPPR_NODE_BUS)
	if (remappr_cluster_fwd_pending()) {
		return true;
	}
#endif
	return kb_pointer_busy() || IS_ENABLED(CONFIG_REMAPPR_BEHAVIOR_PROFILE);
}

/* Awake (not asleep): the loop also polls what has no wake of its own — the
 * host-link replay of a report no host took, and the link LED. */
static bool kb_loop_awake(void)
{
#if defined(CONFIG_REMAPPR_POWER)
	return remappr_power_svc_level() < REMAPPR_POWER_SLEEP;
#else
	return true;
#endif
}

/* How long the run loop may sleep (audit 2026-11 #1): to the engine's next
 * deadline exactly, a KB tick while something steps, the housekeeping poll
 * while awake, and otherwise until an input event or a remappr_app_loop_wake()
 * (control request, slider move, role change). Asleep it does not wake at all. */
static uint32_t kb_loop_wait_us(void)
{
	const uint32_t now = now_us();
	uint32_t wait = kb_mark_good_wait_us();
	uint32_t dl;

	if (remappr_engine_next_deadline(&engine, now, &dl)) {
		wait = MIN(wait, remappr_app_loop_until(now, dl));
	}
	if (kb_loop_stepping()) {
		wait = MIN(wait, KB_TICK_MS * 1000U);
	}
	if (kb_loop_awake()) {
		wait = MIN(wait, CONFIG_REMAPPR_KB_IDLE_POLL_MS * 1000U);
	}
	return wait;
}

/* The settled-event loop: pull queued key events into the engine, fire due
 * deadlines, follow the active layer for per-key RGB, and service control +
 * bench inputs. Shared verbatim by the legacy and unified-boot entry points. */
/* One loop pass (the node runtime feeds the watchdog around it). */
static void kb_step(void)
{
	remappr_app_loop_wait(&kb_msgq, kb_loop_wait_us());

	struct kb_event kb_evt;
	int ret = k_msgq_get(&kb_msgq, &kb_evt, K_NO_WAIT);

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

	kb_release_lost();
#if defined(CONFIG_REMAPPR_CLUSTER)
	/* §5.10: hold combo / tap-hold decisions for a member's late edge, only
	 * while this coordinator has a member (an engine reload clears it). */
	remappr_engine_set_late_us(&engine, (remappr_node_bus_is_main() &&
					     remappr_cluster_member_count() != 0U)
						    ? CONFIG_REMAPPR_CLUSTER_LATE_US
						    : 0U);
#endif
	/* Drain the engine queue and fire any due deadlines. */
	remappr_engine_pump(&engine, now_us());

#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
	/* §5.4: advance the uplink hysteresis; a change switches the link now. */
	if (remappr_cluster_uplink_poll()) {
		kb_report_redrive();
	}
#endif
	kb_config_sync_poll(); /* §5.5: adopt a config the node bus pulled */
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
	remappr_cluster_fwd_retry();
#endif

	/* §F pointer: a held mouse-move / scroll key produces motion per tick,
	 * not per press. No-op while nothing pointer-ish is held. */
	kb_pointer_tick();

	kb_mark_good_poll();

#if defined(CONFIG_REMAPPR_SCREEN) && defined(CONFIG_REMAPPR_BEHAVIOR)
	kb_screen_follow(); /* a page may show the active layer */
#endif

#if defined(CONFIG_REMAPPR_BEHAVIOR) && defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH) && \
defined(CONFIG_REMAPPR_RGB_LED)
	/* Follow the engine's active layer so per-key colors track layer
	 * changes (momentary holds, app SET_BASE_LAYER, etc.). The per-key
	 * map lives in the stored config, so only with the flash store
	 * (kb_rgb.c, kb_internal.h). */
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

	/* Apply the sliders the board declares (`remappr,slider`) on THIS
	 * (engine) thread: TBL_SLIDER through the engine, a brightness
	 * change serialized with engine lighting. No-op without sliders. */
	remappr_slider_poll(kb_slider_bind);

#if defined(REMAPPR_HAVE_CONTROL)
	/* Service any app control request between events (same thread as
	 * the engine, so a COMMIT can activate a keymap safely). */
	control_poll();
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
#if defined(CONFIG_REMAPPR_POWER)
	/* Idle clock: inputs keep it awake; after the timeouts the parts and the
	 * radio sleep (never on external power). */
	(void)remappr_power_svc_start();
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
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	/* The boot role (Kconfig or the config's role_flags) never fires the role
	 * observer, so push it once: the radio paired as STANDALONE_MAIN. */
	(void)remappr_radio_set_role(remappr_node_bus_is_main()
					     ? (uint8_t)REMAPPR_ROLE_CLUSTER_MAIN
					     : (uint8_t)REMAPPR_ROLE_FOLLOWER);
#endif
#endif

	return 0;
}

#if defined(CONFIG_REMAPPR_RGB_LED)
/* Apply the per-key map from the stored config and seed a visible boot effect.
 * The module manager started the LED service (the render loop); without it
 * (a personality that does not ask for RGB) this only latches state. Must run
 * after the engine is up (reads the active layer) and after the config store is
 * open (read by rgb_apply_from_store). Shared by both entry points. */
static void kb_rgb_boot_seed(void)
{
#if defined(CONFIG_REMAPPR_BEHAVIOR) && defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
	/* The per-key map comes from the stored config; without the flash store
	 * there is none and the strip runs effects only. */
	rgb_apply_from_store();
	rgb_last_layer = remappr_engine_active_layer(&engine);
	remappr_rgb_led_set_layer(rgb_last_layer);
#endif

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
/* Phase E svc mode: purge the shared input ingress. The input pump thread is
 * already live (K_THREAD_DEFINE). Shared by both entry points; idempotent. */
static void kb_input_start(void)
{
	(void)remappr_ui_input_svc_init();
}
#endif

#if !defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
#error "the keyboard boots through remappr_boot_run() (CONFIG_REMAPPR_BOOT_SEQUENCE)"
#endif

/* ---- boot: remappr_boot_run() sequences these (ruling Q16) ---------------
 *
 * The boot core runs HAL -> caps -> config -> role -> modules -> pipelines ->
 * transports. Boot reads the stored config (kb_boot_config_load), checks it
 * against the board and takes the personality it declares; a config that
 * declares none (every one from before TBL_PERSONALITY) gets the app's
 * KEYBOARD_NODE default. The runtime modules (the parts, RGB, haptic, OLED)
 * start in the module phase, before the pipelines and the transports.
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
	return 0;
}

/* The board's capabilities (kb_caps_bits(), shared with the control plane). */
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
	/* The boot path already started the modules (rgb_led's core among them);
	 * this adds the app-specific per-key map + boot effect. */
	kb_rgb_boot_seed();
#endif
#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)
	kb_input_start();
#endif
	return 0;
}

/* What a stored config may bind beyond this board's own hardware: a cluster
 * coordinator binds the encoders and sliders of its followers (the store gate
 * allows the same, kb_config.c KB_ENCODER_SPACE / KB_SLIDER_SPACE). Without
 * this, boot refused a keymap that binds a follower's encoder on a board with
 * none. */
#if defined(CONFIG_REMAPPR_KB_CFG_CLUSTER_ENCODERS) && (CONFIG_REMAPPR_KB_CFG_CLUSTER_ENCODERS > 0)
#define KB_BOOT_CLUSTER_ENCODERS REMAPPR_CAP_ENCODERS
#else
#define KB_BOOT_CLUSTER_ENCODERS 0U
#endif
#if defined(CONFIG_REMAPPR_SLIDER_SVC) && (CONFIG_REMAPPR_SLIDER_REMOTE_MAX > 0)
#define KB_BOOT_CLUSTER_SLIDERS REMAPPR_CAP_SLIDERS
#else
#define KB_BOOT_CLUSTER_SLIDERS 0U
#endif

static const struct remappr_boot_ops kb_boot_ops = {
	.hal_init = kb_boot_hal,
	.board_caps = kb_boot_caps,
	.config_load = kb_boot_config_load,
	.pipelines_start = kb_boot_pipelines,
	.transports_start = kb_boot_transports,
	.default_personality = REMAPPR_PERSONALITY_KEYBOARD_NODE,
	.config_extra_caps = KB_BOOT_CLUSTER_ENCODERS | KB_BOOT_CLUSTER_SLIDERS,
};

const struct node_function node_function = {
	.name = "keyboard_node",
	.loop_name = "keyboard loop",
	.boot = &kb_boot_ops,
	.boot_state = KB_BOOT_STATE_OUT,
	.step = kb_step,
};


#endif /* CONFIG_REMAPPR_BEHAVIOR */

#else /* !CONFIG_REMAPPR_HID */

/* No HID path (native_sim): the node logs its boot only. */
const struct node_function node_function = {
	.name = "keyboard_node",
};

#endif /* CONFIG_REMAPPR_HID */
