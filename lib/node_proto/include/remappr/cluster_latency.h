/*
 * Cluster latency histograms (docs/plans/universal-device-model.md §11.1, §5.10):
 * capture → arrival at the coordinator, per member, in log2 microsecond
 * buckets. Pure logic (lib/node_proto/cluster_latency.c, native_sim-tested);
 * the keyboard coordinator records into it and NS_CLUSTER GET_LATENCY serves it.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CLUSTER_LATENCY_H_
#define REMAPPR_CLUSTER_LATENCY_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Bucket count; bucket k counts latencies below 2^(FIRST_LOG2 + k) µs that no
 *  lower bucket took, and the last bucket counts everything above. */
#define REMAPPR_LAT_BUCKETS    12U
#define REMAPPR_LAT_FIRST_LOG2 7U /* bucket 0: < 128 µs */

/** One histogram; counts stop at UINT16_MAX. */
struct remappr_lat_hist {
	uint16_t n[REMAPPR_LAT_BUCKETS];
};

/** The bucket @p us falls in. */
uint8_t remappr_lat_bucket(uint32_t us);

/** Count one latency of @p us microseconds. */
void remappr_lat_add(struct remappr_lat_hist *h, uint32_t us);

/** The upper bound (µs) of the bucket holding the @p pct percentile (1..100):
 *  0 for an empty histogram, UINT32_MAX when it lands in the last bucket. */
uint32_t remappr_lat_percentile_us(const struct remappr_lat_hist *h, uint8_t pct);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CLUSTER_LATENCY_H_ */
