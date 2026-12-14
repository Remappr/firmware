/*
 * subsys/remappr/wireless/include/remappr/wireless.h — Wireless MCU-family descriptor (family layer).
 *
 * The 2.4 GHz stack is partitioned by MCU vendor family (Nordic / ESP32 /
 * STM32WB / Realtek / NXP) under subsys/remappr/wireless/<family>/. Exactly ONE
 * family is compiled into an image, chosen by the `REMAPPR_WIRELESS_MCU_FAMILY`
 * Kconfig choice — the family is a coherent bundle of the vendor's radio
 * backends (the device/hub PHY behind subsys/remappr/wireless/include/remappr/radio_phy.h, its coproc
 * transport, its crypto). Selection is COMPILE-TIME on purpose: linking five
 * vendors' radio stacks into one image to switch at runtime is wrong for
 * firmware. The per-role PHY vtables (remappr_phy_dev / remappr_phy_hub) remain
 * the actual dispatch seam; this descriptor is the thin runtime face of the
 * selected family for bring-up logging, diagnostics and capabilities.
 *
 * Adding a family = a new subsys/remappr/wireless/<family>/ slot; see
 * docs/dev/adding-a-wireless-family.md.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_WIRELESS_H_
#define REMAPPR_WIRELESS_H_

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Introspection facts about the wireless family linked into this image. Const,
 * resolved at compile time from the selected family; one instance is returned by
 * remappr_wireless_family(). Roles are per-image: a node links the device PHY, a
 * dongle the hub PHY, so has_dev / has_hub report what is actually present here.
 */
struct remappr_wireless_family {
	const char *name; /* "nordic" | "none" (never NULL) */
	const char *phy;  /* active PHY name: "esb" | "mock" | "none" */
	bool has_dev;     /* device / PTX role linked in this image */
	bool has_hub;     /* hub / PRX role linked in this image */
};

/**
 * The wireless family compiled into this image. Never NULL — a build with no
 * proprietary radio family (native_sim, wired/BLE-only) returns the "none"
 * descriptor.
 */
const struct remappr_wireless_family *remappr_wireless_family(void);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_WIRELESS_H_ */
