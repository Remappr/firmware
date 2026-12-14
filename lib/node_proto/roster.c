// pattern-check: skip — pure serde + fixed-array table ops (frozen wire),
// mirrors route.c/hello.c; no GoF abstraction in a wire codec.
/*
 * §5 cluster roster — pure serde + table ops (see node_roster.h for the wire
 * layout and the one-model/two-transports design note).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <remappr/node_roster.h>

static struct remappr_roster_entry *
roster_find_mut(struct remappr_roster *r, uint16_t node_id)
{
	for (uint8_t i = 0; i < r->count; i++) {
		if (r->entries[i].node_id == node_id) {
			return &r->entries[i];
		}
	}
	return NULL;
}

const struct remappr_roster_entry *
remappr_roster_find(const struct remappr_roster *r, uint16_t node_id)
{
	if (r == NULL) {
		return NULL;
	}
	return roster_find_mut((struct remappr_roster *)r, node_id);
}

bool remappr_roster_upsert(struct remappr_roster *r, uint16_t node_id,
			   uint8_t role, uint8_t personality)
{
	if (r == NULL) {
		return false;
	}

	struct remappr_roster_entry *e = roster_find_mut(r, node_id);

	if (e != NULL) {
		if (e->role == role && e->personality == personality) {
			return false;
		}
		e->role = role;
		e->personality = personality;
		return true;
	}
	if (r->count >= REMAPPR_ROSTER_MAX) {
		return false; /* deliberate bound — newcomer dropped */
	}
	r->entries[r->count] = (struct remappr_roster_entry){
		.node_id = node_id,
		.role = role,
		.personality = personality,
	};
	r->count++;
	return true;
}

bool remappr_roster_remove(struct remappr_roster *r, uint16_t node_id)
{
	if (r == NULL) {
		return false;
	}
	for (uint8_t i = 0; i < r->count; i++) {
		if (r->entries[i].node_id != node_id) {
			continue;
		}
		/* Order is not part of the model — swap the tail in. */
		r->entries[i] = r->entries[r->count - 1U];
		r->count--;
		return true;
	}
	return false;
}

int remappr_roster_encode(const struct remappr_roster *r,
			  uint8_t *out, size_t out_cap)
{
	if (r == NULL || out == NULL) {
		return -1;
	}

	const size_t ent = REMAPPR_ROSTER_WIRE_MIN +
			   (size_t)r->count * REMAPPR_ROSTER_ENTRY_WIRE;
	const size_t ct = ent + (r->has_cluster ? REMAPPR_ROSTER_CLUSTER_WIRE : 0U);
	const size_t need = ct + (r->has_config ? REMAPPR_ROSTER_CONFIG_WIRE : 0U);

	if (out_cap < need) {
		return -1;
	}
	out[0] = REMAPPR_ROSTER_VERSION;
	out[1] = r->epoch;
	out[2] = (uint8_t)(r->main_id & 0xFFU);
	out[3] = (uint8_t)(r->main_id >> 8);
	out[4] = r->count;
	out[5] = (r->has_cluster ? REMAPPR_ROSTER_FLAG_CLUSTER : 0U) |
		 (r->has_config ? REMAPPR_ROSTER_FLAG_CONFIG : 0U);
	for (uint8_t i = 0; i < r->count; i++) {
		uint8_t *e = &out[REMAPPR_ROSTER_WIRE_MIN +
				  (size_t)i * REMAPPR_ROSTER_ENTRY_WIRE];

		e[0] = (uint8_t)(r->entries[i].node_id & 0xFFU);
		e[1] = (uint8_t)(r->entries[i].node_id >> 8);
		e[2] = r->entries[i].role;
		e[3] = r->entries[i].personality;
	}
	if (r->has_cluster) {
		for (int i = 0; i < 8; i++) {
			out[ent + (size_t)i] = (uint8_t)(r->cluster_id >> (8 * i));
		}
		out[ent + 8U] = r->id_source;
	}
	if (r->has_config) {
		for (int i = 0; i < 4; i++) {
			out[ct + (size_t)i] = (uint8_t)(r->config_version >> (8 * i));
			out[ct + 4U + (size_t)i] = (uint8_t)(r->config_crc >> (8 * i));
		}
	}
	return (int)need;
}

int remappr_roster_decode(const uint8_t *in, size_t len,
			  struct remappr_roster *r)
{
	if (in == NULL || r == NULL || len < REMAPPR_ROSTER_WIRE_MIN) {
		return -1;
	}
	if (in[0] != REMAPPR_ROSTER_VERSION) {
		return -1;
	}

	uint8_t wire_count = in[4];

	if (len < REMAPPR_ROSTER_WIRE_MIN +
			  (size_t)wire_count * REMAPPR_ROSTER_ENTRY_WIRE) {
		return -1;
	}

	/* Snapshot semantics: replace wholesale, clamp to capacity. */
	uint8_t keep = (wire_count > REMAPPR_ROSTER_MAX) ? REMAPPR_ROSTER_MAX
							 : wire_count;

	memset(r, 0, sizeof(*r));
	r->epoch = in[1];
	r->main_id = (uint16_t)in[2] | ((uint16_t)in[3] << 8);
	r->count = keep;
	for (uint8_t i = 0; i < keep; i++) {
		const uint8_t *e = &in[REMAPPR_ROSTER_WIRE_MIN +
				       (size_t)i * REMAPPR_ROSTER_ENTRY_WIRE];

		r->entries[i].node_id = (uint16_t)e[0] | ((uint16_t)e[1] << 8);
		r->entries[i].role = e[2];
		r->entries[i].personality = e[3];
	}

	/* The cluster tail follows every wire entry, kept or not; a short tail
	 * reads as "no cluster id" (the MAC, when there is one, comes after). */
	const size_t ct = REMAPPR_ROSTER_WIRE_MIN +
			  (size_t)wire_count * REMAPPR_ROSTER_ENTRY_WIRE;

	if ((in[5] & REMAPPR_ROSTER_FLAG_CLUSTER) != 0U &&
	    len >= ct + REMAPPR_ROSTER_CLUSTER_WIRE) {
		r->has_cluster = true;
		for (int i = 0; i < 8; i++) {
			r->cluster_id |= (uint64_t)in[ct + (size_t)i] << (8 * i);
		}
		r->id_source = in[ct + 8U];
	}

	/* The config tail follows the cluster tail when that is on the wire. */
	const size_t cf = ct + (((in[5] & REMAPPR_ROSTER_FLAG_CLUSTER) != 0U)
					? REMAPPR_ROSTER_CLUSTER_WIRE : 0U);

	if ((in[5] & REMAPPR_ROSTER_FLAG_CONFIG) != 0U &&
	    len >= cf + REMAPPR_ROSTER_CONFIG_WIRE) {
		r->has_config = true;
		for (int i = 0; i < 4; i++) {
			r->config_version |= (uint32_t)in[cf + (size_t)i] << (8 * i);
			r->config_crc |= (uint32_t)in[cf + 4U + (size_t)i] << (8 * i);
		}
	}
	return 0;
}
