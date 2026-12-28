// pattern-check: skip — moved from app/remappr/src/node/keyboard (kb_config.c, kb_node_bus.c).
/*
 * Where the members' inputs sit in the coordinator's keymap (docs/plans/
 * universal-device-model.md §5.3), and mode A (§N4c): a member that advertises
 * CAP_POSITION sends raw positions instead of resolved usages, and this node resolves
 * them through its keymap of the whole cluster.
 *
 * The map comes from the config (TBL_CLUSTER), or from what each member declares
 * in its HELLO: its first key places it. The image hands over the config and
 * takes the resolved inputs back (cluster_coord.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/cluster.h>
#include <remappr/cluster_coord.h>
#include <remappr/cluster_id.h>
#include <remappr/cluster_ns.h> /* REMAPPR_CLUSTER_BASE_UNKNOWN */
#include <remappr/config_blob.h>
#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#include <remappr/slider.h> /* the cluster's slider space */

#include "cluster_place.h"

LOG_MODULE_DECLARE(remappr_cluster, LOG_LEVEL_INF);

/* Guards the map across the main loop (COMMIT) and the node_bus thread (RX
 * resolve, placement, release). */
static K_MUTEX_DEFINE(map_lock);

/* §N4c mode-A coordinator map. Decoded from the active blob's TBL_CLUSTER and
 * held here (must outlive the node-bus RX path — file-static). */
#define NODES_CAP 16 /* a cluster is a handful of boards */
static struct remappr_cluster_node map_nodes[NODES_CAP];
static struct remappr_cluster_config map;
static bool map_active;

/* §5.3 side map: the config's TBL_CLUSTER v2 one, else derived from this
 * build (same-image split: every side is as big as this node). */
static struct remappr_cluster_side sides[CONFIG_REMAPPR_KB_CLUSTER_SIDES];
static uint8_t side_count;

/* Cluster keymap size the map is gated against — kept from the last apply so the
 * §N4c self-describing placement below can bound a runtime assignment by the same
 * keymap the static entries were validated against. */
static uint16_t map_positions;

/* How many of the pool's entries came from the blob. Placements append after
 * them and only placements are ever released, so this prefix is the config's. */
static uint8_t static_count;

/* §N4c mode-A: apply the config-declared input-forwarding mode (personality
 * fwd_mode byte) to the node bus, beside its role. A mode-A node then
 * advertises REMAPPR_NODE_CAP_POSITION so each hop negotiates position semantics;
 * absent/mode-B keeps today's resolved-HID forwarding. */
static void apply_fwd_mode(const uint8_t *buf, size_t len)
{
	uint8_t fwd_mode = REMAPPR_FWD_MODE_RESOLVED;

	if (remappr_config_decode_fwd_mode(buf, len, &fwd_mode) != REMAPPR_CONFIG_OK) {
		return; /* malformed table: keep the default (mode B) */
	}
#if IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FWD_PHYSICAL_BOOT)
	/* A config with no explicit fwd_mode (decode returns RESOLVED for an absent
	 * TBL_PERSONALITY — e.g. the auto-seeded built-in DT keymap) must NOT pull a
	 * FWD_PHYSICAL_BOOT follower back to mode B: keep the PHYSICAL boot default so
	 * mode-A survives across reboots without a pushed personality blob. */
	{
		uint16_t pver;
		const uint8_t *pdata;
		uint32_t pdlen;

		if (fwd_mode == REMAPPR_FWD_MODE_RESOLVED &&
		    !remappr_blob_find_table(buf, len, REMAPPR_TBL_PERSONALITY, &pver,
					     &pdata, &pdlen)) {
			fwd_mode = REMAPPR_FWD_MODE_PHYSICAL;
		}
	}
#endif
	(void)remappr_node_bus_set_fwd_mode(fwd_mode);
	if (fwd_mode == REMAPPR_FWD_MODE_PHYSICAL) {
		LOG_INF("Config selects mode-A physical-position forwarding");
	}
}

/* The side map of the config, or the one this build implies. */
static int apply_sides(const uint8_t *buf, size_t len)
{
	int rc = remappr_config_decode_cluster_sides(buf, len, sides, ARRAY_SIZE(sides),
						     &side_count);
	struct remappr_coord_inputs own;

	if (rc != REMAPPR_CONFIG_OK || side_count != 0U) {
		return rc;
	}
	remappr_coord_own_inputs(&own);
	for (uint8_t s = 0; s < ARRAY_SIZE(sides); s++) {
		sides[s] = (struct remappr_cluster_side){
			.side = s,
			.rows = own.rows,
			.cols = own.cols,
			.encoder_count = own.encoders,
			.slider_count = own.sliders,
		};
	}
	side_count = ARRAY_SIZE(sides);
	return REMAPPR_CONFIG_OK;
}

/* §N4c mode-A: (re)decode the coordinator's TBL_CLUSTER address map from a freshly
 * activated blob and gate it against this node's loaded keymap (§21 final map
 * check — the live caller of remappr_cluster_validate): a pure per-table re-decode
 * on boot load + every COMMIT.
 *
 * The map is ACTIVATED only when it decodes AND every node fits @p num_positions
 * with no cross-node overlap. Otherwise the node degrades to mode B: it RETRACTS
 * the position capability (set_fwd_mode RESOLVED, so each follower negotiates
 * resolved-HID and never emits a raw position the coordinator cannot place) and
 * leaves the map inactive — a bad map never resolves a live event, never a dead
 * key. An absent table is plain mode B with the capability left as the blob's
 * fwd_mode set it (no cluster was declared). */
static void apply_map(const uint8_t *buf, size_t len, uint16_t num_positions)
{
	map_active = false;
	map_positions = num_positions;
	static_count = 0U;

	int rc = apply_sides(buf, len);

	/* §5.2: a half infers its side only against a side map. */
	remappr_cluster_set_side_count((rc == REMAPPR_CONFIG_OK) ? side_count : 0U);
	if (rc == REMAPPR_CONFIG_OK) {
		rc = remappr_config_decode_cluster(buf, len, map_nodes,
						   ARRAY_SIZE(map_nodes), &map);
	}
	if (rc != REMAPPR_CONFIG_OK) {
		LOG_WRN("Cluster map (§N4c) decode failed (%d); mode B", rc);
		(void)remappr_node_bus_set_fwd_mode(REMAPPR_FWD_MODE_RESOLVED);
		return;
	}
	if (map.node_count == 0U) {
		/* §N4c self-describing join: no static map, but a keymap with room
		 * beyond this node's own keys is a cluster waiting to be filled —
		 * activate it EMPTY so followers can be placed from what they declare
		 * at join (place()). Without that headroom there is nowhere to
		 * place anyone, so this stays plain mode B with the capability
		 * untouched, exactly as before. */
		struct remappr_coord_inputs own;

		remappr_coord_own_inputs(&own);
		if (num_positions > own.positions) {
			/* The decode leaves nodes NULL for an empty table; point it at
			 * the pool so a placement has somewhere to append. */
			map.nodes = map_nodes;
			map_active = true;
			LOG_INF("Cluster open (§N4c self-describing): %u position(s) "
				"free for followers to claim",
				num_positions - own.positions);
		}
		return;
	}

	uint8_t bad = 0U;
	enum remappr_cluster_validate_status vs =
		remappr_cluster_validate(&map, num_positions, &bad);

	if (vs != REMAPPR_CLUSTER_VALIDATE_OK) {
		LOG_WRN("Cluster map invalid (%s at node %u vs %u positions); mode B",
			vs == REMAPPR_CLUSTER_VALIDATE_OVERLAP ? "overlap" : "OOB",
			bad, num_positions);
		(void)remappr_node_bus_set_fwd_mode(REMAPPR_FWD_MODE_RESOLVED);
		return;
	}

	map_active = true;
	static_count = map.node_count;
	LOG_INF("Cluster map active (§N4c mode-A): %u node(s), %u positions",
		map.node_count, num_positions);
}

static uint8_t own_side(void)
{
	struct remappr_cluster_ident me;

	remappr_cluster_ident_get(&me);
	return me.side;
}

/* Where a follower of @p side with @p span keys goes (§5.3). Side numbering is
 * on while this node's own side is in the map: a follower of another mapped
 * side that fits its range gets that range (true); one of no side, an unmapped
 * side, our own side or too big goes first fit above the map (false, @p r holds
 * the floors). With side numbering off, first fit above this node's own
 * inputs, as before. */
static bool member_slot(uint8_t side, uint32_t span, struct remappr_cluster_side_range *r)
{
	const uint8_t own = own_side();

	if (!remappr_cluster_side_range(sides, side_count, own, r)) {
		struct remappr_coord_inputs mine;

		remappr_coord_own_inputs(&mine);
		*r = (struct remappr_cluster_side_range){
			.position_base = mine.positions,
			.encoder_base = mine.encoders,
			.slider_base = mine.sliders,
		};
		return false;
	}
	if (side != own &&
	    remappr_cluster_side_range(sides, side_count, side, r) &&
	    span <= r->position_span) {
		return true;
	}
	if (side != REMAPPR_SIDE_NONE) {
		LOG_WRN("Follower of side %u (%u keys) does not fit a side of its own; "
			"placing it above the side map", side, span);
	}
	(void)remappr_cluster_side_range(sides, side_count, REMAPPR_SIDE_NONE, r);
	return false;
}

/* The side map's end in every address space: the floor above it. */
static void map_end(struct remappr_cluster_side_range *r)
{
	(void)remappr_cluster_side_range(sides, side_count, REMAPPR_SIDE_NONE, r);
}

void remappr_coord_own_range(struct remappr_cluster_side_range *out)
{
	if (!remappr_cluster_side_range(sides, side_count, own_side(), out) ||
	    (uint32_t)out->position_base + out->position_span > map_positions) {
		/* No side, or a keymap of this node's keys only: nothing to shift. */
		*out = (struct remappr_cluster_side_range){0};
	}
}

/* Slider cluster proposal A2: give a placed (or statically mapped) follower a range
 * of the cluster slider space for the @p slider_count sliders its HELLO declared:
 * its @p side's range, else above the side map (above this node's own when side
 * numbering is off). @return true when it holds one afterwards (or declared none). */
static bool place_sliders(struct remappr_cluster_node *node, uint8_t slider_count,
			  uint8_t side)
{
	struct remappr_cluster_side_range r;
	bool fixed = member_slot(side, (uint32_t)node->rows * node->cols, &r);

	if (fixed && slider_count > r.slider_count) {
		map_end(&r); /* more than its side holds: above the map */
		fixed = false;
	}
	if (!remappr_cluster_place_sliders(&map, node, slider_count,
					   remappr_slider_cluster_max(), r.slider_base)) {
		return false;
	}
	/* A side's range is fixed: first fit from its base must land on it. */
	if (fixed && slider_count != 0U && node->slider_base != r.slider_base) {
		node->slider_count = 0U;
		return false;
	}
	return true;
}

static bool place_encoders(struct remappr_cluster_node *node, uint16_t encoder_count,
			   uint8_t side)
{
	struct remappr_cluster_side_range r;
	bool fixed = member_slot(side, (uint32_t)node->rows * node->cols, &r);

	if (fixed && encoder_count > r.encoder_count) {
		map_end(&r); /* more than its side holds: above the map */
		fixed = false;
	}
	if (!remappr_cluster_place_encoders(&map, node, encoder_count, UINT8_MAX + 1,
					    r.encoder_base)) {
		return false;
	}
	return !fixed || encoder_count == 0U || node->encoder_base == r.encoder_base;
}

/* §N4c self-describing join: PLACE a follower the static map never mentioned. Given
 * what it declared about itself in its HELLO, assign it a range in this node's cluster
 * address space: its @p side's range (§5.3), so the numbering does not depend on
 * who coordinates, else after this node's own key space and every range already
 * claimed. Idempotent per UID: a re-join keeps the range it already holds.
 *
 * @return true when the follower holds a range afterwards; false when it declares no
 * key space, when the cluster table is full, or when the range would not fit the
 * loaded cluster keymap (§21) — the caller then retracts mode A so the follower
 * self-resolves to HID rather than forwarding positions that cannot land. */
static bool place(const uint8_t *uid, uint8_t uid_len, uint8_t rows, uint8_t cols,
		  uint16_t encoder_count, uint8_t slider_count, uint8_t side)
{
	const struct remappr_cluster_node *placed = NULL;
	struct remappr_cluster_side_range r;
	const bool fixed = member_slot(side, (uint32_t)rows * cols, &r);

	/* The address arithmetic lives in the pure cluster toolkit beside
	 * find/resolve/validate; this node supplies the floor (its side's base, or
	 * the end of what is reserved below) and the keymap the range must fit. */
	enum remappr_cluster_place_status st = remappr_cluster_place(
		&map, (uint8_t)ARRAY_SIZE(map_nodes), uid, uid_len,
		rows, cols, map_positions, r.position_base, &placed);

	if (st == REMAPPR_CLUSTER_PLACE_OK && fixed && placed->position_base != r.position_base) {
		/* Another node holds its side's range: above the map instead. */
		LOG_WRN("Side %u's range is taken; placing the follower above the side map",
			side);
		(void)remappr_cluster_unplace(&map, uid, uid_len);
		map_end(&r);
		side = REMAPPR_SIDE_NONE;
		st = remappr_cluster_place(&map, (uint8_t)ARRAY_SIZE(map_nodes),
					   uid, uid_len, rows, cols, map_positions,
					   r.position_base, &placed);
	}
	if (!fixed) {
		side = REMAPPR_SIDE_NONE; /* its encoders and sliders follow its keys */
	}

	switch (st) {
	case REMAPPR_CLUSTER_PLACE_OK: {
		struct remappr_cluster_node *n = &map_nodes[map.node_count - 1U];

		map_active = true; /* a placed follower activates an empty map */
		/* §4a: give it a slice of the cluster ENCODER space too. One that does
		 * not fit would land its detents on someone else's encoders, so refuse
		 * the whole placement. */
		if (!place_encoders(n, encoder_count, side)) {
			LOG_WRN("Cannot place follower's %u encoder(s); dropping it",
				encoder_count);
			(void)remappr_cluster_unplace(&map, uid, uid_len);
			return false;
		}
		/* Its sliders too: one that does not fit only loses its sliders
		 * (their moves drop), the keys still land. */
		if (!place_sliders(n, slider_count, side)) {
			LOG_WRN("Cannot place follower's %u slider(s)", slider_count);
		}
		LOG_INF("Placed follower (%ux%u, side %u) at cluster position base %u "
			"(%u node(s))", rows, cols, side, placed->position_base,
			map.node_count);
		return true;
	}
	case REMAPPR_CLUSTER_PLACE_PRESENT:
		return true; /* a re-join keeps the range it already holds */
	case REMAPPR_CLUSTER_PLACE_FULL:
		LOG_WRN("Cluster full (%u nodes); cannot place a new follower",
			map.node_count);
		return false;
	case REMAPPR_CLUSTER_PLACE_NO_SPACE:
		LOG_WRN("Cannot place follower (%ux%u vs %u cluster positions)",
			rows, cols, map_positions);
		return false;
	default:
		return false; /* nothing to place, or a UID we cannot key on */
	}
}

#if defined(CONFIG_REMAPPR_CONTROL_NS_CLUSTER)
/* GET_MEMBERS position_base (§5.3): this node's side base (0 as a coordinator
 * with no side), or where a member was placed. */
static uint16_t position_base_of(const uint8_t *uid)
{
	struct remappr_cluster_side_range r;
	uint16_t base = REMAPPR_CLUSTER_BASE_UNKNOWN;

	if (uid == NULL) {
		if (remappr_cluster_side_range(sides, side_count, own_side(), &r)) {
			return r.position_base;
		}
		return remappr_node_bus_is_main() ? 0U : REMAPPR_CLUSTER_BASE_UNKNOWN;
	}
	(void)k_mutex_lock(&map_lock, K_FOREVER);
	const struct remappr_cluster_node *n =
		remappr_cluster_find(map_active ? &map : NULL, uid, 8U);

	if (n != NULL) {
		base = n->position_base;
	}
	(void)k_mutex_unlock(&map_lock);
	return base;
}
#endif

/* §N4c departure observer (node_bus thread). */
static void release(const uint8_t *uid, uint8_t uid_len, void *user)
{
	ARG_UNUSED(user);
	/* A follower we PLACED has gone for good: hand its range back so the next
	 * module to arrive can claim it. A statically mapped node is left alone —
	 * its entry belongs to the config, which re-decodes it on the next load, and
	 * dropping it here would silently edit the user's map.
	 *
	 * The blob's entries occupy the front of the pool (the decode fills it) and
	 * placements only ever append, so an index below the static count is the
	 * config's; releases never disturb that prefix. */
	(void)k_mutex_lock(&map_lock, K_FOREVER);

	const struct remappr_cluster_node *n =
		remappr_cluster_find(&map, uid, uid_len);

	if (n != NULL && (size_t)(n - map_nodes) >= static_count &&
	    remappr_cluster_unplace(&map, uid, uid_len)) {
		LOG_INF("Released departed follower's cluster range (%u node(s) left)",
			map.node_count);
	}
	(void)k_mutex_unlock(&map_lock);
}

void remappr_coord_map_apply(const uint8_t *buf, size_t len, uint16_t num_positions)
{
#if defined(CONFIG_REMAPPR_CONTROL_NS_CLUSTER)
	remappr_cluster_set_base_fn(position_base_of); /* idempotent, every load */
#endif
	(void)k_mutex_lock(&map_lock, K_FOREVER);
	apply_fwd_mode(buf, len);
	/* A bad map degrades to mode B (retracts the capability). Followers placed
	 * under the previous map are placed again on their next event. */
	apply_map(buf, len, num_positions);
	/* §6 N5b: publish whether we hold a resolvable cluster map so a mode-A main
	 * that lacks one retracts CAP_POSITION (promote->mode-B). */
	(void)remappr_node_bus_set_cluster_resolvable(map_active);
	(void)k_mutex_unlock(&map_lock);
	/* A COMMIT may change what this node advertises: peers re-negotiate. */
	(void)remappr_node_bus_request_rehello();
}

void remappr_coord_map_clear(void)
{
#if defined(CONFIG_REMAPPR_CONTROL_NS_CLUSTER)
	remappr_cluster_set_base_fn(position_base_of);
#endif
	(void)k_mutex_lock(&map_lock, K_FOREVER);
	(void)remappr_node_bus_set_fwd_mode(
		IS_ENABLED(CONFIG_REMAPPR_NODE_BUS_FWD_PHYSICAL_BOOT) ? REMAPPR_FWD_MODE_PHYSICAL
								      : REMAPPR_FWD_MODE_RESOLVED);
	map_active = false;
	map.node_count = 0U;
	static_count = 0U;
	map_positions = 0U; /* no keymap: own range unshifted */
	(void)remappr_node_bus_set_cluster_resolvable(false);
	(void)k_mutex_unlock(&map_lock);
	(void)remappr_node_bus_request_rehello();
}

/* ---- mode A: the members' raw input, on the node-bus thread ----------------- */

/* Per-reason drop counters (§5.2): a source absent from the cluster map (NO_NODE —
 * e.g. a mode-A follower not in TBL_CLUSTER, or a relayed descendant whose UID never
 * reached the coordinator) or a position past the follower's declared rows*cols
 * (OOB). Written on the node_bus RX thread; read for GET_CLUSTER_DIAG. A u32
 * read/write is atomic on every target, and these are diagnostics — a torn count is
 * harmless, so no lock. */
static uint32_t drop_no_node;
static uint32_t drop_oob;

void remappr_coord_raw_drops(uint32_t *no_node, uint32_t *oob)
{
	*no_node = drop_no_node;
	*oob = drop_oob;
}

/* Capture time (µs of this node's uptime) for a forwarded mode-A event. The
 * follower stamps in the root-clock (cycle counter) domain, which is NOT the
 * uptime domain, so we can't use the stamp as an absolute time.
 * Instead take its AGE — how long ago it was pressed, a domain-free duration
 * (root-now minus stamp) — and subtract that from the uptime. That both lands the
 * event in the engine's own clock and folds in the real transport latency, so a
 * key that took a few ms to arrive is timed from its press, not its arrival.
 * ts16 == 0 (unstamped: mode-B / pre-sync) → 0, "now" to the image. */
static uint32_t capture_us(uint16_t ts16)
{
	if (ts16 == 0U) {
		return 0U;
	}
	uint32_t age = remappr_input_event_age_us(
		ts16, remappr_node_bus_cluster_now_us());
	/* Both clocks are free-running u32 µs that wrap (~71.6 min), so this is a
	 * plain modular difference — never a `now > age` comparison, which breaks
	 * at the wrap; the engine compares times wrap-safely. 0 is the "unstamped"
	 * sentinel, so an exact 0 is nudged to 1 µs. */
	uint32_t t = (uint32_t)k_ticks_to_us_floor64(k_uptime_ticks()) - age;

	return (t != 0U) ? t : 1U;
}

/* The slider count source @p src declared in its HELLO, 0 when none. */
static uint8_t src_sliders(uint8_t src)
{
	uint8_t n = 0U;

	(void)remappr_node_bus_src_sliders(src, &n);
	return n;
}

/* ev->input_id is the follower's local matrix position. Resolve it to its absolute
 * whole-cluster position via the cached UID -> cluster node. */
static void raw_key(const struct remappr_input_event *ev, const uint8_t *uid, uint8_t uid_len)
{
	uint16_t abs_pos = 0U;
	enum remappr_cluster_resolve_status st = remappr_cluster_resolve_node(
		remappr_cluster_find(&map, uid, uid_len), ev->input_id, &abs_pos);

	if (st == REMAPPR_CLUSTER_RESOLVE_NO_NODE) {
		/* §N4c self-describing join: the map does not mention this follower, but
		 * the follower described itself at join. Place it now — a hot-plugged
		 * node earns a cluster range from what it declared, with no coordinator
		 * config — and resolve again against the map it is now in. */
		uint8_t rows = 0, cols = 0;
		uint16_t enc = 0, ptr = 0;

		if (remappr_node_bus_src_geometry(ev->src, &rows, &cols, &enc, &ptr) &&
		    place(uid, uid_len, rows, cols, enc, src_sliders(ev->src),
			  remappr_cluster_member_side(ev->src))) {
			st = remappr_cluster_resolve_node(
				remappr_cluster_find(&map, uid, uid_len), ev->input_id, &abs_pos);
		}
	}

	if (st != REMAPPR_CLUSTER_RESOLVE_OK) {
		/* §5.2 drop: count per reason (surfaced via GET_CLUSTER_DIAG) and log for
		 * bench visibility. */
		if (st == REMAPPR_CLUSTER_RESOLVE_OOB) {
			drop_oob++;
		} else {
			drop_no_node++;
			/* NO_NODE = an unmapped / hot-plugged follower this coordinator
			 * cannot place. Rather than leave its keys dead, retract mode A
			 * cluster-wide so every follower self-resolves to HID (mode B,
			 * zero coordinator config). Idempotent; re-HELLOs the change. */
			(void)remappr_node_bus_retract_position();
		}
		LOG_DBG("mode-A drop (%s): src %u local-pos %u",
			st == REMAPPR_CLUSTER_RESOLVE_OOB ? "OOB" : "NO_NODE",
			ev->src, ev->input_id);
		return;
	}
	LOG_DBG("mode-A: src %u local-pos %u -> cluster pos %u %s", ev->src, ev->input_id,
		abs_pos, ev->pressed ? "down" : "up");
	remappr_coord_position(abs_pos, ev->pressed, capture_us(ev->timestamp));
}

/* A follower's local encoder index into the cluster encoder space. */
static void raw_encoder(const struct remappr_input_event *ev, const uint8_t *uid, uint8_t uid_len)
{
	uint16_t abs_index = 0U;

	if (remappr_cluster_resolve_encoder(remappr_cluster_find(&map, uid, uid_len),
					    ev->input_id, &abs_index) !=
	    REMAPPR_CLUSTER_RESOLVE_OK ||
	    abs_index > UINT8_MAX) {
		/* An unplaced source, or an index outside the engine's u8 encoder
		 * space. Counted with the key drops — same cause, same diagnostic. */
		drop_no_node++;
		LOG_DBG("mode-A encoder drop: src %u local-index %u", ev->src,
			ev->input_id);
		return;
	}
	remappr_coord_encoder((uint8_t)abs_index, ev->pressed, capture_us(ev->timestamp));
}

/* Slider cluster proposal A1: the follower's slider rank (input_id low byte) to its
 * cluster slider index, the position in the high byte. A node mapped statically
 * gets its slider range from its HELLO count here. */
static void raw_slider(const struct remappr_input_event *ev, const uint8_t *uid, uint8_t uid_len)
{
	struct remappr_cluster_node *node =
		(struct remappr_cluster_node *)remappr_cluster_find(&map, uid, uid_len);
	uint8_t abs = 0U;

	if (node != NULL && node->slider_count == 0U) {
		(void)place_sliders(node, src_sliders(ev->src),
				    remappr_cluster_member_side(ev->src));
	}
	if (remappr_cluster_resolve_slider(node, (uint8_t)(ev->input_id & 0xFFU), &abs) !=
	    REMAPPR_CLUSTER_RESOLVE_OK) {
		drop_no_node++;
		LOG_DBG("mode-A slider drop: src %u slider %u", ev->src, ev->input_id & 0xFFU);
		return;
	}
	remappr_coord_slider(abs, (uint8_t)(ev->input_id >> 8), capture_us(ev->timestamp));
}

bool remappr_coord_raw_input(const struct remappr_input_event *ev)
{
	uint8_t uid[REMAPPR_CLUSTER_UID_MAX];
	uint8_t uid_len = 0U;
	bool raw;

	/* A COMMIT on the main loop may be re-decoding the map this thread reads. */
	(void)k_mutex_lock(&map_lock, K_FOREVER);
	/* Membership in the node-bus dispatch IS the per-source mode-A signal: it is
	 * populated only for CAP_POSITION followers at join. */
	raw = map_active && remappr_node_bus_src_uid(ev->src, uid, &uid_len);
	if (raw) {
		switch (ev->kind) {
		case REMAPPR_INPUT_KEY:
			raw_key(ev, uid, uid_len);
			break;
		case REMAPPR_INPUT_ENCODER:
			raw_encoder(ev, uid, uid_len);
			break;
		default:
			raw_slider(ev, uid, uid_len);
			break;
		}
	}
	(void)k_mutex_unlock(&map_lock);
	return raw;
}

void remappr_coord_place_start(void)
{
	struct remappr_coord_inputs own;

	/* §N4c self-describing join: tell peers how much key space this node owns, so
	 * a coordinator can place it without a per-follower entry; slider cluster
	 * proposal A2: and how many sliders. */
	remappr_coord_own_inputs(&own);
	(void)remappr_node_bus_set_geometry(own.rows, own.cols, own.encoders, 0);
	(void)remappr_node_bus_set_sliders(own.sliders);

	/* §N4c: hand a departed follower's cluster range back to the pool, so a
	 * coordinator that outlives several module swaps still has space to place
	 * the next arrival. */
	remappr_node_bus_set_departed_cb(release, NULL);
}
