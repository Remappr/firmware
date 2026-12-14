/*
 * Host values store (display part design §4): numbers, the ticking time, text
 * in pieces, expiry, slots and bad input.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

// pattern-check: skip ztest cases, one assertion group per behavior

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <remappr/host_values.h>

#define TTL 5000U

static struct remappr_host_store st;

static void before(void *f)
{
	ARG_UNUSED(f);
	remappr_host_store_init(&st, TTL);
}

static const uint8_t *le32(int32_t v)
{
	static uint8_t b[4];

	b[0] = (uint8_t)v;
	b[1] = (uint8_t)(v >> 8);
	b[2] = (uint8_t)(v >> 16);
	b[3] = (uint8_t)(v >> 24);
	return b;
}

ZTEST(host_store, test_number_and_expiry)
{
	struct remappr_host_value v;

	zassert_equal(remappr_host_store_get(&st, REMAPPR_HOST_KEY_CPU, 0, &v), -ENODATA);
	zassert_equal(remappr_host_store_set(&st, REMAPPR_HOST_KEY_CPU, REMAPPR_HOST_INT, 0, 4,
					     le32(37), 4, 1000),
		      1);
	zassert_ok(remappr_host_store_get(&st, REMAPPR_HOST_KEY_CPU, 1000 + TTL, &v));
	zassert_equal(v.num, 37);
	zassert_equal(remappr_host_store_get(&st, REMAPPR_HOST_KEY_CPU, 1001 + TTL, &v), -ENODATA,
		      "no refresh: gone");
}

ZTEST(host_store, test_time_ticks)
{
	struct remappr_host_value v;

	zassert_equal(remappr_host_store_set(&st, REMAPPR_HOST_KEY_TIME, REMAPPR_HOST_TIME, 0, 4,
					     le32(45240), 4, 2000),
		      1);
	zassert_ok(remappr_host_store_get(&st, REMAPPR_HOST_KEY_TIME, 2000 + 61500, &v));
	zassert_equal(v.num, 45240 + 61, "ticks on from its set time");
	zassert_ok(remappr_host_store_get(&st, REMAPPR_HOST_KEY_TIME, 2000 + 3600000, &v),
		   "the time lives past the short TTL");
}

ZTEST(host_store, test_text_in_pieces)
{
	struct remappr_host_value v;
	const char *s = "Now playing: a long title";
	const uint8_t total = (uint8_t)strlen(s);
	const uint8_t k = REMAPPR_HOST_KEY_MEDIA_TITLE;

	zassert_equal(remappr_host_store_set(&st, k, REMAPPR_HOST_TEXT, 0, total,
					     (const uint8_t *)s, 20, 0),
		      0, "held until the rest arrives");
	zassert_equal(remappr_host_store_get(&st, k, 0, &v), -ENODATA);
	zassert_equal(remappr_host_store_set(&st, k, REMAPPR_HOST_TEXT, 20, total,
					     (const uint8_t *)s + 20, total - 20, 0),
		      1);
	zassert_ok(remappr_host_store_get(&st, k, 0, &v));
	zassert_equal(v.len, total);
	zassert_mem_equal(v.text, s, total);

	/* A piece out of order is refused; a new off 0 starts again. */
	zassert_equal(remappr_host_store_set(&st, k, REMAPPR_HOST_TEXT, 4, 8,
					     (const uint8_t *)"abcd", 4, 0),
		      -EINVAL);
	zassert_equal(remappr_host_store_set(&st, k, REMAPPR_HOST_TEXT, 0, 2,
					     (const uint8_t *)"ok", 2, 0),
		      1);
	zassert_ok(remappr_host_store_get(&st, k, 0, &v));
	zassert_equal(v.len, 2);
}

ZTEST(host_store, test_slots)
{
	struct remappr_host_value v;

	for (uint8_t k = 1; k <= REMAPPR_HOST_SLOTS; k++) {
		zassert_equal(remappr_host_store_set(&st, k, REMAPPR_HOST_INT, 0, 4, le32(k), 4, 0),
			      1);
	}
	zassert_equal(remappr_host_store_set(&st, 0x30, REMAPPR_HOST_INT, 0, 4, le32(1), 4, 10),
		      -ENOSPC, "every slot holds a live value");
	zassert_equal(remappr_host_store_set(&st, 0x30, REMAPPR_HOST_INT, 0, 4, le32(1), 4,
					     TTL + 10),
		      1, "an expired slot is reused");
	zassert_ok(remappr_host_store_get(&st, 0x30, TTL + 10, &v));

	remappr_host_store_clear(&st);
	zassert_equal(remappr_host_store_get(&st, 0x30, TTL + 10, &v), -ENODATA);
}

ZTEST(host_store, test_bad_input)
{
	const uint8_t d[REMAPPR_HOST_DATA_MAX + 1] = {0};

	zassert_equal(remappr_host_store_set(&st, 0, REMAPPR_HOST_INT, 0, 4, d, 4, 0), -EINVAL);
	zassert_equal(remappr_host_store_set(&st, 0x40, REMAPPR_HOST_INT, 0, 4, d, 4, 0), -EINVAL);
	zassert_equal(remappr_host_store_set(&st, 1, 9, 0, 4, d, 4, 0), -EINVAL, "type");
	zassert_equal(remappr_host_store_set(&st, 1, REMAPPR_HOST_INT, 0, 4, d, 3, 0), -EINVAL);
	zassert_equal(remappr_host_store_set(&st, 1, REMAPPR_HOST_TEXT, 0, 100, d, 4, 0), -EINVAL,
		      "longer than the text max");
	zassert_equal(remappr_host_store_set(&st, 1, REMAPPR_HOST_TEXT, 0, 30, d, sizeof(d), 0),
		      -EINVAL, "piece longer than one SET carries");
}

ZTEST_SUITE(host_store, NULL, NULL, before, NULL, NULL);
