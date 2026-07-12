// pattern-check: skip -- plain C API header, one function declaration, no class/interface design surface
/*
 * Remappr keyboard-matrix driver — runtime controls (§20).
 *
 * Extra knobs on the `remappr,kbd-matrix` input driver beyond the standard
 * Zephyr input API. Today: runtime debounce, so an app-pushed config blob can
 * tune the scan-level debounce without a reflash (the devicetree values are
 * only the boot defaults).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_KBD_MATRIX_H_
#define REMAPPR_KBD_MATRIX_H_

#include <stdint.h>

#include <zephyr/device.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Retune the matrix scan debounce at runtime.
 *
 * Values are rounded up to whole poll periods (minimum one tick) exactly like
 * the devicetree `debounce-press-ms` / `debounce-release-ms` boot defaults.
 * A zero keeps that side unchanged, so a config can tune one direction only.
 *
 * Safe to call while the scan is running: the tick counts are single-byte
 * state consumed once per poll, and an in-flight per-key debounce counter is
 * at worst compared against the new threshold one poll early/late.
 *
 * @param dev        A `remappr,kbd-matrix` device.
 * @param press_ms   New press debounce in ms, 0 = keep current.
 * @param release_ms New release debounce in ms, 0 = keep current.
 *
 * @retval 0        on success
 * @retval -ENODEV  when @p dev is not ready
 */
int remappr_kbd_matrix_set_debounce(const struct device *dev,
				    uint16_t press_ms, uint16_t release_ms);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_KBD_MATRIX_H_ */
