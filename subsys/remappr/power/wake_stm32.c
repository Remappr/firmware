/*
 * Wake backend for STM32: shutdown mode wakes only on the PWR wake-up lines,
 * each fed by one of the GPIOs the chip's devicetree maps to it
 * (st,stm32-pwr wkup-pin@N wkup-gpios). Outputs float in shutdown, so nothing
 * can be held. Arming is Zephyr's stm32_pwr_wkup_pin_cfg_gpio: the line, its
 * source, the polarity from the pin's active level, the pull from its flags.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>

#include <zephyr/devicetree.h>
#include <zephyr/drivers/misc/stm32_wkup_pins/stm32_wkup_pins.h>

#include <zephyr/logging/log.h>
#include <stm32_ll_pwr.h>

#include <remappr/wake_backend.h>

LOG_MODULE_DECLARE(remappr_power, CONFIG_REMAPPR_POWER_LOG_LEVEL);

#define PWR_NODE DT_INST(0, st_stm32_pwr)

struct wkup_src {
	const struct device *port;
	uint8_t pin;
	uint8_t line;
};

#define WKUP_SRC(node, prop, idx)                                                                  \
	{.port = DEVICE_DT_GET(DT_GPIO_CTLR_BY_IDX(node, prop, idx)),                              \
	 .pin = DT_GPIO_PIN_BY_IDX(node, prop, idx),                                               \
	 .line = DT_REG_ADDR(node)},
#define WKUP_LINE(node) DT_FOREACH_PROP_ELEM(node, wkup_gpios, WKUP_SRC)

static const struct wkup_src srcs[] = {DT_FOREACH_CHILD_STATUS_OKAY(PWR_NODE, WKUP_LINE)};

void remappr_wake_backend_pin(const struct gpio_dt_spec *pin, struct remappr_off_pin *out)
{
	out->kind = REMAPPR_OFF_PIN_CANNOT;
	out->line = 0U;
	for (size_t i = 0; i < ARRAY_SIZE(srcs); i++) {
		if (srcs[i].port == pin->port && srcs[i].pin == pin->pin) {
			out->kind = REMAPPR_OFF_PIN_LINE;
			out->line = srcs[i].line;
			return;
		}
	}
}

bool remappr_wake_backend_can_hold(void)
{
	return false;
}

int remappr_wake_backend_hold(const struct gpio_dt_spec *pin)
{
	ARG_UNUSED(pin);
	return -ENOTSUP;
}

int remappr_wake_backend_arm(const struct gpio_dt_spec *pin)
{
	return stm32_pwr_wkup_pin_cfg_gpio(pin);
}

/* PWR_WUSR: one flag per wake-up line (bit n-1 = WKUPn), set by the wake and
 * kept until cleared. */
#define WUF_MASK 0xFFU

void remappr_wake_backend_report(void)
{
	const uint32_t wuf = PWR->WUSR & WUF_MASK;

	if (wuf == 0U) {
		return;
	}
	for (uint8_t n = 1U; n <= 8U; n++) {
		if ((wuf & BIT(n - 1U)) != 0U) {
			LOG_INF("Woke from power off on wake-up line %u", n);
		}
	}
	PWR->WUSCR = wuf;
}
