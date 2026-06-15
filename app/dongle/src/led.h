/*
 * Remappr dongle status LEDs — a bench liveness + pairing-state indicator.
 * The dongle is headless (no console — the USB controller carries the HID
 * device, §HIL), so the LEDs are the at-a-glance "alive / pairing / bonded"
 * readout.
 *
 *   - LD1 (single green, alias led0): 1 Hz heartbeat = powered + RTOS alive.
 *   - LD2 (RGB, aliases led1/led2/led3): blue = pairing window open,
 *     green flash = a device just bonded.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_APP_DONGLE_LED_H_
#define REMAPPR_APP_DONGLE_LED_H_

#include <stdbool.h>

/** Configure the LED GPIOs and start the heartbeat blink. Safe to call once
 *  at bring-up; missing/!ready LEDs are skipped so it never fails the run. */
void remappr_dongle_led_init(void);

/** Reflect the pairing window: @p open lights the blue RGB channel. */
void remappr_dongle_led_pairing(bool open);

/** Flash the green RGB channel briefly to mark a completed bond. */
void remappr_dongle_led_bonded(void);

#endif /* REMAPPR_APP_DONGLE_LED_H_ */
