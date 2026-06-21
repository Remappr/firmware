# SPDX-License-Identifier: Apache-2.0

zephyr_library()
# §13 backends. LOCAL (single-chip tier): the link core runs on this SoC over
# in-process ESB. SPI (split tier): a thin shim drives the radio coprocessor —
# the core, crypto and bonds live there (§14), so neither builds here.
zephyr_library_sources_ifdef(CONFIG_REMAPPR_RADIO_LOCAL radio_link.c)
# PHY-HAL backends (radio_phy.h). ESB is the reference; new radios add a
# source line here gated on their own CONFIG_REMAPPR_RADIO_PHY_<chip>.
zephyr_library_sources_ifdef(CONFIG_REMAPPR_RADIO_PHY_ESB phy_esb_dev.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_RADIO_PHY_MOCK phy_mock.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_RADIO_SPI radio_link_spi.c)
# radio_crypto.h pulls in <psa/crypto.h> — take the include paths from the
# mbedTLS interface lib on PSA-via-mbedTLS builds (LOCAL tier only).
zephyr_library_link_libraries_ifdef(CONFIG_MBEDTLS mbedTLS)
