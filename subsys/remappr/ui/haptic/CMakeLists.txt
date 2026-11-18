# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(haptic.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_CONTROL_NS_HAPTIC haptic_control.c)
