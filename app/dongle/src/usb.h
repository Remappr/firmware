/*
 * Remappr dongle composite USB HID device: keyboard (boot 6KRO + NKRO),
 * mouse, consumer control and system control interfaces.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_APP_DONGLE_USB_H_
#define REMAPPR_APP_DONGLE_USB_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/radio_proto.h>

/** Register the four HID interfaces and bring up the USB device. */
int remappr_dongle_usb_init(void);

/** DONGLE.SET_NKRO (§5.9 verb 0x07) backing store: route relayed keystrokes out
 *  the NKRO interface (true) or the boot 6KRO interface (false, default). The
 *  choice persists across reboots when the board has a settings store. */
void remappr_dongle_usb_nkro_set(bool enabled);
bool remappr_dongle_usb_nkro_get(void);

/** Submit the 16-byte NKRO merge (or its boot 6KRO projection when the host
 *  selected boot protocol). @return 0, -EAGAIN when no host listens. */
int remappr_dongle_usb_kbd(const uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD]);

/** Submit a mouse report. */
int remappr_dongle_usb_mouse(const struct remappr_radio_mouse *m);

/** Submit a consumer-control usage (0 = release). */
int remappr_dongle_usb_consumer(uint16_t usage);

/** Submit a system-control usage (0 = release). */
int remappr_dongle_usb_system(uint8_t usage);

#endif /* REMAPPR_APP_DONGLE_USB_H_ */
