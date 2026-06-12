# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(radio_link.c)
# §13 backends: in-process ESB (single-chip tier). The SPI coprocessor
# backend lands with M7.5.
zephyr_library_sources_ifdef(CONFIG_ESB backend_local.c)
# radio_crypto.h pulls in <psa/crypto.h> — take the include paths from the
# mbedTLS interface lib on PSA-via-mbedTLS builds.
zephyr_library_link_libraries_ifdef(CONFIG_MBEDTLS mbedTLS)
