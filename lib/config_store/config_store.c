/*
 * Remappr dual-slot config storage — pure slot-selection / staging logic over
 * an injected flash backend (see include/remappr/config_store.h). Validation
 * reuses lib/config_blob, so a slot is "valid" iff it holds a blob the firmware
 * would actually accept.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/config_store.h>
#include <remappr/config_blob.h>
#include <remappr/byte_order.h>

#include <string.h>

/* Read a slot's blob into scratch and validate it (structure, then the
 * optional content gate). */
static int load_slot(struct remappr_config_store *s, uint8_t slot,
		     uint32_t *out_version, size_t *out_len)
{
	struct remappr_blob_header h;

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
	if (s->accept != NULL && s->accept(s->accept_user, s->scratch, total) != 0) {
		return REMAPPR_STORE_ERR_INVALID;
	}

	*out_version = h.config_version;
	*out_len = total;
	return REMAPPR_STORE_OK;
}

int remappr_config_store_init(struct remappr_config_store *s,
			      const struct remappr_flash_backend *be,
			      uint8_t *scratch, size_t scratch_cap)
{
	return remappr_config_store_init_ex(s, be, scratch, scratch_cap, NULL, NULL);
}

int remappr_config_store_init_ex(struct remappr_config_store *s,
				 const struct remappr_flash_backend *be,
				 uint8_t *scratch, size_t scratch_cap,
				 remappr_config_accept_fn accept, void *accept_user)
{
	memset(s, 0, sizeof(*s));
	s->be = be;
	s->scratch = scratch;
	s->scratch_cap = scratch_cap;
	s->accept = accept;
	s->accept_user = accept_user;
	s->active_slot = -1;
	s->stage_slot = -1;

	int8_t best = -1;
	uint32_t best_ver = 0;
	size_t best_len = 0;
	int8_t in_scratch = -1; /* slot whose full blob scratch holds right now */

	for (uint8_t slot = 0; slot < REMAPPR_CONFIG_SLOTS; slot++) {
		uint32_t ver;
		size_t len;

		if (load_slot(s, slot, &ver, &len) != REMAPPR_STORE_OK) {
			in_scratch = -1; /* a failed load may have clobbered it */
			continue;
		}
		in_scratch = (int8_t)slot;
		if (best < 0 || ver > best_ver) {
			best = (int8_t)slot;
			best_ver = ver;
			best_len = len;
		}
	}

	if (best < 0) {
		return REMAPPR_STORE_ERR_NO_ACTIVE;
	}

	/* Reload the winner into scratch only if a later slot's load replaced it
	 * (saves a full read + CRC pass at boot when the winner was loaded last). */
	if (in_scratch != best) {
		uint32_t ver;
		size_t len;

		if (load_slot(s, (uint8_t)best, &ver, &len) != REMAPPR_STORE_OK) {
			return REMAPPR_STORE_ERR_IO;
		}
	}
	s->active_slot = best;
	s->active_version = best_ver;
	s->active_len = best_len;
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

int remappr_config_store_stage_begin(struct remappr_config_store *s)
{
	/* Stage into the slot that is NOT active (or slot 1 if none active, so
	 * a first-ever config lands in a deterministic place). */
	uint8_t slot = s->active_slot == 0 ? 1U
		     : s->active_slot == 1 ? 0U
					   : 1U;

	if (s->be->erase(s->be->ctx, slot) != 0) {
		return REMAPPR_STORE_ERR_IO;
	}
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
	if (s->stage_off + len > s->be->slot_size) {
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
		if (s->active_slot >= 0) {
			uint32_t aver;
			size_t alen;

			(void)load_slot(s, (uint8_t)s->active_slot, &aver, &alen);
		}
		return rc == REMAPPR_STORE_ERR_IO ? rc : REMAPPR_STORE_ERR_INVALID;
	}
	/* Monotonic config_version guards against activating a stale or rolled
	 * config (§19). A first-ever config (no active) is always accepted. */
	if (s->active_slot >= 0 && ver <= s->active_version) {
		/* reload the still-active slot back into scratch */
		(void)load_slot(s, (uint8_t)s->active_slot, &ver, &len);
		s->staging = false;
		return REMAPPR_STORE_ERR_VERSION;
	}

	s->active_slot = s->stage_slot;
	s->active_version = ver;
	s->active_len = len;
	s->staging = false;
	s->stage_slot = -1;
	return REMAPPR_STORE_OK;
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
	if (s->active_slot >= 0) {
		uint32_t aver;
		size_t alen;

		(void)load_slot(s, (uint8_t)s->active_slot, &aver, &alen);
	}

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
	s->staging = false;
	s->stage_slot = -1;
	s->stage_off = 0;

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
	return REMAPPR_STORE_OK;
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
	s->stage_slot = -1;
	s->stage_off = 0;
	s->staging = false;
	return rc;
}
