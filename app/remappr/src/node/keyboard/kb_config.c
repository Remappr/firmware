/*
 * Remappr keyboard_node — stored config.
 *
 * Split from main.c (see kb_internal.h). The config store and the control core
 * are the device config service's (remappr/device_config.h), the decode pools the
 * engine's (../engine/node_engine.c); this file is the keyboard's descriptor for
 * the service: the store gate, the keymap apply (§19), the §24 seed of the
 * built-in keymap and the keyboard's config consumers. load_stored_config()
 * starts the service, which puts the active stored config (in recovery the
 * compiled-in safe blob) on the engine; without one the built-in keymap keeps
 * running, so the board always types (§24). Without
 * CONFIG_REMAPPR_CONFIG_STORE_FLASH the load is a stub.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <errno.h>
#include <string.h>

#include "kb_internal.h"
#include "engine/node_engine.h"
#include "node_safe_mode.h"
#include "node_sinks.h" /* NODE_PERIPHERAL_KINDS */
#include "node_tables.h"
#include <remappr/slider.h> /* cluster slider space */

#if defined(CONFIG_REMAPPR_HID) && defined(CONFIG_REMAPPR_BEHAVIOR)

#include <remappr/config_consumer.h> /* the keyboard's tables register as consumers */
#include <remappr/behavior.h> /* engine pool element types (combo/macro/...) */
#include <remappr/link_profile.h> /* §8 effective link knobs (N6) */
#if IS_ENABLED(CONFIG_REMAPPR_BATTERY)
#include <remappr/battery_svc.h> /* §8.1 power-tier COMMIT enforcement (N6) */
#endif
#include <dt-bindings/remappr/sensor.h> /* part registry ids */
#if defined(CONFIG_REMAPPR_PART)
#include <remappr/part_registry.h> /* every matrix is a part (MATRIX class) */
#endif

LOG_MODULE_DECLARE(remappr_node, LOG_LEVEL_INF);


/* A config that can tune the matrix needs the matrices as parts: without the
 * part subsystem its tuning would be dropped without a word. */
BUILD_ASSERT(!(IS_ENABLED(CONFIG_REMAPPR_CONFIG_STORE_FLASH) &&
	       IS_ENABLED(CONFIG_REMAPPR_KBD_MATRIX) && !IS_ENABLED(CONFIG_REMAPPR_PART)),
	     "a keyboard with a stored config and a remappr matrix needs CONFIG_REMAPPR_PART");

/* §20: a config's matrix scan timing (TBL_LAYER's tail) for every matrix part
 * the board has. Matrix timing is the MATRIX part's own setting now
 * (TBL_PART); a non-zero tail value is handed to the parts as their lowest
 * config layer (remappr_part_legacy_set), so a config written before the PART
 * namespace still tunes the matrix, and TBL_PART wins where it names the same
 * setting. 0 = the board's value. The parts apply it with the config
 * (remappr_part_config_apply). Kept for one release. No matrix part = no-op. */
void kb_apply_matrix_timing(const struct remappr_keymap *km)
{
#if defined(CONFIG_REMAPPR_PART)
	const struct {
		uint8_t id;
		uint16_t ms;
	} tail[] = {
		{REMAPPR_SENSOR_SCAN_PERIOD_MS, km->matrix_poll_period_ms},
		{REMAPPR_SENSOR_DEBOUNCE_PRESS_MS, km->matrix_press_debounce_ms},
		{REMAPPR_SENSOR_DEBOUNCE_RELEASE_MS, km->matrix_release_debounce_ms},
	};
	/* Room for 8 matrix parts, CONFIG_REMAPPR_PART_MAX's old default; the
	 * part count is no longer capped at build time, so the loop stops at it. */
	struct remappr_part_entry e[8U * ARRAY_SIZE(tail)];
	uint16_t n = 0U;

	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		if (remappr_part_at(i)->desc->cls != REMAPPR_SENSOR_CLASS_MATRIX ||
		    n + ARRAY_SIZE(tail) > ARRAY_SIZE(e)) {
			continue;
		}
		for (size_t k = 0; k < ARRAY_SIZE(tail); k++) {
			if (tail[k].ms != 0U) {
				e[n++] = (struct remappr_part_entry){
					.sensor = i, .id = tail[k].id, .value = tail[k].ms,
				};
			}
		}
	}
	remappr_part_legacy_set(e, n);
#else
	ARG_UNUSED(km);
#endif
}

#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)

#include <zephyr/sys/byteorder.h>

#include <remappr/config_store.h>
#include <remappr/config_blob.h>
#include <remappr/cluster_id.h>
#if defined(CONFIG_REMAPPR_CLUSTER)
#include <remappr/cluster.h> /* synced config (§5.5) */
#include <remappr/cluster_coord.h> /* the members' places */
#endif
#if IS_ENABLED(CONFIG_REMAPPR_APP_LOOP)
#include <remappr/app_loop.h>
#include <remappr/cluster_ns.h> /* REMAPPR_CLUSTER_REFUSE_* */
#endif
#include <remappr/device_config.h> /* the store, the gate and COMMIT (D1) */
#include <app_version.h>
#if defined(CONFIG_REMAPPR_PART)
#include <remappr/part_registry.h> /* TBL_SENSOR: sensor-settings plan §4 */
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h> /* TBL_RADIO -> remappr_radio_apply_settings */
#endif
#if defined(CONFIG_REMAPPR_POWER)
#include <remappr/power_svc.h> /* TBL_POWER */
#endif
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
#include <remappr/safe_blob.h>
#endif
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
#include <remappr/personality_adapter.h> /* §F: consume TBL_ACTION_BINDING */
#endif
#if defined(CONFIG_REMAPPR_NODE_BUS)
#include <remappr/node_bus.h> /* §N4b: config-blob role_flags -> runtime role */
#endif

/* The engine has loaded its boot config (or found none): from here on a
 * config arrives by COMMIT. Set by load_stored_config(). */
static bool kb_config_booted;

/* The keyboard reads its tables through the consumer list (kb_tbl_* below). */
BUILD_ASSERT(IS_ENABLED(CONFIG_REMAPPR_CONFIG_CONSUMERS),
	     "a keyboard with a config store needs CONFIG_REMAPPR_CONFIG_CONSUMERS");
BUILD_ASSERT(IS_ENABLED(CONFIG_REMAPPR_DEVICE_CONFIG),
	     "a keyboard with a config store needs CONFIG_REMAPPR_DEVICE_CONFIG");
/* Points an acceleration curve may have: as many as the pointer function takes. */
#define KB_ACCEL_POINTS 8
#if defined(CONFIG_REMAPPR_HID_MOUSE) && !defined(CONFIG_REMAPPR_NODE_MOUSE)
/* §15 TBL_MOUSE pointer settings. Decoded beside the keymap and read by the §F
 * pointer path, which had been ramping at built-in constants — the table was
 * decodable and app-writable but nothing ever consumed it. Held file-static: the
 * accel curve outlives the decode. */
static struct remappr_mouse_accel_point cfg_mouse_accel[KB_ACCEL_POINTS];
static struct remappr_mouse_config cfg_mouse;

const struct remappr_mouse_config *kb_mouse_config(void)
{
	return &cfg_mouse;
}

/* (Re)decode TBL_MOUSE on boot load and on every COMMIT, like the other tables.
 * An absent table zeroes the config, which the pointer path reads as "keep the
 * built-in ramp" — so a blob without it behaves exactly as before. */
static void kb_apply_mouse(const uint8_t *buf, size_t len)
{
	if (buf == NULL) {
		memset(&cfg_mouse, 0, sizeof(cfg_mouse)); /* defaults: the built-in ramp */
		return;
	}
	int rc = remappr_config_decode_mouse(buf, len, cfg_mouse_accel,
					     ARRAY_SIZE(cfg_mouse_accel), &cfg_mouse);

	if (rc != REMAPPR_CONFIG_OK) {
		LOG_WRN("Pointer settings (§15) decode failed (%d); built-in ramp", rc);
		memset(&cfg_mouse, 0, sizeof(cfg_mouse));
		return;
	}
	if (cfg_mouse.accel_point_count > 0U) {
		LOG_INF("Pointer accel curve active: %u point(s)",
			cfg_mouse.accel_point_count);
	}
}

REMAPPR_CONFIG_CONSUMER_DEFINE(kb_tbl_mouse, NULL, kb_apply_mouse);
#endif /* CONFIG_REMAPPR_HID_MOUSE && !CONFIG_REMAPPR_NODE_MOUSE */

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
/* (Re)apply TBL_RADIO on boot load and on every COMMIT (device-config plan,
 * step 2). The radio service keeps the settings, so this may run before
 * remappr_radio_init(); on a split build it forwards them to the coprocessor.
 * An absent or rejected table restores the build defaults, so a blob without
 * it behaves exactly as before. */
static void kb_apply_radio(const uint8_t *buf, size_t len)
{
	struct remappr_radio_settings rs = {0};
	int rc = (buf != NULL) ? remappr_config_decode_radio(buf, len, &rs)
			       : REMAPPR_CONFIG_OK;

	if (rc != REMAPPR_CONFIG_OK) {
		LOG_WRN("Radio settings decode failed (%d); build defaults", rc);
		rs = (struct remappr_radio_settings){0};
	}
	rc = remappr_radio_apply_settings(&rs);
	if (rc != 0) {
		LOG_WRN("Radio settings not applied (%d)", rc);
	}
}

REMAPPR_CONFIG_CONSUMER_DEFINE(kb_tbl_radio, NULL, kb_apply_radio);
#endif /* CONFIG_REMAPPR_RADIO_LINK_SVC */

#if defined(CONFIG_REMAPPR_AUTOCORRECT)
/* (Re)bind TBL_AUTOCORRECT on boot load and on every COMMIT (§5.2-E).
 *
 * The dictionary is bound BY POINTER into the active config blob — the matcher
 * walks it in place, so it costs no RAM — which means every rebind must happen
 * while `buf` is the live active blob, exactly like the keymap itself. The
 * engine validates the trie and refuses a broken one, so a bad table degrades to
 * "no correction" rather than to nonsense corrections.
 *
 * The bind also decides the engine's autocorrect FLAG, because nothing else
 * does: the flag starts clear, so a device whose config carries a dictionary
 * would correct nothing until some key happened to fire &autocorrect — a
 * dictionary the user deliberately pushed, silently inert. Committing a
 * non-empty dictionary is the request; an empty or rejected one turns it back
 * off so the toggle can never be left on with nothing to match against.
 * &autocorrect still overrides this at runtime, until the next commit. */
static void kb_apply_autocorrect(const uint8_t *buf, size_t len)
{
	const uint8_t *dict = NULL;
	uint32_t dict_len = 0;

	if (buf == NULL) {
		/* Defaults: no dictionary, and none may stay bound into a blob the
		 * store has replaced. */
		remappr_engine_set_autocorrect_dict(node_engine_get(), NULL, 0U);
		remappr_engine_set_autocorrect(node_engine_get(), false);
		return;
	}
	int rc = remappr_config_decode_autocorrect(buf, len, &dict, &dict_len);

	if (rc != REMAPPR_CONFIG_OK) {
		LOG_WRN("Autocorrect dictionary (§5.2-E) decode failed (%d); off", rc);
		remappr_engine_set_autocorrect_dict(node_engine_get(), NULL, 0U);
		remappr_engine_set_autocorrect(node_engine_get(), false);
		return;
	}
	remappr_engine_set_autocorrect_dict(node_engine_get(), dict, dict_len);
	remappr_engine_set_autocorrect(node_engine_get(), dict_len > 0U);
	if (dict_len > 0U) {
		LOG_INF("Autocorrect dictionary active (%u bytes)", dict_len);
	}
}

REMAPPR_CONFIG_CONSUMER_DEFINE(kb_tbl_autocorrect, NULL, kb_apply_autocorrect);
#endif /* CONFIG_REMAPPR_AUTOCORRECT */

#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
/* §F (Phase F): decode pool for the optional TBL_ACTION_BINDING table. Borrowed
 * by the personality adapter (must outlive it — file-static).
 * A binding is one position's action, so one per position the engine sees. */
#define KB_CFG_ACTION_BINDINGS_CAP KB_ENGINE_POSITIONS
static struct remappr_action_binding cfg_action_bindings[KB_CFG_ACTION_BINDINGS_CAP];

/* §F: (re)load the semantic action bindings from a freshly activated blob and
 * hand them to the personality output adapter. A pure per-table re-decode called
 * on boot load and every COMMIT activation. An absent
 * table decodes to zero bindings, which clears any stale ones. A decode error
 * (over-cap / malformed frame) also clears, so a bad table can never leave the
 * previous config's bindings live. */
static void kb_apply_action_bindings(const uint8_t *buf, size_t len)
{
	uint16_t count = 0U, num_positions = 0U;

	if (buf == NULL) {
		remappr_personality_adapter_set_action_bindings(NULL, 0); /* defaults: none */
		return;
	}
	int rc = remappr_config_decode_actions(
		buf, len, cfg_action_bindings,
		(uint16_t)ARRAY_SIZE(cfg_action_bindings), &count, &num_positions);

	if (rc != REMAPPR_CONFIG_OK) {
		LOG_WRN("Action bindings (§F) decode failed (%d); cleared", rc);
		remappr_personality_adapter_set_action_bindings(NULL, 0);
		return;
	}
	remappr_personality_adapter_set_action_bindings(cfg_action_bindings, count);
	if (count > 0U) {
		LOG_INF("Loaded %u §F action binding(s)", count);
	}
}

REMAPPR_CONFIG_CONSUMER_DEFINE(kb_tbl_actions, NULL, kb_apply_action_bindings);
#endif /* CONFIG_REMAPPR_PERSONALITY_ADAPTER */

#if defined(CONFIG_REMAPPR_NODE_BUS)
/* §N4b: apply the config blob's node-bus role_flags, letting a stored config pick
 * this node's coordinator/follower role over the compile-time
 * CONFIG_REMAPPR_NODE_BUS_MAIN pin. An absent/unset field — every pre-N4b blob —
 * leaves the Kconfig default, so one universal binary can be role-specialized by
 * its stored config. Applied at boot only: a role CHANGE takes effect on the next
 * reboot, since flipping a live node's role needs the roster handover handled by
 * the N4b role-transition slice. */
static void kb_apply_role(const uint8_t *buf, size_t len)
{
	uint8_t role_flags = 0U;

	if (remappr_config_decode_role(buf, len, &role_flags) != REMAPPR_CONFIG_OK ||
	    (role_flags & REMAPPR_CFG_ROLE_VALID) == 0U) {
		return; /* malformed table or no role declared: keep the default */
	}
	bool coordinator = (role_flags & REMAPPR_CFG_ROLE_COORD) != 0U;

	(void)remappr_node_bus_set_main(coordinator);
	LOG_INF("Config declares node role: %s",
		coordinator ? "coordinator" : "follower");
}

/* §6 (N5b): provision the cluster PSK (TBL_CLUSTER_SEC) that authenticates the
 * election/roster control plane. Independent of mode-A position forwarding, so it
 * sits outside the POSITION_FWD gate beside kb_apply_role. An absent table clears
 * the key (unauthenticated cluster); remappr_node_bus_set_cluster_psk() stubs to
 * -ENOTSUP unless election is compiled in, so this is a no-op on a non-election
 * build. */
static void kb_apply_cluster_psk(const uint8_t *buf, size_t len, bool synced)
{
	uint8_t psk[REMAPPR_CLUSTER_PSK_LEN];
	bool present = false;

	if (IS_ENABLED(CONFIG_REMAPPR_CLUSTER_KEY_DEVICE)) {
		return; /* F7: the key is the device's own (settings), not the config's */
	}
	if (remappr_config_decode_cluster_psk(buf, len, psk, &present) !=
	    REMAPPR_CONFIG_OK) {
		return; /* malformed table: keep any previously provisioned key */
	}
	if (IS_ENABLED(CONFIG_REMAPPR_CLUSTER_KEY_APP)) {
		/* F7 app mode: the coordinator takes its own config's key and hands
		 * it on; the node bus holds the key, so a config never clears it. A
		 * synced config carries none (CONFIG_SYNC blanks it). */
		if (present && !synced) {
			(void)remappr_node_bus_offer_cluster_key(psk, kb_config_booted);
		}
		(void)memset(psk, 0, sizeof(psk));
		return;
	}
	(void)remappr_node_bus_set_cluster_psk(present ? psk : NULL,
					       present ? sizeof(psk) : 0U);
	(void)memset(psk, 0, sizeof(psk)); /* drop the transient stack copy */
}

/* §8 (N6): decode the optional TBL_LINK_PROFILE, resolve + validate it against
 * the firmware constraint table, and apply the effective knobs to the node bus
 * (today: the §6 election cadence). An absent table resolves to the balanced
 * default (= today's build); an invalid combo is logged and rejected, keeping
 * defaults. Independent of mode-A forwarding, so it sits outside the POSITION_FWD
 * gate beside kb_apply_cluster_psk. */
/* A config's profile is on the node bus now (an earlier boot load or COMMIT
 * applied one), so a config without one has to put the default back. */
static bool kb_link_profile_live;

/* Back to the default cadence after a config whose profile was live. The
 * balanced profile is the documented Kconfig default (asserted in the link
 * profile tests), so this is the built-in cadence again. */
static void kb_link_profile_restore(void)
{
	struct remappr_link_profile def;

	if (!kb_link_profile_live) {
		return; /* never left the built-in cadence: touch nothing */
	}
	remappr_link_profile_default(&def);
	(void)remappr_node_bus_apply_link_profile(&def);
	kb_link_profile_live = false;
	LOG_INF("Link profile: back to the built-in cadence");
}

static void kb_apply_link_profile(const uint8_t *buf, size_t len)
{
	struct remappr_link_profile profile;
	bool present = false;
	int rc = remappr_config_decode_link_profile(buf, len, &profile, &present);

	/* Default-equivalence: apply the profile ONLY when the blob actually carries
	 * TBL_LINK_PROFILE. An absent table (present == false) or a rejected one
	 * leaves the node bus on its Kconfig-seeded cadence, so a pre-N6 blob is
	 * bit-identical to today's build for any Kconfig timing — and a COMMIT that
	 * drops the table puts that cadence back. */
	if (rc != REMAPPR_CONFIG_OK) {
		LOG_WRN("Link profile rejected (%d): keeping the built-in cadence", rc);
		kb_link_profile_restore();
		return;
	}
	if (!present) {
		kb_link_profile_restore();
		return;
	}

	/* §8.1 (N6) power-tier enforcement: a WIRED-tier profile (gaming) requires
	 * external/charging power. Fail OPEN — a node with no battery source
	 * (no battery service, or no reading yet) is assumed wired, so
	 * a plain USB node is never blocked; only a node positively on battery and
	 * NOT charging keeps the built-in cadence. */
	bool powered = true;
#if IS_ENABLED(CONFIG_REMAPPR_BATTERY)
	{
		struct remappr_battery_reading br;

		if (remappr_battery_svc_get(&br) == 0) {
			powered = br.charging;
		}
	}
#endif
	if (!remappr_link_profile_power_ok(&profile, powered)) {
		LOG_WRN("Link profile id=%u needs wired power (on battery) — keeping the "
			"built-in cadence", profile.profile_id);
		kb_link_profile_restore();
		return;
	}

	LOG_INF("Link profile id=%u (baud=%u, heartbeat=%ums)", profile.profile_id,
		profile.usart_baud, profile.elect_heartbeat_ms);
	(void)remappr_node_bus_apply_link_profile(&profile);
	kb_link_profile_live = true;
}

/* No config: every cluster setting back to what a node boots with. A cluster
 * map is validated against the keymap it came with, so it must not outlive it
 * (the engine is on the built-in keymap when this runs after a failed COMMIT). */
static void kb_cluster_defaults(void)
{
	if (!IS_ENABLED(CONFIG_REMAPPR_CLUSTER_KEY_XFER)) {
		(void)remappr_node_bus_set_cluster_psk(NULL, 0U); /* F7 keeps its own */
	}
	kb_link_profile_restore();
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
	remappr_cluster_uplink_set_mode(REMAPPR_CLUSTER_MODE_AUTO);
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK) && defined(CONFIG_REMAPPR_CLUSTER_POWER)
	remappr_cluster_uplink_set_power(REMAPPR_CLUSTER_POWER_AUTO);
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	remappr_coord_map_clear();
#endif
}

/* The cluster tables of a config, as one consumer because they build on each
 * other: the node role (boot only), the PSK, the link profile, the forwarding
 * mode and the cluster map, which is gated against the keymap decoded just
 * before the consumers run (node_engine_config_keymap()). */
#if defined(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC) && defined(CONFIG_REMAPPR_CLUSTER)
/* §5.5 CONFIG_SYNC: the node bus serves the active config from device_config
 * and hands a pulled one here; it is adopted on the run loop, which owns the
 * store and every table's state. */
static atomic_t kb_sync_pending;
static const uint8_t *kb_sync_blob;
static size_t kb_sync_len;
static bool kb_cfg_from_sync; /* the commit being applied came from the pull */

static int kb_sync_active(const uint8_t **blob, size_t *len)
{
	return remappr_device_config_load(blob, len);
}

static int kb_sync_adopt(const uint8_t *blob, size_t len)
{
	kb_sync_blob = blob;
	kb_sync_len = len;
	atomic_set(&kb_sync_pending, 1);
#if IS_ENABLED(CONFIG_REMAPPR_APP_LOOP)
	remappr_app_loop_wake();
#endif
	return -EINPROGRESS;
}

static const struct remappr_node_bus_config_src kb_sync_src = {
	.active = kb_sync_active,
	.adopt = kb_sync_adopt,
};

/* device_config's errno as the reason the app hears (CONFIG_REFUSED). */
static int kb_sync_reason(int rc)
{
	switch (rc) {
	case 0:
		return 0;
	case -EFBIG:
		return -REMAPPR_CLUSTER_REFUSE_SIZE;
	case -ENODEV:
		return -REMAPPR_CLUSTER_REFUSE_DEVICE;
	case -EBADMSG:
		return -REMAPPR_CLUSTER_REFUSE_TABLE;
	default:
		return -REMAPPR_CLUSTER_REFUSE_STORE;
	}
}

void kb_config_sync_poll(void)
{
	if (!atomic_cas(&kb_sync_pending, 1, 0)) {
		return;
	}
	kb_cfg_from_sync = true;
	const int rc = remappr_device_config_adopt(kb_sync_blob, kb_sync_len);

	kb_cfg_from_sync = false;
	remappr_node_bus_config_adopted(kb_sync_reason(rc));
}

/* Record where the config now active came from (a runtime COMMIT), and say
 * whether its role and cluster_mode apply here: not when it is the
 * coordinator's (ruling 2026-11-19). */
static bool kb_config_is_synced(const uint8_t *buf)
{
	remappr_node_bus_config_changed(sys_get_le32(&buf[8]), sys_get_le32(&buf[16]));
	/* At boot, and when a pulled config failed to apply and the one before it
	 * runs again: the mark is that config's already. */
	if (!kb_config_booted ||
	    (kb_cfg_from_sync && memcmp(&buf[8], &kb_sync_blob[8], 4U) != 0)) {
		return remappr_cluster_config_synced();
	}
	if (remappr_cluster_config_synced() != kb_cfg_from_sync) {
		remappr_cluster_set_config_synced(kb_cfg_from_sync);
	}
	return kb_cfg_from_sync;
}
#else
static bool kb_config_is_synced(const uint8_t *buf)
{
	ARG_UNUSED(buf);
	return false;
}
#endif

static void kb_apply_cluster_tables(const uint8_t *buf, size_t len)
{
	const struct remappr_keymap *km = node_engine_config_keymap();
	const uint16_t num_positions = (km != NULL) ? km->num_positions : 0U;

#if defined(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC) && defined(CONFIG_REMAPPR_CLUSTER)
	remappr_node_bus_set_config_src(&kb_sync_src); /* idempotent, every load */
#endif
	if (buf == NULL) {
#if defined(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC) && defined(CONFIG_REMAPPR_CLUSTER)
		remappr_node_bus_config_changed(0U, 0U);
#endif
		kb_cluster_defaults();
		return;
	}
	const bool synced = kb_config_is_synced(buf);

	if (!kb_config_booted && !synced) {
		kb_apply_role(buf, len); /* §N4b: config-declared coordinator/follower role */
	}
	kb_apply_cluster_psk(buf, len, synced); /* §6 N5b: cluster PSK for election/roster MAC */
	kb_apply_link_profile(buf, len); /* §8 N6: latency/link profile knobs */
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK)
	if (synced) {
		remappr_cluster_uplink_set_mode(REMAPPR_CLUSTER_MODE_AUTO); /* the coordinator's own */
	} else {
		remappr_cluster_uplink_apply_config(buf, len); /* §5.4: coordinated, or alone */
	}
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK) && defined(CONFIG_REMAPPR_CLUSTER_POWER)
	/* §5.8: per cluster, so a synced blob's value applies here too. */
	remappr_cluster_uplink_apply_power(buf, len);
#endif
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	remappr_coord_map_apply(buf, len, num_positions); /* §N4c: mode A, members' places */
#else
	ARG_UNUSED(num_positions);
#endif
}

REMAPPR_CONFIG_CONSUMER_DEFINE(kb_tbl_cluster, NULL, kb_apply_cluster_tables);
#endif /* CONFIG_REMAPPR_NODE_BUS */

/* The shared tables this image reads, checked by the same rules the mouse and
 * the joystick use (audit 2026-11 E #30), at the pool sizes it decodes into. */
static const struct remappr_config_shared_rules kb_shared_rules = {
	.tables = (IS_ENABLED(CONFIG_REMAPPR_RADIO_LINK_SVC) ? REMAPPR_SHARED_TBL_RADIO : 0U) |
		  (IS_ENABLED(CONFIG_REMAPPR_HID_MOUSE) ? REMAPPR_SHARED_TBL_MOUSE : 0U) |
		  (IS_ENABLED(CONFIG_REMAPPR_PERSONALITY_ADAPTER) ? REMAPPR_SHARED_TBL_ACTIONS
								   : 0U),
#if defined(CONFIG_REMAPPR_HID_MOUSE)
	.accel_points = KB_ACCEL_POINTS,
#endif
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
	.action_cap = KB_CFG_ACTION_BINDINGS_CAP,
#endif
};

/* A coordinator's config also has to be for this node's keys (§5.5): a module
 * keeps its own rather than take the keymap of the board it plugs into. */
static int kb_config_check_synced(const uint8_t *blob, size_t len)
{
#if defined(CONFIG_REMAPPR_NODE_BUS_CONFIG_SYNC) && defined(CONFIG_REMAPPR_CLUSTER)
	if (kb_cfg_from_sync) {
		return remappr_config_check_geometry(blob, len, KB_NUM_POSITIONS,
						     remappr_node_bus_config_src_positions());
	}
#endif
	ARG_UNUSED(blob);
	ARG_UNUSED(len);
	return REMAPPR_CONFIG_OK;
}

/* Store gate, the keyboard's part: only a config with a keymap (audit 2026-11
 * E #27), whose shared tables pass the shared check, whose &peripheral
 * keys name a driven peripheral and whose encoder and slider bindings name
 * inputs it can bind. A host's new config must also use only the behavior
 * families built in (kb_config_check_push()). device_config adds the
 * rest (a config this node can take, TBL_SENSOR fits the sensors present, TBL_POWER,
 * no consumer refuses a table), so only such a config is accepted at VALIDATE
 * and may become active (sensor-settings plan §0). A refused stored slot is
 * kept, not erased (device_config's seed). */
static int kb_config_check(const uint8_t *blob, size_t len)
{
	int rc = remappr_config_check_keyboard(blob, len);

	if (rc != REMAPPR_CONFIG_OK) {
		return rc;
	}
	rc = kb_config_check_synced(blob, len);
	if (rc != REMAPPR_CONFIG_OK) {
		LOG_WRN("Coordinator's config v%u refused: not for this node's %u keys",
			sys_get_le32(&blob[8]), KB_NUM_POSITIONS);
		return rc;
	}
	rc = remappr_config_check_shared(blob, len, &kb_shared_rules);
	/* §5.2-J: only the &peripheral kinds this build drives (E #34). */
	rc = (rc != 0) ? rc : remappr_config_check_peripherals(blob, len, NODE_PERIPHERAL_KINDS);
	/* §4a: bindings only for the encoders this image can bind; the slider
	 * service checks TBL_SLIDER the same way, so without it none may bind. */
	rc = (rc != 0) ? rc : remappr_config_encoders_check(blob, len, KB_ENCODER_SPACE);
#if !defined(CONFIG_REMAPPR_SLIDER_SVC)
	rc = (rc != 0) ? rc : remappr_config_sliders_check(blob, len, 0U);
#endif
	return rc;
}

#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
/* Set @p direct for each position with a direct action. kb_config_check() has
 * checked the table's framing, not its positions against this image's. */
static void kb_mark_direct(const uint8_t *blob, size_t len, bool *direct)
{
	const uint8_t *data;
	uint32_t dlen;
	uint16_t ver;

	if (!remappr_blob_find_table(blob, len, REMAPPR_TBL_ACTION_BINDING, &ver, &data, &dlen)) {
		return;
	}
	const uint8_t *rec = &data[REMAPPR_ACTION_TBL_HDR_LEN];

	for (uint16_t n = sys_get_le16(data); n > 0U; n--, rec += REMAPPR_ACTION_TBL_REC_LEN) {
		const uint16_t pos = sys_get_le16(rec);

		if (pos < REMAPPR_BEHAVIOR_POSITIONS_MAX) {
			direct[pos] = true;
		}
	}
}
#endif

/* A host's new config may use only the behaviors and families this build has,
 * only behaviors whose host outputs it counts (lib/behavior/Kconfig), and only
 * macro calls the player makes (config_check.c). A combo may not name a position
 * with a direct action: the engine never sees that key. A stored or synced config
 * still loads without this: the keys bound to a missing behavior do nothing
 * (kb_log_inert(), GET_BEHAVIORS), and such a combo never completes. */
static int kb_config_check_push(const uint8_t *blob, size_t len)
{
	int rc = remappr_config_check_families(blob, len);
#if defined(CONFIG_REMAPPR_BEHAVIOR_MACROS)
	/* shortcut: one stack byte per config macro (32 by default); move to a
	 * static if CONFIG_REMAPPR_KB_CFG_MACROS grows past a few hundred. */
	uint8_t nested[CONFIG_REMAPPR_KB_CFG_MACROS];

	rc = (rc != 0) ? rc
		       : remappr_config_check_macro_calls(blob, len, nested, ARRAY_SIZE(nested));
#endif
	/* Every bound and reference the commit's decode checks, at the pools'
	 * capacities, before activation and without touching the live pools. */
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
	bool direct[REMAPPR_BEHAVIOR_POSITIONS_MAX] = {false};
	const struct remappr_input_bounds bounds = {
		.max_positions = ARRAY_SIZE(direct),
		.max_layers = UINT8_MAX,
		.direct = direct,
	};

	kb_mark_direct(blob, len, direct);
	return (rc != 0) ? rc
			 : remappr_config_check_input_keymap(blob, len, node_engine_pools(), &bounds);
#else
	return (rc != 0) ? rc : remappr_config_check_keymap(blob, len, node_engine_pools());
#endif
}

/* Count the cells whose behavior this build lacks: the engine skips them. */
static void kb_log_inert(const struct remappr_keymap *km, const uint8_t *blob)
{
	const uint32_t cells = (uint32_t)km->num_layers * km->num_positions;
	uint32_t inert = 0U;

	if (REMAPPR_BEHAVIOR_ALL_BUILT) {
		return;
	}
	for (uint32_t i = 0; i < cells; i++) {
		inert += remappr_behavior_type_present(km->cells[i].type) ? 0U : 1U;
	}
	if (inert != 0U) {
		LOG_WRN("Config v%u: %u keys use behaviors this firmware lacks; they do nothing",
			sys_get_le32(&blob[8]), inert);
	}
}

/* device_config's apply(), on the boot load and on every COMMIT (§19): the keymap,
 * then device_config applies the other tables live (the parts, TBL_POWER and every
 * consumer: the keyboard's own kb_tbl_* and the services'); only the node role
 * waits for a reboot. Runs on the main loop's thread, or at boot before the loop.
 *
 * NULL, or a keymap that does not decode, runs the built-in one: device_config
 * then puts every other table on its defaults, and after a failed COMMIT reverts
 * the store and activates the previous config again. In recovery the stored config
 * is the suspect, none of its tables run, and the compiled-in safe blob does. */
static int kb_config_apply(const uint8_t *blob, size_t len)
{
	const struct remappr_keymap *km;

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	if (blob == NULL && !kb_config_booted && node_recovery()) {
		blob = remappr_safe_blob(&len);
	}
#endif
	const int rc = node_engine_apply(blob, len);

	km = node_engine_config_keymap();
	if (km != NULL) {
		kb_log_inert(km, blob);
	}
	/* The built-in one carries no override: the devicetree's timing. */
	kb_apply_matrix_timing((km != NULL) ? km : kb_builtin_keymap());
	if (kb_config_booted) {
		/* The swap took the config's base layer and mode; the user's saved
		 * choice goes back on (the engine refuses a layer the new keymap no
		 * longer has). engine_setup() does this at boot. */
		kb_base_layer_restore(node_engine_get());
		kb_unicode_mode_restore(node_engine_get());
	}
	return (rc == REMAPPR_CONFIG_OK) ? 0 : -EINVAL;
}

/* §24: materialize the built-in (DT-derived) keymap as config v1 so the app can
 * READ + round-trip a factory-fresh node's real multi-layer keymap (otherwise it
 * looks empty and a save would clobber the real keys). device_config calls this
 * only for a store that holds no blob at all, and stores it without applying it:
 * the engine already runs the identical built-in keymap. A keymap that does not
 * fit is not seeded — the board still types. */
static int kb_config_seed(uint8_t *buf, size_t cap)
{
	int n = remappr_config_encode_keymap(kb_builtin_keymap(), buf, cap, 1U);

	if (n <= 0) {
		LOG_WRN("Built-in keymap encode failed (%d); store left empty", n);
		return n;
	}
	/* Check the seed against the pools a boot load uses. A built-in keymap they
	 * cannot hold (more composites/macros than the pools) would be stored, fail
	 * to decode on every following boot, and be re-seeded each time — a slot
	 * erase + write per boot. */
	int rc = remappr_config_check_keymap(buf, (size_t)n, node_engine_pools());

	if (rc != REMAPPR_CONFIG_OK) {
		LOG_WRN("Built-in keymap does not fit the config pools (%d); not seeded", rc);
		return 0;
	}
	return n;
}

/* The keyboard as the device config service sees it. Not const: boot fills in
 * the board's hardware caps and the recovery verdict (load_stored_config()). A
 * config from before TBL_PERSONALITY is the keyboard's own: shipped keyboards
 * hold such configs, and the §24 seed has no personality table. */
static struct remappr_device_config_desc kb_desc = {
	.info = {
		.schema_version = REMAPPR_BLOB_READER_VERSION,
		.fw_major = APP_VERSION_MAJOR,
		.fw_minor = APP_VERSION_MINOR,
		.fw_patch = APP_PATCHLEVEL,
		.hw_rev = 0,
		.role = REMAPPR_ROLE_NODE,
		.personality = REMAPPR_PERSONALITY_KEYBOARD_NODE,
	},
	.personality = REMAPPR_PERSONALITY_KEYBOARD_NODE,
	.accept_missing_personality = true,
	.check = kb_config_check,
	.tables = NODE_TABLES,
	.positions = KB_NUM_POSITIONS,
	.check_push = kb_config_check_push,
	.apply = kb_config_apply,
	.seed = kb_config_seed,
};

/* The boot path's config_load (remappr/boot.h): the active stored config, so
 * boot validates it against the board and takes the personality it declares.
 * Nothing is decoded or applied here; the engine does that in the pipelines
 * phase (load_stored_config). In recovery this is still the stored config —
 * boot ignores what it declares and the engine runs the safe blob. */
int kb_boot_config_load(const uint8_t **blob, size_t *len)
{
#if defined(CONFIG_REMAPPR_NODE_JOYSTICK)
	(void)joystick_config_init(); /* before the store starts the parts */
#endif
	(void)remappr_device_config_open(&kb_desc); /* the slot scan, once per boot */
	return remappr_device_config_load(blob, len);
}

void load_stored_config(void)
{
	/* What the control core reports (GET_PERSONALITY_MAP): a keyboard NODE,
	 * with the board's hardware-capability bitmask. */
	kb_desc.info.hw_caps = kb_caps_bits();
	/* In recovery the keyboard runs the compiled-in safe blob, not the user's
	 * config: say so, so the app offers a re-flash instead of a keymap editor
	 * over a config that is not running (audit 2026-11 E #33). The store stays
	 * wired so a host can re-flash (the whole point of recovery). */
	if (node_recovery()) {
		kb_desc.info.personality = REMAPPR_PERSONALITY_RECOVERY;
		kb_desc.recovery = true;
	}
	(void)remappr_device_config_init(&kb_desc);
	kb_config_booted = true; /* a later config is a COMMIT: no role change */
}

#else /* !CONFIG_REMAPPR_CONFIG_STORE_FLASH */

void load_stored_config(void)
{
}

int kb_boot_config_load(const uint8_t **blob, size_t *len)
{
	ARG_UNUSED(blob);
	ARG_UNUSED(len);
#if defined(CONFIG_REMAPPR_NODE_JOYSTICK)
	(void)joystick_config_init();
#endif
	return -ENOENT; /* no config store on this board */
}

#if defined(CONFIG_REMAPPR_HID_MOUSE) && !defined(CONFIG_REMAPPR_NODE_MOUSE)
/* No config store on this board, so TBL_MOUSE can never arrive — but the §F
 * pointer path still asks for the settings every tick. Report "none", which it
 * reads as "keep the built-in ramp". */
const struct remappr_mouse_config *kb_mouse_config(void)
{
	return NULL;
}
#endif

#endif /* CONFIG_REMAPPR_CONFIG_STORE_FLASH */

#endif /* CONFIG_REMAPPR_HID && CONFIG_REMAPPR_BEHAVIOR */
