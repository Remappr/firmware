// Pattern check: no GoF pattern (-) — rejected — service API header; the binding hook is a plain function pointer the image supplies.
/*
 * Remappr sliders — what a slider's position does.
 *
 * Each `remappr,slider` node is an input device (drivers/input/slider/remappr_slider.c)
 * and a SLIDER part; this service applies its 0..255 position. The meaning is
 * the config's TBL_SLIDER (slider part design §4b), resolved by the image's
 * binding hook (the keyboard hands it to its engine). A slider no TBL_SLIDER
 * entry names falls back to its devicetree `function`, if it has one.
 *
 * Caller-driven: the image's input callback hands every slider event to
 * remappr_slider_feed(), and the image calls remappr_slider_poll() from the
 * thread that owns the state a slider changes (the keyboard run loop: the
 * engine and RGB), so a slider never races that thread.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_SLIDER_H_
#define REMAPPR_SLIDER_H_

#include <zephyr/device.h>

#include <remappr/behavior.h>

#ifdef __cplusplus
extern "C" {
#endif

/** The image's binding hook: apply @p mv through the config, or return
 *  REMAPPR_SLIDER_UNBOUND (the devicetree fallback then applies). */
typedef enum remappr_slider_result (*remappr_slider_bind_fn)(const struct remappr_slider_move *mv,
							      struct remappr_slider_level *level);

#if defined(CONFIG_REMAPPR_SLIDER_SVC)

/** Slider @p dev reported ABS event @p code (REMAPPR_SLIDER_ABS_CODE: its
 *  position): kept for the next poll, the newest one wins, and the loop is
 *  woken. For the image's input callback: never blocks, any context. Only in an
 *  image with a `remappr,slider` node. */
void remappr_slider_feed(const struct device *dev, uint16_t code, int32_t value);

/** Apply every slider that moved since the last call: through @p bind (NULL =
 *  no config meaning), else its devicetree `function`. Cheap when none moved. */
void remappr_slider_poll(remappr_slider_bind_fn bind);

/** A mode-A follower's slider moved (slider cluster proposal A1): cluster
 *  slider @p slider (above this image's own) is now at @p pos. Applied through
 *  @p bind like a local move, its `from` kept here; a LEVEL applies, nothing
 *  else (the follower applies its own devicetree fallback). A slider past
 *  what this image takes is dropped. Call from the same thread as the poll. */
void remappr_slider_remote(uint8_t slider, uint8_t pos, remappr_slider_bind_fn bind);

/** How many sliders the config may name: this image's own plus the followers'
 *  it can take (CONFIG_REMAPPR_SLIDER_REMOTE_MAX). */
uint8_t remappr_slider_cluster_max(void);

/** This image's own sliders (its SLIDER parts): the bottom of the slider
 *  space, below any follower's. */
uint8_t remappr_slider_local_count(void);

#else

static inline void remappr_slider_poll(remappr_slider_bind_fn bind)
{
	(void)bind;
}

static inline void remappr_slider_remote(uint8_t slider, uint8_t pos,
					 remappr_slider_bind_fn bind)
{
	(void)slider;
	(void)pos;
	(void)bind;
}

static inline uint8_t remappr_slider_cluster_max(void)
{
	return 0U;
}

static inline uint8_t remappr_slider_local_count(void)
{
	return 0U;
}

#endif /* CONFIG_REMAPPR_SLIDER_SVC */

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_SLIDER_H_ */
