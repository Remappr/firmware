/*
 * Remappr node-bus join pipeline state machine (see lib/node_proto/include/remappr/node_proto.h,
 * §12). Pure logic, injected wall clock — no I/O, no allocation — so it runs
 * identically under the node_bus subsystem and the cluster simulator and is
 * unit-tested/fuzzed on native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/node_proto.h>

void remappr_join_init(struct remappr_join *j,
		       const struct remappr_join_config *cfg)
{
	if (j == NULL) {
		return;
	}
	j->cfg = cfg;
	j->state = REMAPPR_JOIN_IDLE;
	j->deadline_ms = 0;
	j->negotiated_ver = 0;
	j->short_id = 0;
	j->crossover_tried = false;
}

uint32_t remappr_join_detect(struct remappr_join *j, bool asserted,
			     uint32_t now_ms)
{
	if (j == NULL || j->cfg == NULL) {
		return REMAPPR_JOIN_ACT_NONE;
	}

	if (asserted) {
		/* Rising edge only matters when we are not already engaged. */
		if (j->state == REMAPPR_JOIN_IDLE) {
			j->state = REMAPPR_JOIN_DEBOUNCE;
			j->deadline_ms = now_ms + j->cfg->debounce_ms;
		}
		return REMAPPR_JOIN_ACT_NONE;
	}

	/* DETECT deasserted — the node (or its subtree) is gone. */
	uint32_t act = REMAPPR_JOIN_ACT_NONE;

	if (j->state == REMAPPR_JOIN_READY) {
		/* A READY port may have keys held down — release them (rule 21). */
		act = REMAPPR_JOIN_ACT_SYNTHESIZE_RELEASES;
	}
	j->state = REMAPPR_JOIN_IDLE;
	j->crossover_tried = false;
	return act;
}

uint32_t remappr_join_hello(struct remappr_join *j,
			    const struct remappr_hello *remote, uint32_t now_ms)
{
	int ver;

	if (j == NULL || j->cfg == NULL || remote == NULL) {
		return REMAPPR_JOIN_ACT_NONE;
	}
	if (j->state != REMAPPR_JOIN_HELLO_WAIT) {
		return REMAPPR_JOIN_ACT_NONE; /* unsolicited / duplicate */
	}

	ver = remappr_proto_negotiate(j->cfg->local_proto_min,
				      j->cfg->local_proto_max,
				      remote->proto_min, remote->proto_max);
	if (ver < 0) {
		j->state = REMAPPR_JOIN_INCOMPATIBLE;
		return REMAPPR_JOIN_ACT_GO_INCOMPATIBLE;
	}

	j->negotiated_ver = (uint16_t)ver;
	j->short_id = j->cfg->assign_short_id;
	j->state = REMAPPR_JOIN_TIME_SYNC;
	j->deadline_ms = now_ms + REMAPPR_JOIN_STEP_MS;
	return REMAPPR_JOIN_ACT_ASSIGN_SHORT_ID | REMAPPR_JOIN_ACT_START_TIME_SYNC;
}

uint32_t remappr_join_time_synced(struct remappr_join *j, uint32_t now_ms)
{
	if (j == NULL || j->state != REMAPPR_JOIN_TIME_SYNC) {
		return REMAPPR_JOIN_ACT_NONE;
	}
	j->state = REMAPPR_JOIN_CONFIG_CHECK;
	j->deadline_ms = now_ms + REMAPPR_JOIN_STEP_MS;
	return REMAPPR_JOIN_ACT_NONE;
}

uint32_t remappr_join_config_hash(struct remappr_join *j, uint32_t remote_hash,
				  uint32_t now_ms)
{
	(void)now_ms;
	if (j == NULL || j->cfg == NULL || j->state != REMAPPR_JOIN_CONFIG_CHECK) {
		return REMAPPR_JOIN_ACT_NONE;
	}

	if (remote_hash == j->cfg->local_config_hash) {
		j->state = REMAPPR_JOIN_READY;
		return REMAPPR_JOIN_ACT_MARK_READY;
	}
	j->state = REMAPPR_JOIN_CONFIG_SYNC;
	return REMAPPR_JOIN_ACT_REQUEST_CONFIG_SYNC;
}

uint32_t remappr_join_config_synced(struct remappr_join *j, uint32_t now_ms)
{
	(void)now_ms;
	if (j == NULL || j->state != REMAPPR_JOIN_CONFIG_SYNC) {
		return REMAPPR_JOIN_ACT_NONE;
	}
	j->state = REMAPPR_JOIN_READY;
	return REMAPPR_JOIN_ACT_MARK_READY;
}

bool remappr_join_stalled(const struct remappr_join *j, uint32_t now_ms)
{
	return j != NULL &&
	       (j->state == REMAPPR_JOIN_TIME_SYNC || j->state == REMAPPR_JOIN_CONFIG_CHECK) &&
	       (uint32_t)(now_ms - j->deadline_ms) < 0x80000000u;
}

uint32_t remappr_join_tick(struct remappr_join *j, uint32_t now_ms)
{
	if (j == NULL || j->cfg == NULL) {
		return REMAPPR_JOIN_ACT_NONE;
	}

	/* Unsigned-safe "deadline reached": (now - deadline) hasn't wrapped. */
	bool expired = (uint32_t)(now_ms - j->deadline_ms) < 0x80000000u;

	switch (j->state) {
	case REMAPPR_JOIN_DEBOUNCE:
		if (expired) {
			j->state = REMAPPR_JOIN_HELLO_WAIT;
			j->deadline_ms = now_ms + j->cfg->hello_timeout_ms;
			j->crossover_tried = false;
			return REMAPPR_JOIN_ACT_OPEN_AND_HELLO;
		}
		break;
	case REMAPPR_JOIN_HELLO_WAIT:
		if (expired) {
			if (!j->crossover_tried) {
				/* Auto-crossover: swap TX/RX and probe once more. */
				j->crossover_tried = true;
				j->deadline_ms = now_ms + j->cfg->hello_timeout_ms;
				return REMAPPR_JOIN_ACT_SWAP_AND_RETRY;
			}
			/* No HELLO on either polarity — abandon, await re-plug. */
			j->state = REMAPPR_JOIN_IDLE;
		}
		break;
	default:
		break;
	}
	return REMAPPR_JOIN_ACT_NONE;
}

bool remappr_join_is_ready(const struct remappr_join *j)
{
	return j != NULL && j->state == REMAPPR_JOIN_READY;
}
