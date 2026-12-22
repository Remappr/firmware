# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

# The node runtime's one main(), then the function the preset picks.
target_sources(app PRIVATE main.c)
target_include_directories(app PRIVATE .)
# Only with a HID path (the native_sim boot-log build has nothing to bring up).
target_sources_ifdef(CONFIG_REMAPPR_BOOT_SEQUENCE app PRIVATE node_bringup.c)

add_subdirectory_ifdef(CONFIG_REMAPPR_NODE_KEYBOARD keyboard)
add_subdirectory_ifdef(CONFIG_REMAPPR_NODE_ENGINE engine)
add_subdirectory_ifdef(CONFIG_REMAPPR_NODE_MOUSE mouse)
add_subdirectory_ifdef(CONFIG_REMAPPR_NODE_JOYSTICK joystick)
