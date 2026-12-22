/*
 * Safe mode on every node (see node_safe_mode.h): the boot counter and the
 * mark-good that resets it, kept in one place because either one alone is
 * wrong: a counter nobody resets turns normal restarts into a trip.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>

#if defined(CONFIG_REMAPPR_DEVICE_CONFIG)
#include <remappr/device_config.h>
#endif
#include <remappr/safe_mode.h>

#include "node_safe_mode.h"

static int (*fn_pipelines)(const struct remappr_role_output *role);
static bool recovery;
static bool settled; /* marked good, or in recovery: nothing left to do */

/* The boot path resolved RECOVERY iff the counter tripped or a forced request
 * was latched. */
static int pipelines(const struct remappr_role_output *role)
{
	recovery = (role->personality == REMAPPR_PERSONALITY_RECOVERY);
	settled = recovery;
	return fn_pipelines(role);
}

void node_safe_mode_begin(struct remappr_boot_ops *ops)
{
	const struct remappr_safe_persist_backend *be = remappr_safe_mode_retained_backend();

	/* Before the boot path reads the counter, so holding the button at
	 * power-on always lands in recovery. */
	if (remappr_safe_boot_button_pressed()) {
		(void)remappr_safe_mode_force_recovery(be);
	}
	ops->safe_mode_backend = be;
	fn_pipelines = ops->pipelines_start;
	ops->pipelines_start = pipelines;
}

bool node_recovery(void)
{
	return recovery;
}

bool node_presence(void)
{
	return remappr_safe_boot_button_pressed();
}

/* "Good" is a delayed uptime milestone, not "transports came up", so a config
 * that faults seconds after boot is still caught by the counter. */
void node_mark_good_poll(void)
{
	uint32_t version = 0U;

	if (settled || k_uptime_get_32() < CONFIG_REMAPPR_SAFE_MODE_MARK_GOOD_MS) {
		return;
	}
#if defined(CONFIG_REMAPPR_DEVICE_CONFIG)
	(void)remappr_device_config_active(&version); /* none active: 0 */
#endif
	(void)remappr_safe_mode_mark_good(remappr_safe_mode_retained_backend(), version);
	settled = true;
}

uint32_t node_mark_good_wait_us(void)
{
	if (settled) {
		return REMAPPR_APP_LOOP_FOREVER_US;
	}
	return remappr_app_loop_until(k_ticks_to_us_floor32(k_uptime_ticks()),
				      CONFIG_REMAPPR_SAFE_MODE_MARK_GOOD_MS * 1000U);
}
