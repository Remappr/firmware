// Pattern check: Adapter (Tier 1) — extended — registers any Zephyr display driver under the part registry, as drivers/input/qdec/remappr_qdec_adapter.c does for gpio-qdec.
/*
 * Remappr display parts (display part design §2).
 *
 * Every panel is one DISPLAY part: a `remappr,display` node (its `display`
 * phandle names any Zephyr display driver) or, on a board without one, the
 * chosen `zephyr,display`. The part owns the panel: its frame buffer (a
 * canvas, <remappr/canvas.h>), brightness, inversion and rotation (part
 * settings 0x70-0x72) and its "In sleep" dimming. What it shows is the
 * consumer's: draw between remappr_display_begin() and remappr_display_end().
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_DISPLAY_PART_H_
#define REMAPPR_DISPLAY_PART_H_

#include <stdint.h>

#include <zephyr/device.h>

#include <remappr/canvas.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Panels on this device. */
uint8_t remappr_display_count(void);

/** Display @p d's panel device, or NULL. */
const struct device *remappr_display_dev(uint8_t d);

/** Display @p d's panel size in pixels, before rotation. @return 0 or -ENOENT. */
int remappr_display_panel_size(uint8_t d, uint16_t *w, uint16_t *h);

/** The display whose panel is @p dev, or -ENOENT. */
int remappr_display_of(const struct device *dev);

/**
 * Start drawing on display @p d: holds it and returns its canvas, sized as
 * the content sees the panel (after rotation). Every begin is closed by
 * remappr_display_end(). @return NULL when there is no such display or its
 * panel is not ready.
 */
struct remappr_canvas *remappr_display_begin(uint8_t d);

/** Push the canvas drawn since begin to the panel (skipped when it is what
 *  the panel already shows) and release it. @return 0 or the panel driver's
 *  error. */
int remappr_display_end(uint8_t d);

/**
 * Called (from the thread that changed it) when a display's canvas was reset
 * (its rotation changed): draw it again. One listener; NULL removes it.
 */
void remappr_display_set_redraw(void (*fn)(uint8_t d));

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_DISPLAY_PART_H_ */
