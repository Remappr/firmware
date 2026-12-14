/*
 * Wake backend for chips whose GPIO level interrupt wakes them from system
 * off on any pin, with pin levels kept through it (nRF: the pin's SENSE).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/drivers/hwinfo.h>
#include <zephyr/logging/log.h>

#include <remappr/wake_backend.h>

LOG_MODULE_DECLARE(remappr_power, CONFIG_REMAPPR_POWER_LOG_LEVEL);

void remappr_wake_backend_pin(const struct gpio_dt_spec *pin, struct remappr_off_pin *out)
{
	ARG_UNUSED(pin);
	out->kind = REMAPPR_OFF_PIN_ANY;
	out->line = 0U;
}

bool remappr_wake_backend_can_hold(void)
{
	return true;
}

int remappr_wake_backend_hold(const struct gpio_dt_spec *pin)
{
	return gpio_pin_configure_dt(pin, GPIO_OUTPUT_ACTIVE);
}

int remappr_wake_backend_arm(const struct gpio_dt_spec *pin)
{
	return gpio_pin_interrupt_configure_dt(pin, GPIO_INT_LEVEL_ACTIVE);
}

void remappr_wake_backend_report(void)
{
#if defined(CONFIG_HWINFO)
	uint32_t cause = 0U;

	if (hwinfo_get_reset_cause(&cause) == 0 && (cause & RESET_LOW_POWER_WAKE) != 0U) {
		LOG_INF("Woke from power off (a pin)");
	}
#endif
}
