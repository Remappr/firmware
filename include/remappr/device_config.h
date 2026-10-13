/*
 * Remappr device config — the config store + control core an image needs to be
 * configured by a pushed config (JSON compiled to an RMBC blob), for images that
 * are not the keyboard (the dongle first, then the mouse).
 *
 * The image describes itself once: its identity, the personality every config
 * for it must declare (TBL_PERSONALITY), and one apply() that reads the tables
 * it understands. The service then:
 *   - at init, loads the newest stored config that names this device and
 *     applies it, or applies the image defaults (apply(NULL, 0)) when none;
 *   - answers the COMMON config verbs (WRITE/VALIDATE/COMMIT/ROLLBACK,
 *     READ_CONFIG_CHUNK, …) handed to it as universal 0xE2 frames, and applies
 *     a committed config right away.
 * A config that names another device (or none), or that check() refuses, is
 * refused at VALIDATE and COMMIT and never becomes active, so a keyboard config
 * pushed to a dongle cannot be half-applied.
 *
 * Needs the config_a / config_b flash partitions (or Partition Manager
 * partitions of those names). Not thread-safe: call everything from the thread
 * that owns the state apply() changes.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_DEVICE_CONFIG_H_
#define REMAPPR_DEVICE_CONFIG_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <remappr/control.h>
#include <remappr/role.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Apply a config. @p blob is a validated config for this device, or NULL to
 * return every setting to the image default (no config stored, or the stored
 * one could not be applied). Return 0 when applied; non-zero when a table is
 * malformed or out of range (the host then sees ERR_ACTIVATE).
 */
typedef int (*remappr_device_config_apply_fn)(const uint8_t *blob, size_t len);

/**
 * Check a config without applying it: decode every table the image reads and
 * return 0 when all are well-formed and in range. Runs on each stored slot at
 * boot and on the staged config at VALIDATE and COMMIT, so a config that would
 * fail to apply never becomes active.
 */
typedef int (*remappr_device_config_check_fn)(const uint8_t *blob, size_t len);

struct remappr_device_config_desc {
	/** Identity reported by the control core (schema/fw/role/personality). */
	struct remappr_device_info info;
	/** Every config for this image must declare this personality. */
	enum remappr_personality personality;
	/** Refuses a config whose tables are malformed or out of range (may be
	 *  NULL: then only the personality is checked). */
	remappr_device_config_check_fn check;
	/** Applies a config, or the defaults on NULL. */
	remappr_device_config_apply_fn apply;
	/** Radio link state for GET_DIAGNOSTICS: true while up. NULL for an image
	 *  without a link of its own (the dongle). */
	bool (*link_up)(void);
};

/**
 * Load and apply the stored config (or the defaults). @p desc must stay valid
 * for the life of the image. @return 0, or a negative errno when the store
 * could not be read (the defaults are applied anyway).
 */
int remappr_device_config_init(const struct remappr_device_config_desc *desc);

/**
 * Dispatch one control frame that reached this device directly (USB, or the
 * dongle's own target 0): a universal (0xE2) frame, or a legacy flat frame.
 * Writes the reply to @p resp. @return reply length, 0 for no reply.
 */
size_t remappr_device_config_dispatch(const uint8_t *req, size_t len,
				      uint8_t *resp, size_t resp_cap);

/**
 * Dispatch one universal (0xE2) frame that arrived over the dongle relay (RUCP
 * §6): its target_node is this device's short-id, authenticated by the radio
 * session. Call it ONLY for frames off the relay leg. @return reply length.
 */
size_t remappr_device_config_dispatch_relayed(const uint8_t *req, size_t len,
					      uint8_t *resp, size_t resp_cap);

/**
 * The control core, so the image can register its optional verb handlers
 * (mouse ops, unpair, diagnostics, ...). NULL before remappr_device_config_init().
 */
struct remappr_control *remappr_device_config_control(void);

/** True when a stored config is active; its config_version goes to
 *  @p version_out (may be NULL). */
bool remappr_device_config_active(uint32_t *version_out);

/** Largest config the store accepts, in bytes. */
size_t remappr_device_config_capacity(void);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_DEVICE_CONFIG_H_ */
