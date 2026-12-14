# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

target_sources(app PRIVATE main.c spi_host.c)

# SPIS transport backend (Strategy — exactly one concrete backend is linked,
# picked by Kconfig). Default: the portable Zephyr spi_transceive slave loop,
# which runs on any SPI-slave MCU. Opt-in: the nRF always-armed nrfx_spis driver
# (REMAPPR_COPROC_SPIS_ALWAYS_ARMED). See spi_host_backend.h.
if(CONFIG_REMAPPR_COPROC_SPIS_ALWAYS_ARMED)
  target_sources(app PRIVATE spi_host_nrfx_spis.c)
else()
  target_sources(app PRIVATE spi_host_zephyr.c)
endif()
