# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(link.c)
# radio_crypto.h pulls in <psa/crypto.h> — take the include paths from the
# mbedTLS interface lib on PSA-via-mbedTLS builds (native_sim, STM32U5).
zephyr_library_link_libraries_ifdef(CONFIG_MBEDTLS mbedTLS)
