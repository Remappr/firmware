// Pattern check: Template Method (Tier 1) — extended — instantiates the shared dimmable-output adapter (<remappr/part_output.h>) for the RGB service.
/*
 * RGB LEDs (the RGB LED service's strip or controller) as a part: the "In
 * sleep" settings (off, the default / dim / on). The device power level
 * reaches the service as an output percent (remappr_rgb_led_set_output_pct);
 * at 0 the render loop is parked. One RGB service per image, so one part; it
 * names no device of its own (the backend binds the strip or controller).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/part_output.h>
#include <remappr/rgb_led.h>

REMAPPR_PART_OUTPUT_DEFINE(rgb_led_part, "RGB", REMAPPR_SENSOR_CLASS_LED_STRIP, NULL,
			   remappr_rgb_led_set_output_pct);
