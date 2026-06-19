/*
 * RGB LED service tests on uart_emul (§7, M10b). The test process plays a peer
 * node on a single downstream node-bus port: it injects RGB_SYNC CONTROL frames
 * as RX and reads the firmware's flooded TX. These exercise the reusable §7
 * downstream CONTROL plane end-to-end through the RGB service —
 *
 *   - remappr_rgb_led_set() stamps the epoch, floods one RGB_SYNC verb out the
 *     downstream port, and latches the state locally (originator self-apply);
 *   - a broadcast RGB_SYNC arriving as RX (FLOOD) is decoded and latched;
 *   - a unicast RGB_SYNC addressed to our node id (CONSUME) is also latched;
 *   - a non-RGB downstream verb still floods but is ignored by the RGB sink.
 *
 * No `remappr,led-strip` is chosen on native_sim, so the service is state-only;
 * the per-pixel render math is covered by lib/ui/feedback/rgb's own tests.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/ztest.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/serial/uart_emul.h>
#include <string.h>

#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#include <remappr/rgb.h>
#include <remappr/rgb_led.h>

#define RGB_UART DEVICE_DT_GET(DT_NODELABEL(rgb_uart))
#define MY_NODE_ID 1

/* ---- TX frame parsing ---------------------------------------------------- */

/* Drain TX and copy the payload of the first CONTROL frame of @p type. */
static bool tx_get_control(uint8_t type, uint8_t *out, uint16_t *out_len)
{
	uint8_t raw[512];
	uint32_t n = uart_emul_get_tx_data(RGB_UART, raw, sizeof(raw));
	size_t start = 0;

	for (size_t i = 0; i < n; i++) {
		if (raw[i] != REMAPPR_FRAME_DELIMITER) {
			continue;
		}
		if (i > start) {
			uint8_t scratch[REMAPPR_CTRL_RECORD_MAX];
			struct remappr_ctrl_header h;
			const uint8_t *pl;

			if (remappr_ctrl_deframe(&raw[start], i - start, scratch,
						 sizeof(scratch), &h, &pl) ==
				    REMAPPR_NP_OK &&
			    h.type == type) {
				memcpy(out, pl, h.len);
				*out_len = h.len;
				return true;
			}
		}
		start = i + 1;
	}
	return false;
}

/* ---- peer frame injection ------------------------------------------------ */

static void inject_control(uint8_t type, uint16_t dst, const uint8_t *pl,
			   uint16_t len)
{
	struct remappr_ctrl_header h = {
		.len = len,
		.type = type,
		.src = 0,
		.dst = dst,
		.hop_limit = 8,
	};
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
	int n = remappr_ctrl_frame(&h, len ? pl : NULL, frame, sizeof(frame));

	zassert_true(n > 0, "peer control frame build failed (%d)", n);
	uart_emul_put_rx_data(RGB_UART, frame, (size_t)n);
}

static void inject_rgb_sync(uint16_t dst, const struct remappr_rgb_sync *s)
{
	uint8_t body[REMAPPR_RGB_SYNC_LEN];
	int n = remappr_rgb_sync_encode(s, body);

	zassert_equal(n, REMAPPR_RGB_SYNC_LEN, "rgb_sync encode (%d)", n);
	inject_control(REMAPPR_PKT_RGB_SYNC, dst, body, REMAPPR_RGB_SYNC_LEN);
}

/* ---- shared setup -------------------------------------------------------- */

static void *rgb_led_setup(void)
{
	zassert_ok(remappr_node_bus_init(), "node_bus init failed");
	zassert_ok(remappr_rgb_led_init(), "rgb_led init failed");
	zassert_equal(remappr_node_bus_port_count(), 1, "expected 1 port");
	return NULL;
}

/* The main floods an RGB_SYNC verb and self-applies the same state. */
ZTEST(rgb_led, test_set_floods_and_latches)
{
	struct remappr_rgb_sync want = {
		.effect = REMAPPR_RGB_SOLID,
		.hue = 10, .sat = 20, .val = 30, .speed = 40,
	};

	zassert_ok(remappr_rgb_led_set(&want), "set failed");
	k_sleep(K_MSEC(30));

	/* It went out on the wire as an RGB_SYNC body. */
	uint8_t body[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t len = 0;

	zassert_true(tx_get_control(REMAPPR_PKT_RGB_SYNC, body, &len),
		     "main did not flood RGB_SYNC");
	zassert_equal(len, REMAPPR_RGB_SYNC_LEN, "wrong RGB_SYNC length");

	struct remappr_rgb_sync wire;

	zassert_equal(remappr_rgb_sync_decode(body, &wire), 0, "wire decode");
	zassert_equal(wire.effect, REMAPPR_RGB_SOLID, "wire effect");
	zassert_equal(wire.hue, 10, "wire hue");
	zassert_equal(wire.speed, 40, "wire speed");

	/* And the originator latched it for its own strip. */
	struct remappr_rgb_sync cur;

	zassert_true(remappr_rgb_led_current(&cur), "no latched state");
	zassert_equal(cur.effect, REMAPPR_RGB_SOLID, "latched effect");
	zassert_equal(cur.hue, 10, "latched hue");
	zassert_equal(cur.sat, 20, "latched sat");
	zassert_equal(cur.val, 30, "latched val");
	zassert_equal(cur.speed, 40, "latched speed");
}

/* Regression (§7): a relative lighting nudge (e.g. brightness) on a running
 * effect must NOT restart the animation. set() re-stamps the epoch only when the
 * effect changes; a same-effect re-set preserves the origin so the phase is
 * continuous. (Without this, an EC11 brightness turn reset the rainbow.) */
ZTEST(rgb_led, test_same_effect_preserves_epoch)
{
	struct remappr_rgb_sync first = {
		.effect = REMAPPR_RGB_RAINBOW,
		.hue = 0, .sat = 255, .val = 30, .speed = 2,
	};
	uint8_t body[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t len = 0;
	struct remappr_rgb_sync wire;

	/* First set of this effect stamps a fresh epoch. */
	zassert_ok(remappr_rgb_led_set(&first), "first set failed");
	k_sleep(K_MSEC(30));
	zassert_true(tx_get_control(REMAPPR_PKT_RGB_SYNC, body, &len), "flood 1");
	zassert_equal(remappr_rgb_sync_decode(body, &wire), 0, "decode 1");
	uint32_t epoch0 = wire.epoch_ms;

	/* Let the shared clock advance, then nudge brightness on the SAME effect:
	 * the flooded epoch must be unchanged so the rainbow keeps its phase. */
	k_sleep(K_MSEC(50));
	struct remappr_rgb_sync brighter = first;

	brighter.val = 200;
	zassert_ok(remappr_rgb_led_set(&brighter), "nudge set failed");
	k_sleep(K_MSEC(30));
	zassert_true(tx_get_control(REMAPPR_PKT_RGB_SYNC, body, &len), "flood 2");
	zassert_equal(remappr_rgb_sync_decode(body, &wire), 0, "decode 2");
	zassert_equal(wire.epoch_ms, epoch0,
		      "brightness nudge reset the effect epoch (%u != %u)",
		      wire.epoch_ms, epoch0);
	zassert_equal(wire.val, 200, "nudged val not carried");

	/* A real effect change DOES move the origin (new animation). */
	k_sleep(K_MSEC(50));
	struct remappr_rgb_sync swap = brighter;

	swap.effect = REMAPPR_RGB_SOLID;
	zassert_ok(remappr_rgb_led_set(&swap), "effect-change set failed");
	k_sleep(K_MSEC(30));
	zassert_true(tx_get_control(REMAPPR_PKT_RGB_SYNC, body, &len), "flood 3");
	zassert_equal(remappr_rgb_sync_decode(body, &wire), 0, "decode 3");
	zassert_not_equal(wire.epoch_ms, epoch0,
			  "effect change kept the stale epoch");
}

/* A broadcast RGB_SYNC arriving as RX (FLOOD verdict) is decoded and latched. */
ZTEST(rgb_led, test_rx_broadcast_latches)
{
	struct remappr_rgb_sync want = {
		.effect = REMAPPR_RGB_RAINBOW,
		.hue = 77, .sat = 200, .val = 128, .speed = 9,
		.epoch_ms = 12345,
	};

	inject_rgb_sync(REMAPPR_CTRL_BROADCAST, &want);
	k_sleep(K_MSEC(30));

	struct remappr_rgb_sync cur;

	zassert_true(remappr_rgb_led_current(&cur), "broadcast not latched");
	zassert_equal(cur.effect, REMAPPR_RGB_RAINBOW, "effect");
	zassert_equal(cur.hue, 77, "hue");
	zassert_equal(cur.val, 128, "val");
	zassert_equal(cur.speed, 9, "speed");
	zassert_equal(cur.epoch_ms, 12345, "epoch carried through");
}

/* A unicast RGB_SYNC addressed to our node id (CONSUME verdict) is latched. */
ZTEST(rgb_led, test_rx_unicast_latches)
{
	struct remappr_rgb_sync want = {
		.effect = REMAPPR_RGB_BREATHING,
		.hue = 5, .sat = 6, .val = 7, .speed = 8,
	};

	inject_rgb_sync(MY_NODE_ID, &want);
	k_sleep(K_MSEC(30));

	struct remappr_rgb_sync cur;

	zassert_true(remappr_rgb_led_current(&cur), "unicast not latched");
	zassert_equal(cur.effect, REMAPPR_RGB_BREATHING, "effect");
	zassert_equal(cur.hue, 5, "hue");
	zassert_equal(cur.speed, 8, "speed");
}

/* The reusable send_control path floods any downstream verb; the RGB sink
 * ignores a non-RGB type, leaving the latched RGB state untouched. */
ZTEST(rgb_led, test_send_control_generic_verb)
{
	/* Latch a known RGB state first, then drain the TX it produced. */
	struct remappr_rgb_sync rgb = {.effect = REMAPPR_RGB_CYCLE, .hue = 99};
	uint8_t drain[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t drain_len = 0;

	zassert_ok(remappr_rgb_led_set(&rgb), "seed set failed");
	k_sleep(K_MSEC(30));
	(void)tx_get_control(REMAPPR_PKT_RGB_SYNC, drain, &drain_len);

	/* Flood an unrelated downstream verb. */
	uint8_t blob[3] = {0xAB, 0xCD, 0xEF};

	zassert_ok(remappr_node_bus_send_control(REMAPPR_PKT_DISPLAY_DATA,
						 REMAPPR_CTRL_BROADCAST, blob,
						 sizeof(blob)),
		   "send_control failed");
	k_sleep(K_MSEC(30));

	uint8_t out[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t len = 0;

	zassert_true(tx_get_control(REMAPPR_PKT_DISPLAY_DATA, out, &len),
		     "generic verb did not flood downstream");
	zassert_equal(len, 3, "wrong verb payload length");
	zassert_equal(out[0], 0xAB, "verb payload byte 0");

	/* The RGB sink ignored it — latched RGB state is unchanged. */
	struct remappr_rgb_sync cur;

	zassert_true(remappr_rgb_led_current(&cur), "rgb state lost");
	zassert_equal(cur.effect, REMAPPR_RGB_CYCLE, "rgb state clobbered by verb");
	zassert_equal(cur.hue, 99, "rgb hue clobbered");
}

ZTEST_SUITE(rgb_led, NULL, rgb_led_setup, NULL, NULL, NULL);
