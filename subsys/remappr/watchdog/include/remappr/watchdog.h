/*
 * Remappr watchdog: a task-watchdog channel per main loop, and reboot on a
 * fatal error (CONFIG_REMAPPR_WATCHDOG). Without it every call is a no-op, so
 * loops call it unconditionally.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_WATCHDOG_H_
#define REMAPPR_WATCHDOG_H_

#ifdef __cplusplus
extern "C" {
#endif

#if defined(CONFIG_REMAPPR_WATCHDOG)
/**
 * Give the calling loop a watchdog channel. Returns the channel id, or a
 * negative errno (the loop then runs unwatched). Call once, from the loop's
 * thread, before its first pass.
 */
int remappr_watchdog_add(const char *name);

/** Feed channel @p id (a negative id is ignored). Call once per loop pass. */
void remappr_watchdog_feed(int id);
#else
static inline int remappr_watchdog_add(const char *name)
{
	(void)name;
	return -1;
}

static inline void remappr_watchdog_feed(int id)
{
	(void)id;
}
#endif

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_WATCHDOG_H_ */
