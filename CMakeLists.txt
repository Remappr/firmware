# Remappr Firmware — module-level build glue.
# Pulled in for every app via zephyr/module.yml. Subsystem/driver/lib sources
# are added here as they appear (M2+); apps live under app/<target>/.
# Public headers (remappr/*.h) available to apps and subsystems.
zephyr_include_directories_ifdef(CONFIG_REMAPPR include)

add_subdirectory_ifdef(CONFIG_REMAPPR lib)
add_subdirectory_ifdef(CONFIG_REMAPPR subsys)
