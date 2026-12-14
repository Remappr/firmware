/*
 * Which behaviors this image has, and which the active keymap uses: the body of
 * the KEYBOARD GET_BEHAVIORS verb (docs/protocols/universal-request-response-protocol.md).
 *
 * A page is   u8 total | u8 start | u8 count | u16 inert_cells (LE)
 * then count  u8 id | u8 flags | u8 missing | u8 name_len | name_len bytes
 * for each behavior the image builds and each one the keymap uses but the image
 * lacks, in ID order. `missing` is the REMAPPR_BEHAVIOR_OUT_* outputs the
 * behavior needs that the image does not count (CONFIG_REMAPPR_BEHAVIOR_OUTPUT_*).
 * Names are empty for a behavior the image lacks, and for every behavior when
 * CONFIG_REMAPPR_BEHAVIOR_NAMES is off.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_BEHAVIOR_INFO_H_
#define REMAPPR_BEHAVIOR_INFO_H_

#include <stddef.h>
#include <stdint.h>

#include <remappr/behavior_table.h>

#ifdef __cplusplus
extern "C" {
#endif

#define REMAPPR_BEHAVIOR_LIST_HDR_LEN   5U
#define REMAPPR_BEHAVIOR_LIST_ENTRY_LEN 4U /* before the name */

/* Entry flags. */
#define REMAPPR_BEHAVIOR_LIST_BUILT   (1U << 0) /* the image has it          */
#define REMAPPR_BEHAVIOR_LIST_USED    (1U << 1) /* the active keymap uses it */
#define REMAPPR_BEHAVIOR_LIST_MISSING (1U << 2) /* an output it needs is off */

/** What the active keymap binds. */
struct remappr_behavior_usage {
	uint8_t  used[16];    /* bit per behavior ID 0..127 in a cell or sub-behavior */
	uint16_t inert_cells; /* keys bound to a behavior the image lacks (saturates) */
};

/** Fill @p u from @p km (NULL: nothing used). */
void remappr_behavior_usage_scan(const struct remappr_keymap *km,
				 struct remappr_behavior_usage *u);

/**
 * Encode the page of entries from entry @p start into @p buf.
 * @return its length, or -1 when @p cap holds the header but not one entry that
 * is due (or not even the header).
 */
int remappr_behavior_list(const struct remappr_behavior_usage *u, uint8_t start,
			  uint8_t *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_BEHAVIOR_INFO_H_ */
