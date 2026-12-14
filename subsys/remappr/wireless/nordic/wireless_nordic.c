/*
 * subsys/remappr/wireless/nordic/wireless_nordic.c — Nordic family descriptor.
 *
 * The Nordic (nRF) family: the ESB PHY backends (phy_esb_dev.c / phy_esb_hub.c
 * in this folder) plus the coprocessor SPI transport (app/remappr/src/coproc,
 * Kconfig-gated on SOC_FAMILY_NORDIC_NRF). Compiled only when
 * CONFIG_REMAPPR_WIRELESS_FAMILY_NORDIC is set; wireless.c resolves this object
 * as the active family.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/wireless.h>

#include <zephyr/sys/util.h>

const struct remappr_wireless_family remappr_wireless_family_nordic = {
	.name = "nordic",
	.phy = "esb",
	/* Roles are per-image: a node/coprocessor links the device PHY, the
	 * dongle links the hub PHY. */
	.has_dev = IS_ENABLED(CONFIG_REMAPPR_RADIO_LINK_SVC),
	.has_hub = IS_ENABLED(CONFIG_REMAPPR_DONGLE_HUB),
};
