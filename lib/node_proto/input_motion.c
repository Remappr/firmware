/*
 * Remappr node-bus MOTION / SCROLL / AXIS input records (any-device clusters,
 * docs/plans/universal-device-model.md §9.2): what the fixed 6-byte INPUT_EVENT
 * record's input_id and seq carry for each kind. Pure C, no Zephyr dependency.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/node_proto.h>

static int8_t take_i8(int32_t *acc)
{
	int32_t v = *acc;

	if (v > INT8_MAX) {
		v = INT8_MAX;
	} else if (v < INT8_MIN) {
		v = INT8_MIN;
	}
	*acc -= v;
	return (int8_t)v;
}

static bool is_pair_kind(uint8_t kind)
{
	return kind == REMAPPR_INPUT_MOTION || kind == REMAPPR_INPUT_SCROLL;
}

int remappr_input_pair_pack(uint8_t kind, int32_t *hi, int32_t *lo,
			    struct remappr_input_event *ev)
{
	if (hi == NULL || lo == NULL || ev == NULL || !is_pair_kind(kind)) {
		return REMAPPR_NP_EINVAL;
	}
	const uint8_t h = (uint8_t)take_i8(hi);
	const uint8_t l = (uint8_t)take_i8(lo);

	ev->kind = kind;
	ev->pressed = false;
	ev->input_id = (uint16_t)(((uint16_t)h << 8) | l);
	return REMAPPR_NP_OK;
}

int remappr_input_pair_unpack(const struct remappr_input_event *ev, int8_t *hi,
			      int8_t *lo)
{
	if (ev == NULL || hi == NULL || lo == NULL || !is_pair_kind(ev->kind)) {
		return REMAPPR_NP_EINVAL;
	}
	*hi = (int8_t)(uint8_t)(ev->input_id >> 8);
	*lo = (int8_t)(uint8_t)(ev->input_id & 0xFFU);
	return REMAPPR_NP_OK;
}

int remappr_input_axis_pack(uint8_t rank, int16_t value,
			    struct remappr_input_event *ev)
{
	if (ev == NULL || rank > REMAPPR_INPUT_AXIS_RANK_MAX) {
		return REMAPPR_NP_EINVAL;
	}
	ev->kind = REMAPPR_INPUT_AXIS;
	ev->pressed = false;
	ev->seq = rank;
	ev->input_id = (uint16_t)value;
	return REMAPPR_NP_OK;
}

int remappr_input_axis_unpack(const struct remappr_input_event *ev, uint8_t *rank,
			      int16_t *value)
{
	if (ev == NULL || rank == NULL || value == NULL ||
	    ev->kind != REMAPPR_INPUT_AXIS) {
		return REMAPPR_NP_EINVAL;
	}
	*rank = ev->seq;
	*value = (int16_t)ev->input_id;
	return REMAPPR_NP_OK;
}
