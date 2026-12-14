# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources(bond_store.c)
zephyr_library_sources(bind_presence.c)
# control_auth.h pulls in <psa/crypto.h>; take the include path from the mbedTLS
# interface lib on PSA-via-mbedTLS builds (no-op when CONFIG_MBEDTLS is off).
zephyr_library_link_libraries_ifdef(CONFIG_MBEDTLS mbedTLS)
