# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources(kdf.c pairing.c session.c)
zephyr_library_link_libraries_ifdef(CONFIG_MBEDTLS mbedTLS)
