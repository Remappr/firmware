/*
 * Remappr Firmware — dongle entry point (M7.3b).
 *
 * On the real dongle (nrf52840dongle, board conf) this runs the full 2.4 GHz
 * receiver: ESB PRX + TDMA beacon loop glued to lib/dongle_hub, fanning out
 * to a composite USB HID device. On boards without the radio/USB stack
 * (native_sim CI smoke) it compiles down to the boot log only.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(remappr_dongle, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_DONGLE_HUB)

#include "dongle.h"

int main(void)
{
	LOG_INF("Remappr dongle boot");

	int err = remappr_dongle_run();

	LOG_ERR("Dongle bring-up failed (%d)", err);
	return err;
}

#else /* !CONFIG_REMAPPR_DONGLE_HUB */

int main(void)
{
	LOG_INF("Remappr dongle boot");
	return 0;
}

#endif /* CONFIG_REMAPPR_DONGLE_HUB */
