cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(remappr_radio_coprocessor)

target_sources(app PRIVATE src/main.c src/spi_host.c)

# SPIS transport backend (Strategy — exactly one concrete backend is linked,
# picked by Kconfig). Default: the portable Zephyr spi_transceive slave loop,
# which runs on any SPI-slave MCU. Opt-in: the nRF always-armed nrfx_spis driver
# (REMAPPR_COPROC_SPIS_ALWAYS_ARMED). See src/spi_host_backend.h.
if(CONFIG_REMAPPR_COPROC_SPIS_ALWAYS_ARMED)
  target_sources(app PRIVATE src/spi_host_nrfx_spis.c)
else()
  target_sources(app PRIVATE src/spi_host_zephyr.c)
endif()
