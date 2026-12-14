# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
# Own include dir: the matrix also builds without CONFIG_REMAPPR (e.g. MCUboot),
# where the module-wide include path is not set.
zephyr_library_include_directories(include)
zephyr_library_sources(remappr_kbd_matrix.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_KBD_MATRIX_ADAPTER remappr_kbd_matrix_adapter.c)
