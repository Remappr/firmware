/*
 * Remappr diagnostics surface — pure encoder/decoder (architecture plan §20,
 * Phase H).
 *
 * Exposes the system state the universal-modular spine already resolved at boot
 * — boot/reset reason (incl. a safe-mode trip), the active role + personality
 * (§D), the enabled-module set (§C), per-pool resource headroom (§B), the active
 * config version, and a worst-case stack high-water — over the EXISTING control
 * protocol (§18), not a new transport. The host reads it with one GET_DIAGNOSTICS
 * command; it is a read-only observability verb (stays open under the §19 control
 * auth Phase I).
 *
 * This is the exact analogue of the other pure spine units (role_mgr.h,
 * action.h, safe_mode.h): zero Zephyr dependency, no allocation, no side effects,
 * no time — so the wire codec is unit-tested on native_sim. The Zephyr glue that
 * READS the live values (hwinfo reset cause, k_thread_stack_space, the module
 * iterable section, the config-store header) and fills this struct lives in
 * subsys/remappr/diagnostics (CONFIG_REMAPPR_DIAGNOSTICS_SVC); lib/diagnostics is
 * pure.
 *
 * The wire record is a FIXED-LENGTH little-endian frame led by a version byte so
 * it round-trips through one 64-byte control HID report (the 49-byte payload fits
 * the 58-byte response budget) and can grow additively behind a version bump.
 *
 * Frame layout (little-endian, REMAPPR_DIAG_FRAME_VERSION = 2). The v2 fields
 * (49..54) are appended behind the version bump; a v1 frame (49 bytes) still
 * decodes, leaving the v2 fields zero/invalid (see remappr_diagnostics_decode).
 *   off  size  field
 *    0    1    frame_version
 *    1    1    role            (enum remappr_role, raw)
 *    2    1    personality     (enum remappr_personality, raw)
 *    3    1    flags           (enum remappr_diag_flag bitmask)
 *    4    2    boot_attempts   (safe-mode boots since last mark_good)
 *    6    4    reset_cause     (hwinfo RESET_* bitmask)
 *   10    4    config_version  (active blob config_version)
 *   14    1    module_count    (registered modules)
 *   15    4    enabled_modules (resolved request mask)
 *   19    2    stack_min_free  (bytes, worst monitored thread)
 *   21   28    pools[7]        (each: u16 used, u16 capacity)
 *   49    1    ext_flags       (enum remappr_diag_ext_flag: link/battery/uptime valid) [v2]
 *   50    1    link_state      (enum remappr_diag_link)                         [v2]
 *   51    1    battery_soc     (0..100)                                         [v2]
 *   52    4    uptime_s        (seconds since boot)                             [v2]
 *   56        == REMAPPR_DIAG_WIRE_LEN
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_DIAGNOSTICS_H_
#define REMAPPR_DIAGNOSTICS_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Current diagnostics frame version (bump on any additive wire change). */
#define REMAPPR_DIAG_FRAME_VERSION 2

/** Radio link state for the wire `link_state` byte (§20 v2). Compact on purpose
 *  — a node has one link; the dongle's per-node table is DONGLE.LIST_NODES. */
enum remappr_diag_link {
	REMAPPR_DIAG_LINK_UNKNOWN = 0, /* no radio link compiled / not reported   */
	REMAPPR_DIAG_LINK_DOWN    = 1, /* radio present, link down / searching    */
	REMAPPR_DIAG_LINK_UP      = 2, /* link up (bonded + session)              */
};

/** Validity bits for the v2 extension `ext_flags` byte — each field carries its
 *  own raw value plus a validity bit, so the frame round-trips exactly. */
enum remappr_diag_ext_flag {
	REMAPPR_DIAG_EXT_LINK_VALID    = 1u << 0,
	REMAPPR_DIAG_EXT_BATTERY_VALID = 1u << 1,
	REMAPPR_DIAG_EXT_UPTIME_VALID  = 1u << 2,
};

/**
 * Resource pools reported, in wire order. Mirrors the field order of
 * struct remappr_resource_budget (resource_budget.h); the glue maps them
 * field-by-field so this order is the contract the host decodes against.
 */
enum remappr_diag_pool {
	REMAPPR_DIAG_POOL_CELLS = 0,
	REMAPPR_DIAG_POOL_COMBOS,
	REMAPPR_DIAG_POOL_SUBS,
	REMAPPR_DIAG_POOL_MACROS,
	REMAPPR_DIAG_POOL_CONDITIONALS,
	REMAPPR_DIAG_POOL_KEY_OVERRIDES,
	REMAPPR_DIAG_POOL_LEADERS,
	REMAPPR_DIAG_POOL_COUNT,
};

/** Boolean state packed into the wire `flags` byte. */
enum remappr_diag_flag {
	REMAPPR_DIAG_FLAG_SAFE_MODE        = 1u << 0, /* booted into RECOVERY (§G)   */
	REMAPPR_DIAG_FLAG_CONFIG_PRESENT   = 1u << 1, /* a stored config exists      */
	REMAPPR_DIAG_FLAG_CONFIG_VALID     = 1u << 2, /* it passed validation        */
	REMAPPR_DIAG_FLAG_ROLE_FALLBACK    = 1u << 3, /* role resolve used a default */
	REMAPPR_DIAG_FLAG_BUDGET_OK        = 1u << 4, /* no pool overflows           */
	REMAPPR_DIAG_FLAG_BUDGET_VALID     = 1u << 5, /* pools[] are meaningful      */
	REMAPPR_DIAG_FLAG_RESET_CAUSE_VALID = 1u << 6, /* reset_cause was read       */
	REMAPPR_DIAG_FLAG_STACK_VALID      = 1u << 7, /* stack_min_free was read     */
};

/** One pool's headroom (host-natural widths; the wire carries u16 each). */
struct remappr_diag_pool_use {
	uint16_t used;
	uint16_t capacity;
};

/**
 * Decoded diagnostics snapshot. This is the host-natural in-memory form; the
 * compact wire frame is produced by remappr_diagnostics_encode().
 */
struct remappr_diagnostics {
	uint8_t  role;              /* enum remappr_role (raw, mirror idiom)     */
	uint8_t  personality;      /* enum remappr_personality (raw)            */
	bool     safe_mode;
	bool     config_present;
	bool     config_valid;
	bool     role_fallback;
	bool     budget_ok;
	bool     budget_valid;     /* pools[] populated by the glue             */
	bool     reset_cause_valid;
	bool     stack_valid;
	uint16_t boot_attempts;
	uint32_t reset_cause;      /* hwinfo RESET_* bitmask                    */
	uint32_t config_version;
	uint8_t  module_count;
	uint32_t enabled_modules;  /* resolved module request mask             */
	uint16_t stack_min_free;   /* bytes free in the tightest watched stack  */
	struct remappr_diag_pool_use pools[REMAPPR_DIAG_POOL_COUNT];
	/* ---- v2 additions (present iff the frame is version >= 2) ---- */
	uint8_t  link_state;       /* enum remappr_diag_link (raw)             */
	bool     link_valid;       /* a radio link state was reported          */
	uint8_t  battery_soc;      /* 0..100 state-of-charge                   */
	bool     battery_valid;    /* a battery reading was reported           */
	uint32_t uptime_s;         /* seconds since boot                       */
	bool     uptime_valid;     /* v2 frame: uptime_s is meaningful         */
};

/** Fixed length of a version-2 diagnostics wire frame. */
#define REMAPPR_DIAG_WIRE_LEN 56

/** Length of a legacy version-1 frame (decode still accepts it). */
#define REMAPPR_DIAG_WIRE_LEN_V1 49

/* The frame must fit one control HID response payload (64-byte report minus the
 * 6-byte response header) so a host reads it in a single round trip. */
_Static_assert(REMAPPR_DIAG_WIRE_LEN <= 58,
	       "diagnostics frame must fit one control response payload");

enum remappr_diag_result {
	REMAPPR_DIAG_OK            = 0,
	REMAPPR_DIAG_ERR_BOUNDS    = -1, /* encode: output capacity too small   */
	REMAPPR_DIAG_ERR_TRUNCATED = -2, /* decode: input shorter than the frame */
	REMAPPR_DIAG_ERR_VERSION   = -3, /* decode: unknown frame version        */
};

/**
 * Serialize @p d into the fixed-length wire frame at @p buf.
 *
 * @param buf     output buffer.
 * @param cap     capacity of @p buf in bytes.
 * @param out_len receives the bytes written (always set; 0 on error). May be
 *                NULL.
 * @return REMAPPR_DIAG_OK, or REMAPPR_DIAG_ERR_BOUNDS if @p buf is NULL or
 *         @p cap < REMAPPR_DIAG_WIRE_LEN.
 */
int remappr_diagnostics_encode(const struct remappr_diagnostics *d,
			       uint8_t *buf, size_t cap, size_t *out_len);

/**
 * Parse a diagnostics wire frame into @p out.
 *
 * @p out is ALWAYS fully written (zeroed first), even on error, so a caller may
 * use the zeroed snapshot on a negative return.
 *
 * @return REMAPPR_DIAG_OK; REMAPPR_DIAG_ERR_TRUNCATED if @p buf is NULL or
 *         @p len is too short; REMAPPR_DIAG_ERR_VERSION if the frame version is
 *         not understood.
 */
int remappr_diagnostics_decode(const uint8_t *buf, size_t len,
			       struct remappr_diagnostics *out);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_DIAGNOSTICS_H_ */
