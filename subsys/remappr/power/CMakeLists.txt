# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources(power_svc.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_POWER_OFF power_off.c)
if(CONFIG_REMAPPR_POWER_OFF)
  # The plan's room, reserved by the keys and the wake parts (off_wake_room.h).
  zephyr_linker_sources(NOINIT power_off_sections.ld)
  zephyr_library_sources_ifdef(CONFIG_REMAPPR_WAKE_BACKEND_ANY_PIN wake_any_pin.c)
  zephyr_library_sources_ifdef(CONFIG_REMAPPR_WAKE_BACKEND_STM32 wake_stm32.c)
endif()
zephyr_linker_sources(SECTIONS power_sections.ld)
