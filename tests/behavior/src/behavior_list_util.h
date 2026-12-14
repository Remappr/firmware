/*
 * Reading a GET_BEHAVIORS page (remappr/behavior_info.h) in the tests.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef BEHAVIOR_LIST_UTIL_H_
#define BEHAVIOR_LIST_UTIL_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <remappr/behavior_info.h>

static inline bool bl_used(const struct remappr_behavior_usage *u, uint8_t id)
{
	return (u->used[id / 8U] & (1U << (id % 8U))) != 0U;
}

/* The entry for @p id in a page, or NULL. */
static inline const uint8_t *bl_find(const uint8_t *page, size_t len, uint8_t id)
{
	for (size_t at = REMAPPR_BEHAVIOR_LIST_HDR_LEN; at + REMAPPR_BEHAVIOR_LIST_ENTRY_LEN <= len;
	     at += REMAPPR_BEHAVIOR_LIST_ENTRY_LEN + page[at + 3U]) {
		if (page[at] == id) {
			return &page[at];
		}
	}
	return NULL;
}

/* How many entries a page holds, walked by their lengths; -1 when an ID is not
 * above the one before or the lengths do not end at @p len. */
static inline int bl_walk(const uint8_t *page, size_t len)
{
	size_t at = REMAPPR_BEHAVIOR_LIST_HDR_LEN;
	int count = 0;
	int last = -1;

	while (at + REMAPPR_BEHAVIOR_LIST_ENTRY_LEN <= len) {
		if ((int)page[at] <= last) {
			return -1;
		}
		last = page[at];
		at += REMAPPR_BEHAVIOR_LIST_ENTRY_LEN + page[at + 3U];
		count++;
	}
	return (at == len) ? count : -1;
}

#endif /* BEHAVIOR_LIST_UTIL_H_ */
