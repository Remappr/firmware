// Pattern check: Observer (Tier 1) — applied — control contributors register themselves in a link-time list; whoever owns a control core asks all of them to wire it instead of naming them
/*
 * Remappr control contributors (universal device model §4.2): a service that
 * serves verbs of the control protocol registers here, and whoever owns a
 * control core (the device-config service, the keyboard) asks every
 * contributor to wire its handlers into it. A new service, or a service on a
 * new kind of device, then needs no edit where the core is set up, and a
 * service that is not built contributes nothing.
 *
 *     static void my_wire(struct remappr_control *c)
 *     {
 *             remappr_control_set_my_ops(c, &my_ops, NULL);
 *     }
 *     REMAPPR_CONTROL_CONTRIBUTOR_DEFINE(my_service, my_wire);
 *
 * Contributors are called in no promised order, on the thread that sets the
 * core up, after remappr_control_init(). Each wires only its own verbs.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CONTROL_CONTRIBUTOR_H_
#define REMAPPR_CONTROL_CONTRIBUTOR_H_

#include <zephyr/sys/iterable_sections.h>

#include <remappr/control.h>

#ifdef __cplusplus
extern "C" {
#endif

/** One service that serves control verbs. */
struct remappr_control_contributor {
	/** Wire the service's handlers into @p c. */
	void (*wire)(struct remappr_control *c);
};

#define REMAPPR_CONTROL_CONTRIBUTOR_DEFINE(_name, _wire)                                           \
	static const STRUCT_SECTION_ITERABLE(remappr_control_contributor, _name) = {               \
		.wire = (_wire),                                                                   \
	}

/** Have every contributor wire its handlers into @p c (initialized). */
void remappr_control_contributors_wire(struct remappr_control *c);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CONTROL_CONTRIBUTOR_H_ */
