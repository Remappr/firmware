/*
 * Remappr dual-slot config storage — pure slot-selection / staging logic over
 * an injected flash backend (see lib/config_store/include/remappr/config_store.h). Validation
 * reuses lib/config_blob, so a slot is "valid" iff it holds a blob the firmware
 * would actually accept.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/config_store.h>
#include <remappr/config_blob.h>
#include <remappr/byte_order.h>

#include <string.h>

/* Commit marker at the end of a slot: magic, config_version, ~config_version,
 * then erased padding. Its version must match the blob's, so a marker left from
 * an older blob can never vouch for a newer one. */
#define TRAILER_MAGIC 0x4D434D52U /* "RMCM" */

static size_t trailer_off(const struct remappr_config_store *s)
{
	return s->be->slot_size - REMAPPR_CONFIG_STORE_TRAILER_LEN;
}

/* Largest blob a slot can hold: the slot less its commit marker. */
static size_t slot_blob_cap(const struct remappr_config_store *s)
{
	return trailer_off(s);
}

static bool slot_committed(const struct remappr_config_store *s, uint8_t slot,
			   uint32_t version)
{
	uint8_t t[12];

	if (s->be->read(s->be->ctx, slot, (uint32_t)trailer_off(s), t, sizeof(t)) != 0) {
		return false;
	}
	return rd_u32(&t[0]) == TRAILER_MAGIC && rd_u32(&t[4]) == version &&
	       rd_u32(&t[8]) == ~version;
}

static bool trailer_erased(const struct remappr_config_store *s, uint8_t slot)
{
	uint8_t t[REMAPPR_CONFIG_STORE_TRAILER_LEN];

	if (s->be->read(s->be->ctx, slot, (uint32_t)trailer_off(s), t, sizeof(t)) != 0) {
		return false;
	}
	for (size_t i = 0; i < sizeof(t); i++) {
		if (t[i] != 0xFFU) {
			return false;
		}
	}
	return true;
}

static int mark_committed(const struct remappr_config_store *s, uint8_t slot,
			  uint32_t version)
{
	uint8_t t[REMAPPR_CONFIG_STORE_TRAILER_LEN];

	memset(t, 0xFF, sizeof(t));
	wr_u32(&t[0], TRAILER_MAGIC);
	wr_u32(&t[4], version);
	wr_u32(&t[8], ~version);
	return s->be->write(s->be->ctx, slot, (uint32_t)trailer_off(s), t, sizeof(t)) == 0
		       ? REMAPPR_STORE_OK
		       : REMAPPR_STORE_ERR_IO;
}

/* Read a slot's blob into scratch and validate it (structure, then the
 * optional content gate). @p structural_ok, when non-NULL, reports whether the
 * blob passed the structural checks, whatever the gate then said. */
static int load_slot_ex(struct remappr_config_store *s, uint8_t slot,
			uint32_t *out_version, size_t *out_len, bool *structural_ok)
{
	struct remappr_blob_header h;

	if (structural_ok != NULL) {
		*structural_ok = false;
	}
	if (s->be->read(s->be->ctx, slot, 0, s->scratch,
			REMAPPR_BLOB_HEADER_LEN) != 0) {
		return REMAPPR_STORE_ERR_IO;
	}
	if (rd_u32(&s->scratch[0]) != REMAPPR_BLOB_MAGIC) {
		return REMAPPR_STORE_ERR_INVALID;
	}

	uint32_t body_len = rd_u32(&s->scratch[12]);
	size_t total = (size_t)REMAPPR_BLOB_HEADER_LEN + body_len;

	if (total > s->scratch_cap || total > s->be->slot_size) {
		return REMAPPR_STORE_ERR_SIZE;
	}
	if (s->be->read(s->be->ctx, slot, 0, s->scratch, total) != 0) {
		return REMAPPR_STORE_ERR_IO;
	}
	if (remappr_blob_validate(s->scratch, total, &h) != REMAPPR_CONFIG_OK) {
		return REMAPPR_STORE_ERR_INVALID;
	}
	if (structural_ok != NULL) {
		*structural_ok = true;
	}
	*out_version = h.config_version;
	*out_len = total;
	if (s->stage_check != NULL && s->staging && (int8_t)slot == s->stage_slot &&
	    s->stage_check(s->stage_check_user, s->scratch, total) != 0) {
		return REMAPPR_STORE_ERR_INVALID;
	}
#if defined(CONFIG_REMAPPR_CONFIG_STORE_GATE_STAGED)
	const bool staged = s->staging && (int8_t)slot == s->stage_slot;
#else
	const bool staged = false;
#endif

	if (s->accept != NULL && s->accept(s->accept_user, s->scratch, total, staged) != 0) {
		return REMAPPR_STORE_ERR_INVALID;
	}
	return REMAPPR_STORE_OK;
}

static int load_slot(struct remappr_config_store *s, uint8_t slot,
		     uint32_t *out_version, size_t *out_len)
{
	return load_slot_ex(s, slot, out_version, out_len, NULL);
}

/* Put the active blob back into scratch after a load used it as a work buffer. */
static void reload_active(struct remappr_config_store *s)
{
	uint32_t ver;
	size_t len;

	if (s->active_slot >= 0) {
		(void)load_slot(s, (uint8_t)s->active_slot, &ver, &len);
	}
}

int remappr_config_store_init(struct remappr_config_store *s,
			      const struct remappr_flash_backend *be,
			      uint8_t *scratch, size_t scratch_cap)
{
	return remappr_config_store_init_ex(s, be, scratch, scratch_cap, NULL, NULL);
}

/* One slot as seen at init. */
struct slot_scan {
	bool     accepted;
	bool     committed;
	uint32_t version;
	size_t   len;
};

static void scan_slots(struct remappr_config_store *s,
		       struct slot_scan scan[REMAPPR_CONFIG_SLOTS])
{
	for (uint8_t slot = 0; slot < REMAPPR_CONFIG_SLOTS; slot++) {
		struct slot_scan *e = &scan[slot];
		bool structural = false;
		int rc = load_slot_ex(s, slot, &e->version, &e->len, &structural);

		e->accepted = rc == REMAPPR_STORE_OK;
		e->committed = e->accepted && slot_committed(s, slot, e->version);
		if (structural) {
			s->stored_mask |= (uint8_t)(1U << slot);
			s->stored_version[slot] = e->version;
		}
	}
}

/* The active slot: the newest committed blob the gate accepts; with no
 * committed blob at all (slots written before the marker existed), the newest
 * accepted blob. */
static int8_t pick_active(const struct slot_scan scan[REMAPPR_CONFIG_SLOTS],
			  bool *out_legacy)
{
	int8_t best = -1;
	bool any_committed = false;

	for (uint8_t slot = 0; slot < REMAPPR_CONFIG_SLOTS; slot++) {
		any_committed = any_committed || scan[slot].committed;
	}
	for (uint8_t slot = 0; slot < REMAPPR_CONFIG_SLOTS; slot++) {
		const struct slot_scan *e = &scan[slot];

		if (!e->accepted || (any_committed && !e->committed)) {
			continue;
		}
		if (best < 0 || e->version > scan[best].version) {
			best = (int8_t)slot;
		}
	}
	*out_legacy = !any_committed;
	return best;
}

int remappr_config_store_init_ex(struct remappr_config_store *s,
				 const struct remappr_flash_backend *be,
				 uint8_t *scratch, size_t scratch_cap,
				 remappr_config_accept_fn accept, void *accept_user)
{
	struct slot_scan scan[REMAPPR_CONFIG_SLOTS] = {0};
	bool legacy;

	memset(s, 0, sizeof(*s));
	s->be = be;
	s->scratch = scratch;
	s->scratch_cap = scratch_cap;
	s->accept = accept;
	s->accept_user = accept_user;
	s->active_slot = -1;
	s->stage_slot = -1;
	s->prev_slot = -1;

	scan_slots(s, scan);

	int8_t best = pick_active(scan, &legacy);

	if (best < 0) {
		return REMAPPR_STORE_ERR_NO_ACTIVE;
	}

	/* The last slot scanned is the one in scratch; reload the winner. */
	uint32_t ver;
	size_t len;

	if (load_slot(s, (uint8_t)best, &ver, &len) != REMAPPR_STORE_OK) {
		return REMAPPR_STORE_ERR_IO;
	}
	/* Migrate a store written before the marker: mark the winner so a later
	 * uncommitted stage can never beat it. Only into an erased trailer. */
	if (legacy && trailer_erased(s, (uint8_t)best)) {
		(void)mark_committed(s, (uint8_t)best, ver);
	}
	s->active_slot = best;
	s->active_version = ver;
	s->active_len = len;
	return REMAPPR_STORE_OK;
}

int remappr_config_store_active(const struct remappr_config_store *s,
				const uint8_t **buf, size_t *len)
{
	if (s->active_slot < 0) {
		return REMAPPR_STORE_ERR_NO_ACTIVE;
	}
	*buf = s->scratch;
	*len = s->active_len;
	return REMAPPR_STORE_OK;
}

/* With no active config: a slot holding no blob, else the older one, else 1
 * (a first-ever config lands in a deterministic place). */
static uint8_t stage_slot_without_active(const struct remappr_config_store *s)
{
	bool has0 = (s->stored_mask & 1U) != 0U;
	bool has1 = (s->stored_mask & 2U) != 0U;

	if (!has1) {
		return 1U;
	}
	if (!has0) {
		return 0U;
	}
	return s->stored_version[0] <= s->stored_version[1] ? 0U : 1U;
}

int remappr_config_store_stage_begin(struct remappr_config_store *s)
{
	uint8_t slot = s->active_slot == 0   ? 1U
		       : s->active_slot == 1 ? 0U
					     : stage_slot_without_active(s);

	if (s->be->erase(s->be->ctx, slot) != 0) {
		return REMAPPR_STORE_ERR_IO;
	}
	s->stored_mask &= (uint8_t)~(1U << slot);
	/* Staging overwrites the previous config's backup slot, so a COMMIT made
	 * before this session can no longer be reverted. */
	s->prev_slot = -1;
	s->can_revert = false;
	s->stage_slot = (int8_t)slot;
	s->stage_off = 0;
	s->staging = true;
	return REMAPPR_STORE_OK;
}

int remappr_config_store_stage_write(struct remappr_config_store *s,
				     const uint8_t *chunk, size_t len)
{
	if (!s->staging) {
		return REMAPPR_STORE_ERR_STATE;
	}
	if (s->stage_off + len > slot_blob_cap(s)) {
		return REMAPPR_STORE_ERR_SIZE;
	}
	if (s->be->write(s->be->ctx, (uint8_t)s->stage_slot, s->stage_off, chunk,
			 len) != 0) {
		return REMAPPR_STORE_ERR_IO;
	}
	s->stage_off += len;
	return REMAPPR_STORE_OK;
}

int remappr_config_store_staged_header(struct remappr_config_store *s,
				       uint8_t *out, size_t cap)
{
	if (s == NULL || out == NULL || cap == 0) {
		return REMAPPR_STORE_ERR_STATE;
	}
	if (!s->staging || s->stage_off < cap) {
		return REMAPPR_STORE_ERR_STATE;
	}
	if (s->be->read(s->be->ctx, (uint8_t)s->stage_slot, 0, out, cap) != 0) {
		return REMAPPR_STORE_ERR_IO;
	}
	return REMAPPR_STORE_OK;
}

int remappr_config_store_commit(struct remappr_config_store *s)
{
	if (!s->staging) {
		return REMAPPR_STORE_ERR_STATE;
	}

	uint32_t ver;
	size_t len;
	int rc = load_slot(s, (uint8_t)s->stage_slot, &ver, &len);

	if (rc != REMAPPR_STORE_OK) {
		/* load_slot() used scratch as its work buffer, and scratch is the
		 * live active blob (callers hold pointers into it — the engine walks
		 * the autocorrect dictionary in place). Put the active blob back
		 * before reporting the rejection, exactly as validate_staged() does. */
		reload_active(s);
		return rc == REMAPPR_STORE_ERR_IO ? rc : REMAPPR_STORE_ERR_INVALID;
	}
	/* Monotonic config_version guards against activating a stale or rolled
	 * config (§19). A first-ever config (no active) is always accepted. The
	 * top version is refused so the counter can never saturate. */
	if ((s->active_slot >= 0 && ver <= s->active_version) || ver == UINT32_MAX) {
		reload_active(s);
		s->staging = false;
		return REMAPPR_STORE_ERR_VERSION;
	}
	if (mark_committed(s, (uint8_t)s->stage_slot, ver) != REMAPPR_STORE_OK) {
		reload_active(s);
		return REMAPPR_STORE_ERR_IO;
	}

	s->prev_slot = s->active_slot;
	s->can_revert = true;
	s->active_slot = s->stage_slot;
	s->active_version = ver;
	s->active_len = len;
	s->stored_mask |= (uint8_t)(1U << s->stage_slot);
	s->stored_version[s->stage_slot] = ver;
	s->staging = false;
	s->stage_slot = -1;
	return REMAPPR_STORE_OK;
}

int remappr_config_store_revert_commit(struct remappr_config_store *s)
{
	if (s->staging || !s->can_revert || s->active_slot < 0) {
		return REMAPPR_STORE_ERR_STATE;
	}

	uint8_t bad = (uint8_t)s->active_slot;
	int8_t prev = s->prev_slot;

	/* Drop the committed slot first: a power loss after this boots the
	 * previous config (or none), never the one that failed to activate. */
	int erc = s->be->erase(s->be->ctx, bad);

	s->stored_mask &= (uint8_t)~(1U << bad);
	s->can_revert = false;
	s->prev_slot = -1;
	s->active_slot = -1;
	s->active_version = 0;
	s->active_len = 0;
	if (prev < 0) {
		return erc == 0 ? REMAPPR_STORE_OK : REMAPPR_STORE_ERR_IO;
	}

	uint32_t ver;
	size_t len;

	if (load_slot(s, (uint8_t)prev, &ver, &len) != REMAPPR_STORE_OK) {
		return REMAPPR_STORE_ERR_IO;
	}
	s->active_slot = prev;
	s->active_version = ver;
	s->active_len = len;
	return erc == 0 ? REMAPPR_STORE_OK : REMAPPR_STORE_ERR_IO;
}

int remappr_config_store_validate_staged(struct remappr_config_store *s)
{
	if (!s->staging) {
		return REMAPPR_STORE_ERR_STATE;
	}

	uint32_t ver;
	size_t len;
	int rc = load_slot(s, (uint8_t)s->stage_slot, &ver, &len);

	/* Restore the active blob into scratch (load_slot used it). */
	reload_active(s);

	if (rc == REMAPPR_STORE_ERR_IO) {
		return rc;
	}
	return rc == REMAPPR_STORE_OK ? REMAPPR_STORE_OK
				      : REMAPPR_STORE_ERR_INVALID;
}

int remappr_config_store_rollback(struct remappr_config_store *s)
{
	if (!s->staging) {
		return REMAPPR_STORE_ERR_STATE;
	}

	uint8_t slot = (uint8_t)s->stage_slot;

	s->staging = false;
	s->stage_slot = -1;
	s->stage_off = 0;

	/* The staged bytes have no commit marker, so they cannot win at boot;
	 * erase them anyway so a store written before the marker can't either. */
	int erc = s->be->erase(s->be->ctx, slot);

	/* Restore the active blob into scratch (commit attempts may have used
	 * it). */
	if (s->active_slot >= 0) {
		uint32_t ver;
		size_t len;

		if (load_slot(s, (uint8_t)s->active_slot, &ver, &len) !=
		    REMAPPR_STORE_OK) {
			return REMAPPR_STORE_ERR_IO;
		}
	}
	return erc == 0 ? REMAPPR_STORE_OK : REMAPPR_STORE_ERR_IO;
}

int remappr_config_store_wipe(struct remappr_config_store *s)
{
	int rc = REMAPPR_STORE_OK;

	/* Erase every slot so neither validates at the next boot. Keep going on
	 * an error so a single bad slot can't strand the other one half-erased;
	 * report the first failure. */
	for (uint8_t slot = 0; slot < REMAPPR_CONFIG_SLOTS; slot++) {
		if (s->be->erase(s->be->ctx, slot) != 0) {
			rc = REMAPPR_STORE_ERR_IO;
		}
	}

	/* Drop to "no active config", matching a fresh remappr_config_store_init()
	 * over erased flash. The old blob may linger in scratch, but active_slot < 0
	 * gates remappr_config_store_active() / _has_active() so it is unreachable. */
	s->active_slot = -1;
	s->active_version = 0;
	s->active_len = 0;
	s->prev_slot = -1;
	s->can_revert = false;
	s->stored_mask = 0;
	s->stage_slot = -1;
	s->stage_off = 0;
	s->staging = false;
	return rc;
}
