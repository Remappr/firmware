/*
 * Remappr safe-mode boot resilience — pure boot-attempt FSM (§G, Phase G).
 *
 * Boot-counter / forced-recovery / mark-good logic over an injected persisted
 * state seam. No allocation, no Zephyr dependency, no time — native_sim tested.
 * The retained-RAM backend and boot-path integration are the Zephyr glue in
 * subsys/remappr/safe_mode.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/safe_mode.h>

#include <string.h>

/* Load the persisted state, or synthesize a clean start. A NULL backend, a
 * missing load(), a load failure, or a bad magic all mean "no usable history"
 * — start the counters at zero. *out is always fully written. */
static void load_or_init(const struct remappr_safe_persist_backend *be,
			 struct remappr_safe_mode_state *out)
{
	if (be != NULL && be->load != NULL &&
	    be->load(be->ctx, out, sizeof(*out)) == 0 &&
	    out->magic == REMAPPR_SAFE_MODE_MAGIC) {
		return;
	}

	memset(out, 0, sizeof(*out));
	out->magic = REMAPPR_SAFE_MODE_MAGIC;
}

/* Persist @p st; returns 0 on success, negative if the backend cannot store. */
static int persist(const struct remappr_safe_persist_backend *be,
		   const struct remappr_safe_mode_state *st)
{
	if (be == NULL || be->store == NULL) {
		return -1;
	}
	return be->store(be->ctx, st, sizeof(*st));
}

enum remappr_config_slot_source
remappr_safe_mode_slot_source(enum remappr_config_slot_role role)
{
	switch (role) {
	case REMAPPR_SLOT_FACTORY:
	case REMAPPR_SLOT_SAFE:
		return REMAPPR_SLOT_SRC_BUILTIN;
	case REMAPPR_SLOT_ACTIVE:
		return REMAPPR_SLOT_SRC_STORE;
	case REMAPPR_SLOT_STAGED:
	case REMAPPR_SLOT_BACKUP:
	default:
		return REMAPPR_SLOT_SRC_NONE; /* reserved vocabulary, no backing yet */
	}
}

enum remappr_safe_boot_decision
remappr_safe_mode_boot_begin(const struct remappr_safe_persist_backend *be,
			     uint16_t threshold)
{
	struct remappr_safe_mode_state st;

	load_or_init(be, &st);

	/* Count this boot attempt (saturating, so a stuck counter never wraps
	 * back below the threshold and silently escapes recovery). */
	if (st.boot_attempts != UINT16_MAX) {
		st.boot_attempts++;
	}
	(void)persist(be, &st); /* best-effort: the verdict still stands */

	if ((st.flags & REMAPPR_SAFE_FLAG_FORCED) != 0u) {
		return REMAPPR_SAFE_BOOT_RECOVERY;
	}
	if (threshold != 0u && st.boot_attempts >= threshold) {
		return REMAPPR_SAFE_BOOT_RECOVERY;
	}
	return REMAPPR_SAFE_BOOT_NORMAL;
}

int remappr_safe_mode_mark_good(const struct remappr_safe_persist_backend *be,
				uint32_t config_version)
{
	struct remappr_safe_mode_state st;

	load_or_init(be, &st);
	st.boot_attempts     = 0u;
	st.flags            &= (uint16_t)~REMAPPR_SAFE_FLAG_FORCED;
	st.last_good_version = config_version;

	return persist(be, &st);
}

int remappr_safe_mode_force_recovery(const struct remappr_safe_persist_backend *be)
{
	struct remappr_safe_mode_state st;

	load_or_init(be, &st);
	st.flags |= (uint16_t)REMAPPR_SAFE_FLAG_FORCED;

	return persist(be, &st);
}

int remappr_safe_mode_load(const struct remappr_safe_persist_backend *be,
			   struct remappr_safe_mode_state *out)
{
	if (out == NULL) {
		return -1;
	}
	load_or_init(be, out);
	return 0;
}
