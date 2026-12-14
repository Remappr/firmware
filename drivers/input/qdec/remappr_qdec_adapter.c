// Pattern check: Adapter (Tier 1) — extended — registers Zephyr's stock gpio-qdec under the part registry, as drivers/input/kbd_matrix/remappr_kbd_matrix_adapter.c does for the matrix.
/*
 * Rotary encoder (Zephyr's stock gpio-qdec) — part adapter. An encoder has no
 * runtime setting the stock driver can change (its steps-per-period is a
 * devicetree value), so the part lists none: what it gives is the encoder's
 * identity. Each gpio-qdec node is one ENCODER part, ranked in devicetree
 * order, and a personality names "encoder N" by the device an input event came
 * from (remappr_part_class_rank) instead of by the relative axis it reports —
 * so two encoders on the same axis code are still two encoders.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#define DT_DRV_COMPAT gpio_qdec

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>

#include <remappr/part_registry.h>

static const struct remappr_part_desc qdec_desc = {
	.name = "Encoder",
	.cls = REMAPPR_SENSOR_CLASS_ENCODER,
};

static bool qdec_ready(const struct device *dev)
{
	return device_is_ready(dev);
}

/* No settings: the subsystem never asks for one (the descriptor lists none). */
static int qdec_get(const struct device *dev, uint8_t ch, uint8_t id, int32_t *value)
{
	ARG_UNUSED(ch);
	ARG_UNUSED(dev);
	ARG_UNUSED(id);
	ARG_UNUSED(value);
	return -EINVAL;
}

static int qdec_set(const struct device *dev, uint8_t ch, uint8_t id, int32_t value, int32_t *applied)
{
	ARG_UNUSED(ch);
	ARG_UNUSED(dev);
	ARG_UNUSED(id);
	ARG_UNUSED(value);
	ARG_UNUSED(applied);
	return -EINVAL;
}

static const struct remappr_part_api qdec_api = {
	.ready = qdec_ready,
	.get = qdec_get,
	.set = qdec_set,
};

/* ---- one registry entry per encoder on the board ---------------------------------------- */

#define QDEC_PART(n)                                                                               \
	REMAPPR_PART_DEFINE(qdec_part_##n, .desc = &qdec_desc, .dev = DEVICE_DT_INST_GET(n),       \
			    .api = &qdec_api);

DT_INST_FOREACH_STATUS_OKAY(QDEC_PART)
