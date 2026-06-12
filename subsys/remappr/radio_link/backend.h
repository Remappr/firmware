/*
 * Private radio backend interface for the radio_link service (§13): the
 * hardware half the service thread drives. LOCAL = in-process ESB on this
 * SoC; the SPI coprocessor backend lands with M7.5.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_SUBSYS_RADIO_LINK_BACKEND_H_
#define REMAPPR_SUBSYS_RADIO_LINK_BACKEND_H_

#include <stddef.h>
#include <stdint.h>

#include <remappr/radio_crypto.h>

/** RX delivery — runs in radio IRQ context, must only queue. */
typedef void (*remappr_radio_backend_rx_cb)(const uint8_t *data, uint8_t len);

/** Bring up the radio listening on the well-known pairing/beacon address. */
int remappr_radio_backend_init(remappr_radio_backend_rx_cb rx_cb);

/** Retune reception to @p channel (hop follow / scan). */
int remappr_radio_backend_listen(uint8_t channel);

/**
 * Transmit one uplink frame NOW on @p channel: @p pipe 0 goes to the
 * pairing/beacon address, any bonded pipe to the address programmed by
 * remappr_radio_backend_set_bond(). Blocks until the air is done (one
 * frame, sub-millisecond), then resumes reception.
 */
int remappr_radio_backend_tx(uint8_t pipe, uint8_t channel,
			     const uint8_t *buf, size_t len);

/** Program the bonded-pipe ESB address assigned at pairing (§17). */
int remappr_radio_backend_set_bond(const struct remappr_pair_link *link);

#endif /* REMAPPR_SUBSYS_RADIO_LINK_BACKEND_H_ */
