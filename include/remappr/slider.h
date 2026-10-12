/*
 * Remappr sliders — analog inputs declared in devicetree.
 *
 * A device's sliders are `remappr,slider` nodes (dts/bindings/remappr,slider.yaml):
 * the ADC channel and the FUNCTION the slider controls. No image hardcodes an
 * ADC channel or what it drives. Each slider is normalized to 0..255 by the pure
 * remappr_ui_slider_update() (lib/ui/input) and applied to its function.
 *
 * Caller-driven: the image calls remappr_slider_poll() from the thread that owns
 * the state the functions change (the keyboard run loop, for RGB brightness),
 * so a slider never races that thread. Each slider is read at its own poll-ms.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_SLIDER_H_
#define REMAPPR_SLIDER_H_

#ifdef __cplusplus
extern "C" {
#endif

#if defined(CONFIG_REMAPPR_SLIDER_SVC)

/** Read every slider whose poll-ms has elapsed and apply any change past its
 *  deadband to its function. Cheap when nothing is due. */
void remappr_slider_poll(void);

#else

static inline void remappr_slider_poll(void)
{
}

#endif /* CONFIG_REMAPPR_SLIDER_SVC */

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_SLIDER_H_ */
