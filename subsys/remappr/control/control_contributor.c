// Pattern check: Observer (Tier 1) — applied — walks the link-time contributor list (subsys/remappr/control/include/remappr/control_contributor.h)
/*
 * Remappr control contributors: the walk over every registered contributor.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/control_contributor.h>

void remappr_control_contributors_wire(struct remappr_control *c)
{
	STRUCT_SECTION_FOREACH(remappr_control_contributor, k) {
		k->wire(c);
	}
}
