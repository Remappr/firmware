/*
 * Remappr node runtime: the one main() of every input device image (keyboard,
 * mouse, joystick; docs/plans/universal-device-model.md §3.1, ruling Q16). The
 * preset's function (node.h) supplies the boot steps and the loop step.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/watchdog.h>
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
#include <remappr/safe_mode.h>
#endif

#include "node.h"

LOG_MODULE_REGISTER(remappr_node_main, LOG_LEVEL_INF);

int main(void)
{
	const struct node_function *fn = &node_function;

	LOG_INF("Remappr %s boot", fn->name);
#if defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
	if (fn->boot == NULL) {
		return 0;
	}

	struct remappr_boot_ops ops = *fn->boot;

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* The retained-RAM boot counter (its pointer is not a compile-time
	 * constant): boot counts this attempt and resolves RECOVERY on a trip. */
	ops.safe_mode_backend = remappr_safe_mode_retained_backend();
#endif
	int err = remappr_boot_run(&ops, fn->boot_state);

	if (err) {
		return err;
	}

	const int wdt = remappr_watchdog_add(fn->loop_name);

	while (true) {
		remappr_watchdog_feed(wdt);
		fn->step();
	}
#endif /* CONFIG_REMAPPR_BOOT_SEQUENCE: none without the HID path */
	return 0;
}
