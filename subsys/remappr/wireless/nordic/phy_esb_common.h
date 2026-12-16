/*
 * Shared ESB radio (re)configuration for the Remappr 2.4 GHz PHY (plan §15/§16,
 * C2). Both the dongle hub (phy_esb_hub.c) and the device (phy_esb_dev.c) —
 * each PRX by default, flipping to PTX only for its own transmissions — bring
 * the stock nRF ESB driver up the same way — full esb_disable()/esb_init()
 * (the driver has no live PTX/PRX switch),
 * then base-address-0, optional base-address-1, pipe prefixes and the RF
 * channel. Only the address *sources* and the event handler differ per role, so
 * the apply sequence lives here once: a swapped address or call order is a
 * silent no-link, exactly the kind of drift a single source of truth removes.
 *
 * Header-only static inline so it needs no link home shared between an app TU
 * (dongle) and a subsys TU (radio_link): a dongle image carries only the hub,
 * a node image only the device. An ESB-peer image carries both, and
 * remappr_phy_set_role() (phy_role.c) decides which one drives the radio.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_PHY_ESB_COMMON_H_
#define REMAPPR_PHY_ESB_COMMON_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <esb.h>

/**
 * Bring ESB up in @p mode and apply the Remappr pipe addressing. Mirrors the
 * stock-driver bring-up both roles share:
 *   esb_disable() -> esb_init(DPL, 2 Mbps, @p mode, @p event_handler,
 *   selective_auto_ack) -> base_address_0(@p base0) -> [base_address_1(@p base1)
 *   iff non-NULL] -> set_prefixes(@p prefixes, @p n_prefixes) -> rf_channel.
 *
 * @param mode          ESB_MODE_PTX or ESB_MODE_PRX
 * @param event_handler the role's ESB event callback (RX/TX completion)
 * @param base0         4-byte base address for pipe 0 (pairing/beacon)
 * @param base1         4-byte base address for pipes 1..7, or NULL to leave it
 *                      unset (an unbonded device with only the pairing pipe)
 * @param prefixes      pipe address prefixes
 * @param n_prefixes    number of valid entries in @p prefixes
 * @param channel       RF channel
 * @return 0 on success, or the first failing esb_* error code
 */
static inline int remappr_esb_apply_config(enum esb_mode mode,
		void (*event_handler)(struct esb_evt const *),
		const uint8_t base0[4], const uint8_t *base1,
		const uint8_t *prefixes, uint8_t n_prefixes, uint8_t channel)
{
	struct esb_config config = ESB_DEFAULT_CONFIG;
	int err;

	config.protocol = ESB_PROTOCOL_ESB_DPL;
	config.bitrate = ESB_BITRATE_2MBPS;
	config.mode = mode;
	config.event_handler = event_handler;
	config.selective_auto_ack = true;
	config.tx_output_power = CONFIG_REMAPPR_ESB_TX_POWER_DBM;

	esb_disable();

	err = esb_init(&config);
	if (err) {
		return err;
	}

	err = esb_set_base_address_0(base0);
	if (err) {
		return err;
	}

	if (base1 != NULL) {
		err = esb_set_base_address_1(base1);
		if (err) {
			return err;
		}
	}

	err = esb_set_prefixes(prefixes, n_prefixes);
	if (err) {
		return err;
	}

	return esb_set_rf_channel(channel);
}

#endif /* REMAPPR_PHY_ESB_COMMON_H_ */
