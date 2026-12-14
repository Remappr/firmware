// Pattern check: no GoF pattern (-) — rejected — fixed-slot store with injected time; per-type set is a small Dispatch Map (Tier 0).
/*
 * Remappr host values: the store (lib/host_values/include/remappr/host_values.h). Pure C, the
 * time passed in, unit-tested on native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <remappr/host_values.h>

void remappr_host_store_init(struct remappr_host_store *st, uint32_t ttl_ms)
{
	memset(st, 0, sizeof(*st));
	st->ttl_ms = ttl_ms;
}

void remappr_host_store_clear(struct remappr_host_store *st)
{
	remappr_host_store_init(st, st->ttl_ms);
}

static uint32_t ttl_of(const struct remappr_host_store *st, const struct remappr_host_slot *s)
{
	return (s->type == REMAPPR_HOST_TIME) ? REMAPPR_HOST_TIME_TTL_MS : st->ttl_ms;
}

static bool expired(const struct remappr_host_store *st, const struct remappr_host_slot *s,
		    uint32_t now_ms)
{
	return (uint32_t)(now_ms - s->set_ms) > ttl_of(st, s);
}

static struct remappr_host_slot *find(struct remappr_host_store *st, uint8_t key)
{
	for (size_t i = 0; i < REMAPPR_HOST_SLOTS; i++) {
		if (st->slots[i].used && st->slots[i].key == key) {
			return &st->slots[i];
		}
	}
	return NULL;
}

/* The slot of @p key: its own, else a free one, else one whose value expired. */
static struct remappr_host_slot *slot_for(struct remappr_host_store *st, uint8_t key,
					  uint32_t now_ms)
{
	struct remappr_host_slot *s = find(st, key);

	for (size_t i = 0; s == NULL && i < REMAPPR_HOST_SLOTS; i++) {
		if (!st->slots[i].used || expired(st, &st->slots[i], now_ms)) {
			s = &st->slots[i];
		}
	}
	return s;
}

static int put(struct remappr_host_store *st, uint8_t key, uint8_t type, int32_t num,
	       const char *text, uint8_t len, uint32_t now_ms)
{
	struct remappr_host_slot *s = slot_for(st, key, now_ms);

	if (s == NULL) {
		return -ENOSPC;
	}
	*s = (struct remappr_host_slot){
		.used = true, .key = key, .type = type, .len = len, .num = num, .set_ms = now_ms,
	};
	if (len > 0U) {
		memcpy(s->text, text, len);
	}
	return 1;
}

static int set_number(struct remappr_host_store *st, uint8_t key, uint8_t type, uint8_t off,
		      uint8_t total, const uint8_t *data, size_t len, uint32_t now_ms)
{
	if (off != 0U || total != 4U || len != 4U) {
		return -EINVAL;
	}
	const int32_t v = (int32_t)((uint32_t)data[0] | ((uint32_t)data[1] << 8) |
				    ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24));

	return put(st, key, type, v, NULL, 0U, now_ms);
}

/* A TEXT piece: off 0 starts the value, the rest must follow in order. */
static int set_text(struct remappr_host_store *st, uint8_t key, uint8_t type, uint8_t off,
		    uint8_t total, const uint8_t *data, size_t len, uint32_t now_ms)
{
	if (total > REMAPPR_HOST_TEXT_MAX || (size_t)off + len > total) {
		return -EINVAL;
	}
	if (off == 0U) {
		st->stage_key = key;
		st->stage_total = total;
		st->stage_got = 0U;
	}
	if (st->stage_key != key || st->stage_total != total || st->stage_got != off) {
		return -EINVAL; /* a piece out of order: send the value again from 0 */
	}
	memcpy(&st->stage[off], data, len);
	st->stage_got = (uint8_t)(off + len);
	if (st->stage_got < total) {
		return 0;
	}
	st->stage_key = 0U;
	return put(st, key, type, 0, st->stage, total, now_ms);
}

/* Type -> its setter (Dispatch Map). */
static int (*const setters[])(struct remappr_host_store *st, uint8_t key, uint8_t type,
			      uint8_t off, uint8_t total, const uint8_t *data, size_t len,
			      uint32_t now_ms) = {
	[REMAPPR_HOST_INT] = set_number,
	[REMAPPR_HOST_TEXT] = set_text,
	[REMAPPR_HOST_TIME] = set_number,
};

int remappr_host_store_set(struct remappr_host_store *st, uint8_t key, uint8_t type, uint8_t off,
			   uint8_t total, const uint8_t *data, size_t len, uint32_t now_ms)
{
	if (key == 0U || key > REMAPPR_HOST_KEY_MAX || len > REMAPPR_HOST_DATA_MAX ||
	    type >= sizeof(setters) / sizeof(setters[0])) {
		return -EINVAL;
	}
	return setters[type](st, key, type, off, total, data, len, now_ms);
}

int remappr_host_store_get(const struct remappr_host_store *st, uint8_t key, uint32_t now_ms,
			   struct remappr_host_value *out)
{
	const struct remappr_host_slot *s = find((struct remappr_host_store *)st, key);

	if (s == NULL || expired(st, s, now_ms)) {
		return -ENODATA;
	}
	*out = (struct remappr_host_value){
		.type = s->type, .num = s->num, .len = s->len, .text = s->text,
	};
	if (s->type == REMAPPR_HOST_TIME) {
		out->num = (int32_t)((uint32_t)s->num + (now_ms - s->set_ms) / 1000U);
	}
	return 0;
}
