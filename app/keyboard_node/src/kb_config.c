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

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "kb_internal.h"

#if defined(CONFIG_REMAPPR_HID) && defined(CONFIG_REMAPPR_BEHAVIOR)

#include <remappr/behavior.h> /* engine pool element types (combo/macro/...) */

LOG_MODULE_DECLARE(remappr_node, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)

#include <remappr/config_store.h>
#include <remappr/config_blob.h>
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
#include <remappr/safe_blob.h>
#endif

/* Decode storage for an app-pushed config blob (§19). Sized for a
 * single-keyboard config; the active blob is held in cfg_scratch. */
#define CFG_SCRATCH_BYTES 8192
struct remappr_config_store cfg_store;
static uint8_t cfg_scratch[CFG_SCRATCH_BYTES];
static struct remappr_behavior cfg_behaviors[128];
static struct remappr_behavior cfg_cells[KB_CFG_CELLS_CAP];
static struct remappr_combo cfg_combos[32];
static uint16_t cfg_combo_pos[128];
static uint16_t cfg_trigger_pos[128];
static struct remappr_behavior cfg_subs[64];
static struct remappr_macro cfg_macros[32];
static struct remappr_macro_step cfg_macro_steps[256];
static struct remappr_conditional cfg_conditionals[16];
static uint8_t cfg_cond_if[64];
static struct remappr_key_override cfg_key_overrides[32];
static struct remappr_leader_seq cfg_leaders[16];
static uint8_t cfg_leader_usages[80];
struct remappr_keymap cfg_keymap;
const struct remappr_config_pools cfg_pools = {
	.behaviors = cfg_behaviors, .behaviors_cap = ARRAY_SIZE(cfg_behaviors),
	.cells = cfg_cells, .cells_cap = ARRAY_SIZE(cfg_cells),
	.combos = cfg_combos, .combos_cap = ARRAY_SIZE(cfg_combos),
	.combo_positions = cfg_combo_pos,
	.combo_positions_cap = ARRAY_SIZE(cfg_combo_pos),
	.trigger_positions = cfg_trigger_pos,
	.trigger_positions_cap = ARRAY_SIZE(cfg_trigger_pos),
	.subs = cfg_subs, .subs_cap = ARRAY_SIZE(cfg_subs),
	.macros = cfg_macros, .macros_cap = ARRAY_SIZE(cfg_macros),
	.macro_steps = cfg_macro_steps,
	.macro_steps_cap = ARRAY_SIZE(cfg_macro_steps),
	.conditionals = cfg_conditionals,
	.conditionals_cap = ARRAY_SIZE(cfg_conditionals),
	.conditional_if = cfg_cond_if,
	.conditional_if_cap = ARRAY_SIZE(cfg_cond_if),
	.key_overrides = cfg_key_overrides,
	.key_overrides_cap = ARRAY_SIZE(cfg_key_overrides),
	.leaders = cfg_leaders, .leaders_cap = ARRAY_SIZE(cfg_leaders),
	.leader_usages = cfg_leader_usages,
	.leader_usages_cap = ARRAY_SIZE(cfg_leader_usages),
};

/* Load + decode the active stored config. Returns the decoded keymap, or NULL
 * to use the built-in fallback. */
const struct remappr_keymap *load_stored_config(void)
{
	const uint8_t *buf;
	size_t len;

	/* Initialize the store FIRST, unconditionally: even in recovery the control
	 * core needs the backend wired so a host can re-flash (the whole point of
	 * recovery). An absent/invalid slot (ERR_NO_ACTIVE) still leaves the store
	 * usable for staging. */
	if (remappr_config_store_init(&cfg_store,
				      remappr_config_store_flash_backend(),
				      cfg_scratch, sizeof(cfg_scratch)) !=
	    REMAPPR_STORE_OK) {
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
	return &cfg_keymap;
}

#else /* !CONFIG_REMAPPR_CONFIG_STORE_FLASH */

const struct remappr_keymap *load_stored_config(void)
{
	return NULL;
}

#endif /* CONFIG_REMAPPR_CONFIG_STORE_FLASH */

#endif /* CONFIG_REMAPPR_HID && CONFIG_REMAPPR_BEHAVIOR */
