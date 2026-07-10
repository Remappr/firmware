# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(rgb_led.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_RGB_LED_BACKEND_STRIP  rgb_be_strip.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_RGB_LED_BACKEND_LEDCTLR rgb_be_led.c)
# Runtime module-contract adoption (§5/§29): only when the module manager (which
# provides the iterable section + REMAPPR_MODULE_DEFINE) is present.
zephyr_library_sources_ifdef(CONFIG_REMAPPR_MODULE_MGR rgb_led_module.c)
