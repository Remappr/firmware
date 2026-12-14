# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
# The hub is split across TUs for navigability; cross-TU helpers are the hub_*
# declarations in hub_internal.h.
zephyr_library_sources(hub.c hub_pairing.c hub_relay.c report_fifo.c)
# radio_crypto.h pulls in <psa/crypto.h> — take the include paths from the
# mbedTLS interface lib on PSA-via-mbedTLS builds (native_sim, STM32U5).
zephyr_library_link_libraries_ifdef(CONFIG_MBEDTLS mbedTLS)
