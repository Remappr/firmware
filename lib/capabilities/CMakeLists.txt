# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources(capabilities.c)
# Caps-aware blob validation only when the config_blob codec is present.
zephyr_library_sources_ifdef(CONFIG_REMAPPR_CONFIG_BLOB caps_blob_validate.c)
