/*
 * Remappr Firmware — mouse_node entry point.
 *
 * M9b: bring up the USB HID mouse interface (subsys/remappr/hid mouse.c) so the
 * node enumerates as a pointer device. "It enumerates." The input subsystem ->
 * accumulator (lib/mouse) -> report path that makes it move lands in M9c.
 *
 * On boards without the HID path (e.g. native_sim, which has no USB
 * controller), this compiles down to the boot log only — keeping the CI smoke
 * build/run green.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(remappr_mouse, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_HID_MOUSE)

#include <remappr/hid_mouse.h>

int main(void)
{
	int err;

	LOG_INF("Remappr mouse_node boot");

	err = remappr_hid_mouse_init();
	if (err) {
		LOG_ERR("HID mouse init failed (%d)", err);
		return err;
	}

	/* M9c attaches the input subsystem and drives reports from here. */
	while (true) {
		k_sleep(K_FOREVER);
	}

	return 0;
}

#else /* !CONFIG_REMAPPR_HID_MOUSE */

int main(void)
{
	LOG_INF("Remappr mouse boot");
	return 0;
}

#endif /* CONFIG_REMAPPR_HID_MOUSE */
