/*
 * Remappr keyboard_node — app control plane (RUCP / §19 sealed control).
 *
 * Split from main.c (see kb_internal.h). Wires the keyboard's layer / keymap-
 * layout / diagnostics ops into the device config service's control core (the
 * config verbs and COMMIT are that service's, kb_config.c), and fans live input
 * to local transports (control_emit_input). The shared device runtime
 * (remappr/device_runtime.h) serves the requests over every compiled transport —
 * the local USB/BLE vendor-HID control interfaces and the 2.4 GHz dongle relay
 * (RUCP §6) — with the §19 auth session and its cross-transport owner guard.
 * REMAPPR_HAVE_CONTROL / REMAPPR_HAVE_LOCAL_CONTROL_TX are computed in
 * kb_internal.h so the run loop + boot agree. The engine, the config pools and
 * keymap and the boot verdict are reached through the internal header.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "kb_internal.h"

#if defined(CONFIG_REMAPPR_HID) && defined(CONFIG_REMAPPR_BEHAVIOR) && \
	defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)

#if defined(CONFIG_REMAPPR_CONTROL_NS_CLUSTER)
#include <remappr/cluster.h>
#include <remappr/cluster_ns.h>
#endif
#include <remappr/config_store.h>
#include <remappr/config_blob.h>
#include <remappr/behavior_info.h>
#include <remappr/table_limits.h>
#include <remappr/device_config.h> /* the control core and the store */
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h> /* relay-only control: poll + reply over the 2.4 GHz link (§6) */
#endif
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
#include <remappr/safe_mode.h> /* §19 rebind presence */
#endif
#if defined(CONFIG_REMAPPR_BLE)
#include <remappr/ble.h> /* §13 profile slots: the manager + its action sink */
#endif
#if defined(CONFIG_REMAPPR_DIAGNOSTICS_SVC) && defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
#include <remappr/boot.h>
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
#include <remappr/control_contributor.h>
#if defined(CONFIG_REMAPPR_PART)
#include <remappr/part_registry.h>
#endif
#include <remappr/capabilities.h> /* board hw-caps for the universal GET_PERSONALITY_MAP */
#include <remappr/control_usb.h> /* event-frame constants, shared by all transports */
#include <remappr/device_runtime.h> /* the control transports + §19 auth */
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

/* GET_BEHAVIORS: the behaviors built in, and what the running keymap uses. */
static int control_behaviors(void *user, uint8_t start, uint8_t *buf, size_t cap)
{
	struct remappr_behavior_usage u;

	ARG_UNUSED(user);
	remappr_behavior_usage_scan(engine.km, &u);
	return remappr_behavior_list(&u, start, buf, cap);
}

/* GET_TABLE_LIMITS: the pools the config decoder fills, so a limit is what a
 * push is refused at. GET_OP_SUPPORT: the peripheral kinds VALIDATE accepts. */
static int control_table_limits(void *user, uint16_t start, uint8_t *buf, size_t cap)
{
	ARG_UNUSED(user);
	return remappr_table_limits_page(&cfg_pools, start, buf, cap);
}

static int control_op_support(void *user, uint16_t start, uint8_t *buf, size_t cap)
{
	ARG_UNUSED(user);
	return remappr_op_support_page(kb_peripheral_kinds(), start, buf, cap);
}

static const struct remappr_control_keymap_ops control_keymap_ops = {
	.count = control_keymap_count,
	.get = control_keymap_get,
	.bounds = control_keymap_bounds,
	.behaviors = control_behaviors,
	.table_limits = control_table_limits,
	.op_support = control_op_support,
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
		.store = remappr_device_config_store(),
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

#if !defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
/* GET_ERROR_COUNTERS (§20) on a wired-only keyboard: there is no radio to
 * read, so the snapshot stays zeroed with radio_valid false — the verb still
 * answers, honestly empty. A radio build's counters come from the radio
 * link's own contributor (radio_link_control.c). */
static int kb_err_counters_fill(void *user,
				struct remappr_control_err_counters *out)
{
	ARG_UNUSED(user);
	ARG_UNUSED(out);
	return 0;
}
#endif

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

/* Role-transition observer (§N4b-3). Runs on the node_bus thread: latches the
 * host EVENT for control_poll(). Dormant until a runtime role change fires
 * (config-blob role is boot-only; live flips arrive with the §6 election, N5).
 * The radio link and the forwarding caches observe the role themselves
 * (radio_link_role.c, kb_node_bus.c). */
static void kb_role_event_cb(uint8_t role)
{
	ARG_UNUSED(role); /* the event reads the role when it is emitted */
	atomic_set(&kb_role_event_pending, 1);
	remappr_app_loop_wake(); /* control_poll() emits it on the run loop */
}

REMAPPR_NODE_BUS_ROLE_OBSERVER_DEFINE(kb_role_event, kb_role_event_cb);

/* Send one encoded UCH(EVENT) frame on every host control transport (n == 0:
 * nothing to send). */
static void kb_event_send(const uint8_t *frame, size_t n)
{
	if (n == 0U) {
		return;
	}
#if defined(CONFIG_REMAPPR_CONTROL_USB)
	(void)remappr_control_usb_send_frame(frame, n);
#endif
#if defined(CONFIG_REMAPPR_BLE_CONTROL)
	(void)remappr_ble_control_send_frame(frame, n);
#endif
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

	size_t n = remappr_control_encode_event(remappr_device_config_control(),
						REMAPPR_NS_COMMON,
						REMAPPR_CONTROL_EVT_CLASS_ROLE,
						REMAPPR_CONTROL_EVENT_ROLE,
						payload, sizeof(payload),
						frame, sizeof(frame));
	kb_event_send(frame, n); /* n == 0: no host subscribed to the ROLE class */
}

#if defined(CONFIG_REMAPPR_CONTROL_NS_CLUSTER)
/* Push the pending NS_CLUSTER membership events (universal device model §7.1)
 * to subscribed hosts; same lossy path as the role event. Dispatch thread only. */
static void kb_cluster_events_emit(void)
{
	struct remappr_cluster_event ev;
	uint8_t payload[REMAPPR_CLUSTER_EVENT_MAX_LEN];
	uint8_t frame[REMAPPR_CONTROL_USB_REPORT_LEN];

	while (remappr_cluster_event_take(&ev)) {
		size_t len = remappr_cluster_event_payload(&ev, payload, sizeof(payload));
		size_t n = remappr_control_encode_event(remappr_device_config_control(),
							REMAPPR_NS_CLUSTER,
							REMAPPR_CONTROL_EVT_CLASS_CLUSTER, ev.id,
							payload, len, frame, sizeof(frame));

		kb_event_send(frame, n);
	}
}
#endif
#endif /* CONFIG_REMAPPR_NODE_BUS */

/* The keyboard's own verbs, as a control contributor: layers, the key and
 * input layouts, the unicode input method, and the cluster diagnostics. They
 * all read the one engine, on the dispatch thread. */
static void kb_control_wire(struct remappr_control *c)
{
	remappr_control_set_layer_ops(c, &control_layer_ops, &engine);
	remappr_control_set_keymap_ops(c, &control_keymap_ops, NULL);
#if defined(CONFIG_REMAPPR_INPUT_LAYOUT_DT)
	(void)remappr_input_layout_dt(&kb_inputs); /* extra inputs, if declared */
	remappr_control_set_input_ops(c, &remappr_input_table_ops, &kb_inputs);
#endif
	remappr_control_set_unicode_ops(c, &control_unicode_ops, &engine);
#if !defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	remappr_control_set_err_counters_source(c, kb_err_counters_fill, NULL);
#endif
#if defined(CONFIG_REMAPPR_NODE_BUS)
	/* §N4b-3: the cluster-diagnostics read verb (dormant on a node with no
	 * node-bus port). Role-transition events come from the kb_role_event
	 * observer above. */
	remappr_control_set_cluster_diag_source(c, kb_cluster_diag_fill, NULL);
#endif
}

REMAPPR_CONTROL_CONTRIBUTOR_DEFINE(kb_control, kb_control_wire);

/* Wire the control core to every compiled transport. load_stored_config()
 * started it (the device config service: the store, the config verbs, the
 * identity, every contributor's verbs, the keyboard's own among them); the USB
 * interface must be registered before remappr_hid_init() enables the shared
 * usbd device (the BLE GATT service is static, so it needs no setup here). */
void control_setup(void)
{
	struct remappr_control *c = remappr_device_config_control();

#if defined(CONFIG_REMAPPR_DIAGNOSTICS_SVC)
	/* The keyboard's GET_DIAGNOSTICS: the engine's pools, the boot verdict,
	 * the battery and the radio, in place of the service's generic one. */
	remappr_control_set_diag_source(c, kb_diag_fill, NULL);
#endif

	/* The runtime serves the control transports into this core and carries
	 * control auth (§19) on them. The §19 rebind window opens if the safe-boot
	 * button is held at power-on: read here (shared by both boot paths, before
	 * the first control_poll()) rather than in the boot-sequence-only HAL hook.
	 * A board without the safe-mode glue has no presence source, so rebind is
	 * disabled there (a factory-fresh device still TOFU-binds the first host). */
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	remappr_device_runtime_control_attach(c, remappr_safe_boot_button_pressed());
#else
	remappr_device_runtime_control_attach(c, false);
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
	remappr_control_set_profiles(remappr_device_config_control(), mgr,
				     remappr_ble_apply_action, NULL);
	/* The manager races the BT RX callbacks; the glue's own select/clear take
	 * its lock, so the control verbs go through them. */
	remappr_control_set_profile_cmd(remappr_device_config_control(), kb_profile_cmd);
}
#endif

/* Service the pending control requests of every transport (non-blocking): the
 * role event this node owes its hosts first, then the runtime's dispatch. */
void control_poll(void)
{
#if defined(CONFIG_REMAPPR_NODE_BUS)
	if (atomic_cas(&kb_role_event_pending, 1, 0)) {
		kb_role_event_emit();
	}
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_CLUSTER)
	kb_cluster_events_emit();
#endif
	remappr_device_runtime_control_poll();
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
