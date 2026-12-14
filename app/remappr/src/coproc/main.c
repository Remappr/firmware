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
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "spi_host.h"

#include <remappr/radio.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(remappr_radio_coprocessor, CONFIG_REMAPPR_COPROC_LOG_LEVEL);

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

	/* The status LEDs the board declares (heartbeat, link, SPI activity) run
	 * on their own: the SPI host's status thread reports the radio link edges
	 * it already tracks, so the main thread has nothing left to do. */
	return 0;
}
