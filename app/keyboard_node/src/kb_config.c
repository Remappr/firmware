/*
 * Remappr keyboard_node — stored config load + decode pools.
 *
 * Split from main.c (see kb_internal.h). Owns the config store, the decode pools
 * an app-pushed RMBC blob lands in (§19), and load_stored_config(): at boot it
 * returns the keymap decoded from the active stored blob — or, in recovery, the
 * compiled-in safe blob — leaving NULL to mean "use the built-in fallback so the
 * board always types (§24)". cfg_store / cfg_pools / cfg_keymap are shared with
 * the RGB and control paths (re-decode on COMMIT, re-flash over control). Without
 * CONFIG_REMAPPR_CONFIG_STORE_FLASH the load is a stub.
 *
 * SPDX-License-Identifier: Apache-2.0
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

#include <zephyr/storage/flash_map.h> /* config slot size */
#include <zephyr/sys/byteorder.h>

#include <remappr/config_store.h>
#include <remappr/config_blob.h>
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

/* Decode storage for an app-pushed config blob (§19), sized by Kconfig
 * (CONFIG_REMAPPR_KB_CFG_*) and, for the bindings that name the board's own
 * inputs, by the devicetree. The active blob is held in cfg_scratch. */
/* The engine has loaded its boot config (or found none): from here on a
 * config arrives by COMMIT. Set by load_stored_config(). */
static bool kb_config_booted;

/* The keyboard reads its tables through the consumer list (kb_tbl_* below). */
BUILD_ASSERT(IS_ENABLED(CONFIG_REMAPPR_CONFIG_CONSUMERS),
	     "a keyboard with a config store needs CONFIG_REMAPPR_CONFIG_CONSUMERS");

struct remappr_config_store cfg_store;
static uint8_t cfg_scratch[CONFIG_REMAPPR_KB_CFG_SCRATCH_BYTES];
BUILD_ASSERT(CONFIG_REMAPPR_KB_CFG_SCRATCH_BYTES <= FIXED_PARTITION_SIZE(config_a_partition),
	     "CONFIG_REMAPPR_KB_CFG_SCRATCH_BYTES is larger than a config slot");
/* At least one record per built-in cell: the §24 seed encodes the built-in grid
 * one BEHAVIOR record per cell, and it must decode back on the next boot. */
static struct remappr_behavior
	cfg_behaviors[MAX(KB_BUILTIN_CELLS, CONFIG_REMAPPR_KB_CFG_BEHAVIORS)];
static struct remappr_behavior cfg_cells[KB_CFG_CELLS_CAP];
/* A behavior family built out (lib/behavior/Kconfig) has no pool here: its
 * table is refused before it decodes (remappr_config_check_families). */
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

	if (remappr_config_store_active(&cfg_store, &buf, &len) != REMAPPR_STORE_OK) {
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
static void kb_apply_cluster_psk(const uint8_t *buf, size_t len)
{
	uint8_t psk[REMAPPR_CLUSTER_PSK_LEN];
	bool present = false;

	if (remappr_config_decode_cluster_psk(buf, len, psk, &present) !=
	    REMAPPR_CONFIG_OK) {
		return; /* malformed table: keep any previously provisioned key */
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

static void kb_apply_cluster(const uint8_t *buf, size_t len, uint16_t num_positions)
{
	cfg_cluster_active = false;
	cfg_cluster_positions = num_positions;
	cfg_cluster_static_count = 0U;

	int rc = remappr_config_decode_cluster(buf, len, cfg_cluster_nodes,
					       ARRAY_SIZE(cfg_cluster_nodes),
					       &cfg_cluster);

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

bool kb_cluster_place_sliders(struct remappr_cluster_node *node, uint8_t slider_count)
{
	return remappr_cluster_place_sliders(&cfg_cluster, node, slider_count,
					     remappr_slider_cluster_max(),
					     remappr_slider_local_count());
}

bool kb_cluster_place(const uint8_t *uid, uint8_t uid_len, uint8_t rows, uint8_t cols,
		      uint16_t encoder_count, uint16_t pointer_count, uint8_t slider_count)
{
	const struct remappr_cluster_node *placed = NULL;
	/* The address arithmetic lives in the pure cluster toolkit beside
	 * find/resolve/validate; this node supplies the two facts only it knows —
	 * its own key space (the floor the cursor starts at) and the cluster keymap
	 * the range must fit. Encoder/pointer counts are declared but not yet placed
	 * (those address spaces land with the mouse/encoder forward path). */
	enum remappr_cluster_place_status st = remappr_cluster_place(
		&cfg_cluster, (uint8_t)ARRAY_SIZE(cfg_cluster_nodes), uid, uid_len,
		rows, cols, cfg_cluster_positions, KB_NUM_POSITIONS, &placed);

	ARG_UNUSED(pointer_count);

	switch (st) {
	case REMAPPR_CLUSTER_PLACE_OK:
		cfg_cluster_active = true; /* a placed follower activates an empty map */
		/* §4a: give it a slice of the cluster ENCODER space too, above the
		 * encoders this node owns. A follower with none is a no-op; one that
		 * does not fit keeps encoder_base 0 and its detents land on ours, so
		 * refuse the whole placement rather than shadow our own encoders. */
		if (!remappr_cluster_place_encoders(
			    &cfg_cluster,
			    &cfg_cluster_nodes[cfg_cluster.node_count - 1U],
			    encoder_count, UINT8_MAX + 1, kb_num_encoders())) {
			LOG_WRN("Cannot place follower's %u encoder(s); dropping it",
				encoder_count);
			(void)remappr_cluster_unplace(&cfg_cluster, uid, uid_len);
			return false;
		}
		/* Its sliders too: one that does not fit only loses its sliders
		 * (their moves drop), the keys still land. */
		if (!kb_cluster_place_sliders(&cfg_cluster_nodes[cfg_cluster.node_count - 1U],
					      slider_count)) {
			LOG_WRN("Cannot place follower's %u slider(s)", slider_count);
		}
		LOG_INF("Placed follower (%ux%u) at cluster position base %u (%u node(s))",
			rows, cols, placed->position_base, cfg_cluster.node_count);
		return true;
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
	(void)remappr_node_bus_set_cluster_psk(NULL, 0U);
	kb_link_profile_restore();
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	kb_cluster_lock();
	(void)remappr_node_bus_set_fwd_mode(
		IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FWD_PHYSICAL_BOOT) ? REMAPPR_FWD_MODE_PHYSICAL
								      : REMAPPR_FWD_MODE_RESOLVED);
	cfg_cluster_active = false;
	cfg_cluster.node_count = 0U;
	cfg_cluster_static_count = 0U;
	(void)remappr_node_bus_set_cluster_resolvable(false);
	kb_cluster_unlock();
	(void)remappr_node_bus_request_rehello();
#endif
}

/* The cluster tables of a config, as one consumer because they build on each
 * other: the node role (boot only), the PSK, the link profile, the forwarding
 * mode and the cluster map, which is gated against the keymap decoded just
 * before the consumers run (cfg_keymap). */
static void kb_apply_cluster_tables(const uint8_t *buf, size_t len)
{
	const uint16_t num_positions = cfg_keymap.num_positions;

	if (buf == NULL) {
		kb_cluster_defaults();
		return;
	}
	if (!kb_config_booted) {
		kb_apply_role(buf, len); /* §N4b: config-declared coordinator/follower role */
	}
	kb_apply_cluster_psk(buf, len); /* §6 N5b: cluster PSK for election/roster MAC */
	kb_apply_link_profile(buf, len); /* §8 N6: latency/link profile knobs */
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

/* Store gate: only a keyboard config with a keymap (audit 2026-11 E #27), whose
 * shared tables pass the shared check, whose &peripheral keys name a driven
 * peripheral, whose behaviors are all built in, whose TBL_SENSOR fits the sensors
 * present and whose tables no consumer refuses, is accepted at VALIDATE and
 * may become active (sensor-settings plan §0). A refused stored slot is kept,
 * not erased (kb_seed_builtin_config). */
static int kb_store_accept(void *user, const uint8_t *blob, size_t len)
{
	ARG_UNUSED(user);
	int rc = remappr_config_check_keyboard(blob, len);

	if (rc != REMAPPR_CONFIG_OK) {
		LOG_WRN("Config v%u refused: not a keyboard config (%d)",
			sys_get_le32(&blob[8]), rc);
		return rc;
	}
	rc = remappr_config_check_shared(blob, len, &kb_shared_rules);
	/* §5.2-J: only the &peripheral kinds this build drives (E #34). */
	rc = (rc != 0) ? rc : remappr_config_check_peripherals(blob, len, kb_peripheral_kinds());
	/* Only the behavior families this build has (lib/behavior/Kconfig); with
	 * every family built there is nothing to refuse. */
	rc = (rc != 0 || REMAPPR_BEHAVIOR_ALL_FAMILIES) ? rc
						       : remappr_config_check_families(blob, len);
	/* §4a: bindings only for the encoders this image can bind; the slider
	 * service checks TBL_SLIDER the same way, so without it none may bind. */
	rc = (rc != 0) ? rc : remappr_config_encoders_check(blob, len, KB_ENCODER_SPACE);
#if !defined(CONFIG_REMAPPR_SLIDER_SVC)
	rc = (rc != 0) ? rc : remappr_config_sliders_check(blob, len, 0U);
#endif
#if defined(CONFIG_REMAPPR_PART)
	rc = (rc != 0) ? rc : remappr_part_config_check(blob, len);
#endif
#if defined(CONFIG_REMAPPR_POWER)
	rc = (rc != 0) ? rc : remappr_power_svc_config_check(blob, len);
#endif
#if defined(CONFIG_REMAPPR_CONFIG_CONSUMERS)
	rc = (rc != 0) ? rc : remappr_config_consumers_check(blob, len);
#endif
	return rc;
}

/* The config store over the flash slots, gated by what the image validates. */
static int kb_store_init(void)
{
	return remappr_config_store_init_ex(&cfg_store, remappr_config_store_flash_backend(),
					    cfg_scratch, sizeof(cfg_scratch),
					    kb_store_accept, NULL);
}

/* Open the store once per boot: the unified boot path opens it in its
 * config-load phase (kb_boot_config_load), the legacy path when the engine
 * loads its config; whichever comes first does the slot scan. */
static bool kb_store_opened;
static int kb_store_rc;

static int kb_config_store_open(void)
{
	if (kb_store_opened) {
		return kb_store_rc;
	}
	kb_store_opened = true;
#if defined(CONFIG_REMAPPR_PART)
	(void)remappr_part_start(); /* defaults before the gate checks or applies a config */
#endif
	kb_store_rc = kb_store_init();
	return kb_store_rc;
}

/* The boot path's config_load (remappr/boot.h): the active stored config, so
 * boot validates it against the board and takes the personality it declares.
 * Nothing is decoded or applied here; the engine does that in the pipelines
 * phase (load_stored_config). In recovery this is still the stored config —
 * boot ignores what it declares and the engine runs the safe blob. */
int kb_boot_config_load(const uint8_t **blob, size_t *len)
{
	if (kb_config_store_open() != REMAPPR_STORE_OK ||
	    remappr_config_store_active(&cfg_store, blob, len) != REMAPPR_STORE_OK) {
		return -ENOENT;
	}
	return 0;
}

/* Load + decode the active stored config. Returns the decoded keymap, or NULL
 * to use the built-in fallback. */
static const struct remappr_keymap *kb_load_stored_config(void)
{
	const uint8_t *buf;
	size_t len;

	/* Initialize the store FIRST, unconditionally: even in recovery the control
	 * core needs the backend wired so a host can re-flash (the whole point of
	 * recovery). An absent/invalid slot (ERR_NO_ACTIVE) still leaves the store
	 * usable for staging. */
	if (kb_config_store_open() != REMAPPR_STORE_OK) {
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
		/* In recovery a missing slot is expected and irrelevant — the engine
		 * runs the safe blob below — so don't bail; keep the wired store for
		 * re-flash. */
		if (!kb_safe_mode)
#endif
		return NULL;
	}

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	if (kb_safe_mode) {
		/* Recovery: drive the engine from the compiled-in safe blob (the stored
		 * config is suspect) while the initialized store stays wired for a host
		 * re-flash over control_usb. */
		buf = remappr_safe_blob(&len);
		if (remappr_config_decode_keymap(buf, len, &cfg_pools, &cfg_keymap) ==
		    REMAPPR_CONFIG_OK) {
			return &cfg_keymap;
		}
		return NULL; /* fall back to the built-in keymap */
	}
#endif

	if (remappr_config_store_active(&cfg_store, &buf, &len) !=
	    REMAPPR_STORE_OK) {
		return NULL;
	}
	if (remappr_config_decode_keymap(buf, len, &cfg_pools, &cfg_keymap) !=
	    REMAPPR_CONFIG_OK) {
		LOG_WRN("Stored config failed to decode; using built-in keymap");
		return NULL;
	}
	kb_apply_matrix_timing(&cfg_keymap);
#if defined(CONFIG_REMAPPR_PART)
	(void)remappr_part_config_apply(buf, len); /* checked by the store gate */
#endif
#if defined(CONFIG_REMAPPR_POWER)
	remappr_power_svc_config_apply(buf, len);
#endif
	/* Every other table, through its consumer: the keyboard's own below
	 * (kb_tbl_*: pointer settings, radio settings kept until the radio starts,
	 * §F action bindings, the cluster tables with the boot-only node role) and
	 * the services' (sliders, screens).
	 * NOTE: the autocorrect dictionary bound here does not last — it is engine
	 * state, and remappr_engine_init() (which runs after this returns) zeroes
	 * it. kb_bind_active_autocorrect() binds it once the engine exists. */
	remappr_config_consumers_apply(buf, len);
	return &cfg_keymap;
}

const struct remappr_keymap *load_stored_config(void)
{
	const struct remappr_keymap *km = kb_load_stored_config();

	kb_config_booted = true; /* a later config is a COMMIT: no role change */
	return km;
}

/* Put the store's view of the active slot back into cfg_scratch after the seed
 * path borrowed the buffer and then gave up (re-scans the slots; erases nothing). */
static void seed_restore_scratch(void)
{
	(void)kb_store_init();
}

void kb_seed_builtin_config(const struct remappr_keymap *km)
{
	if (km == NULL) {
		return;
	}
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	if (kb_safe_mode) {
		return; /* recovery: never overwrite the suspect stored config */
	}
#endif
	/* Reached when no decodable config loaded (kb_engine.c calls us in the
	 * "no stored config" branch). Seed only a store that holds no blob at all.
	 * A blob this image refuses or cannot decode is most likely the user's
	 * config from another firmware version: seeding would erase it, and with it
	 * the way back by re-flashing the older firmware. The engine already runs
	 * the built-in keymap from RAM, so the board types either way. */
	if (remappr_config_store_has_stored_blob(&cfg_store)) {
		LOG_WRN("Stored config not usable by this firmware; running the "
			"built-in keymap and keeping the stored config");
		return;
	}
	const uint32_t seed_ver = 1U;

	/* Encode straight into the store's scratch buffer rather than a dedicated
	 * one that would sit idle in RAM for the life of the image after this
	 * one-shot first boot. Nothing references the scratch on this path: no
	 * stored config decoded (that is why we are here), the control transports
	 * are not up yet, stage_write() streams the bytes to flash, and commit()
	 * reloads the new active blob into it. A keymap that does not fit is simply
	 * not seeded (encode returns ERR_BUDGET) — the board still types. */
	uint8_t *seed = cfg_scratch;
	int n = remappr_config_encode_keymap(km, seed, sizeof(cfg_scratch), seed_ver);

	if (n <= 0) {
		LOG_WRN("Built-in keymap encode failed (%d); store left empty", n);
		seed_restore_scratch();
		return;
	}
	/* The raw config-slot flash backend writes at the device block size (16-byte
	 * quad-words on STM32U5), so pad the blob up to a 16-byte multiple — the same
	 * alignment the app pads its pushed blob to (REMAPPR_CONTROL_BLOB_ALIGN).
	 * decode ignores trailing padding: every table is bounded by body_len. */
	size_t padded = ((size_t)n + 15U) & ~(size_t)15U;

	if (padded > sizeof(cfg_scratch)) {
		LOG_WRN("Built-in keymap seed too large (%zu B); store left empty",
			padded);
		seed_restore_scratch();
		return;
	}
	memset(&seed[n], 0, padded - (size_t)n);

	/* Trial-decode the seed against the pools a boot load uses. A built-in
	 * keymap they cannot hold (more composites/macros than the pools) would be
	 * stored, fail to decode on every following boot, and be re-seeded each
	 * time — a slot erase + write per boot. The engine runs the built-in keymap
	 * here, so the pools are free to borrow. */
	int drc = remappr_config_decode_keymap(seed, (size_t)n, &cfg_pools, &cfg_keymap);

	if (drc != REMAPPR_CONFIG_OK) {
		LOG_WRN("Built-in keymap does not fit the config pools (%d); not seeded",
			drc);
		seed_restore_scratch();
		return;
	}

	/* commit() validates the staged slot and flips it active (§21). */
	int rc = remappr_config_store_stage_begin(&cfg_store);

	if (rc == REMAPPR_STORE_OK) {
		rc = remappr_config_store_stage_write(&cfg_store, seed, padded);
	}
	if (rc == REMAPPR_STORE_OK) {
		rc = remappr_config_store_commit(&cfg_store);
	}
	if (rc != REMAPPR_STORE_OK) {
		LOG_WRN("Built-in keymap seed to store failed (rc=%d)", rc);
		seed_restore_scratch();
		return;
	}
	LOG_INF("Seeded built-in keymap as config v%u (%d bytes)", seed_ver, n);
}

#else /* !CONFIG_REMAPPR_CONFIG_STORE_FLASH */

const struct remappr_keymap *load_stored_config(void)
{
	return NULL;
}

void kb_seed_builtin_config(const struct remappr_keymap *km)
{
	ARG_UNUSED(km);
}

int kb_boot_config_load(const uint8_t **blob, size_t *len)
{
	ARG_UNUSED(blob);
	ARG_UNUSED(len);
	return -ENOENT; /* no config store on this board */
}

#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
/* §N4c mode-A: with no config store there is no pushed cluster map, so the RX path
 * always sees mode B (NULL). */
const struct remappr_cluster_config *kb_cluster_config(void)
{
	return NULL;
}

bool kb_cluster_place_sliders(struct remappr_cluster_node *node, uint8_t slider_count)
{
	ARG_UNUSED(node);
	ARG_UNUSED(slider_count);
	return false;
}

bool kb_cluster_place(const uint8_t *uid, uint8_t uid_len, uint8_t rows, uint8_t cols,
		      uint16_t encoder_count, uint16_t pointer_count, uint8_t slider_count)
{
	ARG_UNUSED(slider_count);
	ARG_UNUSED(uid);
	ARG_UNUSED(uid_len);
	ARG_UNUSED(rows);
	ARG_UNUSED(cols);
	ARG_UNUSED(encoder_count);
	ARG_UNUSED(pointer_count);
	return false; /* nothing to place into */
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
