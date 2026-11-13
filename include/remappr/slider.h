// Pattern check: no GoF pattern (-) — rejected — service API header; the binding hook is a plain function pointer the image supplies.
/*
 * Remappr sliders — what a slider's position does.
 *
 * Each `remappr,slider` node is an input device (drivers/input/remappr_slider.c)
 * and a SLIDER part; this service applies its 0..255 position. The meaning is
 * the config's TBL_SLIDER (slider part design §4b), resolved by the image's
 * binding hook (the keyboard hands it to its engine). A slider no TBL_SLIDER
 * entry names falls back to its devicetree `function`, if it has one.
 *
 * Caller-driven: the image calls remappr_slider_poll() from the thread that owns
 * the state a slider changes (the keyboard run loop: the engine and RGB), so a
 * slider never races that thread.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_SLIDER_H_
#define REMAPPR_SLIDER_H_

#include <remappr/behavior.h>

#ifdef __cplusplus
extern "C" {
#endif

/** The image's binding hook: apply @p mv through the config, or return
 *  REMAPPR_SLIDER_UNBOUND (the devicetree fallback then applies). */
typedef enum remappr_slider_result (*remappr_slider_bind_fn)(const struct remappr_slider_move *mv,
							      struct remappr_slider_level *level);

#if defined(CONFIG_REMAPPR_SLIDER_SVC)

/** Apply every slider that moved since the last call: through @p bind (NULL =
 *  no config meaning), else its devicetree `function`. Cheap when none moved. */
void remappr_slider_poll(remappr_slider_bind_fn bind);

#else

static inline void remappr_slider_poll(remappr_slider_bind_fn bind)
{
	(void)bind;
}

#endif /* CONFIG_REMAPPR_SLIDER_SVC */

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_SLIDER_H_ */
