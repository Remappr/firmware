/*
 * Remappr USB device bring-up (usbd / device_next) — shared by the keyboard
 * HID interface and the dongle's composite HID set.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_USBD_H_
#define REMAPPR_USBD_H_

#include <zephyr/usb/usbd.h>

/**
 * Configure and initialize the Remappr USB device (does not enable it).
 * Product string and PID come from CONFIG_REMAPPR_USBD_PRODUCT/_PID.
 *
 * @param msg_cb optional usbd message callback (VBUS, configuration, ...).
 * @return the initialized device context, or NULL on failure.
 */
struct usbd_context *remappr_usbd_init_device(usbd_msg_cb_t msg_cb);

/**
 * Re-enumerate the USB device after a personality change (§11/§29, Phase D seam).
 *
 * The active personality owns the composite descriptor set. Changing it (e.g. a
 * config push that swaps keyboard <-> mouse interfaces) requires a controlled
 * re-enumeration — save config, then disconnect/reconnect or reboot — NOT a live
 * hot-swap. This is the reserved hook where that lands; building NEW interfaces
 * (joystick/gamepad, the mouse-composite) is deferred (the "reserve seams only"
 * decision), so today it is a no-op returning -ENOSYS.
 *
 * @return 0 on a completed re-enumeration, or a negative errno (currently
 *         -ENOSYS: personality-driven re-enumeration is not yet implemented).
 */
int remappr_usbd_reenumerate(void);

#endif /* REMAPPR_USBD_H_ */
