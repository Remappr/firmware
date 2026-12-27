# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources(usbd.c)
if(CONFIG_REMAPPR_HID OR CONFIG_REMAPPR_HID_AUX)
	zephyr_library_sources(hid.c)
endif()
zephyr_library_sources_ifdef(CONFIG_REMAPPR_HID_MOUSE mouse.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_HID_GAMEPAD gamepad.c)

# The pid.codes development VID is for development only, never for hardware
# that ships (docs: usb-ids plan §3 step 3; Zephyr warns the same way for its
# 0x2FE3 test VID). Warning only: hosts find a Remappr device without it.
if(CONFIG_REMAPPR_USBD_VID EQUAL 0x1209)
  message(WARNING "CONFIG_REMAPPR_USBD_VID is the development VID 0x1209 "
                  "(PID ${CONFIG_REMAPPR_USBD_PID}). Hardware that ships needs USB "
                  "IDs its maker owns: set CONFIG_REMAPPR_USBD_VID/PID for the board.")
endif()
