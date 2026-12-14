/*
 * Remappr app loop wake: lets a device's run loop (keyboard, mouse, joystick)
 * sleep until it has work instead of waking on a fixed tick (audit 2026-11 #1).
 *
 * The loop waits on its input queue AND one wake semaphore. Anything that hands
 * the loop work outside that queue (a control request, a slider move, a flag the
 * loop polls) calls remappr_app_loop_wake(). Without CONFIG_REMAPPR_APP_LOOP the
 * wake is a no-op, so producers call it unconditionally.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_APP_LOOP_H_
#define REMAPPR_APP_LOOP_H_

#include <stdint.h>

#include <zephyr/kernel.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Idle wait with nothing pending: sleep until an event or a wake. */
#define REMAPPR_APP_LOOP_FOREVER_US UINT32_MAX

#if defined(CONFIG_REMAPPR_APP_LOOP)

/** Wake the run loop: work is waiting for it. Any context, ISRs included. */
void remappr_app_loop_wake(void);

/**
 * Sleep until @p q (may be NULL) has an entry, a remappr_app_loop_wake(), or
 * @p wait_us µs pass (REMAPPR_APP_LOOP_FOREVER_US = no timeout). The wait is
 * capped so a watched loop still feeds its watchdog in time. Consumes the wake;
 * the queue entry is left for the caller to take. Run-loop thread only.
 */
void remappr_app_loop_wait(struct k_msgq *q, uint32_t wait_us);

#else

static inline void remappr_app_loop_wake(void)
{
}

#endif /* CONFIG_REMAPPR_APP_LOOP */

/** µs from @p now_us until @p deadline_us (wrap-safe; 0 once it is due). */
static inline uint32_t remappr_app_loop_until(uint32_t now_us, uint32_t deadline_us)
{
	const int32_t d = (int32_t)(deadline_us - now_us);

	return (d > 0) ? (uint32_t)d : 0U;
}

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_APP_LOOP_H_ */
