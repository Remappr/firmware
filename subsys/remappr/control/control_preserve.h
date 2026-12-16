/*
 * Guarded config writes and protected-data preservation for the control core
 * (behavior-editing plan v3 §5). Private to subsys/remappr/control.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CONTROL_PRESERVE_H_
#define REMAPPR_CONTROL_PRESERVE_H_

#include <stddef.h>
#include <stdint.h>

#include <remappr/config_store.h>

#if defined(CONFIG_REMAPPR_CONTROL_PRESERVE)

/** Install the staged-blob check on @p store (control init). */
void ctrl_preserve_attach(struct remappr_config_store *store);

uint8_t ctrl_preserve_revision(struct remappr_config_store *store, uint8_t *data,
			       size_t dcap, uint16_t *dlen);
uint8_t ctrl_preserve_begin(struct remappr_config_store *store, const uint8_t *arg,
			    uint16_t arg_len);
uint8_t ctrl_preserve_add(struct remappr_config_store *store, const uint8_t *arg,
			  uint16_t arg_len);
uint8_t ctrl_preserve_map(struct remappr_config_store *store, const uint8_t *arg,
			  uint16_t arg_len);
uint8_t ctrl_preserve_calls(struct remappr_config_store *store, const uint8_t *arg,
			    uint16_t arg_len, uint8_t *data, size_t dcap,
			    uint16_t *dlen);

/** WRITE_CONFIG_CHUNK: plain append, or the guarded merge. A store result. */
int ctrl_preserve_write(struct remappr_config_store *store, const uint8_t *chunk,
			size_t len);

/** A write session ended (legacy BEGIN, ROLLBACK, COMMIT). */
void ctrl_preserve_end(void);

/** After a failed COMMIT: erase the stage of a guarded session. */
void ctrl_preserve_commit_failed(struct remappr_config_store *store);

/** Refine an ERR_INVALID from VALIDATE / COMMIT / CHUNK into ERR_CONFLICT or
 *  ERR_PROTECTED when the staged check gave that reason. */
uint8_t ctrl_preserve_status(uint8_t status);

#else

static inline void ctrl_preserve_attach(struct remappr_config_store *store)
{
	(void)store;
}
static inline int ctrl_preserve_write(struct remappr_config_store *store,
				      const uint8_t *chunk, size_t len)
{
	return remappr_config_store_stage_write(store, chunk, len);
}
static inline void ctrl_preserve_end(void)
{
}
static inline void ctrl_preserve_commit_failed(struct remappr_config_store *store)
{
	(void)store;
}
static inline uint8_t ctrl_preserve_status(uint8_t status)
{
	return status;
}

#endif /* CONFIG_REMAPPR_CONTROL_PRESERVE */

#endif /* REMAPPR_CONTROL_PRESERVE_H_ */
