# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
# The link state machine is split across TUs for navigability; cross-TU helpers
# are the rl_* declarations in link_internal.h.
zephyr_library_sources(link.c link_tdma.c link_rx.c link_tx.c link_scan.c)
# radio_crypto.h pulls in <psa/crypto.h> — take the include paths from the
# mbedTLS interface lib on PSA-via-mbedTLS builds (native_sim, STM32U5).
zephyr_library_link_libraries_ifdef(CONFIG_MBEDTLS mbedTLS)
