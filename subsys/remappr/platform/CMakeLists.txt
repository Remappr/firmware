# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources_ifdef(CONFIG_REMAPPR_STM32_MSI_PLL_RELOCK stm32_msi_pll.c)
