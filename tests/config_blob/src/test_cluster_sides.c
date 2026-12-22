/*
 * TBL_CLUSTER v2 side map (docs/plans/universal-device-model.md §5.3): the decoder
 * reads the side entries after the unchanged node entries and refuses a map it
 * cannot sum, and the side lookup gives each side the bases of the sides before
 * it, so a coordinator swap moves no key.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"
#include <zephyr/ztest.h>

ZTEST_SUITE(cluster_sides, NULL, NULL, NULL, NULL, NULL);

static const uint8_t uid_l[8] = {1, 1, 1, 1, 1, 1, 1, 1};
static const uint8_t uid_r[8] = {2, 2, 2, 2, 2, 2, 2, 2};

/* Left 5x6 with 1 encoder, right 4x6 with 2 encoders and a slider. */
static const struct remappr_cluster_side two_sides[2] = {
	{.side = 0, .rows = 5, .cols = 6, .encoder_count = 1, .slider_count = 0},
	{.side = 1, .rows = 4, .cols = 6, .encoder_count = 2, .slider_count = 1},
};

static int decode_sides(const struct remappr_cluster_side *sides, uint8_t n,
			struct remappr_cluster_side *out, uint8_t cap, uint8_t *count)
{
	static struct bb b;
	const struct bb_cluster_node node = {uid_l, 8, 0, 5, 6, 0, 0};

	bb_init(&b);
	bb_cluster_v2(&b, &node, 1, sides, n);
	bb_finalize(&b, 2, 1, 1);
	return remappr_config_decode_cluster_sides(b.buf, b.len, out, cap, count);
}

ZTEST(cluster_sides, test_v2_decodes_nodes_and_sides)
{
	struct bb b;
	struct remappr_cluster_node nodes[4];
	struct remappr_cluster_config cfg;
	struct remappr_cluster_side sides[4];
	uint8_t n = 0xAA;
	const struct bb_cluster_node node = {uid_r, 8, 30, 4, 6, 1, 0};

	bb_init(&b);
	bb_cluster_v2(&b, &node, 1, two_sides, 2);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_cluster(b.buf, b.len, nodes, 4, &cfg),
		      REMAPPR_CONFIG_OK, "v2 keeps the v1 node entries");
	zassert_equal(cfg.node_count, 1);
	zassert_equal(remappr_cluster_find(&cfg, uid_r, 8)->position_base, 30);

	zassert_equal(remappr_config_decode_cluster_sides(b.buf, b.len, sides, 4, &n),
		      REMAPPR_CONFIG_OK);
	zassert_equal(n, 2);
	zassert_equal(sides[1].rows, 4);
	zassert_equal(sides[1].slider_count, 1);
}

ZTEST(cluster_sides, test_v1_and_absent_have_no_side_map)
{
	struct bb b;
	struct remappr_cluster_side sides[2];
	uint8_t n = 0xAA;
	const struct bb_cluster_node node = {uid_l, 8, 0, 1, 1, 0, 0};

	bb_init(&b);
	bb_cluster(&b, 0, &node, 1);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_cluster_sides(b.buf, b.len, sides, 2, &n),
		      REMAPPR_CONFIG_OK);
	zassert_equal(n, 0, "v1 has no side map");

	bb_init(&b);
	bb_finalize(&b, 2, 1, 1);
	n = 0xAA;
	zassert_equal(remappr_config_decode_cluster_sides(b.buf, b.len, sides, 2, &n),
		      REMAPPR_CONFIG_OK);
	zassert_equal(n, 0, "no table, no side map");
}

ZTEST(cluster_sides, test_v2_refuses_bad_maps)
{
	struct remappr_cluster_side out[4];
	uint8_t n;
	const struct remappr_cluster_side descending[2] = {two_sides[1], two_sides[0]};
	const struct remappr_cluster_side dup[2] = {two_sides[0], two_sides[0]};
	const struct remappr_cluster_side none[1] = {{.side = 0xFF, .rows = 1, .cols = 1}};
	const struct remappr_cluster_side sliders[2] = {
		{.side = 0, .rows = 1, .cols = 1, .slider_count = 200},
		{.side = 1, .rows = 1, .cols = 1, .slider_count = 100},
	};
	const struct remappr_cluster_side wide[2] = {
		{.side = 0, .rows = 255, .cols = 255},
		{.side = 1, .rows = 255, .cols = 255},
	};

	zassert_equal(decode_sides(descending, 2, out, 4, &n), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(decode_sides(dup, 2, out, 4, &n), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(decode_sides(none, 1, out, 4, &n), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(decode_sides(sliders, 2, out, 4, &n), REMAPPR_CONFIG_ERR_BOUNDS);
	zassert_equal(decode_sides(wide, 2, out, 4, &n), REMAPPR_CONFIG_ERR_BOUNDS,
		      "past the u16 position space");
	zassert_equal(decode_sides(two_sides, 2, out, 1, &n), REMAPPR_CONFIG_ERR_BOUNDS,
		      "more sides than the pool");
	zassert_equal(decode_sides(two_sides, 2, out, 2, &n), REMAPPR_CONFIG_OK);
}

ZTEST(cluster_sides, test_v2_truncated_side_map_rejected)
{
	struct bb b;
	struct remappr_cluster_side out[4];
	uint8_t n;

	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_CLUSTER, 2);
	bb_put8(&b, 0); /* no nodes */
	bb_put8(&b, 0);
	bb_put8(&b, 2); /* two sides claimed, one written */
	bb_put8(&b, 0);
	bb_put8(&b, 0);
	bb_put8(&b, 1);
	bb_put8(&b, 1);
	bb_put8(&b, 0);
	bb_put8(&b, 0);
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_cluster_sides(b.buf, b.len, out, 4, &n),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}

ZTEST(cluster_sides, test_side_range_sums_the_sides_before)
{
	struct remappr_cluster_side_range r;

	zassert_true(remappr_cluster_side_range(two_sides, 2, 0, &r));
	zassert_equal(r.position_base, 0);
	zassert_equal(r.position_span, 30);
	zassert_equal(r.encoder_base, 0);
	zassert_equal(r.encoder_count, 1);

	zassert_true(remappr_cluster_side_range(two_sides, 2, 1, &r));
	zassert_equal(r.position_base, 30);
	zassert_equal(r.position_span, 24);
	zassert_equal(r.encoder_base, 1);
	zassert_equal(r.encoder_count, 2);
	zassert_equal(r.slider_base, 0);
	zassert_equal(r.slider_count, 1);

	/* Not in the map: the floors above it, nothing to own. */
	zassert_false(remappr_cluster_side_range(two_sides, 2, 0xFF, &r));
	zassert_equal(r.position_base, 54);
	zassert_equal(r.position_span, 0);
	zassert_equal(r.encoder_base, 3);
	zassert_equal(r.slider_base, 1);
}

/* Whoever coordinates, every key lands at the same cluster position: the
 * coordinator's own keys at its side's base, the follower placed at its own. */
ZTEST(cluster_sides, test_coordinator_swap_keeps_numbering)
{
	struct remappr_cluster_node pool[2];
	struct remappr_cluster_config cfg = {.nodes = pool};
	struct remappr_cluster_side_range left, right;
	const struct remappr_cluster_node *placed;

	zassert_true(remappr_cluster_side_range(two_sides, 2, 0, &left));
	zassert_true(remappr_cluster_side_range(two_sides, 2, 1, &right));

	/* Left coordinates: the right follower goes to its side's base. */
	zassert_equal(remappr_cluster_place(&cfg, 2, uid_r, 8, 4, 6, 54, right.position_base,
					    &placed),
		      REMAPPR_CLUSTER_PLACE_OK);
	const uint16_t right_key_7_left_coord = placed->position_base + 7U;
	const uint16_t left_key_7_left_coord = left.position_base + 7U;

	/* Right coordinates: the left follower goes to base 0, below its own. */
	cfg.node_count = 0U;
	zassert_equal(remappr_cluster_place(&cfg, 2, uid_l, 8, 5, 6, 54, left.position_base,
					    &placed),
		      REMAPPR_CLUSTER_PLACE_OK);
	zassert_equal(placed->position_base + 7U, left_key_7_left_coord);
	zassert_equal(right.position_base + 7U, right_key_7_left_coord);
}

/* ---- which member takes a coordinator's config (§5.5) --------------------- */

/* A keymap of @p keymap positions, with a side map when @p n is not 0. */
static int geometry(uint16_t keymap, const struct remappr_cluster_side *sides, uint8_t n,
		    uint16_t own, uint16_t parent)
{
	struct bb b;

	bb_init(&b);
	bb_layer(&b, 1, keymap, 200, 0);
	if (n != 0U) {
		bb_cluster_v2(&b, NULL, 0, sides, n);
	}
	bb_finalize(&b, 2, 1, 1);
	return remappr_config_check_geometry(b.buf, b.len, own, parent);
}

ZTEST(cluster_sides, test_geometry_equal_and_mismatch)
{
	zassert_equal(geometry(17, NULL, 0, 17, 80), REMAPPR_CONFIG_OK, "its own key count");
	zassert_equal(geometry(80, NULL, 0, 17, 80), REMAPPR_CONFIG_ERR_BOUNDS, "a bigger board");
	zassert_equal(geometry(17, NULL, 0, 80, 17), REMAPPR_CONFIG_ERR_BOUNDS, "a smaller one");
	zassert_equal(geometry(34, NULL, 0, 17, 34), REMAPPR_CONFIG_ERR_BOUNDS,
		      "twice its keys is not a split of it");
	zassert_equal(geometry(80, NULL, 0, 17, 0), REMAPPR_CONFIG_ERR_BOUNDS,
		      "a parent that declares nothing");
}

ZTEST(cluster_sides, test_geometry_side_map_covers)
{
	/* two_sides: 30 and 24 keys. */
	zassert_equal(geometry(54, two_sides, 2, 30, 24), REMAPPR_CONFIG_OK);
	zassert_equal(geometry(54, two_sides, 2, 24, 30), REMAPPR_CONFIG_OK);
	zassert_equal(geometry(71, two_sides, 2, 24, 30), REMAPPR_CONFIG_OK,
		      "room for a module above the map");
	zassert_equal(geometry(71, two_sides, 2, 17, 30), REMAPPR_CONFIG_ERR_BOUNDS,
		      "the module itself is not in it");
	zassert_equal(geometry(40, two_sides, 2, 24, 30), REMAPPR_CONFIG_ERR_BOUNDS,
		      "a keymap that stops short of its map");
}

/* No side map: the build's own applies, so the parent must be the same build. */
ZTEST(cluster_sides, test_geometry_derived_side_map)
{
	zassert_equal(geometry(80, NULL, 0, 40, 40), REMAPPR_CONFIG_OK, "both halves");
	zassert_equal(geometry(97, NULL, 0, 40, 40), REMAPPR_CONFIG_OK,
		      "both halves and room for a module");
	zassert_equal(geometry(80, NULL, 0, 40, 80), REMAPPR_CONFIG_ERR_BOUNDS,
		      "a 40-key module on an 80-key board");
}

ZTEST(cluster_sides, test_geometry_bad_layer_table)
{
	struct bb b;

	bb_init(&b);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_check_geometry(b.buf, b.len, 17, 17),
		      REMAPPR_CONFIG_ERR_MISSING);
	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_LAYER, 1);
	bb_put16(&b, 1);
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_check_geometry(b.buf, b.len, 17, 17),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}
