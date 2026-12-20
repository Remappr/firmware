// Pattern check: Strategy (Tier 1) — extended — dispatches through the remappr_control_cluster_ops table the cluster service fills, as control_host.c does; verbs are a Dispatch Map.
/*
 * Remappr control core — the CLUSTER namespace (docs/plans/universal-device-model.md
 * §7.1): this node's cluster identity and members, and the identity verbs.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>

#include <zephyr/sys/util.h>

#include <remappr/byte_order.h>
#include <remappr/cluster_ns.h>
#include <remappr/control.h>

#include "control_cluster.h"

void remappr_control_set_cluster_ops(struct remappr_control *c,
				     const struct remappr_control_cluster_ops *ops, void *user)
{
	c->cluster_ops = ops;
	c->cluster_user = user;
}

static void wr_u64(uint8_t *p, uint64_t v)
{
	wr_u32(&p[0], (uint32_t)v);
	wr_u32(&p[4], (uint32_t)(v >> 32));
}

/* A verb whose reply comes later: the dispatcher sends nothing now. */
#define STATUS_DEFERRED 0xFFU

static uint8_t status_of(int rc)
{
	if (rc == -EINVAL) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	return (rc < 0) ? REMAPPR_CTRL_ERR_STATE : REMAPPR_CTRL_OK;
}

static uint8_t h_info(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
		      uint8_t *data, size_t dcap, uint16_t *dlen)
{
	struct remappr_cluster_info i = {0};

	ARG_UNUSED(arg);
	ARG_UNUSED(arg_len);
	if (dcap < REMAPPR_CLUSTER_INFO_LEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	c->cluster_ops->info(c->cluster_user, &i);
	wr_u64(&data[0], i.id);
	data[8] = i.id_source;
	data[9] = i.mode;
	data[10] = i.fwd_mode;
	wr_u16(&data[11], i.coordinator);
	data[13] = i.member_count;
	data[14] = i.my_short_id;
	data[15] = i.my_side;
	data[16] = i.flags;
	data[17] = i.my_side_source;
	*dlen = REMAPPR_CLUSTER_INFO_LEN;
	return REMAPPR_CTRL_OK;
}

static void put_member(uint8_t *p, const struct remappr_cluster_member *m)
{
	wr_u16(&p[0], m->short_id);
	for (int i = 0; i < 8; i++) {
		p[2 + i] = m->uid[i];
	}
	p[10] = m->side;
	wr_u32(&p[11], m->function_bits);
	p[15] = m->link;
	p[16] = m->role;
	p[17] = m->battery_soc;
	p[18] = m->fw_major;
	p[19] = m->fw_minor;
	p[20] = m->fw_patch;
	wr_u16(&p[21], m->position_base);
}

static uint8_t h_members(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
			 uint8_t *data, size_t dcap, uint16_t *dlen)
{
	struct remappr_cluster_member m[REMAPPR_CLUSTER_MEMBERS_PER_PAGE];
	uint8_t total = 0;

	if (arg_len < 1U || dcap < REMAPPR_CLUSTER_MEMBERS_HDR_LEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	const size_t fit = (dcap - REMAPPR_CLUSTER_MEMBERS_HDR_LEN) / REMAPPR_CLUSTER_MEMBER_LEN;
	const uint8_t cap = (uint8_t)MIN(fit, (size_t)REMAPPR_CLUSTER_MEMBERS_PER_PAGE);
	const uint8_t n = c->cluster_ops->members(c->cluster_user, arg[0], m, cap, &total);

	data[0] = total;
	data[1] = n;
	for (uint8_t i = 0; i < n; i++) {
		put_member(&data[REMAPPR_CLUSTER_MEMBERS_HDR_LEN + (size_t)i * REMAPPR_CLUSTER_MEMBER_LEN],
			   &m[i]);
	}
	*dlen = (uint16_t)(REMAPPR_CLUSTER_MEMBERS_HDR_LEN + (size_t)n * REMAPPR_CLUSTER_MEMBER_LEN);
	return REMAPPR_CTRL_OK;
}

static uint8_t h_set_id(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
			uint8_t *data, size_t dcap, uint16_t *dlen)
{
	ARG_UNUSED(data);
	ARG_UNUSED(dcap);
	ARG_UNUSED(dlen);
	if (arg_len < 8U) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	const uint64_t id = (uint64_t)rd_u32(&arg[0]) | ((uint64_t)rd_u32(&arg[4]) << 32);

	return status_of(c->cluster_ops->set_id(c->cluster_user, id));
}

static uint8_t h_set_side(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
			  uint8_t *data, size_t dcap, uint16_t *dlen)
{
	ARG_UNUSED(data);
	ARG_UNUSED(dcap);
	ARG_UNUSED(dlen);
	if (arg_len < 3U) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	return status_of(c->cluster_ops->set_side(c->cluster_user, rd_u16(&arg[0]), arg[2]));
}

static uint8_t h_split(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
		       uint8_t *data, size_t dcap, uint16_t *dlen)
{
	ARG_UNUSED(data);
	ARG_UNUSED(dcap);
	ARG_UNUSED(dlen);
	if (arg_len < 2U) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	return status_of(c->cluster_ops->split(c->cluster_user, rd_u16(&arg[0])));
}

static uint8_t h_relay(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
		       uint8_t *data, size_t dcap, uint16_t *dlen)
{
	ARG_UNUSED(data);
	ARG_UNUSED(dcap);
	ARG_UNUSED(dlen);
	if (c->cluster_ops->relay == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	const int rc = c->cluster_ops->relay(c->cluster_user, arg, arg_len);

	return (rc == 0) ? STATUS_DEFERRED : status_of(rc);
}

static uint8_t h_latency(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
			 uint8_t *data, size_t dcap, uint16_t *dlen)
{
	struct remappr_lat_hist h;
	uint8_t link = 0U;

	if (c->cluster_ops->latency == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < REMAPPR_CLUSTER_LATENCY_ARG_LEN ||
	    dcap < REMAPPR_CLUSTER_LATENCY_HDR_LEN + 2U * REMAPPR_LAT_BUCKETS) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	const uint16_t sid = rd_u16(&arg[0]);
	const bool clear = (arg[2] & REMAPPR_CLUSTER_LATENCY_FLAG_CLEAR) != 0U;
	const int rc = c->cluster_ops->latency(c->cluster_user, sid, clear, &h, &link);

	if (rc != 0) {
		return status_of(rc);
	}
	data[0] = REMAPPR_CLUSTER_LATENCY_VERSION;
	wr_u16(&data[1], sid);
	data[3] = link;
	data[4] = REMAPPR_LAT_BUCKETS;
	data[5] = REMAPPR_LAT_FIRST_LOG2;
	for (uint8_t k = 0U; k < REMAPPR_LAT_BUCKETS; k++) {
		wr_u16(&data[REMAPPR_CLUSTER_LATENCY_HDR_LEN + 2U * k], h.n[k]);
	}
	*dlen = REMAPPR_CLUSTER_LATENCY_HDR_LEN + 2U * REMAPPR_LAT_BUCKETS;
	return REMAPPR_CTRL_OK;
}

#if defined(CONFIG_REMAPPR_CONTROL_CLUSTER_PEER_PAIR)
static uint8_t h_peer_pair(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
			   uint8_t *data, size_t dcap, uint16_t *dlen)
{
	ARG_UNUSED(data);
	ARG_UNUSED(dcap);
	ARG_UNUSED(dlen);
	if (c->cluster_ops->peer_pair == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < 1U) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	return status_of(c->cluster_ops->peer_pair(c->cluster_user, arg[0]));
}
#endif

static uint8_t h_rekey(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
		       uint8_t *data, size_t dcap, uint16_t *dlen)
{
	ARG_UNUSED(arg);
	ARG_UNUSED(arg_len);
	ARG_UNUSED(data);
	ARG_UNUSED(dcap);
	ARG_UNUSED(dlen);
	if (c->cluster_ops->rekey == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	return status_of(c->cluster_ops->rekey(c->cluster_user));
}

static uint8_t h_forget(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
			uint8_t *data, size_t dcap, uint16_t *dlen)
{
	ARG_UNUSED(data);
	ARG_UNUSED(dcap);
	ARG_UNUSED(dlen);
	if (c->cluster_ops->forget == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < 2U) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	/* -EBUSY (a wired or deeper member still online) and -EPERM (not the
	 * coordinator) both answer ERR_STATE. */
	return status_of(c->cluster_ops->forget(c->cluster_user, rd_u16(&arg[0])));
}

static const struct {
	uint8_t (*fn)(struct remappr_control *c, const uint8_t *arg, uint16_t arg_len,
		      uint8_t *data, size_t dcap, uint16_t *dlen);
	bool mutating;
} verbs[] = {
	[REMAPPR_CLUSTER_GET_INFO] = {h_info, false},
	[REMAPPR_CLUSTER_GET_MEMBERS] = {h_members, false},
	[REMAPPR_CLUSTER_SET_ID] = {h_set_id, true},
	[REMAPPR_CLUSTER_SET_SIDE] = {h_set_side, true},
	[REMAPPR_CLUSTER_SPLIT] = {h_split, true},
	/* The relayed frame carries its own security, checked by the member. */
	[REMAPPR_CLUSTER_RELAY] = {h_relay, false},
	/* A read; its clear flag only zeroes diagnostics counters. */
	[REMAPPR_CLUSTER_GET_LATENCY] = {h_latency, false},
#if defined(CONFIG_REMAPPR_CONTROL_CLUSTER_PEER_PAIR)
	[REMAPPR_CLUSTER_PEER_PAIR] = {h_peer_pair, true},
#endif
	[REMAPPR_CLUSTER_REKEY] = {h_rekey, true},
	[REMAPPR_CLUSTER_FORGET] = {h_forget, true},
};

static uint8_t run_verb(struct remappr_control *c, uint8_t cmd, const uint8_t *arg,
			uint16_t arg_len, uint8_t *data, size_t dcap, uint16_t *dlen, bool sealed)
{
	if (cmd >= ARRAY_SIZE(verbs) || verbs[cmd].fn == NULL || c->cluster_ops == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	if (!sealed && c->auth != NULL && verbs[cmd].mutating) {
		return REMAPPR_CTRL_ERR_AUTH;
	}
#else
	ARG_UNUSED(sealed);
#endif
	return verbs[cmd].fn(c, arg, arg_len, data, dcap, dlen);
}

size_t remappr_control_cluster_dispatch(struct remappr_control *c, const uint8_t *req,
					size_t req_len, uint8_t *resp, size_t resp_cap,
					bool sealed)
{
	if (req_len < REMAPPR_CONTROL_REQ_HDR_LEN || resp_cap < REMAPPR_CONTROL_RESP_HDR_LEN) {
		return 0;
	}
	const uint8_t cmd = req[0];
	uint16_t arg_len = rd_u16(&req[2]);
	uint16_t dlen = 0;

	if (arg_len > req_len - REMAPPR_CONTROL_REQ_HDR_LEN) {
		arg_len = (uint16_t)(req_len - REMAPPR_CONTROL_REQ_HDR_LEN);
	}
	const uint8_t status = run_verb(c, cmd, &req[REMAPPR_CONTROL_REQ_HDR_LEN], arg_len,
					&resp[REMAPPR_CONTROL_RESP_HDR_LEN],
					resp_cap - REMAPPR_CONTROL_RESP_HDR_LEN, &dlen, sealed);

	if (status == STATUS_DEFERRED) {
		return 0; /* the reply follows on the request's own path */
	}

	resp[0] = cmd;
	resp[1] = req[1];
	resp[2] = status;
	resp[3] = 0;
	wr_u16(&resp[4], (status == REMAPPR_CTRL_OK) ? dlen : 0U);
	return REMAPPR_CONTROL_RESP_HDR_LEN + (size_t)((status == REMAPPR_CTRL_OK) ? dlen : 0U);
}
