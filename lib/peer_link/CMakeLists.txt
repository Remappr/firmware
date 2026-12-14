# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources(follower.c follower_tx.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_DONGLE_HUB hub_queue.c)
# radio_crypto.h pulls in <psa/crypto.h>.
zephyr_library_link_libraries_ifdef(CONFIG_MBEDTLS mbedTLS)
