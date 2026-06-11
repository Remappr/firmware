/*
 * Private USB device bring-up for the Remappr HID subsystem.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_SUBSYS_HID_USBD_H_
#define REMAPPR_SUBSYS_HID_USBD_H_

#include <zephyr/usb/usbd.h>

/**
 * Configure and initialize the Remappr USB device (does not enable it).
 *
 * @param msg_cb optional usbd message callback (VBUS, configuration, ...).
 * @return the initialized device context, or NULL on failure.
 */
struct usbd_context *remappr_usbd_init_device(usbd_msg_cb_t msg_cb);

#endif /* REMAPPR_SUBSYS_HID_USBD_H_ */
