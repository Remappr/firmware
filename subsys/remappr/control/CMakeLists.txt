# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources(control.c control_contributor.c)
# Guarded writes + protected data (behavior-editing plan v3 §5).
zephyr_library_sources_ifdef(CONFIG_REMAPPR_CONTROL_PRESERVE control_preserve.c config_preserve.c)
zephyr_linker_sources(SECTIONS control_contributor_sections.ld)
# JOYSTICK namespace: only where the joystick model wires it.
zephyr_library_sources_ifdef(CONFIG_REMAPPR_CONTROL_NS_JOYSTICK control_joystick.c)
# SENSOR namespace: replies come from lib/parts/settings (sensor-settings plan §3).
zephyr_library_sources_ifdef(CONFIG_REMAPPR_PART_SETTINGS control_sensor.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_HOST_VALUES control_host.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_CONTROL_NS_CLUSTER control_cluster.c)
# Under CONFIG_REMAPPR_CONTROL_AUTH, control.c includes control_auth.h which
# pulls in <psa/crypto.h>; take the include path from the mbedTLS interface lib
# (no-op when CONFIG_MBEDTLS is off, so non-auth builds are unaffected).
zephyr_library_link_libraries_ifdef(CONFIG_MBEDTLS mbedTLS)
