/*
 * Remappr USB HID gamepad / joystick interface (docs/plans/input-layout-joystick-plan.md
 * §4). A standalone joystick node's wired output: one 17-byte report (32
 * buttons, an 8-way hat, six 16-bit axes, no report id) on the shared Remappr
 * usbd core (usbd.h). lib/joystick builds and encodes the report; this layer
 * only owns the USB interface and the submit. USB first: the radio and the
 * dongle carry it in a later step.
 *
 * The application usage is Gamepad, or Joystick when the board's
 * remappr,input-layout form is INPUT_FORM_FLIGHTSTICK.
 *
 * Requires a zephyr,hid-device node labelled hid_gamepad and a usb-device
 * controller (zephyr_udc0) in devicetree, so enable it per board (native_sim
 * has no UDC).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_HID_GAMEPAD_H_
#define REMAPPR_HID_GAMEPAD_H_

#include <stdbool.h>
#include <stdint.h>

#include <remappr/joystick.h> /* REMAPPR_JOY_REPORT_LEN */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Register the gamepad interface and bring up the USB device stack. Register
 * every other interface of the image (the control interface) first.
 *
 * @return 0 on success, negative errno otherwise.
 */
int remappr_hid_gamepad_init(void);

/**
 * Register the gamepad interface only. For an image whose keyboard interface
 * also enumerates (a joystick that types keys): register this first, then
 * remappr_hid_init() registers the keyboard and enables the stack once.
 */
int remappr_hid_gamepad_register(void);

/** @return true once the host has configured the interface and the bus is not
 *  suspended — the submit blocks until the host reads the report. */
bool remappr_hid_gamepad_ready(void);

/**
 * Submit one encoded report (remappr_joy_report_encode()). Single writer: call
 * only from the thread that owns the report.
 *
 * @return 0 on success, -EAGAIN if the interface is not ready, -EINVAL on a
 *         NULL argument, else negative errno from the USB stack.
 */
int remappr_hid_gamepad_submit(const uint8_t report[REMAPPR_JOY_REPORT_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_HID_GAMEPAD_H_ */
