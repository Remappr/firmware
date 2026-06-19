/*
 * Remappr shared UI/sensor input service (architecture plan §12/§29, Phase E) —
 * the Zephyr glue over the pure lib/ui/input normalizer (include/remappr/
 * ui_input.h).
 *
 * It owns the one piece every personality previously hand-rolled: a single
 * INPUT_CALLBACK_DEFINE wrapper that copies each Zephyr input_event into a
 * neutral struct remappr_ui_raw and enqueues it, plus a drain API the app's
 * engine-owning thread pumps. The callback ONLY enqueues (it runs in the input
 * subsystem context); all normalization (encoder detents, pointer routing, key
 * lookup) happens on the app thread via the pure helpers, so the behavior
 * engine's single-thread contract is preserved.
 *
 * An optional ADC slider poll (compiled only when a `zephyr,user` io-channel
 * exists and CONFIG_REMAPPR_UI_INPUT_SVC_ADC is set) samples a wiper through
 * remappr_ui_slider_update() and hands the published 0..255 value to a sink —
 * the bench fader path, lifted out of app/keyboard_node. It is CALLER-DRIVEN
 * (remappr_ui_input_adc_poll from the app's engine thread, not a work item), so
 * the read and the sink stay on the same thread that owns the RGB/engine state
 * — exactly as the legacy inline fader did, with no cross-thread races.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_UI_INPUT_SVC_H_
#define REMAPPR_UI_INPUT_SVC_H_

#include <zephyr/kernel.h>

#include <remappr/ui_input.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialize the shared input ingress. Idempotent. The INPUT_CALLBACK is
 * registered automatically at boot, so this only purges any samples queued
 * before the app was ready and marks the service live. @return 0.
 */
int remappr_ui_input_svc_init(void);

/**
 * Drain one normalized raw sample from the shared ingress queue. Call this from
 * the app's engine-owning thread, then route the sample with the pure helpers
 * (remappr_ui_encoder_feed/expand for REL on an encoder, remappr_ui_pointer_*
 * for a pointer, remappr_ui_code_lookup for a key).
 *
 * @param out     receives the dequeued sample
 * @param timeout how long to wait for a sample (e.g. K_FOREVER, K_NO_WAIT)
 * @return 0 on success, -EINVAL if @p out is NULL, or -EAGAIN on timeout
 */
int remappr_ui_input_get(struct remappr_ui_raw *out, k_timeout_t timeout);

/**
 * Sink for published slider values. Invoked synchronously from
 * remappr_ui_input_adc_poll() (i.e. on the caller's thread) with a 0..255
 * brightness whenever a sample clears the deadband.
 *
 * @param value the published 0..255 value
 * @param user  the opaque pointer passed to remappr_ui_input_adc_poll()
 */
typedef void (*remappr_ui_slider_sink_t)(uint8_t value, void *user);

/**
 * Bind + calibrate the board's `zephyr,user` ADC slider channel and reset the
 * normalizer state. Idempotent. Call once before remappr_ui_input_adc_poll().
 *
 * @return 0 on success, -ENODEV if the ADC channel is not ready, -ENOTSUP when
 *         the board has no `zephyr,user` io-channel / the ADC poll is not
 *         compiled in, or a negative errno from channel setup
 */
int remappr_ui_input_adc_init(void);

/**
 * Read one ADC slider sample, map it to 0..255 via the pure normalizer
 * (deadband CONFIG_REMAPPR_UI_INPUT_SVC_ADC_DEADBAND), and call @p sink with the
 * value when it clears the deadband. CALLER-DRIVEN: invoke this from the app's
 * engine-owning thread at the desired cadence (e.g. ~20 Hz), so the sink runs
 * on that same thread — no work item, no cross-thread RGB/engine races.
 *
 * @param sink callback for a published value (required)
 * @param user opaque pointer forwarded to @p sink
 * @return 1 if a value was published (sink called), 0 if suppressed by the
 *         deadband, -EINVAL on a NULL @p sink, -ENODEV if not initialized,
 *         -EIO on a read failure, or -ENOTSUP when not compiled in
 */
int remappr_ui_input_adc_poll(remappr_ui_slider_sink_t sink, void *user);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_UI_INPUT_SVC_H_ */
