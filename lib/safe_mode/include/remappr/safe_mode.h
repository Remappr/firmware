/*
 * Remappr safe-mode boot resilience — pure boot-attempt FSM (§G, Phase G).
 *
 * Boot resilience independent of config quality. A persisted boot-attempt
 * counter trips the device into a recovery personality after N consecutive
 * boots that never confirmed "good", or immediately on an explicit safe-boot
 * request (a button). The recovery personality runs only the always-on core
 * modules (control_usb + config_store), so a host can always re-flash a node
 * that a bad config would otherwise brick.
 *
 * This header + lib/safe_mode/safe_mode.c are the PURE layer — zero Zephyr
 * dependency, no allocation, no time — so they are unit-tested on native_sim
 * with an in-RAM backend, exactly like the dual-slot config_store resolver
 * (config_store.h) and the role resolver (role_mgr.h). The persisted state
 * lives behind an injected {load,store} seam; the Zephyr glue that backs it
 * with retained SRAM, wires the safe-boot button, and integrates the verdict
 * into the boot path lives in subsys/remappr/safe_mode
 * (CONFIG_REMAPPR_SAFE_MODE). lib/safe_mode is pure.
 *
 * The counter model: boot_begin() increments the persisted attempt count once
 * per boot and returns the verdict; mark_good() resets it once the node has
 * proven stable (see the subsys glue for the "good" definition — a delayed
 * uptime milestone, NOT merely "transports came up"). force_recovery() latches
 * a flag that makes the next boot enter recovery regardless of the count.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_SAFE_MODE_H_
#define REMAPPR_SAFE_MODE_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Identifies a valid persisted state. Retention RAM that does not carry this
 * magic (a cold power-on, or a freshly provisioned region) is treated as a
 * clean start: attempt count 0, no latched flags. */
#define REMAPPR_SAFE_MODE_MAGIC 0x53414645U /* "SAFE" */

/** Latched state flags (persisted alongside the counter). */
enum remappr_safe_mode_flag {
	/* An explicit recovery request (safe-boot button). Makes the next
	 * boot_begin() return RECOVERY regardless of the attempt count; cleared
	 * by mark_good(). */
	REMAPPR_SAFE_FLAG_FORCED = 1u << 0,
};

/**
 * Persisted safe-mode state. A small POD written verbatim to the backend, so
 * its layout is the on-retention format — keep it append-only and fixed-size.
 */
struct remappr_safe_mode_state {
	uint32_t magic;             /* REMAPPR_SAFE_MODE_MAGIC when valid       */
	uint16_t boot_attempts;     /* boots since the last mark_good()         */
	uint16_t flags;             /* enum remappr_safe_mode_flag bitmask      */
	uint32_t last_good_version; /* config_version of the last clean boot    */
};

_Static_assert(sizeof(struct remappr_safe_mode_state) == 12,
	       "remappr_safe_mode_state must stay a fixed 12-byte retention record");

/**
 * Persisted-state backend: a flat byte region (retention RAM on device, a RAM
 * array in tests). NOT slotted like the flash backend — the whole state struct
 * is read/written as one unit. Both callbacks return 0 on success, negative on
 * failure; a failed load() is treated as a clean start.
 */
struct remappr_safe_persist_backend {
	void *ctx;
	int (*load)(void *ctx, void *dst, size_t len);
	int (*store)(void *ctx, const void *src, size_t len);
};

/** Verdict of remappr_safe_mode_boot_begin(). */
enum remappr_safe_boot_decision {
	REMAPPR_SAFE_BOOT_NORMAL   = 0, /* proceed with the resolved config     */
	REMAPPR_SAFE_BOOT_RECOVERY = 1, /* enter the recovery personality       */
};

/*
 * Config-slot vocabulary reconciliation (§14). The design doc names five slots;
 * the device has a dual-slot config_store plus compiled-in built-ins. These map
 * onto what physically exists — they do NOT add flash regions. FACTORY and SAFE
 * are read-only compiled-in blobs; ACTIVE is the highest-version valid store
 * slot. STAGED and BACKUP are RESERVED vocabulary: the store exposes no
 * read-inactive / previous-good accessor today, so they have no backing yet.
 */
enum remappr_config_slot_role {
	REMAPPR_SLOT_FACTORY = 0, /* compiled-in default image (read-only)      */
	REMAPPR_SLOT_SAFE    = 1, /* compiled-in recovery image (read-only)     */
	REMAPPR_SLOT_ACTIVE  = 2, /* highest-version valid config_store slot    */
	REMAPPR_SLOT_STAGED  = 3, /* RESERVED: inactive slot mid-write          */
	REMAPPR_SLOT_BACKUP  = 4, /* RESERVED: prior active slot after a flip   */
};

/** Where a logical slot role is physically backed. */
enum remappr_config_slot_source {
	REMAPPR_SLOT_SRC_NONE    = 0, /* reserved / unimplemented (no backing)  */
	REMAPPR_SLOT_SRC_BUILTIN = 1, /* a compiled-in const blob               */
	REMAPPR_SLOT_SRC_STORE   = 2, /* the dual-slot config_store             */
};

/**
 * Map a logical slot role onto its physical backing. Pure, total: STAGED and
 * BACKUP return REMAPPR_SLOT_SRC_NONE until a read-inactive accessor exists.
 */
enum remappr_config_slot_source
remappr_safe_mode_slot_source(enum remappr_config_slot_role role);

/**
 * Begin a boot: load the persisted state (a missing/garbage region is a clean
 * start), increment the attempt counter, persist it, and return the verdict.
 *
 * Returns RECOVERY if the FORCED flag is latched, or if @p threshold is non-zero
 * and the (post-increment) attempt count has reached it; otherwise NORMAL. A
 * @p threshold of 0 disables count-based tripping (only FORCED triggers).
 *
 * CONTRACT: call exactly once per boot, early (after the SoC can read retention
 * RAM, before the role decision). The single integration site in
 * remappr_boot.c guarantees this; calling it twice counts two attempts.
 */
enum remappr_safe_boot_decision
remappr_safe_mode_boot_begin(const struct remappr_safe_persist_backend *be,
			     uint16_t threshold);

/**
 * Mark this boot good: reset the attempt counter to 0, clear the FORCED flag,
 * and record @p config_version as the last-known-good. Call once the node has
 * proven stable (a delayed uptime milestone, not "transports up"). Returns 0 on
 * success, negative if the backend store failed.
 */
int remappr_safe_mode_mark_good(const struct remappr_safe_persist_backend *be,
				uint32_t config_version);

/**
 * Latch an explicit recovery request (safe-boot button): the next boot_begin()
 * returns RECOVERY regardless of the attempt count. Returns 0 on success,
 * negative if the backend store failed.
 */
int remappr_safe_mode_force_recovery(const struct remappr_safe_persist_backend *be);

/**
 * Read the persisted state for diagnostics (boot reason, last-good version). A
 * missing/garbage region yields a clean-start state (magic set, counters 0).
 * @p out must be non-NULL. Returns 0 always (it never fails — a bad load is a
 * clean start), so callers can read it unconditionally.
 */
int remappr_safe_mode_load(const struct remappr_safe_persist_backend *be,
			   struct remappr_safe_mode_state *out);

/*
 * Zephyr retained-RAM backend, provided by subsys/remappr/safe_mode when
 * CONFIG_REMAPPR_SAFE_MODE_SVC is set. Returns a static backend to pass to the
 * functions above (mirrors remappr_config_store_flash_backend()).
 */
const struct remappr_safe_persist_backend *remappr_safe_mode_retained_backend(void);

/**
 * True if the board's safe-boot button (devicetree alias "safe_boot") is held.
 * Returns false on boards without the alias. The app reads it at boot and calls
 * remappr_safe_mode_force_recovery() to latch a forced recovery entry. Provided
 * by subsys/remappr/safe_mode when CONFIG_REMAPPR_SAFE_MODE_SVC is set.
 */
bool remappr_safe_boot_button_pressed(void);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_SAFE_MODE_H_ */
