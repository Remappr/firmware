/*
 * Rotary encoders as parts (drivers/input/qdec/remappr_qdec_adapter.c): every
 * gpio-qdec node is an ENCODER part, and its rank among them follows
 * devicetree order, so two encoders reporting the same axis code are still
 * encoder 0 and encoder 1 to a personality.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// pattern-check: skip ztest cases over the encoder part adapter, no abstraction

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/ztest.h>

#include <remappr/board_caps.h>
#include <remappr/part_registry.h>

static const struct device *const enc_a = DEVICE_DT_GET(DT_NODELABEL(enc_a));
static const struct device *const enc_b = DEVICE_DT_GET(DT_NODELABEL(enc_b));

ZTEST_SUITE(part_encoder, NULL, NULL, NULL, NULL, NULL);

ZTEST(part_encoder, test_every_encoder_is_a_part)
{
	zassert_equal(remappr_part_count(), 2);
	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		zassert_equal(remappr_part_at(i)->desc->cls, REMAPPR_SENSOR_CLASS_ENCODER);
		zassert_equal(remappr_part_at(i)->desc->setting_count, 0);
	}
}

ZTEST(part_encoder, test_rank_follows_devicetree_order_not_the_axis)
{
	zassert_equal(remappr_part_class_rank(enc_a, REMAPPR_SENSOR_CLASS_ENCODER), 0);
	zassert_equal(remappr_part_class_rank(enc_b, REMAPPR_SENSOR_CLASS_ENCODER), 1,
		      "same axis code, second encoder");
}

ZTEST(part_encoder, test_rank_of_anything_else)
{
	zassert_equal(remappr_part_class_rank(enc_a, REMAPPR_SENSOR_CLASS_MATRIX), -ENOENT,
		      "an encoder is no matrix");
	zassert_equal(remappr_part_class_rank(NULL, REMAPPR_SENSOR_CLASS_ENCODER), -ENOENT);
}

ZTEST(part_encoder, test_class_count)
{
	zassert_equal(remappr_part_class_count(REMAPPR_SENSOR_CLASS_ENCODER), 2);
	zassert_equal(remappr_part_class_count(REMAPPR_SENSOR_CLASS_MATRIX), 0);
}

/* The encoder cap comes from the registered parts, not from a list of
 * compatibles: the devicetree caps alone do not claim it. */
ZTEST(part_encoder, test_caps_from_parts)
{
	zassert_false(remappr_caps_has(remappr_board_caps(), REMAPPR_CAP_ENCODERS));
	zassert_true((remappr_caps_runtime() & REMAPPR_CAP_ENCODERS) != 0U);
	zassert_true((remappr_caps_runtime() & REMAPPR_CAP_MATRIX) == 0U);
}
