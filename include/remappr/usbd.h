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

#endif /* REMAPPR_USBD_H_ */
