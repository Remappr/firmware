# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(rgb_led.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_RGB_LED_BACKEND_STRIP  rgb_be_strip.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_RGB_LED_BACKEND_LEDCTLR rgb_be_led.c)
# Started by the module manager (§5/§29), like every UI service.
zephyr_library_sources(rgb_led_module.c)
# The LEDs as a part: "In sleep" off / dim / on.
zephyr_library_sources_ifdef(CONFIG_REMAPPR_RGB_LED_PART rgb_led_part.c)
