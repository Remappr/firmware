# SPDX-License-Identifier: Apache-2.0
if(CONFIG_REMAPPR_KBD_MATRIX OR CONFIG_REMAPPR_PAW3395_INPUT)
	zephyr_library()
	zephyr_library_sources_ifdef(CONFIG_REMAPPR_KBD_MATRIX remappr_kbd_matrix.c)
	zephyr_library_sources_ifdef(CONFIG_REMAPPR_PAW3395_INPUT remappr_paw3395.c)
	zephyr_library_sources_ifdef(CONFIG_REMAPPR_PAW3395_SHELL remappr_paw3395_shell.c)
endif()
