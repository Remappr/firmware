/*
 * Remappr OTA service (architecture plan §7/§22, M11b) — the node-bus glue that
 * acts on the downstream BOOTLOADER_COMMAND verb (REMAPPR_PKT_BOOTLOADER_COMMAND
 * = 0x0C). The main floods one command over the §7 CONTROL plane; every
 * addressed node decodes it (lib/ota) and runs the matching action:
 *
 *   ENTER_DFU — emit all-keys-released (rule #7) then, after the coordinated
 *               delay, latch the boot-mode retention register and reboot into
 *               MCUboot recovery (so a whole cluster enters DFU in one window);
 *   ABORT     — cancel a scheduled DFU entry;
 *   CONFIRM   — MCUboot test-confirm the running image.
 *
 * The board-specific actions (clearing the HID state, writing the retention
 * register, rebooting, confirming the image) are injected through
 * remappr_ota_svc_ops so the decode/flood/schedule logic stays portable and
 * native_sim-testable; a node wires real ops, the test wires mocks.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_OTA_SVC_H_
#define REMAPPR_OTA_SVC_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/ota.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Board hooks for the OTA service. Any field may be NULL (skipped — the service
 * still logs and tracks state). Invoked from the node_bus thread / a work item.
 */
struct remappr_ota_svc_ops {
	/** Emit all-keys-released across every output transport (rule #7) before
	 *  a reboot, so no key is stuck when the image swaps. */
	void (*prepare)(void *user);
	/** Latch the boot-mode retention register for @p image and reboot into
	 *  MCUboot recovery. @p flags carries REMAPPR_BL_FLAG_*. Does not return
	 *  on real hardware. */
	void (*enter_dfu)(uint8_t image, uint8_t flags, void *user);
	/** MCUboot test-confirm the running image (cancel the pending rollback). */
	void (*confirm_image)(void *user);
};

/**
 * Register the BOOTLOADER_COMMAND handler on the node bus. Call once after
 * remappr_node_bus_init(). @return 0, or a negative errno.
 */
int remappr_ota_svc_init(void);

/** Install the board hooks (see struct remappr_ota_svc_ops). @p ops may be NULL
 *  to clear them. */
void remappr_ota_svc_set_ops(const struct remappr_ota_svc_ops *ops, void *user);

/**
 * Originate a BOOTLOADER_COMMAND: encode @p c and flood it downstream (the frame
 * is also delivered to this node, so the originator acts on it too). Intended
 * for the main. @return 0, -EINVAL on a bad command, or a negative node_bus err.
 */
int remappr_ota_command(const struct remappr_bootloader_command *c);

/** @return true while a DFU entry is scheduled (delay window) — a cue for the
 *  LED UX layer to show the indeterminate "busy" state. */
bool remappr_ota_svc_dfu_pending(void);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_OTA_SVC_H_ */
