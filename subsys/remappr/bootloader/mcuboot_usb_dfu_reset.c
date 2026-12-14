/*
 * Built into MCUboot, not the app: with MCUboot's USB DFU mode
 * (app/remappr/sysbuild/usb-dfu-mcuboot.conf), reset after a DFU session
 * instead of jumping to the new image. MCUboot's USB stack has used the
 * controller's power and connect events by then, and an app whose USB stack
 * waits for them (nRF: VBUS detected) would never enumerate. A reset starts
 * the app as from power-on.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <stdbool.h>

#include <zephyr/sys/reboot.h>

#include <bootutil/mcuboot_status.h>

void mcuboot_status_change(mcuboot_status_type_t status)
{
	static bool dfu_session;

	if (status == MCUBOOT_STATUS_USB_DFU_ENTERED) {
		dfu_session = true;
	} else if (status == MCUBOOT_STATUS_BOOTABLE_IMAGE_FOUND && dfu_session) {
		sys_reboot(SYS_REBOOT_COLD);
	}
}
