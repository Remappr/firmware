/*
 * Uplink packet codec (§15): build/parse round-trips, per-type MIC sizing,
 * fixed-payload enforcement, variable caps, and the typed mouse payload.
 * Pure logic, native_sim.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/radio_proto.h>

#include <string.h>

ZTEST_SUITE(radio_packet, NULL, NULL, NULL, NULL, NULL);

ZTEST(radio_packet, test_mic_len_per_class)
{
	zassert_equal(remappr_radio_mic_len(REMAPPR_RADIO_REPORT_KBD_STATE), 4);
	zassert_equal(remappr_radio_mic_len(REMAPPR_RADIO_REPORT_MOUSE), 4);
	zassert_equal(remappr_radio_mic_len(REMAPPR_RADIO_REPORT_CONSUMER), 4);
	zassert_equal(remappr_radio_mic_len(REMAPPR_RADIO_REPORT_SYSTEM), 4);
	zassert_equal(remappr_radio_mic_len(REMAPPR_RADIO_REPORT_CTRL), 16);
	zassert_equal(remappr_radio_mic_len(REMAPPR_RADIO_REPORT_PAIR), 0);
	zassert_equal(remappr_radio_mic_len(REMAPPR_RADIO_REPORT_CHAN_FAIL), 4);
	zassert_equal(remappr_radio_mic_len(REMAPPR_RADIO_REPORT_GAMEPAD), 4);
	zassert_equal(remappr_radio_mic_len(0x7F), REMAPPR_RP_EBADTYPE);
	zassert_equal(remappr_radio_mic_len(REMAPPR_RADIO_REPORT_NONE),
		      REMAPPR_RP_EBADTYPE);
}

ZTEST(radio_packet, test_kbd_roundtrip)
{
	/* The keyboard payload is the 16-byte NKRO report verbatim. */
	uint8_t nkro[REMAPPR_RADIO_KBD_PAYLOAD];

	for (size_t i = 0; i < sizeof(nkro); i++) {
		nkro[i] = (uint8_t)(0xA0U + i);
	}

	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	struct remappr_radio_view v;
	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_KBD_STATE, 0x42,
				      nkro, sizeof(nkro), pkt, sizeof(pkt), &v);

	zassert_equal(len, 2 + 16 + 4);
	zassert_equal(v.payload_off, 2);
	zassert_equal(v.payload_len, 16);
	zassert_equal(v.mic_off, 18);

	/* MIC bytes are laid out zeroed for the crypto layer to fill. */
	for (int i = 0; i < 4; i++) {
		zassert_equal(pkt[v.mic_off + i], 0x00);
	}

	struct remappr_radio_view p;

	zassert_equal(remappr_radio_parse(pkt, (size_t)len, &p), REMAPPR_RP_OK);
	zassert_equal(p.report, REMAPPR_RADIO_REPORT_KBD_STATE);
	zassert_equal(p.seq, 0x42);
	zassert_equal(p.payload_off, v.payload_off);
	zassert_equal(p.payload_len, v.payload_len);
	zassert_equal(p.mic_off, v.mic_off);
	zassert_mem_equal(&pkt[p.payload_off], nkro, sizeof(nkro));
}

ZTEST(radio_packet, test_chan_fail_roundtrip)
{
	/* §16 bad-channel report: a single RF-channel byte, input-class 4 B MIC. */
	uint8_t ch = 42U;
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	struct remappr_radio_view v;
	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_CHAN_FAIL, 0x11, &ch,
				      REMAPPR_RADIO_CHAN_FAIL_PAYLOAD, pkt,
				      sizeof(pkt), &v);

	zassert_equal(len, 2 + 1 + 4);
	zassert_equal(v.payload_off, 2);
	zassert_equal(v.payload_len, 1);
	zassert_equal(v.mic_off, 3);

	struct remappr_radio_view p;

	zassert_equal(remappr_radio_parse(pkt, (size_t)len, &p), REMAPPR_RP_OK);
	zassert_equal(p.report, REMAPPR_RADIO_REPORT_CHAN_FAIL);
	zassert_equal(p.seq, 0x11);
	zassert_equal(p.payload_len, 1);
	zassert_equal(pkt[p.payload_off], 42U);

	/* Fixed 1-byte type: a wrong payload size is rejected at build. */
	zassert_equal(remappr_radio_build(REMAPPR_RADIO_REPORT_CHAN_FAIL, 0, &ch,
					  2, pkt, sizeof(pkt), NULL),
		      REMAPPR_RP_EINVAL);
}

ZTEST(radio_packet, test_fixed_payload_enforced)
{
	uint8_t buf[64] = {0};
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];

	/* Wrong payload size for a fixed type is rejected at build… */
	zassert_equal(remappr_radio_build(REMAPPR_RADIO_REPORT_MOUSE, 0, buf,
					  6, pkt, sizeof(pkt), NULL),
		      REMAPPR_RP_EINVAL);
	zassert_equal(remappr_radio_build(REMAPPR_RADIO_REPORT_MOUSE, 0, buf,
					  8, pkt, sizeof(pkt), NULL),
		      REMAPPR_RP_EINVAL);

	/* …and at parse: a mouse packet must be exactly 2 + 7 + 4. */
	struct remappr_radio_view v;
	uint8_t wire[2 + 7 + 4] = {REMAPPR_RADIO_REPORT_MOUSE, 0};

	zassert_equal(remappr_radio_parse(wire, sizeof(wire), &v), REMAPPR_RP_OK);
	zassert_equal(remappr_radio_parse(wire, sizeof(wire) - 1, &v),
		      REMAPPR_RP_ETOOSHORT);

	uint8_t longwire[2 + 8 + 4] = {REMAPPR_RADIO_REPORT_MOUSE, 0};

	zassert_equal(remappr_radio_parse(longwire, sizeof(longwire), &v),
		      REMAPPR_RP_ETOOLONG);

	/* A gamepad packet is exactly 2 + 17 + 4, at build and at parse. */
	zassert_equal(remappr_radio_build(REMAPPR_RADIO_REPORT_GAMEPAD, 0, buf,
					  16, pkt, sizeof(pkt), NULL),
		      REMAPPR_RP_EINVAL);
	zassert_equal(remappr_radio_build(REMAPPR_RADIO_REPORT_GAMEPAD, 0, buf,
					  18, pkt, sizeof(pkt), NULL),
		      REMAPPR_RP_EINVAL);

	uint8_t pad[2 + 17 + 4] = {REMAPPR_RADIO_REPORT_GAMEPAD, 0};

	zassert_equal(remappr_radio_parse(pad, sizeof(pad), &v), REMAPPR_RP_OK);
	zassert_equal(v.payload_len, REMAPPR_RADIO_GAMEPAD_PAYLOAD);
	zassert_equal(remappr_radio_parse(pad, sizeof(pad) - 1, &v),
		      REMAPPR_RP_ETOOSHORT);
}

ZTEST(radio_packet, test_variable_caps)
{
	uint8_t buf[80];
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX + 32];

	memset(buf, 0x5A, sizeof(buf));

	/* CTRL: 64 max, 16-byte MIC. */
	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_CTRL, 1, buf,
				      REMAPPR_RADIO_CTRL_MAX, pkt, sizeof(pkt),
				      NULL);
	zassert_equal(len, 2 + 64 + 16);
	zassert_equal(remappr_radio_build(REMAPPR_RADIO_REPORT_CTRL, 1, buf,
					  REMAPPR_RADIO_CTRL_MAX + 1, pkt,
					  sizeof(pkt), NULL),
		      REMAPPR_RP_ETOOLONG);

	/* PAIR: 48 max, no MIC (TOFU — authenticated later, §17). */
	len = remappr_radio_build(REMAPPR_RADIO_REPORT_PAIR, 0, buf,
				  REMAPPR_RADIO_PAIR_MAX, pkt, sizeof(pkt), NULL);
	zassert_equal(len, 2 + 48 + 0);

	/* A zero-length CTRL payload is legal (bare ACK). */
	struct remappr_radio_view v;

	len = remappr_radio_build(REMAPPR_RADIO_REPORT_CTRL, 9, NULL, 0, pkt,
				  sizeof(pkt), &v);
	zassert_equal(len, 2 + 0 + 16);
	zassert_equal(v.payload_len, 0);
	zassert_equal(remappr_radio_parse(pkt, (size_t)len, &v), REMAPPR_RP_OK);
	zassert_equal(v.payload_len, 0);
}

ZTEST(radio_packet, test_bad_args)
{
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	uint8_t payload[REMAPPR_RADIO_KBD_PAYLOAD] = {0};
	struct remappr_radio_view v;

	zassert_equal(remappr_radio_build(REMAPPR_RADIO_REPORT_KBD_STATE, 0,
					  NULL, 16, pkt, sizeof(pkt), NULL),
		      REMAPPR_RP_EINVAL);
	zassert_equal(remappr_radio_build(0x55, 0, payload, sizeof(payload),
					  pkt, sizeof(pkt), NULL),
		      REMAPPR_RP_EBADTYPE);
	zassert_equal(remappr_radio_build(REMAPPR_RADIO_REPORT_KBD_STATE, 0,
					  payload, sizeof(payload), pkt, 10,
					  NULL),
		      REMAPPR_RP_ENOSPC);

	zassert_equal(remappr_radio_parse(NULL, 8, &v), REMAPPR_RP_EINVAL);
	zassert_equal(remappr_radio_parse(pkt, 1, &v), REMAPPR_RP_ETOOSHORT);

	uint8_t bad[8] = {0x55, 0};

	zassert_equal(remappr_radio_parse(bad, sizeof(bad), &v),
		      REMAPPR_RP_EBADTYPE);
}

ZTEST(radio_packet, test_mouse_payload_roundtrip)
{
	const struct remappr_radio_mouse m = {
		.buttons = 0x05,
		.dx = -1234,
		.dy = 4321,
		.wheel = -3,
		.hwheel = 7,
	};
	uint8_t wire[REMAPPR_RADIO_MOUSE_PAYLOAD];

	zassert_equal(remappr_radio_mouse_encode(&m, wire), REMAPPR_RP_OK);

	struct remappr_radio_mouse out;

	zassert_equal(remappr_radio_mouse_decode(wire, &out), REMAPPR_RP_OK);
	zassert_equal(out.buttons, m.buttons);
	zassert_equal(out.dx, m.dx);
	zassert_equal(out.dy, m.dy);
	zassert_equal(out.wheel, m.wheel);
	zassert_equal(out.hwheel, m.hwheel);
}

ZTEST(radio_packet, test_role_roundtrip)
{
	/* §5 live role report: one election-role byte, input-class 4 B MIC. */
	uint8_t role = 0x12U; /* CLUSTER_MAIN | USB_OUTPUT */
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	struct remappr_radio_view v;
	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_ROLE, 0x22, &role,
				      REMAPPR_RADIO_ROLE_PAYLOAD, pkt,
				      sizeof(pkt), &v);

	zassert_equal(len, 2 + 1 + 4);
	zassert_equal(remappr_radio_mic_len(REMAPPR_RADIO_REPORT_ROLE), 4);

	struct remappr_radio_view p;

	zassert_equal(remappr_radio_parse(pkt, (size_t)len, &p), REMAPPR_RP_OK);
	zassert_equal(p.report, REMAPPR_RADIO_REPORT_ROLE);
	zassert_equal(p.payload_len, 1);
	zassert_equal(pkt[p.payload_off], 0x12U);

	/* Fixed 1-byte type: a wrong payload size is rejected at build. */
	zassert_equal(remappr_radio_build(REMAPPR_RADIO_REPORT_ROLE, 0, &role,
					  2, pkt, sizeof(pkt), NULL),
		      REMAPPR_RP_EINVAL);
}

/* §5.9 battery: {charge, flags} since 2026-10-23; the older one-byte form
 * (charge only) still parses, anything longer does not. */
ZTEST(radio_packet, test_battery_one_or_two_bytes)
{
	const uint8_t batt[REMAPPR_RADIO_BATTERY_PAYLOAD] = {64, 0x01};
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	struct remappr_radio_view v;
	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_BATTERY, 0, batt, sizeof(batt), pkt,
				      sizeof(pkt), &v);

	zassert_equal(len, 2 + 2 + 4);
	zassert_equal(remappr_radio_parse(pkt, (size_t)len, &v), REMAPPR_RP_OK);
	zassert_equal(v.payload_len, 2);
	zassert_equal(pkt[v.payload_off + 1], 0x01, "flags byte carried");

	/* The older node's one-byte report: same header, one payload byte. */
	uint8_t old[2 + 1 + 4] = {REMAPPR_RADIO_REPORT_BATTERY, 0, 55};

	zassert_equal(remappr_radio_parse(old, sizeof(old), &v), REMAPPR_RP_OK);
	zassert_equal(v.payload_len, 1);

	uint8_t longer[2 + 3 + 4] = {REMAPPR_RADIO_REPORT_BATTERY, 0, 55, 1, 0};

	zassert_equal(remappr_radio_parse(longer, sizeof(longer), &v), REMAPPR_RP_ETOOLONG);
	zassert_equal(remappr_radio_build(REMAPPR_RADIO_REPORT_BATTERY, 0, batt, 1U, pkt,
					  sizeof(pkt), &v),
		      REMAPPR_RP_EINVAL, "a new node always sends both bytes");
}
