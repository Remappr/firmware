/*
 * Remappr shared UI/sensor input service (architecture plan §12/§29, Phase E) —
 * the Zephyr glue over the pure lib/ui/input normalizer (<remappr/ui_input.h>).
 *
 * It owns the one piece every personality previously hand-rolled: a single
 * INPUT_CALLBACK_DEFINE wrapper that copies each Zephyr input_event into a
 * neutral struct remappr_ui_raw and enqueues it, plus a drain API the app's
 * engine-owning thread pumps. The callback ONLY enqueues (it runs in the input
 * subsystem context); all normalization (encoder detents, pointer routing, key
 * lookup) happens on the app thread via the pure helpers, so the behavior
 * engine's single-thread contract is preserved.
 *
 * Analog sliders are a separate, devicetree-driven service (remappr/slider.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_UI_INPUT_SVC_H_ */
