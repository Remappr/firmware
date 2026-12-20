/*
 * MOUSE decode suite (§4b): TBL_MOUSE expands into a remappr_mouse_config
 * (cpi + auto-layer timeout + acceleration curve), an absent table leaves the
 * pointer on its built-in defaults, a header-only table carries no accel
 * points, and the final gate rejects an oversized curve or a truncated frame
 * (§21).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include "blob_builder.h"
#include <zephyr/ztest.h>

ZTEST_SUITE(mouse_decode, NULL, NULL, NULL, NULL, NULL);

static struct remappr_mouse_accel_point accel_pool[8];

/* 2 accel points: (100 -> 1.00x), (400 -> 1.80x). Flat [speed, mult] pairs. */
static const uint16_t two_points[2 * 2] = {100, 100, 400, 180};

ZTEST(mouse_decode, test_decode_full)
{
	struct bb b;
	struct remappr_mouse_config cfg;

	bb_init(&b);
	bb_mouse(&b, 1600, 400, 0, two_points, 2);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_OK);
	zassert_equal(cfg.cpi, 1600);
	zassert_equal(cfg.auto_layer_timeout_ms, 400);
	zassert_equal(cfg.accel_point_count, 2);
	zassert_not_null(cfg.accel);
	zassert_equal(cfg.accel[0].speed_in, 100);
	zassert_equal(cfg.accel[0].mult_x100, 100);
	zassert_equal(cfg.accel[1].speed_in, 400);
	zassert_equal(cfg.accel[1].mult_x100, 180); /* 1.80x */
}

ZTEST(mouse_decode, test_absent_table_keeps_defaults)
{
	struct bb b;
	struct remappr_mouse_config cfg;

	/* A blob with a LAYER table but no MOUSE table. */
	bb_init(&b);
	bb_layer(&b, 1, 1, 200, 0);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_OK);
	zassert_equal(cfg.cpi, 0, "absent table leaves cpi 0 (built-in default)");
	zassert_equal(cfg.accel_point_count, 0);
	zassert_is_null(cfg.accel);
}

ZTEST(mouse_decode, test_header_only_no_accel)
{
	struct bb b;
	struct remappr_mouse_config cfg;

	bb_init(&b);
	bb_mouse(&b, 800, 0, 0, NULL, 0);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_OK);
	zassert_equal(cfg.cpi, 800);
	zassert_equal(cfg.accel_point_count, 0);
	zassert_is_null(cfg.accel, "no accel points -> NULL curve");
}

ZTEST(mouse_decode, test_accel_exceeds_pool)
{
	struct bb b;
	struct remappr_mouse_config cfg;
	static const uint16_t three[3 * 2] = {10, 100, 20, 120, 30, 140};

	bb_init(&b);
	bb_mouse(&b, 1000, 0, 0, three, 3);
	bb_finalize(&b, 2, 1, 1);

	/* Pool of only 2 points can't hold a 3-point curve. */
	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool, 2,
						  &cfg),
		      REMAPPR_CONFIG_ERR_BOUNDS);
}

ZTEST(mouse_decode, test_truncated_points)
{
	struct bb b;
	struct remappr_mouse_config cfg;

	/* Hand-build a table claiming 2 accel points but carrying only 1. */
	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_MOUSE, 1);
	bb_put16(&b, 1600); /* cpi */
	bb_put16(&b, 0);    /* auto_layer_timeout_ms */
	bb_put8(&b, 2);     /* accel_point_count (lies) */
	bb_put8(&b, 0);     /* flags */
	bb_put16(&b, 100);  /* only one point: speed_in */
	bb_put16(&b, 100);  /*                 mult_x100 */
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);

	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}

/* ---- TBL_MOUSE version 2 (device-config plan, step 3) ---------------------- */

static const uint8_t swap_lr[8] = {1, 0, 2, 3, 4, 5, 6, 0xFF};

ZTEST(mouse_decode, test_v1_reads_v2_fields_as_identity)
{
	struct bb b;
	struct remappr_mouse_config cfg;

	bb_init(&b);
	bb_mouse(&b, 800, 0, 0x1F /* v1 reserved byte, junk */, NULL, 0);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_OK);
	zassert_equal(cfg.flags, 0, "v1 flags are reserved");
	zassert_equal(cfg.scroll_divisor, 0);
	for (uint8_t i = 0; i < 8; i++) {
		zassert_equal(cfg.button_map[i], i);
	}
}

ZTEST(mouse_decode, test_v2_full)
{
	struct bb b;
	struct remappr_mouse_config cfg;

	bb_init(&b);
	bb_mouse_v2(&b, 1200,
		    REMAPPR_MOUSE_FLAG_INVERT_Y | REMAPPR_MOUSE_FLAG_SWAP_XY | 0x80,
		    two_points, 2, 4, swap_lr);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_OK);
	zassert_equal(cfg.cpi, 1200);
	zassert_equal(cfg.flags,
		      REMAPPR_MOUSE_FLAG_INVERT_Y | REMAPPR_MOUSE_FLAG_SWAP_XY,
		      "unknown flag bits are dropped");
	zassert_equal(cfg.accel_point_count, 2);
	zassert_equal(cfg.accel[1].mult_x100, 180);
	zassert_equal(cfg.scroll_divisor, 4);
	zassert_mem_equal(cfg.button_map, swap_lr, sizeof(swap_lr));
}

ZTEST(mouse_decode, test_v2_bounds)
{
	struct bb b;
	struct remappr_mouse_config cfg;
	uint8_t bad_map[8] = {0, 1, 2, 3, 4, 5, 6, 8};

	bb_init(&b);
	bb_mouse_v2(&b, 800, 0, NULL, 0, 17, swap_lr);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_ERR_BOUNDS, "divisor above 16");

	bb_init(&b);
	bb_mouse_v2(&b, 800, 0, NULL, 0, 2, bad_map);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_ERR_BOUNDS, "map entry past button 8");
}

ZTEST(mouse_decode, test_v2_short_tail_and_version)
{
	struct bb b;
	struct remappr_mouse_config cfg;

	/* Version 2 without its tail. */
	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_MOUSE, 2);
	bb_put16(&b, 800);
	bb_put16(&b, 0);
	bb_put8(&b, 0);
	bb_put8(&b, 0);
	bb_put8(&b, 1); /* only the divisor */
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);

	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_MOUSE, 5); /* newer than this firmware */
	for (int i = 0; i < 30; i++) {
		bb_put8(&b, 0);
	}
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_ERR_TABLE_VER);
}

/* The TBL_MOUSE v2 payload the client compiler writes for
 * { cpi: 1600, invertY: true, scrollDivisor: 2, buttonMap: [1,0,2,3,4,5,6,null] }
 * (remapprClientFirmware src/config/__tests__/remappr.device.test.ts). */
ZTEST(mouse_decode, test_v2_golden)
{
	static const uint8_t payload[] = {
		0x40, 0x06, 0x00, 0x00, 0x00, 0x02,
		0x02, 0x00, 0x01, 0x00, 0x02, 0x03, 0x04, 0x05, 0x06, 0xFF,
	};
	static const uint8_t want_map[8] = {1, 0, 2, 3, 4, 5, 6, 0xFF};
	struct bb b;
	struct remappr_mouse_config cfg;

	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_MOUSE, 2);
	for (size_t i = 0; i < sizeof(payload); i++) {
		bb_put8(&b, payload[i]);
	}
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_OK);
	zassert_equal(cfg.cpi, 1600);
	zassert_equal(cfg.flags, REMAPPR_MOUSE_FLAG_INVERT_Y);
	zassert_equal(cfg.scroll_divisor, 2);
	zassert_mem_equal(cfg.button_map, want_map, sizeof(want_map));
}

/* ---- TBL_MOUSE version 3: DPI stages (input-layout plan §3) --------------- */

/* A v3 table: no curve, flags 0, identity button map, then @p tail (12 B). */
static void v3_blob(struct bb *b, uint16_t cpi, const uint8_t tail[12])
{
	bb_init(b);
	bb_table_begin(b, REMAPPR_TBL_MOUSE, 3);
	bb_put16(b, cpi);
	bb_put16(b, 0);
	bb_put8(b, 0);
	bb_put8(b, 0);
	bb_put8(b, 0); /* scroll divisor */
	bb_put8(b, 0);
	for (uint8_t i = 0; i < 8; i++) {
		bb_put8(b, i);
	}
	for (int i = 0; i < 12; i++) {
		bb_put8(b, tail[i]);
	}
	bb_table_end(b);
	bb_finalize(b, 2, 1, 1);
}

static int decode_v3(const uint8_t tail[12], struct remappr_mouse_config *cfg)
{
	struct bb b;

	v3_blob(&b, 800, tail);
	return remappr_config_decode_mouse(b.buf, b.len, accel_pool,
					   ARRAY_SIZE(accel_pool), cfg);
}

/* The TBL_MOUSE v3 payload the client compiler writes for
 * { dpiStages: [400, 800, 1600], dpiStage: 1 } (cpi = the starting stage;
 * remapprClientFirmware src/config/__tests__/remappr.device.test.ts). */
ZTEST(mouse_decode, test_v3_golden)
{
	static const uint8_t payload[] = {
		0x20, 0x03, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
		0x03, 0x01, 0x90, 0x01, 0x20, 0x03, 0x40, 0x06, 0x00, 0x00, 0x00, 0x00,
	};
	struct bb b;
	struct remappr_mouse_config cfg;

	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_MOUSE, 3);
	for (size_t i = 0; i < sizeof(payload); i++) {
		bb_put8(&b, payload[i]);
	}
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_OK);
	zassert_equal(cfg.cpi, 800);
	zassert_equal(cfg.dpi_stage_count, 3);
	zassert_equal(cfg.dpi_stage, 1);
	zassert_equal(cfg.dpi_stages[0], 400);
	zassert_equal(cfg.dpi_stages[2], 1600);
	zassert_equal(cfg.button_map[7], 7, "the v2 tail still reads");
}

ZTEST(mouse_decode, test_v3_no_stages)
{
	static const uint8_t tail[12] = {0};
	struct remappr_mouse_config cfg;

	zassert_equal(decode_v3(tail, &cfg), REMAPPR_CONFIG_OK);
	zassert_equal(cfg.dpi_stage_count, 0);
	zassert_equal(cfg.dpi_stage, 0);
}

ZTEST(mouse_decode, test_v3_bounds)
{
	static const uint8_t six[12] = {6, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0};
	static const uint8_t past[12] = {2, 2, 0x90, 0x01, 0x20, 0x03};
	static const uint8_t unset[12] = {2, 0, 0x90, 0x01, 0x00, 0x00};
	struct remappr_mouse_config cfg;

	zassert_equal(decode_v3(six, &cfg), REMAPPR_CONFIG_ERR_BOUNDS,
		      "more than five stages");
	zassert_equal(decode_v3(past, &cfg), REMAPPR_CONFIG_ERR_BOUNDS,
		      "starting stage past the list");
	zassert_equal(decode_v3(unset, &cfg), REMAPPR_CONFIG_ERR_BOUNDS,
		      "a listed stage of 0");
	zassert_equal(cfg.dpi_stage_count, 0, "a refusal leaves no stages");
	zassert_equal(cfg.button_map[1], 1, "and the identity map");
}

ZTEST(mouse_decode, test_v3_short_tail)
{
	struct bb b;
	struct remappr_mouse_config cfg;

	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_MOUSE, 3);
	for (int i = 0; i < 6 + 10 + 11; i++) { /* one byte short */
		bb_put8(&b, 0);
	}
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_ERR_TABLE_FRAME);
}

/* ---- TBL_MOUSE version 4: report rate (device JSON v2 F3) ----------------- */

ZTEST(mouse_decode, test_v4_report_rate)
{
	static const uint8_t tail[12] = {0};
	struct bb b;
	struct remappr_mouse_config cfg;

	v3_blob(&b, 800, tail);
	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_OK);
	zassert_equal(cfg.report_rate_hz, 0, "below v4 the rate is unpaced");

	bb_init(&b);
	bb_table_begin(&b, REMAPPR_TBL_MOUSE, 4);
	bb_put16(&b, 800);
	bb_put16(&b, 0);
	bb_put8(&b, 0);
	bb_put8(&b, 0);
	bb_put8(&b, 0); /* scroll divisor */
	bb_put8(&b, 0);
	for (uint8_t i = 0; i < 8; i++) {
		bb_put8(&b, i);
	}
	for (int i = 0; i < 12; i++) {
		bb_put8(&b, 0); /* no DPI stages */
	}
	bb_put16(&b, 500);
	bb_table_end(&b);
	bb_finalize(&b, 2, 1, 1);
	zassert_equal(remappr_config_decode_mouse(b.buf, b.len, accel_pool,
						  ARRAY_SIZE(accel_pool), &cfg),
		      REMAPPR_CONFIG_OK);
	zassert_equal(cfg.report_rate_hz, 500);
	zassert_equal(cfg.cpi, 800);
}
