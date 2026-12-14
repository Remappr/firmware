/*
 * Remappr dongle composite USB HID device: keyboard (boot 6KRO + NKRO),
 * mouse, consumer control and system control interfaces.
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_APP_DONGLE_USB_H_
#define REMAPPR_APP_DONGLE_USB_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/radio_proto.h>
#include <remappr/dongle_hub.h> /* REMAPPR_HUB_KBD_LEN */

struct k_poll_signal;

/** Register the four HID interfaces and bring up the USB device. */
int remappr_dongle_usb_init(void);

/** DONGLE.SET_NKRO (§5.9 verb 0x07) backing store: route relayed keystrokes out
 *  the NKRO interface (true) or the boot 6KRO interface (false, default). The
 *  choice persists across reboots when the board has a settings store. */
void remappr_dongle_usb_nkro_set(bool enabled);
bool remappr_dongle_usb_nkro_get(void);

/** A pushed config's NKRO choice (TBL_DONGLE). Applied once per config_version
 *  @p cfg_ver: when that config is committed. Re-applying the same config at
 *  boot does nothing, so a SET_NKRO made after the commit stands until the
 *  next config. */
void remappr_dongle_usb_nkro_from_config(bool enabled, uint32_t cfg_ver);

/** How long a report may wait for its busy buffer before it is queued
 *  (default CONFIG_REMAPPR_DONGLE_HID_SUBMIT_TIMEOUT_MS). */
void remappr_dongle_usb_set_submit_timeout_ms(uint32_t ms);

/** Send the oldest queued report of every interface whose buffer is free.
 *  Never blocks; call after each app-loop wake (a HID IN completion wakes it)
 *  and once per beacon period. */
void remappr_dongle_usb_flush(void);

/* The submit calls below never block past the submit timeout: a report whose
 * interface is still busy waits in order in a per-interface queue
 * (CONFIG_REMAPPR_DONGLE_HID_REPORT_QUEUE; mouse motion merges), they return
 * -EAGAIN, and remappr_dongle_usb_flush() sends it once the host reads the
 * interface. */

/** Submit the 16-byte NKRO merge (or its boot 6KRO projection when the host
 *  selected boot protocol). @return 0, -EAGAIN when no host listens. */
int remappr_dongle_usb_kbd(const uint8_t nkro[REMAPPR_HUB_KBD_LEN]);

/** Submit a mouse report. */
int remappr_dongle_usb_mouse(const struct remappr_radio_mouse *m);

/** Submit a consumer-control usage (0 = release). */
int remappr_dongle_usb_consumer(uint16_t usage);

/** Submit a system-control usage (0 = release). */
int remappr_dongle_usb_system(uint8_t usage);

/** Submit a joystick's gamepad report (17 bytes, verbatim; input-layout plan
 *  §7). Only with CONFIG_REMAPPR_DONGLE_HID_GAMEPAD. @return -ENOTCONN while
 *  the gamepad interface is off the bus (no joystick online). */
int remappr_dongle_usb_gamepad(const uint8_t report[REMAPPR_RADIO_GAMEPAD_PAYLOAD]);

/** Whether any joystick node is online; call every beacon period. The gamepad
 *  interface (booted off the bus) is attached as soon as one is, and detached
 *  once none has been for CONFIG_REMAPPR_DONGLE_GAMEPAD_DETACH_MS — each a USB
 *  re-enumeration, held off while the bus is suspended. Only with
 *  CONFIG_REMAPPR_DONGLE_HID_GAMEPAD. */
void remappr_dongle_usb_set_gamepad_present(bool present);

#endif /* REMAPPR_APP_DONGLE_USB_H_ */
