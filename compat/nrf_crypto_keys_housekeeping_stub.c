/*
 * MCUboot non-Nordic-SoC link shim.
 *
 * NCS sdk-mcuboot (v3.3.0) calls nrf_crypto_keys_housekeeping() unconditionally
 * from boot/zephyr/main.c, but its declaration — and the do-nothing fallback
 * macro — live in <nrf_cleanup.h>, which main.c includes only under
 * CONFIG_MCUBOOT_NRF_CLEANUP_PERIPHERAL (`depends on SOC_FAMILY_NORDIC_NRF`).
 * On a non-Nordic MCUboot target such as the STM32U5A5 that header is excluded,
 * so the symbol is left undefined and the bootloader fails to link.
 *
 * Provide the no-op the header would have supplied. Weak, so a real Nordic
 * implementation (KMU key revocation) still wins where one exists; this object
 * is only compiled into the bootloader image on non-Nordic SoCs anyway (see the
 * guard in the module CMakeLists.txt).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

__attribute__((weak)) void nrf_crypto_keys_housekeeping(void)
{
	/* No Nordic crypto backend / KMU to clean up on this SoC. */
}
