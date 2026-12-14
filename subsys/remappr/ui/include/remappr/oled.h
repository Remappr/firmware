/*
 * Remappr OLED service (architecture plan §7, M10c) — the node-bus glue that
 * renders the DISPLAY_DATA codec (lib/ui/include/remappr/display.h) onto a node's
 * displays (display parts, <remappr/display_part.h>; no LVGL).
 *
 * The main floods a DISPLAY_DATA verb over the §7 downstream CONTROL plane; every
 * addressed node latches the per-slot text and re-renders its framebuffer. Each
 * slot is a logical line; text is laid out top-to-bottom at a fixed row pitch.
 *
 * A display is optional: a node without one (or native_sim) still latches the
 * per-slot text and draws nothing — so the path stays unit-testable
 * (remappr_oled_slot_text reads the latched state back).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_OLED_H_
#define REMAPPR_OLED_H_

#include <stddef.h>
#include <stdint.h>

#include <remappr/display.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Register the DISPLAY_DATA control sink and draw the (empty) slots on every
 * display. Requires remappr_node_bus_init() to have run.
 * Idempotent. @return 0 or a negative errno.
 */
int remappr_oled_init(void);

/**
 * Push one display slot cluster-wide: flood it as a DISPLAY_DATA verb (§7) and
 * self-apply on this node. @return 0, -EINVAL on a NULL/bad slot, or a negative
 * node_proto error from the flood.
 */
int remappr_oled_show(const struct remappr_display_data *d);

/**
 * Copy slot @p slot's latched text into @p buf (NUL-terminated, truncated to
 * @p cap). @return the stored text length, or -EINVAL on a bad slot/NULL.
 */
int remappr_oled_slot_text(uint8_t slot, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_OLED_H_ */
