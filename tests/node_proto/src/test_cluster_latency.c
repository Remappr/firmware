/*
 * §11.1 latency histogram: log2 µs buckets, saturation, percentiles.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/cluster_latency.h>

ZTEST_SUITE(cluster_latency, NULL, NULL, NULL, NULL, NULL);

ZTEST(cluster_latency, test_buckets)
{
	zassert_equal(remappr_lat_bucket(0U), 0U);
	zassert_equal(remappr_lat_bucket(127U), 0U);
	zassert_equal(remappr_lat_bucket(128U), 1U);
	zassert_equal(remappr_lat_bucket(1999U), 4U, "1-2 ms is < 2048");
	zassert_equal(remappr_lat_bucket(131071U), 10U);
	zassert_equal(remappr_lat_bucket(131072U), 11U, "the last bucket takes the rest");
	zassert_equal(remappr_lat_bucket(UINT32_MAX), 11U);
}

ZTEST(cluster_latency, test_percentiles)
{
	struct remappr_lat_hist h = {0};

	zassert_equal(remappr_lat_percentile_us(&h, 99U), 0U, "empty");
	for (int i = 0; i < 98; i++) {
		remappr_lat_add(&h, 300U); /* < 512 */
	}
	remappr_lat_add(&h, 1500U);   /* < 2048 */
	remappr_lat_add(&h, 200000U); /* overflow */
	zassert_equal(remappr_lat_percentile_us(&h, 50U), 512U);
	zassert_equal(remappr_lat_percentile_us(&h, 98U), 512U);
	zassert_equal(remappr_lat_percentile_us(&h, 99U), 2048U);
	zassert_equal(remappr_lat_percentile_us(&h, 100U), UINT32_MAX);
}

ZTEST(cluster_latency, test_saturates)
{
	struct remappr_lat_hist h = {.n = {[3] = UINT16_MAX}};

	remappr_lat_add(&h, 600U);
	zassert_equal(h.n[3], UINT16_MAX, "counts stop at the top");
}
