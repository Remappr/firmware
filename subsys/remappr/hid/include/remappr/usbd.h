/*
 * Remappr USB device bring-up (usbd / device_next) — shared by the keyboard
 * HID interface and the dongle's composite HID set.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_USBD_H_
#define REMAPPR_USBD_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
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
 * Initialize the Remappr USB device with the shared message handler and enable
 * it — at once on a controller without VBUS detection, else on VBUS ready. Call
 * exactly once, after every interface of the image is registered (the keyboard
 * HID init, or the standalone pointer node).
 *
 * The shared handler latches bus SUSPEND (read with remappr_usbd_suspended())
 * and, on a VBUS-aware controller, enables/disables the device on VBUS
 * ready/removed.
 *
 * @return 0 on success, negative errno otherwise.
 */
int remappr_usbd_start(void);

/**
 * @return true while the bus is suspended: the host is asleep, or — on a
 * controller with no VBUS sensing (STM32 OTG on the Nucleo) — the cable was
 * pulled, where SUSPEND is the only signal and the interface stays
 * "configured". A HID interface reports not-ready while this holds, so a submit
 * that could never complete is not attempted and the host-link arbiter falls
 * through to the next transport. Cleared by RESUME / bus RESET.
 */
bool remappr_usbd_suspended(void);

/**
 * @return true when a report can reach the host over USB: the bus is not
 * suspended, or it is and the host armed remote wakeup and a wakeup requested
 * during this suspend has not yet timed out (REMAPPR_USBD_WAKEUP_WAIT_MS). HID
 * interfaces read ready from this, so a keystroke on a sleeping PC waits for
 * USB instead of typing on a dongle or BLE host.
 */
bool remappr_usbd_reachable(void);

/**
 * @return true while a host has configured this device and the bus is not
 * suspended: USB is this half's host link (§5.2 USB-half rule, D7). Built only
 * into cluster images.
 */
bool remappr_usbd_host_attached(void);

/**
 * Ask a suspended host to wake (once per suspend). @return 0 when the bus is
 * not suspended, -EINPROGRESS when a wakeup is (or was already) requested, or
 * the error that refused it (the host did not arm it, the controller can't).
 */
int remappr_usbd_wakeup(void);

/* No-op HID callbacks shared by the Remappr interfaces that have nothing to
 * report on a GET_REPORT and keep no idle rate (hid_device_ops members). */
int remappr_usbd_hid_get_report_nop(const struct device *dev, uint8_t type,
				    uint8_t id, uint16_t len, uint8_t *buf);
void remappr_usbd_hid_set_idle_nop(const struct device *dev, uint8_t id,
				   uint32_t duration);
uint32_t remappr_usbd_hid_get_idle_nop(const struct device *dev, uint8_t id);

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
