/*
 * Remappr bootloader entry: reboot the running image into the board's own
 * bootloader so new firmware can be loaded without a button press. Where the
 * bootloader looks, and for what, comes from the board's remappr,bootloader-entry
 * devicetree node (dts/bindings/remappr,bootloader-entry.yaml).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_BOOTLOADER_H_
#define REMAPPR_BOOTLOADER_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** True when this board declares how to enter its bootloader. */
bool remappr_bootloader_available(void);

/**
 * Reboot into the bootloader after @p delay_ms, so a reply sent now still
 * reaches the host. The marker is written just before the reboot. @return 0
 * when scheduled, -ENOTSUP when the board declares no bootloader entry.
 */
int remappr_bootloader_enter(uint32_t delay_ms);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_BOOTLOADER_H_ */
