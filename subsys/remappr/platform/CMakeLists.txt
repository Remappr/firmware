# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources_ifdef(CONFIG_REMAPPR_STM32_MSI_PLL_RELOCK stm32_msi_pll.c)
