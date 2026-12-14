/*
 * The chip's side of waking from power off (remappr/off_wake.h). Exactly one
 * backend is built, chosen from devicetree (subsys/remappr/power/Kconfig):
 *
 *   wake_any_pin.c   a GPIO level interrupt wakes the chip from system off on
 *                    any pin, and pin levels survive it (nordic,nrf-gpio SENSE)
 *   wake_stm32.c     only the pins the chip's PWR node maps to a wake-up line
 *                    (st,stm32-pwr wkup-pin@N); outputs do not survive shutdown
 *
 * A new chip family = one file implementing these five calls + a Kconfig line.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_WAKE_BACKEND_H_
#define REMAPPR_WAKE_BACKEND_H_

#include <stdbool.h>

#include <zephyr/drivers/gpio.h>

#include <remappr/off_wake.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Can @p pin wake the chip from off, and through which line. Fills
 *  out->kind and out->line; no side effects. */
void remappr_wake_backend_pin(const struct gpio_dt_spec *pin, struct remappr_off_pin *out);

/** The chip keeps output levels through off (a matrix can hold its drive lines). */
bool remappr_wake_backend_can_hold(void);

/** Hold @p pin at its active level through off. */
int remappr_wake_backend_hold(const struct gpio_dt_spec *pin);

/** Arm @p pin to wake the chip from off when it goes active. */
int remappr_wake_backend_arm(const struct gpio_dt_spec *pin);

/** At boot: log whether the chip woke from power off, and on what when the
 *  chip can tell (a wake-up line). */
void remappr_wake_backend_report(void);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_WAKE_BACKEND_H_ */
