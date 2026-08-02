# Remappr Zephyr services (node_bus, control, radio_link, hid, update, power, diag)

add_subdirectory_ifdef(CONFIG_REMAPPR_CAPABILITIES_DT remappr/capabilities)
add_subdirectory_ifdef(CONFIG_REMAPPR_MODULE_MGR remappr/module_mgr)
add_subdirectory_ifdef(CONFIG_REMAPPR_ROLE_MGR_SVC remappr/role_mgr)
add_subdirectory_ifdef(CONFIG_REMAPPR_PERSONALITY_ADAPTER remappr/personality)
add_subdirectory_ifdef(CONFIG_REMAPPR_BOOT_SEQUENCE remappr/boot)
add_subdirectory_ifdef(CONFIG_REMAPPR_SAFE_MODE_SVC remappr/safe_mode)
add_subdirectory_ifdef(CONFIG_REMAPPR_DIAGNOSTICS_SVC remappr/diagnostics)
add_subdirectory_ifdef(CONFIG_REMAPPR_NODE_BUS remappr/node_bus)
add_subdirectory_ifdef(CONFIG_REMAPPR_USBD remappr/hid)
add_subdirectory_ifdef(CONFIG_REMAPPR_HID_STATE remappr/hid_state)
add_subdirectory_ifdef(CONFIG_REMAPPR_CONFIG_STORE_FLASH remappr/config_store)
add_subdirectory_ifdef(CONFIG_REMAPPR_CONTROL remappr/control)
add_subdirectory_ifdef(CONFIG_REMAPPR_CONTROL_AUTH_SVC remappr/control_auth)
add_subdirectory_ifdef(CONFIG_REMAPPR_CONTROL_USB remappr/control_usb)
add_subdirectory_ifdef(CONFIG_REMAPPR_BLE remappr/ble)
add_subdirectory_ifdef(CONFIG_REMAPPR_RADIO_LINK_SVC remappr/radio_link)
add_subdirectory_ifdef(CONFIG_REMAPPR_HOST_LINK remappr/host_link)
# Wireless MCU-family partition (PHY backends + family switch). Built on the
# node, coprocessor AND dongle — see subsys/remappr/wireless/Kconfig.
add_subdirectory_ifdef(CONFIG_REMAPPR_WIRELESS remappr/wireless)
# UI services, grouped under remappr/ui (paths only — §29 regroup; Kconfig
# symbols + flat include/remappr/*.h headers unchanged).
add_subdirectory_ifdef(CONFIG_REMAPPR_RGB_LED remappr/ui/rgb_led)
add_subdirectory_ifdef(CONFIG_REMAPPR_HAPTIC_SVC remappr/ui/haptic)
add_subdirectory_ifdef(CONFIG_REMAPPR_UI_INPUT_SVC remappr/ui/input)
add_subdirectory_ifdef(CONFIG_REMAPPR_OLED remappr/ui/oled)
add_subdirectory_ifdef(CONFIG_REMAPPR_OTA_SVC remappr/ota)
