# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources(status_led_svc.c)
# The LEDs as a part: "In sleep" off / on per LED.
zephyr_library_sources_ifdef(CONFIG_REMAPPR_STATUS_LED_PART status_led_part.c)
