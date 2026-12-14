/*
 * Relayed control request timing counters (subsys/remappr/relay_timing/include/remappr/relay_timing.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>

#include <remappr/relay_timing.h>

/* Legs are counted from several threads and ISRs (radio, SPI, USB). */
static struct k_spinlock lock;
static struct remappr_relay_timing legs[REMAPPR_RELAY_LEG_COUNT];

uint32_t remappr_relay_timing_stamp(void)
{
	uint32_t c = k_cycle_get_32();

	return (c != 0U) ? c : 1U;
}

void remappr_relay_timing_end(uint8_t leg, uint32_t stamp)
{
	if (stamp != 0U) {
		/* Unsigned cycle delta: wrap-safe for any leg under one counter period. */
		remappr_relay_timing_add(leg, k_cyc_to_us_floor32(k_cycle_get_32() - stamp));
	}
}

void remappr_relay_timing_add(uint8_t leg, uint32_t us)
{
	if (leg == 0U || leg >= REMAPPR_RELAY_LEG_COUNT) {
		return;
	}

	k_spinlock_key_t key = k_spin_lock(&lock);
	struct remappr_relay_timing *t = &legs[leg];

	if (t->n != UINT16_MAX) {
		if (t->n == 0U || us < t->min_us) {
			t->min_us = us;
		}
		if (us > t->max_us) {
			t->max_us = us;
		}
		t->sum_us += us;
		t->n++;
		remappr_lat_add(&t->hist, us);
	}
	k_spin_unlock(&lock, key);
}

int remappr_relay_timing_get(uint8_t leg, struct remappr_relay_timing *out, bool clear)
{
	if (leg == 0U || leg >= REMAPPR_RELAY_LEG_COUNT) {
		return -EINVAL;
	}

	k_spinlock_key_t key = k_spin_lock(&lock);

	*out = legs[leg];
	if (clear) {
		memset(&legs[leg], 0, sizeof(legs[leg]));
	}
	k_spin_unlock(&lock, key);
	return 0;
}

size_t remappr_relay_timing_encode(uint8_t leg, bool clear, uint8_t *buf, size_t cap)
{
	struct remappr_relay_timing t;

	if (cap < REMAPPR_RELAY_TIMING_LEN || remappr_relay_timing_get(leg, &t, clear) != 0) {
		return 0U;
	}
	buf[0] = REMAPPR_RELAY_TIMING_VERSION;
	buf[1] = leg;
	sys_put_le16(t.n, &buf[2]);
	sys_put_le32(t.min_us, &buf[4]);
	sys_put_le32(t.n ? (uint32_t)(t.sum_us / t.n) : 0U, &buf[8]);
	sys_put_le32(t.max_us, &buf[12]);
	for (size_t k = 0; k < REMAPPR_LAT_BUCKETS; k++) {
		sys_put_le16(t.hist.n[k], &buf[16U + 2U * k]);
	}
	return REMAPPR_RELAY_TIMING_LEN;
}
