/*
 * Remappr keyboard_node — app control plane (RUCP / §19 sealed control).
 *
 * Split from main.c (see kb_internal.h). Owns the control core + auth session and
 * serves app requests over every compiled transport: the local USB/BLE vendor-HID
 * control interfaces and, relay-only, the 2.4 GHz dongle relay (RUCP §6). It wires
 * the layer / keymap-layout / diagnostics ops to the one engine + config store,
 * activates a freshly COMMITed blob (control_activate), runs the cross-transport
 * session-owner guard, fragments oversized universal replies (§9.2), and fans live
 * input to local transports (control_emit_input). REMAPPR_HAVE_CONTROL /
 * REMAPPR_HAVE_LOCAL_CONTROL_TX are computed in kb_internal.h so the run loop +
 * boot agree. The engine, config pools/store/keymap, the per-key RGB re-apply and
 * the boot verdict are reached through the internal header.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#if defined(CONFIG_REMAPPR_CONFIG_CONSUMERS)
#include <remappr/config_consumer.h>
#endif
#if defined(CONFIG_REMAPPR_HOST_VALUES)
#include <remappr/host_values_svc.h>
#endif
#if defined(CONFIG_REMAPPR_POWER)
#include <remappr/power_svc.h> /* TBL_POWER */
#endif
#include <zephyr/sys/byteorder.h> /* sys_get_le32: read a committed blob's config_version */

#include "kb_internal.h"

#if defined(CONFIG_REMAPPR_HID) && defined(CONFIG_REMAPPR_BEHAVIOR) && \
	defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)

#include <remappr/config_store.h>
#include <remappr/config_blob.h>
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h> /* relay-only control: poll + reply over the 2.4 GHz link (§6) */
#endif
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
#include <remappr/safe_mode.h> /* §19 rebind presence + post-COMMIT mark-good */
#endif
#if defined(CONFIG_REMAPPR_HAPTIC_SVC)
#include <remappr/haptic_svc.h> /* HAPTIC_PULSE (§18) -> §7 cluster-wide fire */
#endif
#if defined(CONFIG_REMAPPR_OLED)
#include <remappr/oled.h> /* SET_DISPLAY (§18) -> §7 cluster-wide push */
#endif
#if defined(CONFIG_REMAPPR_BLE)
#include <remappr/ble.h> /* §13 profile slots: the manager + its action sink */
#endif
#if defined(CONFIG_REMAPPR_RGB_LED)
#include <remappr/rgb_led.h> /* SET_RGB (§18) -> §7 cluster-wide flood */
#endif
#if defined(CONFIG_REMAPPR_DIAGNOSTICS_SVC) && defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
#include <remappr/boot.h>
#endif
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
#include <remappr/personality_adapter.h> /* COMMIT-failure: drop the old §F bindings */
#endif
#if defined(CONFIG_REMAPPR_BATTERY)
#include <remappr/battery_svc.h> /* GET_DIAGNOSTICS v2 battery_soc */
#endif
#include <remappr/keymap_parse.h> /* struct remappr_key_geom for GET_KEY_LAYOUT */
#if defined(CONFIG_REMAPPR_INPUT_LAYOUT_DT)
#include <remappr/input_layout_dt.h> /* GET_INPUT_LAYOUT (input-layout plan §2) */
#endif

LOG_MODULE_DECLARE(remappr_node, LOG_LEVEL_INF);

#if defined(REMAPPR_HAVE_CONTROL)

#include <remappr/control.h>
#if defined(CONFIG_REMAPPR_PART)
#include <remappr/part_registry.h>
#endif
#include <remappr/capabilities.h> /* board hw-caps for the universal GET_PERSONALITY_MAP */
#include <remappr/control_usb.h> /* event-frame constants, shared by all transports */
#include <remappr/control_frag.h> /* §9.2 FRAG: fragment an oversized universal reply */
#if defined(CONFIG_REMAPPR_CONTROL_AUTH)
#include <remappr/control_auth.h> /* §19 session, bond store, rebind window */
#endif
#include <remappr/node_proto.h>
#if defined(CONFIG_REMAPPR_NODE_BUS)
#include <remappr/node_bus.h> /* §N4b-3 cluster-diag source + role-transition event */
#endif
#if defined(CONFIG_REMAPPR_BLE_CONTROL)
#include <remappr/ble_control.h>
#endif
#if defined(CONFIG_REMAPPR_DIAGNOSTICS_SVC)
#include <remappr/diagnostics_svc.h> /* GET_DIAGNOSTICS source (§20) */
#endif

#include <app_version.h>

/* One frame cap serves every transport (USB report = BLE frame = 64 B). */
#define CONTROL_FRAME_CAP 64

/* Assembly buffer for a universal (0xE2) reply before §9.2 fragmentation: a
 * GET_MANIFEST / GET_PERSONALITY_MAP, and now a plaintext GET_KEY_LAYOUT (a whole
 * key matrix), can exceed one frame, so the core builds the whole reply here and
 * remappr_control_frag_send() splits it into CONTROL_FRAME_CAP frames. Legacy and
 * sealed replies are kept to one frame (the dispatch calls below pass
 * CONTROL_FRAME_CAP, not this), so only plaintext universal frames ever fragment.
 *
 * Sized so a layout reply fragments into no more than the radio reply FIFO depth
 * (REMAPPR_LINK_CTRL_FIFO_DEPTH): (320-9)/(64-9) = 6 frames <= 8, i.e. up to ~18
 * keys per dispatch. A board with more keys just re-issues GET_KEY_LAYOUT at the
 * next start offset (the host loops start += count), so nothing truncates. */
#define CONTROL_DISPATCH_CAP 320

static struct remappr_control control;

#if defined(CONFIG_REMAPPR_CONTROL_AUTH)
/* One auth session shared by every control transport (§19). */
static struct remappr_control_auth control_auth;

/* Transport-agnostic owner of the live auth session. Because the session is one
 * global struct, a handshake (BEGIN/FINISH) arriving on one transport must not
 * tear down a session another transport established. Each transport passes a
 * distinct sentinel token; while a session is active only its owner may drive a
 * new handshake. NULL = no owner (session idle), so any transport may claim it. */
/* __maybe_unused: a given build wires only the transports it has (e.g. a
 * USB-only STM32 node never expands CTRL_OWNER_BLE/RADIO), so some tags are
 * legitimately unreferenced — but all three must exist for the macros below. */
static const char ctrl_owner_usb_tag __maybe_unused;
static const char ctrl_owner_ble_tag __maybe_unused;
static const char ctrl_owner_radio_tag __maybe_unused;
#define CTRL_OWNER_USB (&ctrl_owner_usb_tag)
#define CTRL_OWNER_BLE (&ctrl_owner_ble_tag)
/* One token for all host-via-dongle control traffic (§6.4): a node reached
 * through the dongle sees exactly one session, since per-(origin,target) token
 * minting belongs on the DONGLE — the node IS the single endpoint here. */
#define CTRL_OWNER_RADIO (&ctrl_owner_radio_tag)
static const void *ctrl_session_owner;
#else
/* No auth: the owner guard is compiled out, but the transports still pass a
 * token to control_dispatch_one, so give the macros a harmless value. */
#define CTRL_OWNER_USB NULL
#define CTRL_OWNER_BLE NULL
#define CTRL_OWNER_RADIO NULL
#endif

#if defined(CONFIG_REMAPPR_CONTROL_AUTH_SVC)
/* FINISH bond policy over the §19 trust set (multi-bond). A host already in
 * the set is accepted (ENFORCE against its own key); a presence-authorized bind
 * window, or a factory-fresh device with no bonds, allows a TOFU bind (added to
 * the set); an unknown host outside a window — or an unreadable bond store — is
 * refused. FAILS CLOSED: never downgrade a bonded device to accept-any-host. */
static enum remappr_control_bond_verdict kb_auth_bond_policy(void *ctx,
							     const uint8_t presented[32],
							     uint8_t out[32])
{
	ARG_UNUSED(ctx);

	int rc = remappr_control_auth_bond_match(presented);

	if (rc == 1) {
		/* Member of the trust set: pin FINISH to exactly this key. */
		memcpy(out, presented, 32);
		return REMAPPR_CONTROL_BOND_ENFORCE;
	}
	if (rc == 0) {
		return REMAPPR_CONTROL_BOND_TOFU; /* factory-fresh: bind first host */
	}
	if (rc == -ENOENT && remappr_control_bind_active()) {
		return REMAPPR_CONTROL_BOND_TOFU; /* presence bind: add this host */
	}
	return REMAPPR_CONTROL_BOND_DENY; /* unknown host / unreadable store */
}

static void kb_auth_on_bound(void *ctx, const uint8_t peer[32])
{
	ARG_UNUSED(ctx);
	/* A TOFU bind spends the presence window regardless of whether the store
	 * succeeds — otherwise a flaky write would leave the window open for a
	 * second bind (one added host per window). A no-op on the factory path. */
	remappr_control_bind_consumed();
	if (remappr_control_auth_bond_add(peer) == 0) {
		LOG_INF("Control host bonded (added to trust set)");
	} else {
		/* The bond did not persist. Do NOT keep an established-but-unpersisted
		 * session: after a reboot bond_match() would miss this host and the
		 * next FINISH would be refused anyway — worse, on an empty store the
		 * device would TOFU-bind the next host (silent accept-any-host). Fail
		 * closed by dropping the session so the host must re-FINISH once the
		 * store works — the invariant "a bonded session has a persisted bond"
		 * holds across reboots. */
		LOG_ERR("Control bond store failed; rejecting session (fail closed)");
		remappr_control_auth_reset(&control_auth);
	}
}

static const struct remappr_control_auth_hooks kb_auth_hooks = {
	.bond_policy = kb_auth_bond_policy,
	.on_bound = kb_auth_on_bound,
	.ctx = NULL,
};
#endif

/* A committed blob passed the store's validation but not the keymap decode. The
 * decode fills cfg_pools IN PLACE and can stop partway (a later table over its
 * cap, a bad reference), so the pools the engine is running are now a mix of the
 * old and the rejected config, and the commit already replaced the blob the
 * autocorrect dictionary points into. Move the engine onto the built-in
 * (devicetree) keymap and drop every table bound from the old blob. The control
 * core then reverts the store to the previous config and activates it again
 * (h_commit), so this is only the state between the two.
 * (Decoding into a second pool set first would avoid the swap, at the cost of
 * doubling the ~17 KB of decode pools.) */
static void control_activate_fallback(struct remappr_engine *e)
{
	const struct remappr_keymap *km = kb_builtin_keymap();

	LOG_ERR("Committed config failed to decode; running the built-in keymap");
	remappr_engine_set_keymap(e, km);
	kb_apply_matrix_timing(km); /* built-in carries no override: DT defaults */
#if defined(CONFIG_REMAPPR_PART)
	(void)remappr_part_config_apply(NULL, 0);
#endif
#if defined(CONFIG_REMAPPR_POWER)
	remappr_power_svc_config_apply(NULL, 0);
#endif
#if defined(CONFIG_REMAPPR_CONFIG_CONSUMERS)
	remappr_config_consumers_apply(NULL, 0);
#endif
#if defined(CONFIG_REMAPPR_AUTOCORRECT)
	remappr_engine_set_autocorrect_dict(e, NULL, 0U);
	remappr_engine_set_autocorrect(e, false);
#endif
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
	remappr_personality_adapter_set_action_bindings(NULL, 0);
#endif
#if defined(CONFIG_REMAPPR_RGB_LED)
	remappr_rgb_led_set_keymap(NULL);
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	kb_apply_radio(NULL, 0U);
#endif
	kb_base_layer_restore(e);
}

/* COMMIT activation (§19): decode the freshly committed blob and hand the new
 * keymap to the engine. Runs in the main loop (where dispatch happens), so
 * remappr_engine_set_keymap()'s single-thread contract holds. */
static int control_activate(void *user, const uint8_t *blob, size_t len)
{
	struct remappr_engine *e = user;

	/* Flush in-flight tap-holds and macros while the pools still hold the
	 * behaviors and steps they point into; the decode below rewrites them. */
	remappr_engine_quiesce(e);
	if (remappr_config_decode_keymap(blob, len, &cfg_pools, &cfg_keymap) !=
	    REMAPPR_CONFIG_OK) {
		control_activate_fallback(e);
		return -1;
	}
	remappr_engine_set_keymap(e, &cfg_keymap);
	/* The keymap swap resets the engine's base layer; re-apply a persisted
	 * &setbasesaved choice exactly as boot does (the engine refuses a layer
	 * the new keymap no longer has). */
	kb_base_layer_restore(e);
	kb_apply_matrix_timing(&cfg_keymap);
#if defined(CONFIG_REMAPPR_RGB_LED)
	/* Re-decode the per-key RGB map from the same freshly-committed blob. */
	rgb_apply_blob(blob, len);
#endif
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
	/* §F: re-decode the semantic action bindings from the same blob and hand
	 * them to the personality adapter (additive overlay on the keymap). */
	kb_apply_action_bindings(blob, len);
#endif
#if defined(CONFIG_REMAPPR_PART)
	(void)remappr_part_config_apply(blob, len);
#endif
#if defined(CONFIG_REMAPPR_POWER)
	remappr_power_svc_config_apply(blob, len);
#endif
#if defined(CONFIG_REMAPPR_CONFIG_CONSUMERS)
	remappr_config_consumers_apply(blob, len);
#endif
#if defined(CONFIG_REMAPPR_HID_MOUSE)
	/* §15: re-decode the pointer settings from the same freshly-committed blob.
	 * kb_apply_mouse has always documented itself as running "on boot load and
	 * on every COMMIT" — the COMMIT half was simply never called, so an app that
	 * edited the CPI or the accel curve saw nothing until the next reboot. */
	kb_apply_mouse(blob, len);
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	/* Device-config plan, step 2: the radio link settings (TBL_RADIO), live;
	 * a split build forwards them to the coprocessor right away. */
	kb_apply_radio(blob, len);
#endif
#if defined(CONFIG_REMAPPR_NODE_BUS)
	/* The cluster tables (PSK, link profile, forwarding mode, cluster map)
	 * take effect now too, as they do at boot; only the node role still waits
	 * for a reboot (it needs the roster handover). */
	kb_apply_cluster_tables(blob, len, cfg_keymap.num_positions);
#endif
#if defined(CONFIG_REMAPPR_AUTOCORRECT)
	/* §5.2-E: re-bind the dictionary from the same freshly-committed blob.
	 * Without this a pushed dictionary did not take effect until the next
	 * reboot — and the boot path did not bind it either. */
	kb_apply_autocorrect(blob, len);
#endif
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* A freshly committed config is presumed good: clear any boot-counter trip
	 * (so a host re-flash exits recovery on the next boot) and record its
	 * config_version as last-known-good. If the new config is also bad, the
	 * counter simply re-trips. config_version sits at blob offset 8. */
	{
		uint32_t cfg_ver = (len >= 12U) ? sys_get_le32(&blob[8]) : 0U;

		(void)remappr_safe_mode_mark_good(
			remappr_safe_mode_retained_backend(), cfg_ver);
	}
#endif
	LOG_INF("Activated app-pushed config (engine gen %u)",
		remappr_engine_generation(e));
	return 0;
}

/* Runtime layer ops (§28, M12.4): the app switches the base layer and reads the
 * live layer state straight off the one engine instance. Runs on the main loop
 * thread (where dispatch happens), so the engine's single-thread contract holds. */
static int control_layer_set_base(void *user, uint8_t layer)
{
	struct remappr_engine *e = user;

	return remappr_engine_set_base_layer(e, layer) ? 0 : -1;
}

static void control_layer_get_state(void *user, uint8_t *base, uint8_t *active,
				    uint8_t *count)
{
	struct remappr_engine *e = user;

	*base = remappr_engine_base_layer(e);
	*active = remappr_engine_active_layer(e);
	*count = remappr_engine_num_layers(e);
}

static const struct remappr_control_layer_ops control_layer_ops = {
	.set_base = control_layer_set_base,
	.get_state = control_layer_get_state,
};

/* Unicode input-method ops (§5.2-E). The engine types &unicode codepoints as a
 * per-OS keystroke sequence; which one is a property of the host the node is
 * plugged into, so the app owns it as a persisted setting and the engine only
 * holds the current selection. Every method the engine can build is offered —
 * they need no board support, only the right host-side configuration. */
#define KB_UNICODE_SUPPORTED_MASK                                              \
	((1U << REMAPPR_UNICODE_NONE) | (1U << REMAPPR_UNICODE_LINUX) |        \
	 (1U << REMAPPR_UNICODE_MACOS) | (1U << REMAPPR_UNICODE_WINDOWS) |     \
	 (1U << REMAPPR_UNICODE_WINCOMPOSE))

static void control_unicode_get(void *user, uint8_t *mode, uint8_t *supported)
{
	struct remappr_engine *e = user;

	*mode = (uint8_t)remappr_engine_unicode_mode(e);
	*supported = (uint8_t)KB_UNICODE_SUPPORTED_MASK;
}

static int control_unicode_set(void *user, uint8_t mode)
{
	struct remappr_engine *e = user;

	if (mode > REMAPPR_UNICODE_WINCOMPOSE) {
		return -EINVAL; /* -> ERR_ARG; never type an unknown sequence */
	}
	remappr_engine_set_unicode_mode(e, (enum remappr_unicode_mode)mode);
	kb_unicode_mode_persist(mode);
	return 0;
}

static const struct remappr_control_unicode_ops control_unicode_ops = {
	.get = control_unicode_get,
	.set = control_unicode_set,
};

/* Keymap/layout ops (§5.3): expose the board's devicetree keymap so the app can
 * fetch GET_KEY_LAYOUT and render the physical board. The geometry is the table
 * layout_build() resolved from the remappr,keymap DT node (position == index),
 * so @p user is unused. Runs on the main loop thread where dispatch happens. */
static uint16_t control_keymap_count(void *user)
{
	ARG_UNUSED(user);
	return (uint16_t)KB_NUM_POSITIONS;
}

static int control_keymap_get(void *user, uint16_t idx,
			      struct remappr_keymap_pos *out)
{
	ARG_UNUSED(user);

	if (idx >= KB_NUM_POSITIONS) {
		return -1;
	}
	/* keycode = the position's default (built-in layer 0) HID usage — the key's
	 * label for the app to render (one keycode namespace, §5.3). It comes from
	 * the engine cell grid built at boot (eng_cells[0..positions) is layer 0);
	 * 0 when the layer-0 action carries no tap usage (a layer / composite key).
	 * Geometry was filled by layout_build() from the `placement` array. */
	const struct remappr_key_geom *g = kb_key_geom(idx);

	out->keycode = eng_cells[idx].tap;
	out->x = g->x;
	out->y = g->y;
	out->w = g->w;
	out->h = g->h;
	out->rotation = g->rotation;
	out->rotx = g->rotx;
	out->roty = g->roty;
	return 0;
}

/* GET_KEYMAP_BOUNDS (§5.4): the engine layer capacity, the count of layers the
 * board actually defines, and the position count — so the app knows how many
 * layers it may fill. A board with no layer nodes still runs one (the §24
 * always-types fallback), so report at least 1 active. */
static void control_keymap_bounds(void *user, uint8_t *max_layers,
				  uint8_t *active_layers, uint16_t *num_positions)
{
	ARG_UNUSED(user);
	*max_layers = (uint8_t)KB_MAX_LAYERS;
	*active_layers = (KB_NUM_LAYER_NODES > 0) ? (uint8_t)KB_NUM_LAYER_NODES : 1U;
	*num_positions = (uint16_t)KB_NUM_POSITIONS;
}

static const struct remappr_control_keymap_ops control_keymap_ops = {
	.count = control_keymap_count,
	.get = control_keymap_get,
	.bounds = control_keymap_bounds,
};

#if defined(CONFIG_REMAPPR_INPUT_LAYOUT_DT)
/* GET_INPUT_LAYOUT (input-layout plan §2): every keymap position as a KEY input
 * (the same geometry GET_KEY_LAYOUT serves), then whatever the board declares
 * in remappr,input-layout. The wire rotation is signed, so a key turned past
 * 180° goes the other way round. */
static int input_key_geom(void *user, uint16_t pos, struct remappr_input_def *out)
{
	ARG_UNUSED(user);

	const struct remappr_key_geom *g = kb_key_geom(pos);

	if (g == NULL) {
		return -1;
	}
	out->x = g->x;
	out->y = g->y;
	out->w = g->w;
	out->h = g->h;
	out->rot = (int16_t)(g->rotation > 18000U ? (int32_t)g->rotation - 36000
						 : (int32_t)g->rotation);
	out->rotx = g->rotx;
	out->roty = g->roty;
	return 0;
}

/* A declared input's `press` (an encoder's push) is the key reporting that
 * code: its engine position. */
static int input_code_position(void *user, uint16_t code)
{
	ARG_UNUSED(user);
	return code_to_position(code);
}

static struct remappr_input_table kb_inputs = {
	.form = REMAPPR_INPUT_FORM_PERSONALITY,
	.key_count = (uint16_t)KB_NUM_POSITIONS,
	.key_geom = input_key_geom,
	.code_position = input_code_position,
};
#endif

#if defined(CONFIG_REMAPPR_DIAGNOSTICS_SVC)
/* GET_DIAGNOSTICS source (§20): gather the live values into a snapshot. Runs on
 * the dispatch thread, so it reports that thread's stack high-water. */
static int kb_diag_fill(void *user, struct remappr_diagnostics *out)
{
	ARG_UNUSED(user);

	struct remappr_diag_sources src = {
		.store = &cfg_store,
		.watch_thread = k_current_get(),
	};

	/* Per-pool headroom, for the config the engine is actually running: after a
	 * COMMIT-decode fallback the engine is on the built-in keymap and cfg_pools
	 * hold a half-decoded blob, so report nothing rather than that. */
	if (engine.km == &cfg_keymap) {
		src.keymap = &cfg_keymap;
		src.pools = &cfg_pools;
	}
#if defined(CONFIG_REMAPPR_BATTERY)
	struct remappr_battery_reading br;

	if (remappr_battery_svc_get(&br) == 0) {
		src.battery_soc = &br.soc_percent;
	}
#endif

#if defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
	src.boot = &kb_boot_state;
#endif
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	src.safe = remappr_safe_mode_retained_backend();
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	/* §20 v2 link state: a wireless node reports up/down from the radio link. */
	uint8_t link = remappr_radio_ready() ? (uint8_t)REMAPPR_DIAG_LINK_UP
					     : (uint8_t)REMAPPR_DIAG_LINK_DOWN;
	src.link_state = &link;
#endif

	remappr_diagnostics_collect(&src, out);
	return 0;
}
#endif

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
/* UNPAIR_RADIO hook (P1 node re-pair): forget the bonded dongle and re-arm for a
 * fresh pair. Same core path as the &unpair system behavior (kb_sinks.c); on a
 * split tier the radio core relays it to the coprocessor over SPI. Owner-sealed
 * at the control layer, so this only runs after a §19 possession proof. */
static int kb_control_unpair(void *user)
{
	ARG_UNUSED(user);
	return remappr_radio_unpair();
}
#endif

#if defined(CONFIG_REMAPPR_HAPTIC_SVC)
/* HAPTIC_PULSE (§18): fire the decoded trigger cluster-wide — §7 flood +
 * self-apply. A bad effect id is the handler's -EINVAL -> ERR_INVALID. */
static int kb_control_haptic(void *user, uint8_t effect, uint8_t intensity,
			     uint16_t duration_ms)
{
	ARG_UNUSED(user);

	struct remappr_haptic_trigger t = {
		.effect = effect,
		.intensity = intensity,
		.duration_ms = duration_ms,
	};

	return remappr_haptic_fire(&t);
}
#endif

#if defined(CONFIG_REMAPPR_RGB_LED)
/* SET_RGB (§7/§18): the app sends only the effect state — the firmware owns the
 * epoch clock — so hand it straight to the §7 RGB service, which bounds-checks
 * the effect id, stamps (or preserves) the cluster epoch and floods the state
 * downstream. An unknown effect returns -EINVAL, which the core maps to
 * ERR_INVALID. */
static int kb_control_rgb(void *user, uint8_t effect, uint8_t hue, uint8_t sat,
			  uint8_t val, uint8_t speed)
{
	ARG_UNUSED(user);

	const struct remappr_rgb_sync s = {
		.effect = effect,
		.hue = hue,
		.sat = sat,
		.val = val,
		.speed = speed,
	};

	return remappr_rgb_led_set(&s);
}
#endif

#if defined(CONFIG_REMAPPR_OLED)
/* SET_DISPLAY (§18): decode the raw DISPLAY_DATA body and push it cluster-wide
 * (§7 flood + self-apply). A bad slot / oversized text -> ERR_INVALID. */
static int kb_control_display(void *user, const uint8_t *body, uint16_t len)
{
	ARG_UNUSED(user);

	struct remappr_display_data d;

	if (remappr_display_decode(body, len, &d) != 0) {
		return -1;
	}
	return remappr_oled_show(&d);
}
#endif

/* GET_ERROR_COUNTERS (§20): snapshot the radio-link error counters. On a
 * build without a readable radio (wired-only, or the split-tier SPI backend
 * whose counters live on the coprocessor) the snapshot stays zeroed with
 * radio_valid false — the verb still answers, honestly empty. */
static int kb_err_counters_fill(void *user,
				struct remappr_control_err_counters *out)
{
	ARG_UNUSED(user);
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	out->radio_valid = remappr_radio_error_counters(&out->mic_fail,
							&out->tx_chan_fail,
							&out->link_resync) == 0;
	out->relay_valid = remappr_radio_relay_stats(out->relay) == 0;
#else
	ARG_UNUSED(out);
#endif
	return 0;
}

#if defined(CONFIG_REMAPPR_NODE_BUS)
/* GET_CLUSTER_DIAG (§N4b-3): this node's cluster role + each node-bus peer's role
 * status (from the §N4b-2 HELLO caps + HEARTBEAT ROLE_STATUS tail). */
static int kb_cluster_diag_fill(void *user,
				struct remappr_control_cluster_diag *out)
{
	ARG_UNUSED(user);

	out->local_role = remappr_node_bus_is_main() ? 1U : 0U;
	out->local_flags = 0U; /* reserved (BUSY etc. once election lands) */
	out->local_term = 0U;  /* reserved until election */

	uint8_t n = remappr_node_bus_port_count();

	if (n > REMAPPR_CONTROL_CLUSTER_DIAG_MAX_PEERS) {
		n = REMAPPR_CONTROL_CLUSTER_DIAG_MAX_PEERS;
	}
	out->peer_count = n;

	for (uint8_t i = 0; i < n; i++) {
		struct remappr_node_bus_peer_status ps;

		if (remappr_node_bus_peer_status(i, &ps) != 0) {
			continue;
		}
		out->peers[i].role = ps.role;
		out->peers[i].term = ps.term;
		out->peers[i].hb_flags = ps.flags;
		out->peers[i].ready = ps.ready;
		out->peers[i].seen = ps.seen;
	}
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c: the coordinator's mode-A RX drop counts (0 on a follower / mode-B). */
	kb_cluster_modea_drops(&out->modea_drops_no_node, &out->modea_drops_oob);
#endif
	return 0;
}

/* Set by the role observer (node_bus thread), consumed by control_poll() on the
 * dispatch thread, which owns the control core (event sequence, subscriptions)
 * and the transports' TX — so the event is encoded where they are. */
static atomic_t kb_role_event_pending;

/* Role-transition observer (§N4b-3). Runs on the node_bus thread: resets the
 * forwarding caches here (both are thread-safe) and latches the host EVENT for
 * control_poll(). Dormant until a runtime role change fires (config-blob role is
 * boot-only; live flips arrive with the §6 election, N5). */
static void kb_role_event_cb(uint8_t role, void *user)
{
	ARG_UNUSED(user);

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	/* §5: tell the dongle too, or its roster keeps the role this node paired
	 * with (STANDALONE_MAIN) and GET_MASTER can name a follower or a mouse.
	 * The radio keeps its own output bits (USB/RADIO). */
	(void)remappr_radio_set_role(role);
#else
	ARG_UNUSED(role);
#endif

	/* §N5a: a runtime role change (degrade/rejoin) invalidates the follower
	 * forward edge-cache and the coordinator merge buffer — reset both so the
	 * new role starts from a clean report. No-ops on a boot-only role. */
	kb_node_bus_reset_forward();
	kb_coordinator_reset_remote();
	atomic_set(&kb_role_event_pending, 1);
	remappr_app_loop_wake(); /* control_poll() emits it on the run loop */
}

/* Push a RUCP UCH(EVENT) role event to any host subscribed via SUBSCRIBE_EVENTS;
 * lossy fire-and-forget, like the live-input telemetry. Dispatch thread only. */
static void kb_role_event_emit(void)
{
	uint8_t payload[REMAPPR_CONTROL_EVENT_ROLE_LEN] = {
		remappr_node_bus_is_main() ? 1U : 0U, /* role */
		0U,                                   /* flags reserved */
		0U, 0U,                               /* term LE reserved */
	};
	uint8_t frame[REMAPPR_CONTROL_USB_REPORT_LEN];

	size_t n = remappr_control_encode_event(&control, REMAPPR_NS_COMMON,
						REMAPPR_CONTROL_EVT_CLASS_ROLE,
						REMAPPR_CONTROL_EVENT_ROLE,
						payload, sizeof(payload),
						frame, sizeof(frame));
	if (n == 0U) {
		return; /* no host subscribed to the ROLE class */
	}
#if defined(CONFIG_REMAPPR_CONTROL_USB)
	(void)remappr_control_usb_send_frame(frame, n);
#endif
#if defined(CONFIG_REMAPPR_BLE_CONTROL)
	(void)remappr_ble_control_send_frame(frame, n);
#endif
}
#endif /* CONFIG_REMAPPR_NODE_BUS */

/* Wire the control dispatch core to every compiled transport. cfg_store is
 * already initialized by load_stored_config(); the USB interface must be
 * registered before remappr_hid_init() enables the shared usbd device (the BLE
 * GATT service is static, so it needs no setup here). */
void control_setup(void)
{
	/* Non-const so the universal GET_PERSONALITY_MAP (RUCP §7.2) can report this
	 * node's identity: a keyboard NODE, with the board's hardware-capability
	 * bitmask. These fields feed only that verb — the 16-byte GET_DEVICE_INFO
	 * reply is unchanged. */
	static struct remappr_device_info info = {
		.schema_version = REMAPPR_BLOB_READER_VERSION,
		.fw_major = APP_VERSION_MAJOR,
		.fw_minor = APP_VERSION_MINOR,
		.fw_patch = APP_PATCHLEVEL,
		.hw_rev = 0,
		.role = REMAPPR_ROLE_NODE,
		.personality = REMAPPR_PERSONALITY_KEYBOARD_NODE,
	};

	info.hw_caps = kb_caps_bits();
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* In recovery the keyboard runs the compiled-in safe blob, not the user's
	 * config: say so, so the app offers a re-flash instead of a keymap editor
	 * over a config that is not running (audit 2026-11 E #33). */
	if (kb_safe_mode) {
		info.personality = REMAPPR_PERSONALITY_RECOVERY;
	}
#endif

	remappr_control_init(&control, &info, &cfg_store, control_activate,
			     &engine);
	remappr_control_set_layer_ops(&control, &control_layer_ops, &engine);
	remappr_control_set_keymap_ops(&control, &control_keymap_ops, NULL);
#if defined(CONFIG_REMAPPR_INPUT_LAYOUT_DT)
	(void)remappr_input_layout_dt(&kb_inputs); /* extra inputs, if declared */
	remappr_control_set_input_ops(&control, &remappr_input_table_ops, &kb_inputs);
#endif
	remappr_control_set_unicode_ops(&control, &control_unicode_ops, &engine);
#if defined(CONFIG_REMAPPR_PART)
	remappr_part_control_wire(&control); /* a trackball, a touchpad, ... */
#endif
#if defined(CONFIG_REMAPPR_HOST_VALUES)
	remappr_host_values_control_wire(&control); /* what the host shows on screens */
#endif
#if defined(CONFIG_REMAPPR_HAPTIC_SVC)
	remappr_control_set_haptic_handler(&control, kb_control_haptic, NULL);
#endif
#if defined(CONFIG_REMAPPR_OLED)
	remappr_control_set_display_handler(&control, kb_control_display, NULL);
#endif
#if defined(CONFIG_REMAPPR_RGB_LED)
	remappr_control_set_rgb_handler(&control, kb_control_rgb, NULL);
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	/* P1 node re-pair: let the owner forget the bonded dongle over the sealed
	 * control session. Wireless nodes only — a wired-only node has no bond. */
	remappr_control_set_unpair(&control, kb_control_unpair, NULL);
#endif
#if defined(CONFIG_REMAPPR_DIAGNOSTICS_SVC)
	remappr_control_set_diag_source(&control, kb_diag_fill, NULL);
#endif
	remappr_control_set_err_counters_source(&control, kb_err_counters_fill,
						NULL);
#if defined(CONFIG_REMAPPR_NODE_BUS)
	/* §N4b-3: expose the cluster-diagnostics read verb and push role-transition
	 * events (both dormant on a node with no node-bus port). */
	remappr_control_set_cluster_diag_source(&control, kb_cluster_diag_fill,
						NULL);
	remappr_node_bus_set_role_cb(kb_role_event_cb, NULL);
#endif
#if defined(CONFIG_REMAPPR_CONTROL_AUTH)
	remappr_control_auth_reset(&control_auth);
	remappr_control_set_auth(&control, &control_auth);
#if defined(CONFIG_REMAPPR_CONTROL_AUTH_SVC)
	remappr_control_set_auth_hooks(&control, &kb_auth_hooks);
	/* Open the §19 rebind window if the safe-boot button is held at power-on.
	 * Done here (shared by both boot paths, before the first control_poll())
	 * rather than in the boot-sequence-only HAL hook. The presence reader is the
	 * safe-mode glue; a board without it has no presence source, so rebind is
	 * disabled there (a factory-fresh device still TOFU-binds the first host). */
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	remappr_control_bind_bootstrap(remappr_safe_boot_button_pressed());
#else
	remappr_control_bind_bootstrap(false);
#endif
#endif
#endif

#if defined(CONFIG_REMAPPR_CONTROL_USB)
	{
		int err = remappr_control_usb_init();

		if (err) {
			LOG_ERR("Control USB transport init failed (%d)", err);
		}
	}
#endif
}

#if defined(CONFIG_REMAPPR_BLE)
static int kb_profile_cmd(bool select, uint8_t idx)
{
	return select ? remappr_ble_select_profile(idx) : remappr_ble_clear_profile(idx);
}

void control_wire_profiles(void)
{
	struct remappr_profile_mgr *mgr = remappr_ble_profiles();

	if (mgr == NULL) {
		return; /* BLE init failed: leave the profile verbs reporting ERR_CMD */
	}

	/* The manager is the glue's own (one slot per bt_id/bond); the action sink is
	 * the same one the local profile-switch bindings already drive, so a host
	 * switch over the control plane and one from a key take the identical path. */
	remappr_control_set_profiles(&control, mgr, remappr_ble_apply_action, NULL);
	/* The manager races the BT RX callbacks; the glue's own select/clear take
	 * its lock, so the control verbs go through them. */
	remappr_control_set_profile_cmd(&control, kb_profile_cmd);
}
#endif

/* Dispatch one request from @p req/@p n and send the reply via @p send.
 * @p owner_token identifies the originating transport (CTRL_OWNER_USB/BLE) for
 * the cross-transport session-owner guard; ignored on no-auth builds.
 * @p relayed is true ONLY for the radio relay leg (CTRL_OWNER_RADIO), letting a
 * plaintext outer-UCH target_node != 0 through; the caller sets it explicitly
 * per transport (see below). */
static void control_dispatch_frame(const uint8_t *req, int n,
				   int (*send)(const uint8_t *, size_t),
				   const void *owner_token, bool relayed)
{
	uint8_t resp[CONTROL_DISPATCH_CAP];
	size_t rlen;

#if !defined(CONFIG_REMAPPR_CONTROL_AUTH)
	ARG_UNUSED(owner_token);
#endif

	/* @p relayed marks a frame off the radio relay leg (app -> dongle -> node):
	 * it may carry a plaintext outer-UCH target_node != 0 because the dongle
	 * routed it here on our short-id over the authenticated radio session, so the
	 * relay leg authenticates the target (N2b). Direct USB/BLE frames pass
	 * relayed=false and stay strict. Set per-transport by the caller — NOT
	 * inferred from owner_token, which aliases to NULL for every transport on
	 * no-auth builds (a local USB/BLE frame would then be mis-tagged relayed). */

#if defined(CONFIG_REMAPPR_CONTROL_AUTH)
	/* A handshake (BEGIN/FINISH) from a foreign transport may not tear down a
	 * session another transport owns: the session is one global struct, and a
	 * BEGIN resets it unconditionally. Refuse with ERR_AUTH while a session is
	 * active and owned by someone else; a foreign sealed/read frame cannot claim
	 * ownership (only a handshake does) and a foreign sealed frame fails to open
	 * anyway (it lacks the session key).
	 *
	 * A relayed handshake (§6) arrives universal-wrapped ([0xE2][UCH][0x60/0x61…]),
	 * so the guard must peek INSIDE the UCH, not just at req[0] — the pure
	 * predicate recognises both framings (and excludes the sealed forms). */
	bool is_handshake = remappr_ctrl_frame_is_handshake(req, (size_t)n);

	if (remappr_ctrl_owner_guard_blocks(
		    ctrl_session_owner, owner_token,
		    remappr_control_auth_active(&control_auth), is_handshake)) {
		resp[0] = req[0];
		resp[1] = (n >= 2) ? req[1] : 0U;
		resp[2] = REMAPPR_CTRL_ERR_AUTH;
		resp[3] = 0;
		resp[4] = 0;
		resp[5] = 0;
		(void)send(resp, REMAPPR_CONTROL_RESP_HDR_LEN);
		return;
	}

	if (n >= 1 && (uint8_t)req[0] == REMAPPR_CONTROL_UNIVERSAL_TAG) {
		/* Universal (RUCP) frame: the router peels the UCH and self-frames the
		 * reply (0xE2[+0xE1] prefix included). A plaintext 0xE2 frame MAY carry a
		 * handshake over the relay (§6) — the owner guard above already accounted
		 * for that by peeking inside the UCH (remappr_ctrl_frame_is_handshake), so
		 * a relayed BEGIN/FINISH claims/defends ownership just like the legacy
		 * path; a sealed 0xE2 frame is not a handshake and fails to open without
		 * the session key. */
		rlen = relayed
			? remappr_control_dispatch_universal_relayed(
				  &control, req, (size_t)n, resp, sizeof(resp))
			: remappr_control_dispatch_universal(
				  &control, req, (size_t)n, resp, sizeof(resp));
	} else if (n >= 1 && (uint8_t)req[0] == REMAPPR_CONTROL_SEALED_TAG) {
		/* Sealed envelope follows the tag. dispatch_sealed returns either a real
		 * sealed reply (>= envelope overhead) or, on an open failure, a short
		 * PLAINTEXT ERR_AUTH. Tag only the former so a host never mistakes the
		 * un-sealable error frame for a (mal-sized) envelope; the plaintext error
		 * goes back as-is (byte 0 == 0, distinct from any opcode/tag). */
		size_t s = remappr_control_dispatch_sealed(&control, req + 1,
							   (size_t)n - 1, resp + 1,
							   CONTROL_FRAME_CAP - 1);

		if (s >= REMAPPR_CTRL_AUTH_ENVELOPE_OVERHEAD) {
			resp[0] = REMAPPR_CONTROL_SEALED_TAG;
			rlen = s + 1U;
		} else if (s > 0U) {
			memmove(resp, resp + 1, s); /* untagged plaintext ERR_AUTH */
			rlen = s;
		} else {
			rlen = 0U;
		}
	} else {
		/* Plaintext: reads + handshake pass, mutating verbs report ERR_AUTH. */
		rlen = remappr_control_dispatch_gated(&control, req, (size_t)n, resp,
						      CONTROL_FRAME_CAP);
	}
#else
	if (n >= 1 && (uint8_t)req[0] == REMAPPR_CONTROL_UNIVERSAL_TAG) {
		rlen = relayed
			? remappr_control_dispatch_universal_relayed(
				  &control, req, (size_t)n, resp, sizeof(resp))
			: remappr_control_dispatch_universal(
				  &control, req, (size_t)n, resp, sizeof(resp));
	} else {
		rlen = remappr_control_dispatch(&control, req, (size_t)n, resp,
						CONTROL_FRAME_CAP);
	}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_AUTH)
	/* Resync the session owner: a handshake that ran claims the session for its
	 * transport; any path that left the session inactive (IDLE/FAILED) releases
	 * it so another transport may claim. A foreign read/sealed frame never
	 * claims — only a handshake does. */
	ctrl_session_owner = remappr_ctrl_owner_after_dispatch(
		ctrl_session_owner, owner_token,
		remappr_control_auth_active(&control_auth), is_handshake);
#endif

	if (rlen > 0U) {
		/* One frame if it fits, else a §9.2 FRAG chain over @p send. Legacy
		 * and sealed replies are always single-frame (capped above), so only
		 * an oversized universal reply fragments. */
		int err = remappr_control_frag_send(resp, rlen, CONTROL_FRAME_CAP,
						    send);

		if (err && err != -EAGAIN && err != -ENOTCONN) {
			LOG_WRN("Control response send failed (%d)", err);
		}
	}
}

static void control_dispatch_one(const uint8_t *req, int n,
				 int (*send)(const uint8_t *, size_t),
				 const void *owner_token, bool relayed)
{
#if defined(CONFIG_REMAPPR_NODE_BUS)
	/* §N5a: a request may erase/write a config slot (WRITE_CONFIG_BEGIN/CHUNK,
	 * COMMIT + activation) and stall this node for a while. Raise the BUSY
	 * heartbeat flag across the dispatch so a watcher extends its departure
	 * grace instead of failing over. Sealed frames cannot be classified before
	 * they are opened, so every dispatch is bracketed: the flag is a lock-free
	 * store, and a read sampled as BUSY only lengthens a grace window. */
	(void)remappr_node_bus_set_busy(true);
#endif
	control_dispatch_frame(req, n, send, owner_token, relayed);
#if defined(CONFIG_REMAPPR_NODE_BUS)
	(void)remappr_node_bus_set_busy(false);
#endif
}

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
/* Send a control reply back to the app via the dongle (RUCP §6 reply leg). */
static int radio_send_control_reply(const uint8_t *resp, size_t len)
{
	return remappr_radio_send_ctrl_reply(resp, len);
}
#endif

/* Service one pending control request per transport (non-blocking). */
void control_poll(void)
{
	uint8_t req[CONTROL_FRAME_CAP];
	int n;

#if defined(CONFIG_REMAPPR_NODE_BUS)
	if (atomic_cas(&kb_role_event_pending, 1, 0)) {
		kb_role_event_emit();
	}
#endif

#if defined(CONFIG_REMAPPR_BLE_CONTROL) && defined(CONFIG_REMAPPR_CONTROL_AUTH)
	/* The BLE control owner dropped (see ble_control.c): reset the session it
	 * owned, here on the dispatch thread — resetting the PSA session in the BLE
	 * disconnect callback would race the open/seal/handshake calls below. Only
	 * reset if BLE actually OWNED the auth session: a BLE peer that merely held
	 * the transport slot (e.g. issued a read) must not tear down a USB-owned
	 * session. Done before any dispatch so a USB host can claim the freed session
	 * this same tick. */
	if (remappr_ble_control_take_pending_reset() &&
	    ctrl_session_owner == CTRL_OWNER_BLE) {
		remappr_control_auth_reset(&control_auth);
		ctrl_session_owner = NULL;
	}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_USB)
	/* Every queued request, not one per pass: the loop sleeps until the
	 * next wake, and one wake may stand for several requests. */
	while ((n = remappr_control_usb_poll(req, sizeof(req))) > 0) {
		control_dispatch_one(req, n, remappr_control_usb_send,
				     CTRL_OWNER_USB, false);
	}
#endif
#if defined(CONFIG_REMAPPR_BLE_CONTROL)
	while ((n = remappr_ble_control_poll(req, sizeof(req))) > 0) {
		control_dispatch_one(req, n, remappr_ble_control_send,
				     CTRL_OWNER_BLE, false);
	}
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	/* App->dongle->node relayed control (RUCP §6): the link core decrypted a
	 * CTRL frame off the radio session; dispatch it and seal the reply uplink. */
	while ((n = remappr_radio_poll_ctrl(req, sizeof(req))) > 0) {
		/* N2b: no outer-target rewrite — control_dispatch_one routes a
		 * CTRL_OWNER_RADIO frame through the relayed universal entry, which
		 * accepts the dongle-routed target_node (authenticated by the relay). */
		control_dispatch_one(req, n, radio_send_control_reply,
				     CTRL_OWNER_RADIO, true);
	}
#endif
}

#if defined(REMAPPR_HAVE_LOCAL_CONTROL_TX)
/* Stream a live input event to the app (so it can show keys as they are pressed),
 * fanned to every connected transport. Encoded as a node_proto INPUT_EVENT
 * record — the same wire format the 2.4 GHz relay path carries — so the host
 * decodes one layout on every transport. */
void control_emit_input(uint16_t position, bool pressed)
{
	static uint8_t evt_seq;

	struct remappr_input_event ev = {
		.kind = REMAPPR_INPUT_KEY,
		.pressed = pressed,
		.seq = (uint8_t)(evt_seq++ & 0x7U),
		.src = 0U, /* local node */
		.input_id = position,
		.timestamp = (uint16_t)(now_us() >> 4), /* 16 µs ticks */
	};
	uint8_t rec[REMAPPR_INPUT_EVENT_LEN];

	if (remappr_input_event_encode(&ev, rec) != REMAPPR_NP_OK) {
		return;
	}
#if defined(CONFIG_REMAPPR_CONTROL_USB)
	(void)remappr_control_usb_send_event(REMAPPR_CONTROL_USB_EVT_INPUT, rec,
					     sizeof(rec));
#endif
#if defined(CONFIG_REMAPPR_BLE_CONTROL)
	(void)remappr_ble_control_send_event(REMAPPR_CONTROL_USB_EVT_INPUT, rec,
					     sizeof(rec));
#endif
}
#endif /* REMAPPR_HAVE_LOCAL_CONTROL_TX */

#endif /* REMAPPR_HAVE_CONTROL */

#endif /* CONFIG_REMAPPR_HID && CONFIG_REMAPPR_BEHAVIOR && CONFIG_REMAPPR_CONFIG_STORE_FLASH */
