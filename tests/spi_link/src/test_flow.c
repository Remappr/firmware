/*
 * SPI link v2 control plane (§14): version handshake negotiation and per-class
 * credit accounting.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/spi_link.h>

ZTEST_SUITE(spi_link_flow, NULL, NULL, NULL, NULL, NULL);

ZTEST(spi_link_flow, test_version_roundtrip)
{
	struct remappr_spi_link_version v = {.min = 2, .max = 4, .caps = 0xBEEF};
	struct remappr_spi_link_version got;
	struct remappr_spi_link_frame f;
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	int n;

	n = remappr_spi_link_encode_version(buf, sizeof(buf), 0, &v);
	zassert_true(n > 0);
	zassert_equal(remappr_spi_link_decode(buf, n, &f), n);
	zassert_equal(f.type, REMAPPR_SPI_LINK_VERSION);
	zassert_equal(remappr_spi_link_parse_version(&f, &got), REMAPPR_SPI_LINK_OK);
	zassert_equal(got.min, 2);
	zassert_equal(got.max, 4);
	zassert_equal(got.caps, 0xBEEF);
}

ZTEST(spi_link_flow, test_negotiate_overlap)
{
	struct remappr_spi_link_version a = {.min = 2, .max = 5, .caps = 0xF0F0};
	struct remappr_spi_link_version b = {.min = 3, .max = 4, .caps = 0xFF00};
	uint16_t caps = 0;

	/* Highest version in [3,4] = 4; caps AND = 0xF000. */
	zassert_equal(remappr_spi_link_negotiate(&a, &b, &caps), 4);
	zassert_equal(caps, 0xF000);

	/* Symmetric. */
	zassert_equal(remappr_spi_link_negotiate(&b, &a, NULL), 4);
}

ZTEST(spi_link_flow, test_negotiate_disjoint)
{
	struct remappr_spi_link_version a = {.min = 2, .max = 2, .caps = 0};
	struct remappr_spi_link_version b = {.min = 3, .max = 5, .caps = 0};

	zassert_equal(remappr_spi_link_negotiate(&a, &b, NULL), -1);
	zassert_equal(remappr_spi_link_negotiate(&b, &a, NULL), -1);
}

ZTEST(spi_link_flow, test_negotiate_exact)
{
	struct remappr_spi_link_version self = {
		.min = REMAPPR_SPI_LINK_VERSION_MIN,
		.max = REMAPPR_SPI_LINK_VERSION_MAX,
		.caps = 0,
	};

	zassert_equal(remappr_spi_link_negotiate(&self, &self, NULL),
		      REMAPPR_SPI_LINK_PROTO_VERSION);
}

ZTEST(spi_link_flow, test_negotiate_readback_cap)
{
	struct remappr_spi_link_version v3 = {
		.min = 2, .max = 3, .caps = REMAPPR_SPI_LINK_CAP_READBACK,
	};
	struct remappr_spi_link_version v2 = {.min = 2, .max = 2, .caps = 0};
	uint16_t caps;

	/* Two v3 peers keep the read-back capability. */
	zassert_equal(remappr_spi_link_negotiate(&v3, &v3, &caps), 3);
	zassert_true((caps & REMAPPR_SPI_LINK_CAP_READBACK) != 0);

	/* v3 against a v2 peer negotiates down to 2 and ANDs read-back away. */
	zassert_equal(remappr_spi_link_negotiate(&v3, &v2, &caps), 2);
	zassert_false((caps & REMAPPR_SPI_LINK_CAP_READBACK) != 0);
}

ZTEST(spi_link_flow, test_short_id_roundtrip)
{
	struct remappr_spi_link_frame f;
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	uint16_t got;
	int n;

	n = remappr_spi_link_encode_short_id(buf, sizeof(buf), 3, 0x1234);
	zassert_true(n > 0);
	zassert_equal(remappr_spi_link_decode(buf, n, &f), n);
	zassert_equal(f.type, REMAPPR_SPI_LINK_SHORT_ID);
	zassert_equal(remappr_spi_link_parse_short_id(&f, &got),
		      REMAPPR_SPI_LINK_OK);
	zassert_equal(got, 0x1234);
}

ZTEST(spi_link_flow, test_err_counters_roundtrip)
{
	struct remappr_spi_link_err_counters ec = {
		.mic_fail = 0xDEADBEEF,
		.tx_chan_fail = 0x1234,
		.link_resync = 0x5678,
	};
	struct remappr_spi_link_err_counters got;
	struct remappr_spi_link_frame f;
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	int n;

	n = remappr_spi_link_encode_err_counters(buf, sizeof(buf), 7, &ec);
	zassert_true(n > 0);
	zassert_equal(remappr_spi_link_decode(buf, n, &f), n);
	zassert_equal(f.type, REMAPPR_SPI_LINK_ERR_COUNTERS);
	zassert_equal(remappr_spi_link_parse_err_counters(&f, &got),
		      REMAPPR_SPI_LINK_OK);
	zassert_equal(got.mic_fail, 0xDEADBEEF);
	zassert_equal(got.tx_chan_fail, 0x1234);
	zassert_equal(got.link_resync, 0x5678);
}

ZTEST(spi_link_flow, test_credits_take_and_empty)
{
	struct remappr_spi_link_credits c;

	remappr_spi_link_credits_init(&c);
	zassert_false(remappr_spi_link_credits_take(&c, REMAPPR_SPI_LINK_CLASS_INPUT));

	remappr_spi_link_credits_add(&c, REMAPPR_SPI_LINK_CLASS_INPUT, 2);
	zassert_true(remappr_spi_link_credits_take(&c, REMAPPR_SPI_LINK_CLASS_INPUT));
	zassert_true(remappr_spi_link_credits_take(&c, REMAPPR_SPI_LINK_CLASS_INPUT));
	zassert_false(remappr_spi_link_credits_take(&c, REMAPPR_SPI_LINK_CLASS_INPUT));

	/* Classes are independent. */
	remappr_spi_link_credits_add(&c, REMAPPR_SPI_LINK_CLASS_CTRL, 1);
	zassert_true(remappr_spi_link_credits_take(&c, REMAPPR_SPI_LINK_CLASS_CTRL));
}

ZTEST(spi_link_flow, test_credits_saturate)
{
	struct remappr_spi_link_credits c;

	remappr_spi_link_credits_init(&c);
	remappr_spi_link_credits_add(&c, REMAPPR_SPI_LINK_CLASS_INPUT, 0xFFFF);
	remappr_spi_link_credits_add(&c, REMAPPR_SPI_LINK_CLASS_INPUT, 100);
	zassert_equal(c.avail[REMAPPR_SPI_LINK_CLASS_INPUT], 0xFFFF);
}

ZTEST(spi_link_flow, test_credits_bad_class)
{
	struct remappr_spi_link_credits c;

	remappr_spi_link_credits_init(&c);
	remappr_spi_link_credits_add(&c, REMAPPR_SPI_LINK_CLASS_COUNT, 5); /* no-op */
	zassert_false(remappr_spi_link_credits_take(&c, REMAPPR_SPI_LINK_CLASS_COUNT));
}

ZTEST(spi_link_flow, test_credits_frame_roundtrip)
{
	struct remappr_spi_link_credits c;
	struct remappr_spi_link_credits got;
	struct remappr_spi_link_frame f;
	uint8_t buf[REMAPPR_SPI_LINK_FRAME_MAX];
	int n;

	remappr_spi_link_credits_init(&c);
	remappr_spi_link_credits_add(&c, REMAPPR_SPI_LINK_CLASS_INPUT, 0x1234);
	remappr_spi_link_credits_add(&c, REMAPPR_SPI_LINK_CLASS_CTRL, 0x0056);

	n = remappr_spi_link_encode_credits(buf, sizeof(buf), 9, &c);
	zassert_true(n > 0);
	zassert_equal(remappr_spi_link_decode(buf, n, &f), n);
	zassert_equal(f.type, REMAPPR_SPI_LINK_CREDITS);
	zassert_equal(remappr_spi_link_parse_credits(&f, &got), REMAPPR_SPI_LINK_OK);
	zassert_equal(got.avail[REMAPPR_SPI_LINK_CLASS_INPUT], 0x1234);
	zassert_equal(got.avail[REMAPPR_SPI_LINK_CLASS_CTRL], 0x0056);
}

ZTEST(spi_link_flow, test_parse_wrong_type_rejected)
{
	struct remappr_spi_link_frame f = {
		.type = REMAPPR_SPI_LINK_SEND_INPUT, .len = 4,
		.payload = (const uint8_t *)"\x02\x04\x00\x00",
	};
	struct remappr_spi_link_version v;
	struct remappr_spi_link_credits c;

	zassert_equal(remappr_spi_link_parse_version(&f, &v), REMAPPR_SPI_LINK_E_ARG);
	zassert_equal(remappr_spi_link_parse_credits(&f, &c), REMAPPR_SPI_LINK_E_ARG);
}
