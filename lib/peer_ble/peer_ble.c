// Pattern check: no GoF pattern (-) — rejected — pure decision core with one caller; a plan function over three link states.
/*
 * BLE peer link core (docs/universal-device-model.md §8.5, D6 BLE part 2a).
 * See include/remappr/peer_ble.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/peer_ble.h>

#include <string.h>

/* now has reached t (wrap-safe for spans under 2^31 ms). */
static bool reached(uint32_t now, uint32_t t)
{
	return (int32_t)(now - t) >= 0;
}

static bool window_open(const struct remappr_pble *p, uint32_t now)
{
	return p->pairing && !reached(now, p->pair_end);
}

static uint8_t other(uint8_t role)
{
	return role == REMAPPR_PBLE_CENTRAL ? REMAPPR_PBLE_PERIPHERAL : REMAPPR_PBLE_CENTRAL;
}

void remappr_pble_init(struct remappr_pble *p, uint32_t yield_ms, uint32_t settle_ms,
		       uint32_t now)
{
	memset(p, 0, sizeof(*p));
	p->yield_ms = yield_ms != 0U ? yield_ms : 1U;
	p->settle_ms = settle_ms;
	p->unlinked_since = now;
}

void remappr_pble_restore(struct remappr_pble *p, bool bonded, uint8_t last_role)
{
	p->bonded = bonded;
	p->last_role = (last_role == REMAPPR_PBLE_CENTRAL || last_role == REMAPPR_PBLE_PERIPHERAL)
			       ? last_role
			       : REMAPPR_PBLE_NONE;
}

void remappr_pble_set_host(struct remappr_pble *p, bool host)
{
	p->host = host;
}

void remappr_pble_set_coord(struct remappr_pble *p, bool coord)
{
	p->coord = coord;
}

void remappr_pble_set_cluster_id(struct remappr_pble *p, uint64_t id)
{
	p->cluster_id = id;
}

void remappr_pble_pair(struct remappr_pble *p, uint8_t seconds, uint32_t now)
{
	p->pairing = seconds != 0U;
	p->pair_end = now + (uint32_t)seconds * 1000U;
}

void remappr_pble_link_up(struct remappr_pble *p, uint8_t role, uint32_t now)
{
	p->linked = true;
	p->bonded = true;
	p->pairing = false; /* the window found its peer */
	p->link_role = role;
	p->mismatch = false;
	p->mismatch_since = now;
}

void remappr_pble_link_down(struct remappr_pble *p, uint32_t now)
{
	p->linked = false;
	p->link_role = REMAPPR_PBLE_NONE;
	p->mismatch = false;
	p->unlinked_since = now;
}

void remappr_pble_unbonded(struct remappr_pble *p)
{
	p->bonded = false;
	p->last_role = REMAPPR_PBLE_NONE;
}

/* Linked: record the link's role, or swap once the election has disagreed
 * with it for the settle time (a boot-time flip must not drop the link). */
static void tick_linked(struct remappr_pble *p, uint32_t now, struct remappr_pble_plan *out)
{
	const uint8_t want = p->coord ? REMAPPR_PBLE_CENTRAL : REMAPPR_PBLE_PERIPHERAL;

	if (window_open(p, now)) {
		out->drop_link = true; /* pairing again: let a new half in */
		return;
	}
	if (p->link_role == want) {
		p->mismatch = false;
		out->store = p->last_role != want;
		p->last_role = want;
		return;
	}
	if (!p->mismatch) {
		p->mismatch = true;
		p->mismatch_since = now;
	}
	if (!reached(now, p->mismatch_since + p->settle_ms)) {
		return;
	}
	out->drop_link = true;
	out->store = p->last_role != want;
	p->last_role = want; /* the next link comes up the other way round */
}

/* Unlinked and bonded: the last role first, then the two in turns. */
static void tick_reconnect(const struct remappr_pble *p, uint32_t now,
			   struct remappr_pble_plan *out)
{
	uint8_t role = p->last_role;

	if (role == REMAPPR_PBLE_NONE) {
		role = p->host ? REMAPPR_PBLE_CENTRAL : REMAPPR_PBLE_PERIPHERAL;
	}
	if ((((now - p->unlinked_since) / p->yield_ms) & 1U) != 0U) {
		role = other(role);
	}
	if (role == REMAPPR_PBLE_CENTRAL) {
		out->scan = REMAPPR_PBLE_SCAN_RECONNECT;
	} else {
		out->adv = REMAPPR_PBLE_ADV_BONDED;
	}
}

struct remappr_pble_plan remappr_pble_tick(struct remappr_pble *p, uint32_t now)
{
	struct remappr_pble_plan out = {0};

	if (p->pairing && !window_open(p, now)) {
		p->pairing = false;
	}
	if (p->linked) {
		tick_linked(p, now, &out);
		return out;
	}
	if (p->pairing) {
		out.adv = REMAPPR_PBLE_ADV_PAIRABLE;
		out.scan = p->host ? REMAPPR_PBLE_SCAN_PAIRING : REMAPPR_PBLE_SCAN_OFF;
		return out;
	}
	if (p->bonded) {
		tick_reconnect(p, now, &out);
	}
	return out;
}

bool remappr_pble_accept(const struct remappr_pble *p, bool from_bonded_peer, uint32_t now)
{
	return window_open(p, now) || (p->bonded && from_bonded_peer);
}

bool remappr_pble_scan_match(const struct remappr_pble *p, const struct remappr_pble_advert *a,
			     uint32_t now)
{
	if (window_open(p, now)) {
		return a->peer_uuid && (a->cluster_id == 0U || p->cluster_id == 0U ||
					a->cluster_id == p->cluster_id);
	}
	return p->bonded && a->peer_uuid && a->bonded_addr;
}

void remappr_pble_svc_data(uint8_t out[REMAPPR_PBLE_SVC_DATA_LEN], const uint8_t uuid[16],
			   uint64_t cluster_id)
{
	memcpy(out, uuid, 16U);
	for (unsigned int i = 0U; i < 8U; i++) {
		out[16U + i] = (uint8_t)(cluster_id >> (8U * i));
	}
}

bool remappr_pble_svc_data_parse(const uint8_t *data, uint8_t len, const uint8_t uuid[16],
				 uint64_t *cluster_id)
{
	uint64_t id = 0U;

	if (len < REMAPPR_PBLE_SVC_DATA_LEN || memcmp(data, uuid, 16U) != 0) {
		return false;
	}
	for (unsigned int i = 0U; i < 8U; i++) {
		id |= (uint64_t)data[16U + i] << (8U * i);
	}
	*cluster_id = id;
	return true;
}

int remappr_pble_dup_keep(const uint8_t central_a[6], const uint8_t central_b[6])
{
	for (int i = 5; i >= 0; i--) { /* most significant byte last on air */
		if (central_a[i] != central_b[i]) {
			return central_a[i] < central_b[i] ? 0 : 1;
		}
	}
	return 0;
}
