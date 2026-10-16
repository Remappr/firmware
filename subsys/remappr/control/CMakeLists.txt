# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(control.c control_joystick.c)
# SENSOR namespace: replies come from lib/sensors/settings (sensor-settings plan §3).
zephyr_library_sources_ifdef(CONFIG_REMAPPR_SENSOR_SETTINGS control_sensor.c)
# Under CONFIG_REMAPPR_CONTROL_AUTH, control.c includes control_auth.h which
# pulls in <psa/crypto.h>; take the include path from the mbedTLS interface lib
# (no-op when CONFIG_MBEDTLS is off, so non-auth builds are unaffected).
zephyr_library_link_libraries_ifdef(CONFIG_MBEDTLS mbedTLS)
