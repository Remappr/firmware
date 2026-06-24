# SPDX-License-Identifier: Apache-2.0
if(CONFIG_REMAPPR_KBD_MATRIX)
	zephyr_library()
	zephyr_library_sources(remappr_kbd_matrix.c)
endif()
