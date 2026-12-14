/*
 * Remappr watchdog (audit 2026-11 #17b): Zephyr's task watchdog on the board's
 * watchdog0, one channel per main loop, plus a fatal-error handler that
 * reboots, so a crash-looping device reaches the safe-mode boot counter.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/watchdog.h>

#include <zephyr/device.h>
#include <zephyr/fatal.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/task_wdt/task_wdt.h>

LOG_MODULE_REGISTER(remappr_wdt, CONFIG_REMAPPR_WATCHDOG_LOG_LEVEL);

static bool wdt_ready;

static int remappr_watchdog_init(void)
{
	const struct device *hw = DEVICE_DT_GET(DT_ALIAS(watchdog0));

	if (!device_is_ready(hw)) {
		LOG_ERR("watchdog0 not ready; loops run unwatched");
		return 0;
	}
	int err = task_wdt_init(hw);

	if (err != 0) {
		LOG_ERR("task watchdog init failed (%d); loops run unwatched", err);
		return 0;
	}
	wdt_ready = true;
	return 0;
}

SYS_INIT(remappr_watchdog_init, POST_KERNEL, CONFIG_APPLICATION_INIT_PRIORITY);

int remappr_watchdog_add(const char *name)
{
	if (!wdt_ready) {
		return -ENODEV;
	}
	int id = task_wdt_add(CONFIG_REMAPPR_WATCHDOG_TIMEOUT_MS, NULL, NULL);

	if (id < 0) {
		LOG_ERR("%s: no watchdog channel (%d)", name, id);
		return id;
	}
	LOG_INF("%s: watched, %d ms", name, CONFIG_REMAPPR_WATCHDOG_TIMEOUT_MS);
	return id;
}

void remappr_watchdog_feed(int id)
{
	if (id >= 0) {
		(void)task_wdt_feed(id);
	}
}

#if defined(CONFIG_REMAPPR_WATCHDOG_RESET_ON_FATAL)
void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf)
{
	ARG_UNUSED(esf);

	LOG_PANIC();
	LOG_ERR("Fatal error %u: rebooting", reason);
	sys_reboot(SYS_REBOOT_COLD);
	CODE_UNREACHABLE;
}
#endif
