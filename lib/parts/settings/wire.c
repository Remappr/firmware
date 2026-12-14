// Pattern check: no GoF pattern (-) — rejected — fixed byte layouts written with bounds checks, one encoder per reply.
/*
 * Remappr parts — the PART-namespace reply bodies (ns_version 1,
 * docs/protocols/part-wire-v1.md). Every reply starts with a version byte; a reader
 * stops where a newer firmware may append. Little-endian.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <remappr/byte_order.h>
#include <remappr/part.h>

#define REPLY_VERSION 1U
/* GET_PARTS and GET_SETTING grew a channel at ns_version 1. */
#define REPLY_VERSION_CH 2U

#define SENSORS_HDR_LEN  3U /* ver | total | n                                      */
#define SENSOR_REC_LEN   10U /* index | class | u16 model | channels | 3 counts | io | name_len */
#define SETTING_HDR_LEN  14U /* ver | id | type | flags | unit | ch | value | default */
#define SETTING_INT_LEN  12U /* min | max | step                                */
#define SETTING_ENUM_LEN 3U  /* n | gated_mask | procedure, plus n codes        */
#define PROC_HDR_LEN     4U  /* ver | id | phases | flags                       */
#define STATUS_LEN       9U /* ver | state | phase | u16 progress | u16 total | result | flags */
#define METRICS_HDR_LEN  2U
#define METRIC_REC_LEN   9U
#define IO_REC_LEN       8U
#define SUGGEST_REC_LEN  5U

static uint8_t name_len(const char *name)
{
	uint8_t n = 0U;

	while (name != NULL && n < REMAPPR_PART_NAME_MAX && name[n] != '\0') {
		n++;
	}
	return n;
}

static uint8_t option_count(const struct remappr_part_setting *s)
{
	return (s->option_count > REMAPPR_PART_OPTIONS_MAX) ? (uint8_t)REMAPPR_PART_OPTIONS_MAX
							     : s->option_count;
}

/* u8 length then the name; @return bytes written. */
static size_t put_name(uint8_t *p, const char *name)
{
	const uint8_t n = name_len(name);

	p[0] = n;
	if (n > 0U) {
		memcpy(&p[1], name, n);
	}
	return 1U + n;
}

int remappr_part_enc_sensors(const struct remappr_part_desc *const *sensors,
			       uint8_t count, uint8_t first, uint8_t *buf, size_t cap,
			       uint16_t *len)
{
	if (cap < SENSORS_HDR_LEN) {
		return -ENOSPC;
	}

	size_t off = SENSORS_HDR_LEN;
	uint8_t n = 0U;

	for (uint16_t i = first; i < count; i++, n++) {
		const struct remappr_part_desc *d = sensors[i];
		const size_t need = SENSOR_REC_LEN + name_len(d->name);

		if (off + need > cap) {
			break;
		}
		buf[off] = (uint8_t)i;
		buf[off + 1U] = d->cls;
		wr_u16(&buf[off + 2U], d->model_id);
		buf[off + 4U] = remappr_part_channels(d);
		buf[off + 5U] = d->setting_count;
		buf[off + 6U] = d->procedure_count;
		buf[off + 7U] = d->metric_count;
		buf[off + 8U] = d->io_count;
		off += 9U + put_name(&buf[off + 9U], d->name);
	}
	if (first < count && n == 0U) {
		return -ENOSPC;
	}
	buf[0] = REPLY_VERSION_CH;
	buf[1] = count;
	buf[2] = n;
	*len = (uint16_t)off;
	return 0;
}

/* The type-specific middle of a setting reply; @return bytes written. */
static size_t put_type_part(uint8_t *p, const struct remappr_part_setting *s)
{
	if (s->type == REMAPPR_PART_TYPE_INT) {
		wr_u32(&p[0], (uint32_t)s->min);
		wr_u32(&p[4], (uint32_t)s->max);
		wr_u32(&p[8], (uint32_t)s->step);
		return SETTING_INT_LEN;
	}
	if (s->type != REMAPPR_PART_TYPE_ENUM) {
		return 0U;
	}

	const uint8_t n = option_count(s);

	p[0] = n;
	memcpy(&p[1], s->options, n);
	p[1U + n] = s->gated_mask;
	p[2U + n] = s->procedure;
	return SETTING_ENUM_LEN + n;
}

static size_t type_part_len(const struct remappr_part_setting *s)
{
	if (s->type == REMAPPR_PART_TYPE_INT) {
		return SETTING_INT_LEN;
	}
	if (s->type == REMAPPR_PART_TYPE_ENUM) {
		return SETTING_ENUM_LEN + option_count(s);
	}
	return 0U;
}

int remappr_part_enc_setting(const struct remappr_part_setting *s, uint8_t ch,
			       int32_t value, int32_t dflt, uint8_t *buf, size_t cap,
			       uint16_t *len)
{
	const size_t need = SETTING_HDR_LEN + type_part_len(s) + 1U + name_len(s->name);

	if (cap < need) {
		return -ENOSPC;
	}
	buf[0] = REPLY_VERSION_CH;
	buf[1] = s->id;
	buf[2] = s->type;
	buf[3] = s->flags;
	buf[4] = s->unit;
	buf[5] = ch;
	wr_u32(&buf[6], (uint32_t)value);
	wr_u32(&buf[10], (uint32_t)dflt);

	size_t off = SETTING_HDR_LEN + put_type_part(&buf[SETTING_HDR_LEN], s);

	off += put_name(&buf[off], s->name);
	*len = (uint16_t)off;
	return 0;
}

int remappr_part_enc_procedure(const struct remappr_part_procedure *p,
				 uint8_t *buf, size_t cap, uint16_t *len)
{
	const size_t need = PROC_HDR_LEN + 1U + name_len(p->name);

	if (cap < need) {
		return -ENOSPC;
	}
	buf[0] = REPLY_VERSION;
	buf[1] = p->id;
	buf[2] = p->phases;
	buf[3] = p->flags;
	*len = (uint16_t)(PROC_HDR_LEN + put_name(&buf[PROC_HDR_LEN], p->name));
	return 0;
}

int remappr_part_enc_status(const struct remappr_part_status *st, uint8_t *buf,
			      size_t cap, uint16_t *len)
{
	if (cap < STATUS_LEN) {
		return -ENOSPC;
	}
	buf[0] = REPLY_VERSION;
	buf[1] = st->state;
	buf[2] = st->phase;
	wr_u16(&buf[3], st->progress);
	wr_u16(&buf[5], st->total);
	buf[7] = st->result;
	buf[8] = st->flags;
	*len = STATUS_LEN;
	return 0;
}

int remappr_part_enc_metrics(const struct remappr_part_desc *desc,
			       const int32_t *values, uint8_t *buf, size_t cap,
			       uint16_t *len)
{
	const size_t need = METRICS_HDR_LEN + (size_t)desc->metric_count * METRIC_REC_LEN;

	if (cap < need) {
		return -ENOSPC;
	}
	buf[0] = REPLY_VERSION;
	buf[1] = desc->metric_count;

	uint8_t *p = &buf[METRICS_HDR_LEN];

	for (uint8_t i = 0; i < desc->metric_count; i++, p += METRIC_REC_LEN) {
		p[0] = desc->metrics[i].id;
		wr_u32(&p[1], (uint32_t)values[i]);
		wr_u32(&p[5], (uint32_t)desc->metrics[i].max);
	}
	*len = (uint16_t)need;
	return 0;
}

int remappr_part_enc_applied(int32_t applied, uint8_t *buf, size_t cap,
			       uint16_t *len)
{
	if (cap < 4U) {
		return -ENOSPC;
	}
	wr_u32(buf, (uint32_t)applied);
	*len = 4U;
	return 0;
}

int remappr_part_enc_io(const struct remappr_part_desc *desc, uint8_t first,
			  uint8_t *buf, size_t cap, uint16_t *len)
{
	if (cap < SENSORS_HDR_LEN) {
		return -ENOSPC;
	}

	size_t off = SENSORS_HDR_LEN;
	uint8_t n = 0U;

	for (uint16_t i = first; i < desc->io_count && off + IO_REC_LEN <= cap; i++, n++) {
		const struct remappr_part_io *io = &desc->io[i];

		buf[off] = io->kind;
		buf[off + 1U] = io->first_ch;
		buf[off + 2U] = io->count;
		buf[off + 3U] = io->flags;
		wr_u16(&buf[off + 4U], io->a);
		wr_u16(&buf[off + 6U], io->b);
		off += IO_REC_LEN;
	}
	buf[0] = REPLY_VERSION;
	buf[1] = desc->io_count;
	buf[2] = n;
	*len = (uint16_t)off;
	return 0;
}

int remappr_part_enc_suggestions(const struct remappr_part_suggestion *sg, uint8_t n,
				   uint8_t *buf, size_t cap, uint16_t *len)
{
	const size_t need = 2U + (size_t)n * SUGGEST_REC_LEN;

	if (cap < need) {
		return -ENOSPC;
	}
	buf[0] = REPLY_VERSION;
	buf[1] = n;
	for (uint8_t i = 0; i < n; i++) {
		buf[2U + i * SUGGEST_REC_LEN] = sg[i].id;
		wr_u32(&buf[3U + i * SUGGEST_REC_LEN], (uint32_t)sg[i].value);
	}
	*len = (uint16_t)need;
	return 0;
}
