/*
 * Remappr app loop wake (see subsys/remappr/app_loop/include/remappr/app_loop.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <remappr/app_loop.h>

/* Binary: one pending wake covers any number of producers, and the loop
 * services every source on each pass anyway. */
static K_SEM_DEFINE(wake_sem, 0, 1);

#if defined(CONFIG_REMAPPR_WATCHDOG)
/* A watched loop must pass at least this often (half the stall that resets). */
#define WAIT_CAP_US ((uint32_t)CONFIG_REMAPPR_WATCHDOG_TIMEOUT_MS * 500U)
#else
#define WAIT_CAP_US REMAPPR_APP_LOOP_FOREVER_US
#endif

void remappr_app_loop_wake(void)
{
	k_sem_give(&wake_sem);
}

static k_timeout_t wait_timeout(uint32_t wait_us)
{
	const uint32_t us = MIN(wait_us, WAIT_CAP_US);

	return (us == REMAPPR_APP_LOOP_FOREVER_US) ? K_FOREVER : K_USEC(us);
}

void remappr_app_loop_wait(struct k_msgq *q, uint32_t wait_us)
{
	struct k_poll_event ev[2];
	int n = 0;

	k_poll_event_init(&ev[n++], K_POLL_TYPE_SEM_AVAILABLE,
			  K_POLL_MODE_NOTIFY_ONLY, &wake_sem);
	if (q != NULL) {
		k_poll_event_init(&ev[n++], K_POLL_TYPE_MSGQ_DATA_AVAILABLE,
				  K_POLL_MODE_NOTIFY_ONLY, q);
	}
	/* A timeout is not an error: the caller's deadline came. */
	(void)k_poll(ev, n, wait_timeout(wait_us));
	(void)k_sem_take(&wake_sem, K_NO_WAIT);
}
