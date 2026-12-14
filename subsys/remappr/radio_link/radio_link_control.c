// Pattern check: Observer (Tier 1) — applied — the radio link registers itself as a control contributor (subsys/remappr/control/include/remappr/control_contributor.h)
/*
 * Remappr radio link — the control verbs a radio node serves, on any image:
 * GET_ERROR_COUNTERS (§20) from the link's counters, and UNPAIR_RADIO (P1 node
 * re-pair). The keyboard and the device-config service each wired these by
 * hand before.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/sys/util.h>

#include <remappr/control_contributor.h>
#include <remappr/radio.h>

/* The link's error counters plus what became of each relayed control frame. A
 * backend that cannot read them (the split tier: they live on the
 * coprocessor) leaves its part flagged invalid, and the verb answers empty. */
static int err_counters_fill(void *user, struct remappr_control_err_counters *out)
{
	ARG_UNUSED(user);

	out->radio_valid = remappr_radio_error_counters(&out->mic_fail, &out->tx_chan_fail,
							&out->link_resync) == 0;
	out->relay_valid = remappr_radio_relay_stats(out->relay) == 0;
	return 0;
}

#if defined(CONFIG_REMAPPR_CONTROL_NS_UNPAIR)
/* Forget the bonded dongle and re-arm for a fresh pair: the same path as the
 * &unpair key. On a split tier the radio core relays it to the coprocessor.
 * Owner-sealed at the control layer, so with control auth this only runs
 * after a §19 possession proof. */
static int unpair(void *user)
{
	ARG_UNUSED(user);
	return remappr_radio_unpair();
}
#endif

static void radio_control_wire(struct remappr_control *c)
{
	remappr_control_set_err_counters_source(c, err_counters_fill, NULL);
#if defined(CONFIG_REMAPPR_CONTROL_NS_UNPAIR)
	remappr_control_set_unpair(c, unpair, NULL);
#endif
}

REMAPPR_CONTROL_CONTRIBUTOR_DEFINE(remappr_radio, radio_control_wire);
