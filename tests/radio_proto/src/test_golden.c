/*
 * Golden wire fixtures (§35): the radio packet and beacon byte layouts are
 * FROZEN. If one of these arrays needs editing, that is a wire-protocol
 * break — bump REMAPPR_RADIO_PROTO_VERSION and renegotiate at pairing
 * instead of silently shifting bytes.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/radio_proto.h>

#include <string.h>

ZTEST_SUITE(radio_golden, NULL, NULL, NULL, NULL, NULL);

/* Build a GAMEPAD packet from @p golden's payload bytes and its seq, and
 * check it lays out byte for byte as @p golden. */
static void pkt_check_gamepad(const uint8_t *golden, size_t len)
{
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];
	int n = remappr_radio_build(REMAPPR_RADIO_REPORT_GAMEPAD, golden[1],
				    &golden[REMAPPR_RADIO_HDR_LEN],
				    REMAPPR_RADIO_GAMEPAD_PAYLOAD, pkt,
				    sizeof(pkt), NULL);

	zassert_equal(n, (int)len);
	zassert_mem_equal(pkt, golden, len);
}

ZTEST(radio_golden, test_kbd_packet_layout)
{
	/* KBD_STATE seq=0x42, NKRO payload 0xA0..0xAF, zeroed 4-byte MIC. */
	static const uint8_t golden[] = {
		0x01, 0x42,                                     /* type, seq */
		0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, /* mods+bitmap */
		0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF,
		0x00, 0x00, 0x00, 0x00,                         /* MIC */
	};
	uint8_t payload[REMAPPR_RADIO_KBD_PAYLOAD];
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];

	for (size_t i = 0; i < sizeof(payload); i++) {
		payload[i] = (uint8_t)(0xA0U + i);
	}

	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_KBD_STATE, 0x42,
				      payload, sizeof(payload), pkt,
				      sizeof(pkt), NULL);

	zassert_equal(len, (int)sizeof(golden));
	zassert_mem_equal(pkt, golden, sizeof(golden));
}

ZTEST(radio_golden, test_mouse_packet_layout)
{
	/* MOUSE seq=0x07: buttons 0x05, dx=-1234 (0xFB2E), dy=4321 (0x10E1),
	 * wheel=-3, hwheel=7 — little-endian s16s, then the 4-byte MIC. */
	static const uint8_t golden[] = {
		0x02, 0x07,             /* type, seq */
		0x05,                   /* buttons */
		0x2E, 0xFB,             /* dx LE */
		0xE1, 0x10,             /* dy LE */
		0xFD,                   /* wheel */
		0x07,                   /* hwheel */
		0x00, 0x00, 0x00, 0x00, /* MIC */
	};
	const struct remappr_radio_mouse m = {
		.buttons = 0x05,
		.dx = -1234,
		.dy = 4321,
		.wheel = -3,
		.hwheel = 7,
	};
	uint8_t payload[REMAPPR_RADIO_MOUSE_PAYLOAD];
	uint8_t pkt[REMAPPR_RADIO_PKT_MAX];

	zassert_equal(remappr_radio_mouse_encode(&m, payload), REMAPPR_RP_OK);

	int len = remappr_radio_build(REMAPPR_RADIO_REPORT_MOUSE, 0x07,
				      payload, sizeof(payload), pkt,
				      sizeof(pkt), NULL);

	zassert_equal(len, (int)sizeof(golden));
	zassert_mem_equal(pkt, golden, sizeof(golden));
}

ZTEST(radio_golden, test_gamepad_packet_layout)
{
	/* GAMEPAD seq=0x09: buttons 0x80000001, hat 2 (right), X=-32767
	 * (0x8001), Y=1000 (0x03E8), Z..Rz 0 — the USB gamepad report verbatim,
	 * little-endian, then the 4-byte MIC. */
	static const uint8_t golden[] = {
		0x0B, 0x09,             /* type, seq */
		0x01, 0x00, 0x00, 0x80, /* buttons LE */
		0x02,                   /* hat */
		0x01, 0x80,             /* X LE */
		0xE8, 0x03,             /* Y LE */
		0x00, 0x00, 0x00, 0x00, /* Z, Rx */
		0x00, 0x00, 0x00, 0x00, /* Ry, Rz */
		0x00, 0x00, 0x00, 0x00, /* MIC */
	};
	pkt_check_gamepad(golden, sizeof(golden));
}

ZTEST(radio_golden, test_gamepad_neutral)
{
	/* What the dongle drives when the joystick's link drops: no buttons,
	 * hat centred (8), every axis at 0. */
	static const uint8_t golden[REMAPPR_RADIO_GAMEPAD_PAYLOAD] = {
		0x00, 0x00, 0x00, 0x00, 0x08,
	};
	static const uint8_t neutral[] = REMAPPR_RADIO_GAMEPAD_NEUTRAL;

	zassert_equal(sizeof(neutral), REMAPPR_RADIO_GAMEPAD_PAYLOAD);
	zassert_mem_equal(neutral, golden, sizeof(golden));
}

ZTEST(radio_golden, test_beacon_layout)
{
	/* 8-channel map, pairing window open, epoch 0x00C0FFEE, gen 3,
	 * ACK bits for pipes 1 and 4. */
	static const uint8_t golden[] = {
		0x80,                   /* beacon type */
		0x01,                   /* flags: PAIR_OPEN */
		0xEE, 0xFF, 0xC0, 0x00, /* epoch LE */
		0x03,                   /* map_gen */
		0x08,                   /* ch_count */
		2, 8, 14, 20, 26, 32, 38, 44,
		0x12,                   /* ack: pipes 1, 4 */
	};
	struct remappr_radio_beacon b = {
		.flags = REMAPPR_RADIO_BEACON_PAIR_OPEN,
		.epoch_us = 0x00C0FFEEU,
		.map_gen = 3,
		.ch_count = 8,
		.channels = {2, 8, 14, 20, 26, 32, 38, 44},
		.ack_bitmap = 0x12,
	};
	uint8_t wire[REMAPPR_RADIO_BEACON_WIRE_MAX];
	int len = remappr_radio_beacon_encode(&b, wire, sizeof(wire));

	zassert_equal(len, (int)sizeof(golden));
	zassert_mem_equal(wire, golden, sizeof(golden));

	/* And the golden bytes decode back to the same struct. */
	struct remappr_radio_beacon out;

	zassert_equal(remappr_radio_beacon_decode(golden, sizeof(golden), &out),
		      REMAPPR_RP_OK);
	zassert_equal(out.epoch_us, b.epoch_us);
	zassert_mem_equal(out.channels, b.channels, 8);
}

ZTEST(radio_golden, test_frozen_constants)
{
	/* Wire-affecting constants — changing any is a protocol break. */
	zassert_equal(REMAPPR_RADIO_PROTO_VERSION, 1);
	zassert_equal(REMAPPR_RADIO_HDR_LEN, 2);
	zassert_equal(REMAPPR_RADIO_MIC_INPUT, 4);
	zassert_equal(REMAPPR_RADIO_MIC_CTRL, 16);
	zassert_equal(REMAPPR_RADIO_KBD_PAYLOAD, 16);
	zassert_equal(REMAPPR_RADIO_MOUSE_PAYLOAD, 7);
	zassert_equal(REMAPPR_RADIO_BEACON_TYPE, 0x80);
	zassert_equal(REMAPPR_RADIO_HOP_MIN, 8);
	zassert_equal(REMAPPR_RADIO_HOP_MAX, 16);
	zassert_equal(REMAPPR_RADIO_REPORT_KBD_STATE, 0x01);
	zassert_equal(REMAPPR_RADIO_REPORT_MOUSE, 0x02);
	zassert_equal(REMAPPR_RADIO_REPORT_CONSUMER, 0x03);
	zassert_equal(REMAPPR_RADIO_REPORT_SYSTEM, 0x04);
	zassert_equal(REMAPPR_RADIO_REPORT_CTRL, 0x05);
	zassert_equal(REMAPPR_RADIO_REPORT_PAIR, 0x06);
	zassert_equal(REMAPPR_RADIO_REPORT_GAMEPAD, 0x0B);
	zassert_equal(REMAPPR_RADIO_GAMEPAD_PAYLOAD, 17);
	zassert_equal(REMAPPR_RADIO_DEV_KEYBOARD, 0x01);
	zassert_equal(REMAPPR_RADIO_DEV_MOUSE, 0x02);
	zassert_equal(REMAPPR_RADIO_DEV_CONFIG_TOOL, 0x03);
	zassert_equal(REMAPPR_RADIO_DEV_JOYSTICK, 0x04);
}
