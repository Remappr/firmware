/*
 * STM32U5 MSI PLL-mode re-lock.
 *
 * A board with no HSE crystal (the Nucleo-U575ZI-Q ships without X3) runs
 * SYSCLK from MSIS with "msi-pll-mode": the MSI is auto-calibrated against the
 * 32.768 kHz LSE crystal, which makes it crystal-accurate. On the bench the
 * calibration does not engage at boot although MSIPLLEN and LSERDY both read
 * set: the U575 ran 1.2 % fast (+11 765 ppm against the host) while a locked
 * MSIS sits at -600 ppm (its range-4 PLL-mode frequency is 32768 x 122 Hz).
 * Clearing and setting MSIPLLEN with the LSE running engages it at once.
 *
 * 1.2 % halves the node bus UART's baud margin against a crystal-clocked peer
 * and skews every timer, so re-arm the calibration right after the clock
 * driver's PRE_KERNEL_1 init.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/init.h>

#include <stm32_ll_rcc.h>

static int remappr_msi_pll_relock(void)
{
	if (!LL_RCC_LSE_IsReady() || READ_BIT(RCC->CR, RCC_CR_MSIPLLEN) == 0U) {
		return 0;
	}
	LL_RCC_MSI_DisablePLLMode();
	LL_RCC_MSI_EnablePLLMode();
	return 0;
}

SYS_INIT(remappr_msi_pll_relock, PRE_KERNEL_2, 0);
