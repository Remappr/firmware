/*
 * Remappr radio coprocessor — 2.4 GHz personality entry point (§13/§14, M7.5c).
 *
 * Split-tier radio MCU. It runs the device-side 2.4 GHz link stack locally (the
 * LOCAL radio_link service: core + ESB + §17 crypto + bonds) and exposes it to
 * the main MCU over the framed SPI link v2 (spi_host). The main MCU feeds input
 * and pairing commands and consumes link status; everything radio stays here.
 *
 * The BLE personality (stock zephyr,bt-hci-spi) is a separate image selected at
 * flash time — never both at once (§13).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "spi_host.h"

#include <remappr/radio.h>

#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(remappr_radio_coprocessor, LOG_LEVEL_INF);

/* Bench diagnostic LEDs (the coprocessor is otherwise headless): LED1 = boot
 * heartbeat (proves the firmware is running), LED2 = 2.4 GHz link up (radio
 * ready/bonded), LED3 = pulses while SPI frames arrive from the main MCU
 * (proves the SPI link is actually exchanging, not just initialised). Absent
 * on boards without the led aliases (port == NULL → skipped). */
#define DIAG_LED(n) GPIO_DT_SPEC_GET_OR(DT_ALIAS(led##n), gpios, {0})
static const struct gpio_dt_spec led_alive = DIAG_LED(0);
static const struct gpio_dt_spec led_link  = DIAG_LED(1);
static const struct gpio_dt_spec led_spi   = DIAG_LED(2);

static void diag_led_setup(const struct gpio_dt_spec *l)
{
	if (l->port != NULL && gpio_is_ready_dt(l)) {
		(void)gpio_pin_configure_dt(l, GPIO_OUTPUT_INACTIVE);
	}
}

static void diag_led_set(const struct gpio_dt_spec *l, int on)
{
	if (l->port != NULL) {
		(void)gpio_pin_set_dt(l, on);
	}
}

int main(void)
{
	int err;

	LOG_INF("Remappr radio_coprocessor boot (2.4G personality)");

	err = remappr_radio_init();
	if (err) {
		LOG_ERR("Radio link init failed (%d)", err);
		return err;
	}

	err = remappr_coproc_spi_host_init();
	if (err) {
		LOG_ERR("SPI host init failed (%d)", err);
		return err;
	}

	/* Heartbeat + status on the on-board LEDs (the main thread is otherwise
	 * idle once the radio/SPI threads are up). */
	diag_led_setup(&led_alive);
	diag_led_setup(&led_link);
	diag_led_setup(&led_spi);

	uint32_t last_rx = 0;
	bool hb = false;

	for (;;) {
		hb = !hb;
		diag_led_set(&led_alive, hb);                       /* ~3 Hz blink */
		diag_led_set(&led_link, remappr_radio_ready() ? 1 : 0);

		uint32_t rx = remappr_coproc_spi_host_rx_count();

		diag_led_set(&led_spi, rx != last_rx ? 1 : 0);      /* SPI traffic */
		last_rx = rx;
		k_msleep(150);
	}

	return 0;
}
