/*
 * Remappr OLED service (architecture plan §7, M10c) — the node-bus glue that
 * renders the DISPLAY_DATA codec (include/remappr/display.h) onto a node's small
 * OLED via the Zephyr character framebuffer (CFB, no LVGL).
 *
 * The main floods a DISPLAY_DATA verb over the §7 downstream CONTROL plane; every
 * addressed node latches the per-slot text and re-renders its framebuffer. Each
 * slot is a logical line; text is laid out top-to-bottom at a fixed row pitch.
 *
 * The chosen `zephyr,display` is optional: a node without one (or native_sim)
 * still latches the per-slot text, only the CFB render is skipped — so the path
 * stays unit-testable (remappr_oled_slot_text reads the latched state back).
 *
 * SPDX-License-Identifier: Apache-2.0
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
 * Register the DISPLAY_DATA control sink, bind the chosen display (if any),
 * init CFB and clear the screen. Requires remappr_node_bus_init() to have run.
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

/**
 * How bright the display may be, 0..100 % (the device power level through the
 * display part's "In sleep" setting; default 100). 0 blanks the panel; below
 * 100 its contrast drops to that share of CONFIG_REMAPPR_OLED_CONTRAST. Applied
 * on the system work queue, so any thread may call it.
 */
void remappr_oled_set_output_pct(uint8_t pct);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_OLED_H_ */
