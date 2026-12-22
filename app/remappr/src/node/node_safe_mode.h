/*
 * Safe mode on every node (§G; docs/standards/safe-mode-and-config-slots.md):
 * the node runtime counts boots, enters recovery on a trip or a held safe-boot
 * button, and marks a boot good once it has run for a while. A function asks
 * node_recovery() and, if so, runs on its built-in settings; its loop sleeps no
 * longer than node_mark_good_wait_us(). Without CONFIG_REMAPPR_SAFE_MODE_SVC
 * there is no recovery and nothing to mark.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_APP_NODE_SAFE_MODE_H_
#define REMAPPR_APP_NODE_SAFE_MODE_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/app_loop.h>
#include <remappr/boot.h>

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)

/** Before remappr_boot_run(): latch a held safe-boot button and hook the boot
 *  counter and the recovery verdict into @p ops. */
void node_safe_mode_begin(struct remappr_boot_ops *ops);

/** This boot is in recovery: the stored config is the suspect and must not run.
 *  Settled when the function's pipelines step starts, not in config_load. */
bool node_recovery(void);

/** Someone holds the safe-boot button: the presence a §19 rebind needs. */
bool node_presence(void);

/** Once per loop pass: mark the boot good when it is due. Never in recovery,
 *  so a bad config cannot clear its own trip. */
void node_mark_good_poll(void);

/** µs until that is due; REMAPPR_APP_LOOP_FOREVER_US once done, or never. */
uint32_t node_mark_good_wait_us(void);

#else

static inline bool node_recovery(void)
{
	return false;
}

static inline bool node_presence(void)
{
	return false;
}

static inline uint32_t node_mark_good_wait_us(void)
{
	return REMAPPR_APP_LOOP_FOREVER_US;
}

#endif /* CONFIG_REMAPPR_SAFE_MODE_SVC */

#endif /* REMAPPR_APP_NODE_SAFE_MODE_H_ */
