# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(crypto_core.c)
zephyr_library_link_libraries_ifdef(CONFIG_MBEDTLS mbedTLS)
