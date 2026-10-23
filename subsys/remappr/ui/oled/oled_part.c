// Pattern check: Template Method (Tier 1) — extended — instantiates the shared dimmable-output adapter (<remappr/part_output.h>) for the OLED service.
/*
 * The OLED (the chosen zephyr,display) as a part: the "In sleep" settings
 * (off, the default / dim / on). Off blanks the panel, dim lowers its
 * contrast (remappr_oled_set_output_pct).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/devicetree.h>

#include <remappr/oled.h>
#include <remappr/part_output.h>

#if DT_HAS_CHOSEN(zephyr_display)
#define OLED_PART_DEV DEVICE_DT_GET(DT_CHOSEN(zephyr_display))
#else
#define OLED_PART_DEV NULL
#endif

REMAPPR_PART_OUTPUT_DEFINE(oled_part, "Display", REMAPPR_SENSOR_CLASS_DISPLAY, OLED_PART_DEV,
			   remappr_oled_set_output_pct);
