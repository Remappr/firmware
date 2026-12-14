/*
 * Remappr unified boot path (§5/§29, Phase D) — OPT-IN.
 *
 * One ordered boot sequence an app may adopt instead of hand-rolling init:
 *
 *   HAL -> board capabilities -> load config -> caps-validate config ->
 *   resolve role/personality -> enable/disable modules -> start pipelines ->
 *   start transports.
 *
 * The fixed infrastructure phases (caps validate, role resolve, module manager)
 * are owned by the boot core; the app supplies its varying steps (HAL bring-up,
 * config load, pipeline + transport start) through an ops vtable — a Template
 * Method, so migrating an app does not change WHAT it does, only WHO sequences
 * it. Every app hook is optional (NULL = skip), so a partial adopter still gets
 * the infra phases. Apps opt in by calling remappr_boot_run(); the four apps
 * that do not stay on their existing main.c unchanged.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_BOOT_H_
#define REMAPPR_BOOT_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include <remappr/capabilities.h>
#include <remappr/role.h>
#include <remappr/role_mgr.h>

#ifdef CONFIG_REMAPPR_SAFE_MODE_SVC
#include <remappr/safe_mode.h> /* struct remappr_safe_persist_backend (§G) */
#endif

#ifdef __cplusplus
extern "C" {
#endif

/** Boot phases, in order — for diagnostics and to report how far boot got. */
enum remappr_boot_phase {
	REMAPPR_BOOT_PHASE_HAL = 0,
	REMAPPR_BOOT_PHASE_CAPS,
	REMAPPR_BOOT_PHASE_CONFIG_LOAD,
	REMAPPR_BOOT_PHASE_CONFIG_VALIDATE,
	REMAPPR_BOOT_PHASE_ROLE,
	REMAPPR_BOOT_PHASE_MODULES,
	REMAPPR_BOOT_PHASE_PIPELINES,
	REMAPPR_BOOT_PHASE_TRANSPORTS,
	REMAPPR_BOOT_PHASE_DONE,
};

/**
 * App-supplied boot steps (Template Method hooks). All optional.
 *
 * - @c hal_init:        board GPIO/clock/peripheral bring-up. CRITICAL: a
 *                       non-zero return aborts the boot.
 * - @c board_caps:      return the board's capability set; NULL => empty caps
 *                       (only always-on, cap-free modules run).
 * - @c config_load:     hand back the active config blob via @p blob/@p len; a
 *                       negative return (or NULL hook) means "no stored config".
 * - @c pipelines_start: start the input/behavior/report pipeline, given the
 *                       resolved role.
 * - @c transports_start: start control + output transports (USB/BLE/radio),
 *                       given the resolved role.
 * - @c default_personality: the app's baseline identity, used when no valid
 *                       config declares one (a keyboard_node image knows it is a
 *                       keyboard even with no stored config). Leave 0
 *                       (REMAPPR_PERSONALITY_UNKNOWN) to require a config.
 * - @c config_extra_caps: REMAPPR_CAP_* a stored config may bind although the
 *                       board itself lacks them, because the image binds them
 *                       on other cluster members (a coordinator with no
 *                       encoder of its own binds its followers' encoders). Only
 *                       the config check uses them; role and module gating see
 *                       the board's own capabilities. 0 = the board's only.
 */
struct remappr_boot_ops {
	int (*hal_init)(void);
	const struct remappr_capabilities *(*board_caps)(void);
	int (*config_load)(const uint8_t **blob, size_t *len);
	int (*pipelines_start)(const struct remappr_role_output *role);
	int (*transports_start)(const struct remappr_role_output *role);
	enum remappr_personality default_personality;
	uint32_t config_extra_caps;
#ifdef CONFIG_REMAPPR_SAFE_MODE_SVC
	/* Safe-mode persisted-state backend (retained RAM, §G). NULL => safe mode
	 * is off for this boot. Wire remappr_safe_mode_retained_backend() here to
	 * enable the boot-counter recovery path; a trip or a latched forced request
	 * makes boot bring the device up in the RECOVERY personality. */
	const struct remappr_safe_persist_backend *safe_mode_backend;
#endif
};

/** What a boot run resolved + how far it got (optional output). */
struct remappr_boot_state {
	struct remappr_capabilities board;
	enum remappr_personality    declared;
	struct remappr_role_output  role;
	enum remappr_boot_phase     reached;
	bool                        config_present;
	bool                        config_valid;
#ifdef CONFIG_REMAPPR_SAFE_MODE_SVC
	bool                        safe_mode; /* booted into RECOVERY (§G) */
#endif
};

/**
 * Run the unified boot sequence with the app's @p ops. @p out_state is optional;
 * when non-NULL it is filled with the resolution + how far boot reached. Infra
 * phases are fail-open (a bad/absent config falls back to a safe default and
 * boot continues); the app's HAL/pipeline/transport hooks are fatal on error.
 *
 * @return 0 on a complete boot, or the first negative error from a fatal hook.
 */
int remappr_boot_run(const struct remappr_boot_ops *ops,
		     struct remappr_boot_state *out_state);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_BOOT_H_ */
