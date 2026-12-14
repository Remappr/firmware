/*
 * Safe-boot button reader for safe mode (§G, Phase G).
 *
 * Reads a board-defined "safe_boot" devicetree alias (a gpio-keys button held at
 * power-on). The app polls it during HAL bring-up and, if held, latches a forced
 * recovery entry via remappr_safe_mode_force_recovery() so the next boot comes up
 * in recovery regardless of the boot counter. Boards without the alias get a
 * compile-time no-op — safe mode then relies on the boot counter alone.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/safe_mode.h>

#include <zephyr/kernel.h>
#include <zephyr/devicetree.h>

#if DT_NODE_EXISTS(DT_ALIAS(safe_boot))

#include <zephyr/drivers/gpio.h>

static const struct gpio_dt_spec safe_boot_btn =
	GPIO_DT_SPEC_GET(DT_ALIAS(safe_boot), gpios);

bool remappr_safe_boot_button_pressed(void)
{
	if (!gpio_is_ready_dt(&safe_boot_btn)) {
		return false;
	}
	if (gpio_pin_configure_dt(&safe_boot_btn, GPIO_INPUT) != 0) {
		return false;
	}
	return gpio_pin_get_dt(&safe_boot_btn) > 0;
}

#else /* no safe_boot alias on this board */

bool remappr_safe_boot_button_pressed(void)
{
	return false;
}

#endif
