/*
 * Remappr dual-slot config storage (architecture plan §19).
 *
 * Two equal slots (config_a / config_b). Activation is atomic: stage the full
 * blob into the inactive slot, validate it, then commit — which flips the
 * active slot to the one carrying the higher (monotonic) config_version. A
 * power loss mid-write only ever corrupts the inactive slot, so the active
 * config is never lost; a corrupt slot simply loses to the valid one at boot.
 *
 * COMMIT also writes a small commit marker at the end of the slot
 * (REMAPPR_CONFIG_STORE_TRAILER_LEN bytes, never part of the blob). At boot a
 * slot with a marker beats one without, so a blob that was staged but never
 * committed (unplugged before COMMIT, or rolled back) never becomes active.
 * Slots written by firmware older than the marker have none; when no slot has
 * one, the highest valid version wins as before, and the winner gets its
 * marker added if the end of its slot is still erased.
 *
 * The slot-selection / staging logic is pure C over an injected flash backend
 * (read/erase/write), so it is unit-tested on native_sim with a RAM backend
 * (no real flash). subsys/remappr/config_store provides the Zephyr flash_map
 * backend on device.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CONFIG_STORE_H_
#define REMAPPR_CONFIG_STORE_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define REMAPPR_CONFIG_SLOTS 2

enum remappr_store_result {
	REMAPPR_STORE_OK = 0,
	REMAPPR_STORE_ERR_IO        = -1, /* backend read/write/erase failed   */
	REMAPPR_STORE_ERR_NO_ACTIVE = -2, /* no valid config in either slot    */
	REMAPPR_STORE_ERR_STATE     = -3, /* wrong staging state for the call  */
	REMAPPR_STORE_ERR_SIZE      = -4, /* blob exceeds slot or scratch size */
	REMAPPR_STORE_ERR_INVALID   = -5, /* staged blob failed validation     */
	REMAPPR_STORE_ERR_VERSION   = -6, /* staged config_version not newer   */
};

/** Bytes reserved at the end of each slot for the commit marker. A multiple of
 *  every supported flash write block (16 B on STM32U5). */
#define REMAPPR_CONFIG_STORE_TRAILER_LEN 16U

/**
 * Flash backend: two slots of @p slot_size bytes each, addressed 0..slot_size.
 * All callbacks return 0 on success, negative on failure. write() is only ever
 * called on an erased region in ascending offset order.
 */
struct remappr_flash_backend {
	void  *ctx;
	size_t slot_size;
	int (*read)(void *ctx, uint8_t slot, uint32_t off, void *dst, size_t len);
	int (*erase)(void *ctx, uint8_t slot);
	int (*write)(void *ctx, uint8_t slot, uint32_t off, const void *src,
		     size_t len);
};

/**
 * Optional content gate on top of the structural checks: called with every blob
 * that passed magic/framing/CRC (a slot read at init, the staged blob at
 * VALIDATE and COMMIT). Return 0 to accept, non-zero to reject. A rejected
 * staged blob never becomes active, and a rejected slot is skipped at init. The
 * device-config service uses it to refuse a config built for another device.
 * @p staged is true for the staged blob at VALIDATE and COMMIT, and false for a
 * stored slot (init, and the active blob reloaded after a refused commit), so a
 * gate can refuse a new config that a stored one is still allowed to pass.
 * Always false without CONFIG_REMAPPR_CONFIG_STORE_GATE_STAGED.
 */
typedef int (*remappr_config_accept_fn)(void *user, const uint8_t *blob,
					size_t len, bool staged);

/**
 * Optional check of the staged blob only (VALIDATE and COMMIT), run after the
 * structural checks and before the content gate: the control core uses it for
 * guarded writes (revision conflicts, protected data). Return 0 to accept. A
 * rejected staged blob never becomes active. Stored slots never reach it.
 */
typedef int (*remappr_config_stage_check_fn)(void *user, const uint8_t *blob,
					     size_t len);

/** Caller-allocated; treat fields as private. */
struct remappr_config_store {
	const struct remappr_flash_backend *be;
	uint8_t *scratch;       /* holds the active blob; >= max blob size */
	size_t   scratch_cap;

	remappr_config_accept_fn accept; /* NULL = structural checks only */
	void                    *accept_user;

	remappr_config_stage_check_fn stage_check; /* NULL = none */
	void                         *stage_check_user;

	int8_t   active_slot;   /* -1 = none valid                         */
	uint32_t active_version;
	size_t   active_len;

	/* The slot that was active before the last COMMIT, kept until the next
	 * staging session so a COMMIT whose activation fails can be reverted. */
	int8_t   prev_slot;     /* -1 = none                               */
	bool     can_revert;    /* a COMMIT happened and no staging since  */

	/* Slots holding a structurally valid blob (magic, framing, CRC), whether or
	 * not the content gate accepts it, as seen at init. Bit n = slot n. */
	uint8_t  stored_mask;
	uint32_t stored_version[2];

	int8_t   stage_slot;
	size_t   stage_off;
	bool     staging;
};

/**
 * Scan both slots, validate each, and select the active slot (valid blob with
 * the highest config_version), loading it into @p scratch. @p scratch must be
 * at least as large as the biggest blob the device accepts (≤ slot_size).
 *
 * @return REMAPPR_STORE_OK if an active config was found, ERR_NO_ACTIVE if
 *         neither slot holds a valid blob (caller should fall back), or ERR_IO.
 */
int remappr_config_store_init(struct remappr_config_store *s,
			      const struct remappr_flash_backend *be,
			      uint8_t *scratch, size_t scratch_cap);

/**
 * remappr_config_store_init() with a content gate (see remappr_config_accept_fn):
 * a slot the gate rejects is treated as invalid, so init falls back to the other
 * slot, and VALIDATE / COMMIT report REMAPPR_STORE_ERR_INVALID for a staged blob
 * it rejects. @p accept may be NULL (same as plain init).
 */
int remappr_config_store_init_ex(struct remappr_config_store *s,
				 const struct remappr_flash_backend *be,
				 uint8_t *scratch, size_t scratch_cap,
				 remappr_config_accept_fn accept, void *accept_user);

/** Set (or clear, with NULL) the staged-blob check. Survives until replaced;
 *  init clears it. */
static inline void
remappr_config_store_set_stage_check(struct remappr_config_store *s,
				     remappr_config_stage_check_fn fn, void *user)
{
	s->stage_check = fn;
	s->stage_check_user = user;
}

/** Config version of the active blob (0 when none). */
static inline uint32_t
remappr_config_store_active_version(const struct remappr_config_store *s)
{
	return s->active_slot >= 0 ? s->active_version : 0U;
}

/** True if a valid active config is loaded. */
static inline bool
remappr_config_store_has_active(const struct remappr_config_store *s)
{
	return s->active_slot >= 0;
}

/** Index (0/1) of the active slot, or -1 if none. */
static inline int
remappr_config_store_active_index(const struct remappr_config_store *s)
{
	return s->active_slot;
}

/**
 * True if any slot holds a structurally valid blob, even one this image's gate
 * refused or cannot decode. A caller must not seed a default config over such a
 * store: the blob may be the user's config from another firmware version.
 */
static inline bool
remappr_config_store_has_stored_blob(const struct remappr_config_store *s)
{
	return s->stored_mask != 0U;
}

/** Largest blob the store accepts (the scratch buffer, less the slot's commit
 *  marker). The host reads this via GET_LIMITS (§7.4) so it never has to assume
 *  a max config size. */
static inline size_t
remappr_config_store_capacity(const struct remappr_config_store *s)
{
	size_t slot_cap = s->be->slot_size - REMAPPR_CONFIG_STORE_TRAILER_LEN;

	return s->scratch_cap < slot_cap ? s->scratch_cap : slot_cap;
}

/** True while a staging session is open (BEGIN issued, no COMMIT/ROLLBACK yet). */
static inline bool
remappr_config_store_staging(const struct remappr_config_store *s)
{
	return s->staging;
}

/** Bytes appended to the staging slot so far (valid only while staging). Lets a
 *  host resume an interrupted multi-chunk write from this offset (QUERY_STAGE_OFFSET,
 *  §7.6). */
static inline size_t
remappr_config_store_stage_offset(const struct remappr_config_store *s)
{
	return s->stage_off;
}

/**
 * Point @p buf/@p len at the active blob (held in scratch). Valid until the
 * next commit/rollback. Returns ERR_NO_ACTIVE if there is no active config.
 */
int remappr_config_store_active(const struct remappr_config_store *s,
				const uint8_t **buf, size_t *len);

/**
 * Erase the inactive slot and begin staging a new blob into it. With no active
 * config, stage into a slot that holds no valid blob, else into the one with
 * the lower version, so a blob this image refused is kept as long as possible.
 */
int remappr_config_store_stage_begin(struct remappr_config_store *s);

/** Append a chunk to the staging slot (ascending order). */
int remappr_config_store_stage_write(struct remappr_config_store *s,
				     const uint8_t *chunk, size_t len);

/**
 * Validate the staged slot and, if it is a valid blob with a config_version
 * newer than the active one, mark it committed and activate it (atomic flip).
 * On success the new blob is loaded into scratch and becomes the active config.
 * A config_version of 0xFFFFFFFF is refused (ERR_VERSION) so the version can
 * never saturate.
 */
int remappr_config_store_commit(struct remappr_config_store *s);

/**
 * Undo the last COMMIT after its activation failed: erase the slot it made
 * active and make the previous active slot (still intact in flash) active again,
 * reloading it into scratch. With no previous config the store drops to "no
 * active". ERR_STATE if there is no COMMIT to revert.
 */
int remappr_config_store_revert_commit(struct remappr_config_store *s);

/**
 * Validate the staged slot without committing: returns REMAPPR_STORE_OK if it
 * holds a valid blob, ERR_INVALID otherwise. The active blob is restored into
 * scratch afterwards. Requires an in-progress staging session.
 */
int remappr_config_store_validate_staged(struct remappr_config_store *s);

/** Abort staging and erase the staged slot; the active slot is unchanged. */
int remappr_config_store_rollback(struct remappr_config_store *s);

/**
 * Factory reset: erase both slots and reset the in-RAM bookkeeping to
 * "no active config" (aborting any open staging session). The blob currently
 * loaded in @p scratch and already applied by the engine is left running; the
 * wipe takes effect on the next boot, where remappr_config_store_init() finds
 * no valid slot (ERR_NO_ACTIVE) and the caller falls back to its built-in
 * defaults. Backs the §5.2-I &cleareeprom / clear-storage system verb.
 *
 * @return REMAPPR_STORE_OK, or ERR_IO if a backend erase failed (the RAM state
 *         is reset to no-active regardless, so a subsequent
 *         remappr_config_store_has_active() reflects the wipe).
 */
int remappr_config_store_wipe(struct remappr_config_store *s);

/**
 * Copy the first @p cap bytes of the in-progress staged blob's header into
 * @p out (GET_CONFIG_METADATA staged path, §7.6). Requires an open staging
 * session with at least @p cap bytes already written; otherwise nothing is read.
 * @return REMAPPR_STORE_OK, ERR_STATE (not staging / too few bytes staged), or
 *         ERR_IO on a backend read failure.
 */
int remappr_config_store_staged_header(struct remappr_config_store *s,
				       uint8_t *out, size_t cap);

/*
 * Zephyr flash_map backend (config_a / config_b partitions), provided by
 * subsys/remappr/config_store when CONFIG_REMAPPR_CONFIG_STORE_FLASH is set.
 * Returns a static backend to pass to remappr_config_store_init().
 */
const struct remappr_flash_backend *remappr_config_store_flash_backend(void);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CONFIG_STORE_H_ */
