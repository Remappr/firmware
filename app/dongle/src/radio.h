/*
 * Remappr dongle ESB radio glue: PRX uplink reception plus the per-period
 * PTX "beacon window" (sync beacon + queued downlink frames).
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_APP_DONGLE_RADIO_H_
#define REMAPPR_APP_DONGLE_RADIO_H_

#include <stddef.h>
#include <stdint.h>

#include <remappr/radio_proto.h>

/** RX callback — runs in radio IRQ context, must only queue. */
typedef void (*remappr_dongle_radio_rx_cb)(uint8_t pipe, const uint8_t *data,
					   uint8_t len);

/**
 * Bring up ESB as PRX on @p channel: base 0 + prefix[0] = the well-known
 * pairing/beacon address, base 1 + prefixes[1..7] = this dongle's bonded
 * pipes. @p prefixes has 8 entries.
 */
int remappr_dongle_radio_init(const uint8_t base1[4], const uint8_t prefixes[8],
			      uint8_t channel, remappr_dongle_radio_rx_cb rx_cb);

/**
 * The per-period TX window (§15 tick 0): flip to PTX on @p channel, then
 * remappr_dongle_radio_tx() each downlink frame (beacon first), then _end()
 * to resume PRX. The ESB driver has no live PTX/PRX switch, so each flip is
 * a re-init — fine at the 8 ms beacon cadence, revisit at the bench.
 */
int remappr_dongle_radio_window_begin(uint8_t channel);

/** Broadcast one frame (no ACK) on the pairing/beacon address. */
int remappr_dongle_radio_tx(const uint8_t *buf, size_t len);

/** Resume PRX reception on the window's channel. */
int remappr_dongle_radio_window_end(void);

#endif /* REMAPPR_APP_DONGLE_RADIO_H_ */
