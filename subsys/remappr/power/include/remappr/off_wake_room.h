/*
 * Room in the power-off plan (subsys/remappr/power/power_off.c), reserved by
 * whoever brings the inputs: the power service for the board's devicetree
 * keys, each part adapter for its own instances (a matrix's sense lines, a
 * sensor's IRQ). The linker gathers every reservation into one array per
 * kind, so the plan holds exactly the inputs and wake pins the image has and
 * keeps no table sized for the most a device could have.
 *
 * The room is not initialised (.noinit): the plan writes each slot before it
 * reads it. Without CONFIG_REMAPPR_POWER_OFF a reservation is nothing.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip reservation macros over Zephyr iterable sections, as the repo's registries

#ifndef REMAPPR_OFF_WAKE_ROOM_H_
#define REMAPPR_OFF_WAKE_ROOM_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/iterable_sections.h>
#include <zephyr/sys/util.h>

#include <remappr/off_wake.h>
#include <remappr/part_registry.h>

#ifdef __cplusplus
extern "C" {
#endif

/** One input of the plan: what it is and the pins it named. */
struct remappr_off_ref {
	const struct gpio_dt_spec *key; /* a button, or */
#if defined(CONFIG_REMAPPR_PART)
	const struct remappr_part *part; /* a part */
#endif
	struct remappr_part_off_wake pins_of; /* wake / hold pins */
};

/* One array of @p _n @p _type in iterable section @p _sec. */
#define Z_REMAPPR_OFF_ROOM_ARRAY(_type, _sec, _name, _n)                                           \
	static TYPE_SECTION_ITERABLE(_type, _name[_n], _sec, _name)

#define Z_REMAPPR_OFF_WAKE_ROOM(_name, _inputs, _pins)                                             \
	BUILD_ASSERT((_inputs) <= UINT8_MAX && (_pins) <= UINT8_MAX,                               \
		     #_name ": a power-off input names its pins by one-byte offsets");             \
	Z_REMAPPR_OFF_ROOM_ARRAY(struct remappr_off_ref, remappr_off_ref, _name##_off_ref,         \
				 _inputs);                                                         \
	Z_REMAPPR_OFF_ROOM_ARRAY(struct remappr_off_input, remappr_off_input, _name##_off_in,      \
				 _inputs);                                                         \
	Z_REMAPPR_OFF_ROOM_ARRAY(bool, remappr_off_ok, _name##_off_ok, _inputs);                   \
	Z_REMAPPR_OFF_ROOM_ARRAY(struct remappr_off_pin, remappr_off_pin, _name##_off_pin, _pins); \
	Z_REMAPPR_OFF_ROOM_ARRAY(const struct gpio_dt_spec *, remappr_off_spec, _name##_off_spec,  \
				 _pins)

/**
 * Reserve room for @p _inputs inputs with @p _pins wake pins between them.
 * Place at file scope, once per name. A part adapter whose part declares a
 * wake input (REMAPPR_PART_IO_F_WAKE) reserves one input and the most wake
 * pins its off_wake op can name, per instance, from its devicetree:
 *
 *     REMAPPR_OFF_WAKE_ROOM(paw3395_part_0, 1, 1);
 *
 * A wake part without room is left out of the plan, so the device then
 * powers off only with partial-wake.
 */
#define REMAPPR_OFF_WAKE_ROOM(_name, _inputs, _pins)                                               \
	IF_ENABLED(CONFIG_REMAPPR_POWER_OFF, (Z_REMAPPR_OFF_WAKE_ROOM(_name, _inputs, _pins)))

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_OFF_WAKE_ROOM_H_ */
