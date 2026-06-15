# Remappr Zephyr services (node_bus, control, radio_link, hid, update, power, diag)

add_subdirectory_ifdef(CONFIG_REMAPPR_NODE_BUS remappr/node_bus)
add_subdirectory_ifdef(CONFIG_REMAPPR_USBD remappr/hid)
add_subdirectory_ifdef(CONFIG_REMAPPR_CONFIG_STORE_FLASH remappr/config_store)
add_subdirectory_ifdef(CONFIG_REMAPPR_CONTROL remappr/control)
add_subdirectory_ifdef(CONFIG_REMAPPR_BLE remappr/ble)
add_subdirectory_ifdef(CONFIG_REMAPPR_RADIO_LINK_SVC remappr/radio_link)
add_subdirectory_ifdef(CONFIG_REMAPPR_RGB_LED remappr/rgb_led)
