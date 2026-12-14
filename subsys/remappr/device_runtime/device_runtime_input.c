// Pattern check: no GoF pattern (-) — rejected — one small helper for the never-blocking queue put and lost-release debt the three input callbacks each hand-rolled
/*
 * Remappr device runtime — the input callback's side of an image's input
 * queue (see remappr/device_runtime.h): a put that never blocks the reporting
 * driver, and the debt of releases a full queue could not take.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include <remappr/app_loop.h>
#include <remappr/device_runtime.h>

LOG_MODULE_DECLARE(remappr_devrt, CONFIG_REMAPPR_DEVICE_RUNTIME_LOG_LEVEL);

bool remappr_device_runtime_input_put(struct remappr_device_runtime_input *in, const void *evt,
				      int held, bool pressed)
{
	const bool tracked = (held >= 0 && in->lost != NULL);

	if (k_msgq_put(in->msgq, evt, K_NO_WAIT) == 0) {
		if (tracked && pressed) {
			/* The input is down again: the release it owed is moot. */
			atomic_clear_bit(in->lost, held);
		}
		return true;
	}
	if (tracked && !pressed) {
		/* A dropped release is an input stuck down on the host: owe it. */
		atomic_set_bit(in->lost, held);
		remappr_app_loop_wake();
		return false;
	}

	/* The driver can report several events per ms, so one log per drop
	 * would flood the log during a short stall: log at 1, 2, 4, 8, ... */
	const atomic_val_t n = atomic_inc(&in->drops) + 1;

	if ((n & (n - 1)) == 0) {
		LOG_WRN("Input queue full: %ld event(s) dropped so far", (long)n);
	}
	return false;
}

int remappr_device_runtime_input_take_lost(struct remappr_device_runtime_input *in,
					   uint16_t count)
{
	if (in->lost == NULL) {
		return -1;
	}
	for (uint16_t i = 0; i < count; i++) {
		if ((i % ATOMIC_BITS) == 0U && atomic_get(&in->lost[i / ATOMIC_BITS]) == 0) {
			i += ATOMIC_BITS - 1U; /* nothing owed in this word (the usual) */
			continue;
		}
		if (atomic_test_and_clear_bit(in->lost, i)) {
			return (int)i;
		}
	}
	return -1;
}
