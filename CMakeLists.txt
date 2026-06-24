# Remappr Firmware — module-level build glue.
# Pulled in for every app via zephyr/module.yml. Subsystem/driver/lib sources
# are added here as they appear (M2+); apps live under app/<target>/.
# Public headers (remappr/*.h) available to apps and subsystems.
zephyr_include_directories_ifdef(CONFIG_REMAPPR include)

add_subdirectory_ifdef(CONFIG_REMAPPR lib)
add_subdirectory_ifdef(CONFIG_REMAPPR subsys)
# Self-contained input drivers (no CONFIG_REMAPPR gate): the inner CMakeLists
# compiles each only when its CONFIG_REMAPPR_KBD_MATRIX-style symbol is set, which
# auto-enables from devicetree. Built in every image whose DT needs it (incl.
# MCUboot, whose input-keymap consumer links against the matrix device).
add_subdirectory(drivers)

# MCUboot non-Nordic-SoC link shim. NCS sdk-mcuboot calls
# nrf_crypto_keys_housekeeping() unconditionally but only declares its no-op
# under CONFIG_MCUBOOT_NRF_CLEANUP_PERIPHERAL (Nordic SoC only); supply it on
# non-Nordic MCUboot targets (e.g. STM32U5A5). This module CMakeLists is pulled
# into every image, so gate tightly on the bootloader image. See compat/*.c.
if(CONFIG_MCUBOOT AND NOT CONFIG_SOC_FAMILY_NORDIC_NRF)
	zephyr_library_named(remappr_mcuboot_compat)
	zephyr_library_sources(${CMAKE_CURRENT_LIST_DIR}/compat/nrf_crypto_keys_housekeeping_stub.c)
endif()
