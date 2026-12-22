/*
 * Remappr keyboard_node — stored config load + decode pools.
 *
 * Split from main.c (see kb_internal.h). The config store and the control core
 * are the device config service's (remappr/device_config.h); this file is the
 * keyboard's descriptor for it: the store gate, the keymap apply (decode pools an
 * app-pushed RMBC blob lands in, §19), the §24 seed of the built-in keymap and
 * the keyboard's config consumers. load_stored_config() starts the service and
 * returns the keymap decoded from the active stored blob — or, in recovery, the
 * compiled-in safe blob — leaving NULL to mean "use the built-in fallback so the
 * board always types (§24)". cfg_pools / cfg_keymap are shared with the RGB and
 * diagnostics paths. Without CONFIG_REMAPPR_CONFIG_STORE_FLASH the load is a
 * stub.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <errno.h>
#include <string.h>

#include "kb_internal.h"
#include <remappr/slider.h> /* cluster slider space */

#if defined(CONFIG_REMAPPR_HID) && defined(CONFIG_REMAPPR_BEHAVIOR)

#include <remappr/config_consumer.h> /* the keyboard's tables register as consumers */
#include <remappr/behavior.h> /* engine pool element types (combo/macro/...) */
#include <remappr/link_profile.h> /* §8 effective link knobs (N6) */
#if defined(CONFIG_REMAPPR_BLE)
#include <remappr/ble.h> /* S6 host link mode */
#endif
#if IS_ENABLED(CONFIG_REMAPPR_BATTERY)
#include <remappr/battery_svc.h> /* §8.1 power-tier COMMIT enforcement (N6) */
#endif
#include <dt-bindings/remappr/sensor.h> /* part registry ids */
#if defined(CONFIG_REMAPPR_PART)
#include <remappr/part_registry.h> /* every matrix is a part (MATRIX class) */
#endif

LOG_MODULE_DECLARE(remappr_node, LOG_LEVEL_INF);

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* Guards the cluster map across the main loop (COMMIT) and the node_bus thread
 * (RX resolve, placement, release). A k_mutex is recursive for its owner. */
static K_MUTEX_DEFINE(kb_cluster_mtx);

void kb_cluster_lock(void)
{
	(void)k_mutex_lock(&kb_cluster_mtx, K_FOREVER);
}

void kb_cluster_unlock(void)
{
	(void)k_mutex_unlock(&kb_cluster_mtx);
}
#endif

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
#include <remappr/cluster.h> /* own side (§5.3), synced config (§5.5) */
#endif
#if IS_ENABLED(CONFIG_REMAPPR_APP_LOOP)
#include <remappr/app_loop.h>
#include <remappr/cluster_ns.h> /* REMAPPR_CLUSTER_BASE_UNKNOWN */
#endif
#include <remappr/device_config.h> /* the store, the gate and COMMIT (D1) */
#include <app_version.h>
#if defined(CONFIG_REMAPPR_RGB_LED)
#include <remappr/rgb_led.h> /* a failed COMMIT drops the per-key map */
#endif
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
#include <remappr/safe_mode.h> /* a COMMIT marks the config good */
#endif
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
#include <remappr/personality_adapter.h> /* §F: consume TBL_ACTION_BINDING */
#endif
#if defined(CONFIG_REMAPPR_NODE_BUS)
#include <remappr/node_bus.h> /* §N4b: config-blob role_flags -> runtime role */
#endif

/* Decode storage for an app-pushed config blob (§19), sized by Kconfig
 * (CONFIG_REMAPPR_KB_CFG_*) and, for the bindings that name the board's own
 * inputs, by the devicetree. The active blob is held by the device config
 * service. */
/* The engine has loaded its boot config (or found none): from here on a
 * config arrives by COMMIT. Set by load_stored_config(). */
static bool kb_config_booted;

/* The keyboard reads its tables through the consumer list (kb_tbl_* below). */
BUILD_ASSERT(IS_ENABLED(CONFIG_REMAPPR_CONFIG_CONSUMERS),
	     "a keyboard with a config store needs CONFIG_REMAPPR_CONFIG_CONSUMERS");
BUILD_ASSERT(IS_ENABLED(CONFIG_REMAPPR_DEVICE_CONFIG),
	     "a keyboard with a config store needs CONFIG_REMAPPR_DEVICE_CONFIG");
/* At least one record per built-in cell: the §24 seed encodes the built-in grid
 * one BEHAVIOR record per cell, and it must decode back on the next boot. */
static struct remappr_behavior
	cfg_behaviors[MAX(KB_BUILTIN_CELLS, CONFIG_REMAPPR_KB_CFG_BEHAVIORS)];
static struct remappr_behavior cfg_cells[KB_CFG_CELLS_CAP];
/* A behavior family built out (lib/behavior/Kconfig) has no pool here: the
 * decoder skips its table, and a host push that has one is refused. */
#if defined(CONFIG_REMAPPR_BEHAVIOR_COMBOS)
static struct remappr_combo cfg_combos[CONFIG_REMAPPR_KB_CFG_COMBOS];
static uint16_t cfg_combo_pos[CONFIG_REMAPPR_KB_CFG_COMBO_POSITIONS];
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_TAP_HOLD)
static uint16_t cfg_trigger_pos[CONFIG_REMAPPR_KB_CFG_TRIGGER_POSITIONS];
#endif
static struct remappr_behavior cfg_subs[CONFIG_REMAPPR_KB_CFG_SUBS];
#if defined(CONFIG_REMAPPR_BEHAVIOR_MACROS)
static struct remappr_macro cfg_macros[CONFIG_REMAPPR_KB_CFG_MACROS];
static struct remappr_macro_step cfg_macro_steps[CONFIG_REMAPPR_KB_CFG_MACRO_STEPS];
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_CONDITIONALS)
static struct remappr_conditional cfg_conditionals[CONFIG_REMAPPR_KB_CFG_CONDITIONALS];
static uint8_t cfg_cond_if[CONFIG_REMAPPR_KB_CFG_CONDITIONAL_IFS];
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_KEY_OVERRIDES)
static struct remappr_key_override cfg_key_overrides[CONFIG_REMAPPR_KB_CFG_KEY_OVERRIDES];
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_SEQUENCES)
static struct remappr_leader_seq cfg_leaders[CONFIG_REMAPPR_KB_CFG_LEADERS];
static uint8_t cfg_leader_usages[CONFIG_REMAPPR_KB_CFG_LEADER_USAGES];
#endif

/* Encoder and slider bindings: one per input per layer plus an any-layer
 * entry, for the encoders and sliders a config can name here — the board's own
 * (devicetree) and, on a cluster coordinator, its followers'. None, and the
 * decoder refuses a blob that binds one (the store gate already has). */
#define KB_ENCODER_SPACE (KB_DT_ENCODERS + CONFIG_REMAPPR_KB_CFG_CLUSTER_ENCODERS)
#if defined(CONFIG_REMAPPR_SLIDER_SVC)
#define KB_SLIDER_SPACE (KB_DT_SLIDERS + CONFIG_REMAPPR_SLIDER_REMOTE_MAX)
#else
#define KB_SLIDER_SPACE 0
#endif
#if defined(CONFIG_REMAPPR_CONFIG_BLOB_ENCODERS)
#define KB_CFG_ENCODERS_CAP (KB_ENCODER_SPACE * (KB_MAX_LAYERS + 1))
#else
#define KB_CFG_ENCODERS_CAP 0
#endif
#if defined(CONFIG_REMAPPR_CONFIG_BLOB_SLIDERS)
#define KB_CFG_SLIDERS_CAP (KB_SLIDER_SPACE * (KB_MAX_LAYERS + 1))
#else
#define KB_CFG_SLIDERS_CAP 0
#endif
BUILD_ASSERT(KB_CFG_ENCODERS_CAP <= UINT8_MAX && KB_CFG_SLIDERS_CAP <= UINT8_MAX,
	     "encoder/slider binding pools are counted in a u8");
#if KB_CFG_ENCODERS_CAP > 0
static struct remappr_encoder cfg_encoders[KB_CFG_ENCODERS_CAP];
#endif
#if KB_CFG_SLIDERS_CAP > 0
static struct remappr_slider_binding cfg_sliders[KB_CFG_SLIDERS_CAP];
#endif
struct remappr_keymap cfg_keymap;
const struct remappr_config_pools cfg_pools = {
	.behaviors = cfg_behaviors, .behaviors_cap = ARRAY_SIZE(cfg_behaviors),
	.cells = cfg_cells, .cells_cap = ARRAY_SIZE(cfg_cells),
#if defined(CONFIG_REMAPPR_BEHAVIOR_COMBOS)
	.combos = cfg_combos, .combos_cap = ARRAY_SIZE(cfg_combos),
	.combo_positions = cfg_combo_pos,
	.combo_positions_cap = ARRAY_SIZE(cfg_combo_pos),
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_TAP_HOLD)
	.trigger_positions = cfg_trigger_pos,
	.trigger_positions_cap = ARRAY_SIZE(cfg_trigger_pos),
#endif
	.subs = cfg_subs, .subs_cap = ARRAY_SIZE(cfg_subs),
#if defined(CONFIG_REMAPPR_BEHAVIOR_MACROS)
	.macros = cfg_macros, .macros_cap = ARRAY_SIZE(cfg_macros),
	.macro_steps = cfg_macro_steps,
	.macro_steps_cap = ARRAY_SIZE(cfg_macro_steps),
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_CONDITIONALS)
	.conditionals = cfg_conditionals,
	.conditionals_cap = ARRAY_SIZE(cfg_conditionals),
	.conditional_if = cfg_cond_if,
	.conditional_if_cap = ARRAY_SIZE(cfg_cond_if),
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_KEY_OVERRIDES)
	.key_overrides = cfg_key_overrides,
	.key_overrides_cap = ARRAY_SIZE(cfg_key_overrides),
#endif
#if defined(CONFIG_REMAPPR_BEHAVIOR_SEQUENCES)
	.leaders = cfg_leaders, .leaders_cap = ARRAY_SIZE(cfg_leaders),
	.leader_usages = cfg_leader_usages,
	.leader_usages_cap = ARRAY_SIZE(cfg_leader_usages),
#endif
#if KB_CFG_ENCODERS_CAP > 0
	.encoders = cfg_encoders, .encoders_cap = ARRAY_SIZE(cfg_encoders),
#endif
#if KB_CFG_SLIDERS_CAP > 0
	.sliders = cfg_sliders, .sliders_cap = ARRAY_SIZE(cfg_sliders),
#endif
};

#if defined(CONFIG_REMAPPR_HID_MOUSE)
/* §15 TBL_MOUSE pointer settings. Decoded beside the keymap and read by the §F
 * pointer path, which had been ramping at built-in constants — the table was
 * decodable and app-writable but nothing ever consumed it. Held file-static: the
 * accel curve outlives the decode, like cfg_keymap. */
static struct remappr_mouse_accel_point cfg_mouse_accel[8];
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
#endif /* CONFIG_REMAPPR_HID_MOUSE */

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
		remappr_engine_set_autocorrect_dict(&engine, NULL, 0U);
		remappr_engine_set_autocorrect(&engine, false);
		return;
	}
	int rc = remappr_config_decode_autocorrect(buf, len, &dict, &dict_len);

	if (rc != REMAPPR_CONFIG_OK) {
		LOG_WRN("Autocorrect dictionary (§5.2-E) decode failed (%d); off", rc);
		remappr_engine_set_autocorrect_dict(&engine, NULL, 0U);
		remappr_engine_set_autocorrect(&engine, false);
		return;
	}
	remappr_engine_set_autocorrect_dict(&engine, dict, dict_len);
	remappr_engine_set_autocorrect(&engine, dict_len > 0U);
	if (dict_len > 0U) {
		LOG_INF("Autocorrect dictionary active (%u bytes)", dict_len);
	}
}

/* Bind the dictionary from whatever blob is ACTIVE right now.
 *
 * Boot has to do this AFTER remappr_engine_init(), which memsets the whole
 * engine — binding during the config load (where every other table is decoded)
 * left the pointer and the flag zeroed a moment later, so a stored dictionary
 * never reached the matcher at all. Nothing reported it: the decode succeeded,
 * the log line printed, and the keyboard just never corrected. */
void kb_bind_active_autocorrect(void)
{
	const uint8_t *buf;
	size_t len;

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	if (kb_safe_mode) {
		/* Recovery runs the compiled-in safe blob; the store's active blob is
		 * the suspect config, so none of its tables may run (the safe blob
		 * carries no dictionary). */
		return;
	}
#endif

	if (remappr_device_config_load(&buf, &len) != 0) {
		return; /* built-in keymap: no blob, nothing to bind */
	}
	kb_apply_autocorrect(buf, len);
}

/* On a COMMIT this is the bind. At boot the consumers run before the engine
 * exists, so the boot bind is kb_bind_active_autocorrect() above. */
REMAPPR_CONFIG_CONSUMER_DEFINE(kb_tbl_autocorrect, NULL, kb_apply_autocorrect);
#endif /* CONFIG_REMAPPR_AUTOCORRECT */

#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
/* §F (Phase F): decode pool for the optional TBL_ACTION_BINDING table. Borrowed
 * by the personality adapter (must outlive it — file-static, like cfg_keymap).
 * A binding is one position's action, so one per position the engine sees. */
#define KB_CFG_ACTION_BINDINGS_CAP KB_ENGINE_POSITIONS
static struct remappr_action_binding cfg_action_bindings[KB_CFG_ACTION_BINDINGS_CAP];

/* §F: (re)load the semantic action bindings from a freshly activated blob and
 * hand them to the personality output adapter. Mirrors rgb_apply_blob() — a pure
 * per-table re-decode called on boot load and every COMMIT activation. An absent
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

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c mode-A: apply the config-declared input-forwarding mode (personality
 * fwd_mode byte) to the node bus, beside kb_apply_role. A mode-A node then
 * advertises REMAPPR_NODE_CAP_POSITION so each hop negotiates position semantics;
 * absent/mode-B keeps today's resolved-HID forwarding. */
static void kb_apply_fwd_mode(const uint8_t *buf, size_t len)
{
	uint8_t fwd_mode = REMAPPR_FWD_MODE_RESOLVED;

	if (remappr_config_decode_fwd_mode(buf, len, &fwd_mode) != REMAPPR_CONFIG_OK) {
		return; /* malformed table: keep the default (mode B) */
	}
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FWD_PHYSICAL_BOOT)
	/* A config with no explicit fwd_mode (decode returns RESOLVED for an absent
	 * TBL_PERSONALITY — e.g. the auto-seeded built-in DT keymap) must NOT pull a
	 * FWD_PHYSICAL_BOOT follower back to mode B: keep the PHYSICAL boot default so
	 * mode-A survives across reboots without a pushed personality blob. */
	{
		uint16_t pver;
		const uint8_t *pdata;
		uint32_t pdlen;

		if (fwd_mode == REMAPPR_FWD_MODE_RESOLVED &&
		    !remappr_blob_find_table(buf, len, REMAPPR_TBL_PERSONALITY, &pver,
					     &pdata, &pdlen)) {
			fwd_mode = REMAPPR_FWD_MODE_PHYSICAL;
		}
	}
#endif
	(void)remappr_node_bus_set_fwd_mode(fwd_mode);
	if (fwd_mode == REMAPPR_FWD_MODE_PHYSICAL) {
		LOG_INF("Config selects mode-A physical-position forwarding");
	}
}

/* §N4c mode-A coordinator map. Decoded from the active blob's TBL_CLUSTER and
 * held beside cfg_keymap (must outlive the node-bus RX path — file-static). */
#define KB_CFG_CLUSTER_NODES_CAP 16 /* a cluster is a handful of boards */
static struct remappr_cluster_node cfg_cluster_nodes[KB_CFG_CLUSTER_NODES_CAP];
static struct remappr_cluster_config cfg_cluster;
static bool cfg_cluster_active;

/* §5.3 side map: the config's TBL_CLUSTER v2 one, else derived from this
 * build (same-image split: every side is as big as this node). */
static struct remappr_cluster_side cfg_cluster_sides[CONFIG_REMAPPR_KB_CLUSTER_SIDES];
static uint8_t cfg_cluster_side_count;

/* §N4c mode-A: (re)decode the coordinator's TBL_CLUSTER address map from a freshly
 * activated blob and gate it against this node's loaded keymap (§21 final map
 * check — the live caller of remappr_cluster_validate). Mirrors kb_apply_role /
 * kb_apply_action_bindings: a pure per-table re-decode on boot load + every COMMIT.
 *
 * The map is ACTIVATED (kb_cluster_config() non-NULL) only when it decodes AND
 * every node fits @p num_positions with no cross-node overlap. Otherwise the node
 * degrades to mode B: it RETRACTS the position capability (set_fwd_mode RESOLVED,
 * so each follower negotiates resolved-HID and never emits a raw position the
 * coordinator cannot place) and leaves kb_cluster_config() NULL — a bad map never
 * resolves a live event, never a dead key. An absent table is plain mode B with
 * the capability left as the blob's fwd_mode set it (no cluster was declared). */
/* Cluster keymap size the map is gated against — kept from the last apply so the
 * §N4c self-describing placement below can bound a runtime assignment by the same
 * keymap the static entries were validated against. */
static uint16_t cfg_cluster_positions;

/* How many of the pool's entries came from the blob. Placements append after
 * them and only placements are ever released, so this prefix is the config's. */
static uint8_t cfg_cluster_static_count;

/* The side map of the config, or the one this build implies. */
static int kb_apply_cluster_sides(const uint8_t *buf, size_t len)
{
	int rc = remappr_config_decode_cluster_sides(buf, len, cfg_cluster_sides,
						     ARRAY_SIZE(cfg_cluster_sides),
						     &cfg_cluster_side_count);

	if (rc != REMAPPR_CONFIG_OK || cfg_cluster_side_count != 0U) {
		return rc;
	}
	for (uint8_t s = 0; s < ARRAY_SIZE(cfg_cluster_sides); s++) {
		cfg_cluster_sides[s] = (struct remappr_cluster_side){
			.side = s,
			.rows = KB_GEOM_ROWS,
			.cols = KB_GEOM_COLS,
			.encoder_count = kb_num_encoders(),
			.slider_count = remappr_slider_local_count(),
		};
	}
	cfg_cluster_side_count = ARRAY_SIZE(cfg_cluster_sides);
	return REMAPPR_CONFIG_OK;
}

static void kb_apply_cluster(const uint8_t *buf, size_t len, uint16_t num_positions)
{
	cfg_cluster_active = false;
	cfg_cluster_positions = num_positions;
	cfg_cluster_static_count = 0U;

	int rc = kb_apply_cluster_sides(buf, len);

#if defined(CONFIG_REMAPPR_CLUSTER)
	/* §5.2: a half infers its side only against a side map. */
	remappr_cluster_set_side_count((rc == REMAPPR_CONFIG_OK) ? cfg_cluster_side_count : 0U);
#endif
	if (rc == REMAPPR_CONFIG_OK) {
		rc = remappr_config_decode_cluster(buf, len, cfg_cluster_nodes,
						   ARRAY_SIZE(cfg_cluster_nodes), &cfg_cluster);
	}
	if (rc != REMAPPR_CONFIG_OK) {
		LOG_WRN("Cluster map (§N4c) decode failed (%d); mode B", rc);
		(void)remappr_node_bus_set_fwd_mode(REMAPPR_FWD_MODE_RESOLVED);
		return;
	}
	if (cfg_cluster.node_count == 0U) {
		/* §N4c self-describing join: no static map, but a keymap with room
		 * beyond this node's own keys is a cluster waiting to be filled —
		 * activate it EMPTY so followers can be placed from what they declare
		 * at join (kb_cluster_place). Without that headroom there is nowhere to
		 * place anyone, so this stays plain mode B with the capability
		 * untouched, exactly as before. */
		if (num_positions > KB_NUM_POSITIONS) {
			/* The decode leaves nodes NULL for an empty table; point it at
			 * the pool so a placement has somewhere to append. */
			cfg_cluster.nodes = cfg_cluster_nodes;
			cfg_cluster_active = true;
			LOG_INF("Cluster open (§N4c self-describing): %u position(s) "
				"free for followers to claim",
				num_positions - KB_NUM_POSITIONS);
		}
		return;
	}

	uint8_t bad = 0U;
	enum remappr_cluster_validate_status vs =
		remappr_cluster_validate(&cfg_cluster, num_positions, &bad);

	if (vs != REMAPPR_CLUSTER_VALIDATE_OK) {
		LOG_WRN("Cluster map invalid (%s at node %u vs %u positions); mode B",
			vs == REMAPPR_CLUSTER_VALIDATE_OVERLAP ? "overlap" : "OOB",
			bad, num_positions);
		(void)remappr_node_bus_set_fwd_mode(REMAPPR_FWD_MODE_RESOLVED);
		return;
	}

	cfg_cluster_active = true;
	cfg_cluster_static_count = cfg_cluster.node_count;
	LOG_INF("Cluster map active (§N4c mode-A): %u node(s), %u positions",
		cfg_cluster.node_count, num_positions);
}

const struct remappr_cluster_config *kb_cluster_config(void)
{
	return cfg_cluster_active ? &cfg_cluster : NULL;
}

static uint8_t kb_own_side(void)
{
#if defined(CONFIG_REMAPPR_CLUSTER)
	struct remappr_cluster_ident me;

	remappr_cluster_ident_get(&me);
	return me.side;
#else
	return REMAPPR_SIDE_NONE;
#endif
}

/* Where a follower of @p side with @p span keys goes (§5.3). Side numbering is
 * on while this node's own side is in the map: a follower of another mapped
 * side that fits its range gets that range (true); one of no side, an unmapped
 * side, our own side or too big goes first fit above the map (false, @p r holds
 * the floors). With side numbering off, first fit above this node's own
 * inputs, as before. */
static bool kb_follower_slot(uint8_t side, uint32_t span, struct remappr_cluster_side_range *r)
{
	const uint8_t own = kb_own_side();

	if (!remappr_cluster_side_range(cfg_cluster_sides, cfg_cluster_side_count, own, r)) {
		*r = (struct remappr_cluster_side_range){
			.position_base = KB_NUM_POSITIONS,
			.encoder_base = kb_num_encoders(),
			.slider_base = remappr_slider_local_count(),
		};
		return false;
	}
	if (side != own &&
	    remappr_cluster_side_range(cfg_cluster_sides, cfg_cluster_side_count, side, r) &&
	    span <= r->position_span) {
		return true;
	}
	if (side != REMAPPR_SIDE_NONE) {
		LOG_WRN("Follower of side %u (%u keys) does not fit a side of its own; "
			"placing it above the side map", side, span);
	}
	(void)remappr_cluster_side_range(cfg_cluster_sides, cfg_cluster_side_count,
					 REMAPPR_SIDE_NONE, r);
	return false;
}

/* The side map's end in every address space: the floor above it. */
static void kb_map_end(struct remappr_cluster_side_range *r)
{
	(void)remappr_cluster_side_range(cfg_cluster_sides, cfg_cluster_side_count,
					 REMAPPR_SIDE_NONE, r);
}

void kb_own_range(struct remappr_cluster_side_range *out)
{
	if (!remappr_cluster_side_range(cfg_cluster_sides, cfg_cluster_side_count,
					kb_own_side(), out) ||
	    (uint32_t)out->position_base + out->position_span > cfg_cluster_positions) {
		/* No side, or a keymap of this node's keys only: nothing to shift. */
		*out = (struct remappr_cluster_side_range){0};
	}
}

bool kb_cluster_place_sliders(struct remappr_cluster_node *node, uint8_t slider_count,
			      uint8_t side)
{
	struct remappr_cluster_side_range r;
	bool fixed = kb_follower_slot(side, (uint32_t)node->rows * node->cols, &r);

	if (fixed && slider_count > r.slider_count) {
		kb_map_end(&r); /* more than its side holds: above the map */
		fixed = false;
	}
	if (!remappr_cluster_place_sliders(&cfg_cluster, node, slider_count,
					   remappr_slider_cluster_max(), r.slider_base)) {
		return false;
	}
	/* A side's range is fixed: first fit from its base must land on it. */
	if (fixed && slider_count != 0U && node->slider_base != r.slider_base) {
		node->slider_count = 0U;
		return false;
	}
	return true;
}

static bool kb_cluster_place_encoders(struct remappr_cluster_node *node,
				      uint16_t encoder_count, uint8_t side)
{
	struct remappr_cluster_side_range r;
	bool fixed = kb_follower_slot(side, (uint32_t)node->rows * node->cols, &r);

	if (fixed && encoder_count > r.encoder_count) {
		kb_map_end(&r); /* more than its side holds: above the map */
		fixed = false;
	}
	if (!remappr_cluster_place_encoders(&cfg_cluster, node, encoder_count, UINT8_MAX + 1,
					    r.encoder_base)) {
		return false;
	}
	return !fixed || encoder_count == 0U || node->encoder_base == r.encoder_base;
}

bool kb_cluster_place(const uint8_t *uid, uint8_t uid_len, uint8_t rows, uint8_t cols,
		      uint16_t encoder_count, uint8_t slider_count, uint8_t side)
{
	const struct remappr_cluster_node *placed = NULL;
	struct remappr_cluster_side_range r;
	const bool fixed = kb_follower_slot(side, (uint32_t)rows * cols, &r);

	/* The address arithmetic lives in the pure cluster toolkit beside
	 * find/resolve/validate; this node supplies the floor (its side's base, or
	 * the end of what is reserved below) and the keymap the range must fit. */
	enum remappr_cluster_place_status st = remappr_cluster_place(
		&cfg_cluster, (uint8_t)ARRAY_SIZE(cfg_cluster_nodes), uid, uid_len,
		rows, cols, cfg_cluster_positions, r.position_base, &placed);

	if (st == REMAPPR_CLUSTER_PLACE_OK && fixed && placed->position_base != r.position_base) {
		/* Another node holds its side's range: above the map instead. */
		LOG_WRN("Side %u's range is taken; placing the follower above the side map",
			side);
		(void)remappr_cluster_unplace(&cfg_cluster, uid, uid_len);
		kb_map_end(&r);
		side = REMAPPR_SIDE_NONE;
		st = remappr_cluster_place(&cfg_cluster, (uint8_t)ARRAY_SIZE(cfg_cluster_nodes),
					   uid, uid_len, rows, cols, cfg_cluster_positions,
					   r.position_base, &placed);
	}
	if (!fixed) {
		side = REMAPPR_SIDE_NONE; /* its encoders and sliders follow its keys */
	}

	switch (st) {
	case REMAPPR_CLUSTER_PLACE_OK: {
		struct remappr_cluster_node *n = &cfg_cluster_nodes[cfg_cluster.node_count - 1U];

		cfg_cluster_active = true; /* a placed follower activates an empty map */
		/* §4a: give it a slice of the cluster ENCODER space too. One that does
		 * not fit would land its detents on someone else's encoders, so refuse
		 * the whole placement. */
		if (!kb_cluster_place_encoders(n, encoder_count, side)) {
			LOG_WRN("Cannot place follower's %u encoder(s); dropping it",
				encoder_count);
			(void)remappr_cluster_unplace(&cfg_cluster, uid, uid_len);
			return false;
		}
		/* Its sliders too: one that does not fit only loses its sliders
		 * (their moves drop), the keys still land. */
		if (!kb_cluster_place_sliders(n, slider_count, side)) {
			LOG_WRN("Cannot place follower's %u slider(s)", slider_count);
		}
		LOG_INF("Placed follower (%ux%u, side %u) at cluster position base %u "
			"(%u node(s))", rows, cols, side, placed->position_base,
			cfg_cluster.node_count);
		return true;
	}
	case REMAPPR_CLUSTER_PLACE_PRESENT:
		return true; /* a re-join keeps the range it already holds */
	case REMAPPR_CLUSTER_PLACE_FULL:
		LOG_WRN("Cluster full (%u nodes); cannot place a new follower",
			cfg_cluster.node_count);
		return false;
	case REMAPPR_CLUSTER_PLACE_NO_SPACE:
		LOG_WRN("Cannot place follower (%ux%u vs %u cluster positions)",
			rows, cols, cfg_cluster_positions);
		return false;
	default:
		return false; /* nothing to place, or a UID we cannot key on */
	}
}

#if defined(CONFIG_REMAPPR_CONTROL_NS_CLUSTER)
/* GET_MEMBERS position_base (§5.3): this node's side base (0 as a coordinator
 * with no side), or where a member was placed. */
static uint16_t kb_member_base(const uint8_t *uid)
{
	struct remappr_cluster_side_range r;
	uint16_t base = REMAPPR_CLUSTER_BASE_UNKNOWN;

	if (uid == NULL) {
		if (remappr_cluster_side_range(cfg_cluster_sides, cfg_cluster_side_count,
					       kb_own_side(), &r)) {
			return r.position_base;
		}
		return remappr_node_bus_is_main() ? 0U : REMAPPR_CLUSTER_BASE_UNKNOWN;
	}
	kb_cluster_lock();
	const struct remappr_cluster_node *n =
		remappr_cluster_find(kb_cluster_config(), uid, 8U);

	if (n != NULL) {
		base = n->position_base;
	}
	kb_cluster_unlock();
	return base;
}
#endif

void kb_cluster_release(const uint8_t *uid, uint8_t uid_len)
{
	/* A follower we PLACED has gone for good: hand its range back so the next
	 * module to arrive can claim it. A statically mapped node is left alone —
	 * its entry belongs to the config, which re-decodes it on the next load, and
	 * dropping it here would silently edit the user's map.
	 *
	 * The blob's entries occupy the front of the pool (the decode fills it) and
	 * placements only ever append, so an index below the static count is the
	 * config's; releases never disturb that prefix. */
	kb_cluster_lock();

	const struct remappr_cluster_node *n =
		remappr_cluster_find(&cfg_cluster, uid, uid_len);

	if (n != NULL && (size_t)(n - cfg_cluster_nodes) >= cfg_cluster_static_count &&
	    remappr_cluster_unplace(&cfg_cluster, uid, uid_len)) {
		LOG_INF("Released departed follower's cluster range (%u node(s) left)",
			cfg_cluster.node_count);
	}
	kb_cluster_unlock();
}
#endif /* CONFIG_REMAPPR_NODE_BUS_POSITION_FWD */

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
	kb_cluster_lock();
	(void)remappr_node_bus_set_fwd_mode(
		IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FWD_PHYSICAL_BOOT) ? REMAPPR_FWD_MODE_PHYSICAL
								      : REMAPPR_FWD_MODE_RESOLVED);
	cfg_cluster_active = false;
	cfg_cluster.node_count = 0U;
	cfg_cluster_static_count = 0U;
	cfg_cluster_positions = 0U; /* no keymap: own range unshifted */
	(void)remappr_node_bus_set_cluster_resolvable(false);
	kb_cluster_unlock();
	(void)remappr_node_bus_request_rehello();
#endif
}

/* The cluster tables of a config, as one consumer because they build on each
 * other: the node role (boot only), the PSK, the link profile, the forwarding
 * mode and the cluster map, which is gated against the keymap decoded just
 * before the consumers run (cfg_keymap). */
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
	const uint16_t num_positions = cfg_keymap.num_positions;

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD) && defined(CONFIG_REMAPPR_CONTROL_NS_CLUSTER)
	remappr_cluster_set_base_fn(kb_member_base); /* idempotent, every load */
#endif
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
	kb_cluster_lock();
	kb_apply_fwd_mode(buf, len); /* §N4c: config-declared mode-A/B forwarding */
	/* §N4c: decode + §21-gate the cluster map against the keymap just decoded;
	 * a bad map degrades to mode B (retracts the capability). Followers placed
	 * under the previous map are placed again on their next event. */
	kb_apply_cluster(buf, len, num_positions);
	/* §6 N5b: publish whether we hold a resolvable cluster map so a mode-A main
	 * that lacks one retracts CAP_POSITION (promote->mode-B). */
	(void)remappr_node_bus_set_cluster_resolvable(kb_cluster_config() != NULL);
	kb_cluster_unlock();
	/* A COMMIT may change what this node advertises: peers re-negotiate. */
	(void)remappr_node_bus_request_rehello();
#else
	ARG_UNUSED(num_positions);
#endif
}

REMAPPR_CONFIG_CONSUMER_DEFINE(kb_tbl_cluster, NULL, kb_apply_cluster_tables);
#endif /* CONFIG_REMAPPR_NODE_BUS */

#if defined(CONFIG_REMAPPR_BLE)
/* Link speed plan S6: the link profile's BLE host mode. Apart from the node
 * bus's profile apply above: a BLE keyboard may have no node bus, and fast is
 * not tied to the gaming profile's wired-power rule. No config, no
 * TBL_LINK_PROFILE or a rejected one = battery (the decoder resets to it). */
static void kb_apply_ble_host_mode(const uint8_t *buf, size_t len)
{
	struct remappr_link_profile p;
	bool present;

	remappr_link_profile_default(&p);
	if (buf != NULL) {
		(void)remappr_config_decode_link_profile(buf, len, &p, &present);
	}
	remappr_ble_set_host_fast(p.ble_host_mode == REMAPPR_BLE_HOST_MODE_FAST);
}

REMAPPR_CONFIG_CONSUMER_DEFINE(kb_tbl_ble_mode, NULL, kb_apply_ble_host_mode);
#endif /* CONFIG_REMAPPR_BLE */

/* The shared tables this image reads, checked by the same rules the mouse and
 * the joystick use (audit 2026-11 E #30), at the pool sizes it decodes into. */
static const struct remappr_config_shared_rules kb_shared_rules = {
	.tables = (IS_ENABLED(CONFIG_REMAPPR_RADIO_LINK_SVC) ? REMAPPR_SHARED_TBL_RADIO : 0U) |
		  (IS_ENABLED(CONFIG_REMAPPR_HID_MOUSE) ? REMAPPR_SHARED_TBL_MOUSE : 0U) |
		  (IS_ENABLED(CONFIG_REMAPPR_PERSONALITY_ADAPTER) ? REMAPPR_SHARED_TBL_ACTIONS
								   : 0U),
#if defined(CONFIG_REMAPPR_HID_MOUSE)
	.accel_points = ARRAY_SIZE(cfg_mouse_accel),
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

/* Store gate, the keyboard's part: only a keyboard config with a keymap (audit
 * 2026-11 E #27), whose shared tables pass the shared check, whose &peripheral
 * keys name a driven peripheral and whose encoder and slider bindings name
 * inputs it can bind. A host's new config must also use only the behavior
 * families built in (kb_config_check_push()). device_config adds the
 * rest (a config for this device, TBL_SENSOR fits the sensors present, TBL_POWER,
 * no consumer refuses a table), so only such a config is accepted at VALIDATE
 * and may become active (sensor-settings plan §0). A refused stored slot is
 * kept, not erased (device_config's seed). */
static int kb_config_check(const uint8_t *blob, size_t len)
{
	int rc = remappr_config_check_keyboard(blob, len);

	if (rc != REMAPPR_CONFIG_OK) {
		LOG_WRN("Config v%u refused: not a keyboard config (%d)",
			sys_get_le32(&blob[8]), rc);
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
	rc = (rc != 0) ? rc : remappr_config_check_peripherals(blob, len, kb_peripheral_kinds());
	/* §4a: bindings only for the encoders this image can bind; the slider
	 * service checks TBL_SLIDER the same way, so without it none may bind. */
	rc = (rc != 0) ? rc : remappr_config_encoders_check(blob, len, KB_ENCODER_SPACE);
#if !defined(CONFIG_REMAPPR_SLIDER_SVC)
	rc = (rc != 0) ? rc : remappr_config_sliders_check(blob, len, 0U);
#endif
	return rc;
}

/* A host's new config may use only the behaviors and families this build has,
 * only behaviors whose host outputs it counts (lib/behavior/Kconfig), and only
 * macro calls the player makes (config_check.c). A
 * stored or synced one still loads without this: the keys bound to a missing
 * behavior do nothing (kb_log_inert(), GET_BEHAVIORS). */
#if defined(CONFIG_REMAPPR_DEVICE_CONFIG_PUSH_CHECK)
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
	return (rc != 0) ? rc : remappr_config_check_keymap(blob, len, &cfg_pools);
}
#endif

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

/* The keymap the engine boots on (load_stored_config()), decoded before the
 * engine exists. NULL = the built-in one. */
static const struct remappr_keymap *kb_boot_keymap;

/* Boot: decode the stored config's keymap (device_config then applies its other
 * tables: the parts, TBL_POWER, the consumers), or, on the defaults, pick the
 * built-in keymap — the compiled-in safe blob in recovery, where the store's
 * active blob is the suspect config and none of its tables run. */
static int kb_boot_apply(const uint8_t *blob, size_t len)
{
	kb_boot_keymap = NULL;
	if (blob == NULL) {
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
		if (kb_safe_mode) {
			blob = remappr_safe_blob(&len);
			if (remappr_config_decode_keymap(blob, len, &cfg_pools, &cfg_keymap) ==
			    REMAPPR_CONFIG_OK) {
				kb_boot_keymap = &cfg_keymap;
			}
		}
#endif
		return 0;
	}
	if (remappr_config_decode_keymap(blob, len, &cfg_pools, &cfg_keymap) !=
	    REMAPPR_CONFIG_OK) {
		LOG_WRN("Stored config failed to decode; using built-in keymap");
		return -EINVAL;
	}
	kb_log_inert(&cfg_keymap, blob);
	kb_apply_matrix_timing(&cfg_keymap);
	/* The autocorrect dictionary its consumer binds now does not last: it is
	 * engine state, and remappr_engine_init() (which runs after this) zeroes
	 * it. kb_bind_active_autocorrect() binds it once the engine exists. */
	kb_boot_keymap = &cfg_keymap;
	return 0;
}

/* COMMIT (§19): decode the freshly committed blob and hand the new keymap to the
 * engine; device_config then applies its other tables live (the parts,
 * TBL_POWER, and every consumer: the keyboard's own kb_tbl_* — pointer and radio
 * settings, a split build forwarding the radio ones to the coprocessor, the
 * autocorrect dictionary, §F bindings, the cluster tables, where only the node
 * role waits for a reboot — and the services'). Runs on the dispatch thread
 * (the main loop), so remappr_engine_set_keymap()'s single-thread contract
 * holds. */
static int kb_commit_apply(const uint8_t *blob, size_t len)
{
	/* Flush in-flight tap-holds and macros while the pools still hold the
	 * behaviors and steps they point into; the decode below rewrites them. */
	remappr_engine_quiesce(&engine);
	if (remappr_config_decode_keymap(blob, len, &cfg_pools, &cfg_keymap) !=
	    REMAPPR_CONFIG_OK) {
		LOG_ERR("Committed config failed to decode; running the built-in keymap");
		return -EINVAL; /* device_config puts the defaults on: kb_commit_defaults() */
	}
	kb_log_inert(&cfg_keymap, blob);
	remappr_engine_set_keymap(&engine, &cfg_keymap);
	/* The keymap swap resets the engine's base layer; re-apply a persisted
	 * &setbasesaved choice exactly as boot does (the engine refuses a layer
	 * the new keymap no longer has). */
	kb_base_layer_restore(&engine);
	kb_unicode_mode_restore(&engine); /* the swap took the config's mode */
	kb_apply_matrix_timing(&cfg_keymap);
#if defined(CONFIG_REMAPPR_RGB_LED)
	rgb_apply_blob(blob, len); /* the per-key RGB map from the same blob */
#endif
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* A freshly committed config is presumed good: clear any boot-counter trip
	 * (so a host re-flash exits recovery on the next boot) and record its
	 * config_version (blob offset 8) as last-known-good. If the new config is
	 * also bad, the counter simply re-trips. */
	(void)remappr_safe_mode_mark_good(remappr_safe_mode_retained_backend(),
					  (len >= 12U) ? sys_get_le32(&blob[8]) : 0U);
#endif
	LOG_INF("Activated app-pushed config (engine gen %u)",
		remappr_engine_generation(&engine));
	return 0;
}

/* A committed blob passed the store's validation but not the keymap decode. The
 * decode fills cfg_pools IN PLACE and can stop partway (a later table over its
 * cap, a bad reference), so the pools the engine is running are now a mix of the
 * old and the rejected config, and the commit already replaced the blob the
 * autocorrect dictionary points into. Move the engine onto the built-in
 * (devicetree) keymap; device_config returns every other table to its defaults.
 * The control core then reverts the store to the previous config and activates
 * it again (h_commit), so this is only the state between the two.
 * (Decoding into a second pool set first would avoid the swap, at the cost of
 * doubling the ~17 KB of decode pools.) */
static void kb_commit_defaults(void)
{
	const struct remappr_keymap *km = kb_builtin_keymap();

	remappr_engine_set_keymap(&engine, km);
	kb_apply_matrix_timing(km); /* built-in carries no override: DT defaults */
#if defined(CONFIG_REMAPPR_RGB_LED)
	remappr_rgb_led_set_keymap(NULL);
#endif
	kb_base_layer_restore(&engine);
	kb_unicode_mode_restore(&engine);
}

/* device_config's apply(): the boot load until the engine exists, then COMMIT. */
static int kb_config_apply(const uint8_t *blob, size_t len)
{
	if (!kb_config_booted) {
		return kb_boot_apply(blob, len);
	}
	if (blob == NULL) {
		kb_commit_defaults();
		return 0;
	}
	return kb_commit_apply(blob, len);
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
	/* Trial-decode the seed against the pools a boot load uses. A built-in
	 * keymap they cannot hold (more composites/macros than the pools) would be
	 * stored, fail to decode on every following boot, and be re-seeded each
	 * time — a slot erase + write per boot. The engine runs the built-in keymap
	 * here, so the pools are free to borrow. */
	int rc = remappr_config_decode_keymap(buf, (size_t)n, &cfg_pools, &cfg_keymap);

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
#if defined(CONFIG_REMAPPR_DEVICE_CONFIG_PUSH_CHECK)
	.check_push = kb_config_check_push,
#endif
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
	(void)remappr_device_config_open(&kb_desc); /* the slot scan, once per boot */
	return remappr_device_config_load(blob, len);
}

const struct remappr_keymap *load_stored_config(void)
{
	/* What the control core reports (GET_PERSONALITY_MAP): a keyboard NODE,
	 * with the board's hardware-capability bitmask. */
	kb_desc.info.hw_caps = kb_caps_bits();
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* In recovery the keyboard runs the compiled-in safe blob, not the user's
	 * config: say so, so the app offers a re-flash instead of a keymap editor
	 * over a config that is not running (audit 2026-11 E #33). The store stays
	 * wired so a host can re-flash (the whole point of recovery). */
	if (kb_safe_mode) {
		kb_desc.info.personality = REMAPPR_PERSONALITY_RECOVERY;
		kb_desc.recovery = true;
	}
#endif
	(void)remappr_device_config_init(&kb_desc);
	kb_config_booted = true; /* a later config is a COMMIT: no role change */
	return kb_boot_keymap;
}

#else /* !CONFIG_REMAPPR_CONFIG_STORE_FLASH */

const struct remappr_keymap *load_stored_config(void)
{
	return NULL;
}

int kb_boot_config_load(const uint8_t **blob, size_t *len)
{
	ARG_UNUSED(blob);
	ARG_UNUSED(len);
	return -ENOENT; /* no config store on this board */
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
#include <remappr/config_blob.h> /* struct remappr_cluster_side_range (kb_own_range) */

/* §N4c mode-A: with no config store there is no pushed cluster map, so the RX path
 * always sees mode B (NULL). */
const struct remappr_cluster_config *kb_cluster_config(void)
{
	return NULL;
}

bool kb_cluster_place_sliders(struct remappr_cluster_node *node, uint8_t slider_count,
			      uint8_t side)
{
	ARG_UNUSED(node);
	ARG_UNUSED(slider_count);
	ARG_UNUSED(side);
	return false;
}

bool kb_cluster_place(const uint8_t *uid, uint8_t uid_len, uint8_t rows, uint8_t cols,
		      uint16_t encoder_count, uint8_t slider_count, uint8_t side)
{
	ARG_UNUSED(slider_count);
	ARG_UNUSED(uid);
	ARG_UNUSED(uid_len);
	ARG_UNUSED(rows);
	ARG_UNUSED(cols);
	ARG_UNUSED(encoder_count);
	ARG_UNUSED(side);
	return false; /* nothing to place into */
}

void kb_own_range(struct remappr_cluster_side_range *out)
{
	*out = (struct remappr_cluster_side_range){0}; /* no config: no side map */
}

void kb_cluster_release(const uint8_t *uid, uint8_t uid_len)
{
	ARG_UNUSED(uid);
	ARG_UNUSED(uid_len);
}
#endif

#if defined(CONFIG_REMAPPR_HID_MOUSE)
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
