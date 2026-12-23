/*
 * Remappr node runtime: the one main() of every input device image (keyboard,
 * mouse, joystick; docs/plans/universal-device-model.md §3.1, ruling Q16). The
 * function the image links (node.h) supplies the boot steps and the loop step.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/watchdog.h>

#include "node.h"
#include "node_safe_mode.h"

LOG_MODULE_REGISTER(remappr_node_main, LOG_LEVEL_INF);

int main(void)
{
	const struct remappr_node_fn *fn;

	STRUCT_SECTION_GET(remappr_node_fn, 0, &fn);

	LOG_INF("Remappr %s boot", fn->name);
#if defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
	if (fn->boot == NULL) {
		return 0;
	}

	struct remappr_boot_ops ops = *fn->boot;

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* Boot counts this attempt and resolves RECOVERY on a trip. */
	node_safe_mode_begin(&ops);
#endif
	int err = remappr_boot_run(&ops, fn->boot_state);

	if (err) {
		return err;
	}

	const int wdt = remappr_watchdog_add(fn->loop_name);

	while (true) {
		remappr_watchdog_feed(wdt);
		fn->step();
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
		node_mark_good_poll();
#endif
	}
#endif /* CONFIG_REMAPPR_BOOT_SEQUENCE: none without the HID path */
	return 0;
}
