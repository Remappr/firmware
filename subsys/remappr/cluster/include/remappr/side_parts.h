/*
 * Side-gated parts (docs/plans/universal-device-model.md §2.2, §5.2 D7 part 4).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_SIDE_PARTS_H_
#define REMAPPR_SIDE_PARTS_H_

#include <stdbool.h>
#include <stdint.h>

/** Start the side-gated parts of @p side (REMAPPR_SIDE_*): the first known
 *  side of the boot wins, every later call is ignored. REMAPPR_SIDE_NONE logs
 *  once that the parts wait for a side. */
void remappr_side_parts_apply(uint8_t side);

/** True when @p dev is a part gated to the side this half does not run. Before
 *  a side is known every part is present (and a gated one not ready). */
bool remappr_side_parts_absent(const void *dev);

#endif /* REMAPPR_SIDE_PARTS_H_ */
