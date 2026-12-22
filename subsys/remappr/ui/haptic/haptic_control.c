// Pattern check: Observer (Tier 1) — applied — the haptic service registers itself as a control contributor (subsys/remappr/control/include/remappr/control_contributor.h)
/*
 * Remappr haptic service — HAPTIC_PULSE (§18), on any image with the service.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/sys/util.h>

#include <remappr/control_contributor.h>
#include <remappr/haptic_svc.h>

/* Fire the decoded trigger cluster-wide — §7 flood + self-apply, or on this
 * device alone without a node bus. A bad effect id is the service's -EINVAL ->
 * ERR_INVALID. */
static int haptic_pulse(void *user, uint8_t effect, uint8_t intensity, uint16_t duration_ms)
{
	ARG_UNUSED(user);

	struct remappr_haptic_trigger t = {
		.effect = effect,
		.intensity = intensity,
		.duration_ms = duration_ms,
	};

	return remappr_haptic_fire(&t);
}

static void haptic_control_wire(struct remappr_control *c)
{
	remappr_control_set_haptic_handler(c, haptic_pulse, NULL);
}

REMAPPR_CONTROL_CONTRIBUTOR_DEFINE(remappr_haptic, haptic_control_wire);
