# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(control_auth.c)
zephyr_library_sources(bind_window.c)
zephyr_library_link_libraries_ifdef(CONFIG_MBEDTLS mbedTLS)
