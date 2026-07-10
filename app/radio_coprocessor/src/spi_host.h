/*
 * Radio coprocessor host link — the SPI link v2 peripheral side (§14, M7.5c).
 * Bridges the framed SPI transport (to the main MCU) and the local 2.4 GHz
 * link stack (remappr/radio.h). See spi_host.c.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_COPROC_SPI_HOST_H_
#define REMAPPR_COPROC_SPI_HOST_H_

#include <stdint.h>

/**
 * Bring up the SPI peripheral, the DATA_READY line and the bridge threads.
 * Call after remappr_radio_init() so the local link stack is already running.
 * @return 0 on success, negative errno otherwise.
 */
int remappr_coproc_spi_host_init(void);

/** Running count of frames received from the main MCU over SPI — a bench
 *  liveness signal (a changing value means the SPI link is exchanging). */
uint32_t remappr_coproc_spi_host_rx_count(void);

#endif /* REMAPPR_COPROC_SPI_HOST_H_ */
