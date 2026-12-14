/*
 * Cluster latency histograms: log2 µs buckets (lib/node_proto/include/remappr/cluster_latency.h).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/cluster_latency.h>

uint8_t remappr_lat_bucket(uint32_t us)
{
	uint8_t k = 0U;

	while (k < REMAPPR_LAT_BUCKETS - 1U && us >= (1UL << (REMAPPR_LAT_FIRST_LOG2 + k))) {
		k++;
	}
	return k;
}

void remappr_lat_add(struct remappr_lat_hist *h, uint32_t us)
{
	uint16_t *c = &h->n[remappr_lat_bucket(us)];

	if (*c != UINT16_MAX) {
		(*c)++;
	}
}

uint32_t remappr_lat_percentile_us(const struct remappr_lat_hist *h, uint8_t pct)
{
	uint32_t total = 0U;

	for (uint8_t k = 0U; k < REMAPPR_LAT_BUCKETS; k++) {
		total += h->n[k];
	}
	if (total == 0U) {
		return 0U;
	}
	/* The smallest count that reaches pct percent, rounded up. */
	const uint32_t want = (total * pct + 99U) / 100U;
	uint32_t seen = 0U;

	for (uint8_t k = 0U; k < REMAPPR_LAT_BUCKETS - 1U; k++) {
		seen += h->n[k];
		if (seen >= want) {
			return 1UL << (REMAPPR_LAT_FIRST_LOG2 + k);
		}
	}
	return UINT32_MAX;
}
