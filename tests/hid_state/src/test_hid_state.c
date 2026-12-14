/*
 * Downstream host-state plane tests on uart_emul (§5.4). The test process plays
 * a peer node on a single downstream node-bus port: it reads the coordinator's
 * flooded HID_LED_STATE / LAYER_STATE TX and injects them as RX, exercising the
 * reusable §7 downstream CONTROL plane end-to-end through the hid_state service —
 *
 *   - remappr_hid_state_publish_leds() floods one HID_LED_STATE verb out the
 *     downstream port, latches the value, notifies, and suppresses a repeat;
 *   - a broadcast HID_LED_STATE / LAYER_STATE arriving as RX is latched + fires
 *     the change callback;
 *   - the layer verb round-trips the 32-bit mask little-endian.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/serial/uart_emul.h>
#include <string.h>

#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#include <remappr/hid_state.h>

#define HS_UART DEVICE_DT_GET(DT_NODELABEL(hs_uart))

/* ---- change-callback counter --------------------------------------------- */

static volatile uint32_t cb_count;

static void on_change(void *user)
{
	ARG_UNUSED(user);
	cb_count++;
}

/* ---- TX frame parsing ---------------------------------------------------- */

/* Drain TX and copy the payload of the first CONTROL frame of @p type. */
static bool tx_get_control(uint8_t type, uint8_t *out, uint16_t *out_len)
{
	uint8_t raw[512];
	uint32_t n = uart_emul_get_tx_data(HS_UART, raw, sizeof(raw));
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

/* Empty the TX buffer so a later tx_get_control only sees fresh frames. */
static void tx_flush(void)
{
	uint8_t raw[512];

	(void)uart_emul_get_tx_data(HS_UART, raw, sizeof(raw));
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
	uart_emul_put_rx_data(HS_UART, frame, (size_t)n);
}

/* ---- shared setup -------------------------------------------------------- */

static void *hs_setup(void)
{
	zassert_ok(remappr_node_bus_init(), "node_bus init failed");
	zassert_ok(remappr_hid_state_init(), "hid_state init failed");
	zassert_equal(remappr_node_bus_port_count(), 1, "expected 1 port");
	remappr_hid_state_set_cb(on_change, NULL);
	return NULL;
}

/* The coordinator floods an LED verb, self-latches, suppresses a repeat, and a
 * received LED verb latches + notifies. hs_leds is owned by this test only. */
ZTEST(hid_state, test_leds_publish_dedup_and_receive)
{
	uint8_t body[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t len = 0;

	tx_flush();
	cb_count = 0;

	/* Publish Caps-Lock: it floods, latches, and notifies once. */
	zassert_ok(remappr_hid_state_publish_leds(REMAPPR_HID_LED_CAPS_LOCK),
		   "publish leds failed");
	k_sleep(K_MSEC(30));
	zassert_true(tx_get_control(REMAPPR_PKT_HID_LED_STATE, body, &len),
		     "LED verb did not flood downstream");
	zassert_equal(len, 1, "LED payload length");
	zassert_equal(body[0], REMAPPR_HID_LED_CAPS_LOCK, "LED payload byte");
	zassert_equal(remappr_hid_state_leds(), REMAPPR_HID_LED_CAPS_LOCK,
		      "latched LED state");
	zassert_equal(cb_count, 1, "one change notification");

	/* Publishing the same value again is suppressed — no flood, no notify. */
	tx_flush();
	zassert_ok(remappr_hid_state_publish_leds(REMAPPR_HID_LED_CAPS_LOCK),
		   "dedup publish");
	k_sleep(K_MSEC(30));
	zassert_false(tx_get_control(REMAPPR_PKT_HID_LED_STATE, body, &len),
		      "unchanged LED value must not re-flood");
	zassert_equal(cb_count, 1, "no notification for an unchanged value");

	/* A received broadcast LED verb latches + notifies. */
	uint8_t rx = REMAPPR_HID_LED_NUM_LOCK | REMAPPR_HID_LED_SCROLL_LOCK;

	inject_control(REMAPPR_PKT_HID_LED_STATE, REMAPPR_CTRL_BROADCAST, &rx, 1);
	k_sleep(K_MSEC(30));
	zassert_equal(remappr_hid_state_leds(), rx, "received LED state latched");
	zassert_equal(cb_count, 2, "received change notified");
}

/* The layer verb round-trips a 32-bit mask little-endian, both directions.
 * hs_layers is owned by this test only, so it is order-independent. */
ZTEST(hid_state, test_layers_publish_and_receive)
{
	uint8_t body[REMAPPR_CTRL_MAX_PAYLOAD];
	uint16_t len = 0;

	tx_flush();
	cb_count = 0;

	zassert_ok(remappr_hid_state_publish_layers(0x00000005u),
		   "publish layers failed");
	k_sleep(K_MSEC(30));
	zassert_true(tx_get_control(REMAPPR_PKT_LAYER_STATE, body, &len),
		     "layer verb did not flood downstream");
	zassert_equal(len, 4, "layer payload length");
	zassert_equal(body[0], 0x05, "layer LE byte 0");
	zassert_equal(body[1], 0x00, "layer LE byte 1");
	zassert_equal(remappr_hid_state_layers(), 0x00000005u, "latched layers");

	/* A received layer mask latches little-endian. */
	uint8_t rx[4] = {0x06, 0x00, 0x00, 0x80}; /* layers 1,2 + layer 31 */

	inject_control(REMAPPR_PKT_LAYER_STATE, REMAPPR_CTRL_BROADCAST, rx, 4);
	k_sleep(K_MSEC(30));
	zassert_equal(remappr_hid_state_layers(), 0x80000006u,
		      "received layer mask latched");
}

static void on_app_verb(const struct remappr_ctrl_header *h,
			const uint8_t *payload, void *user)
{
	ARG_UNUSED(h);
	ARG_UNUSED(payload);
	ARG_UNUSED(user);
}

/* The roster and hid_state (two verbs) hold their own handler slots, so all of
 * CONFIG_REMAPPR_NODE_BUS_CTRL_HANDLERS stay free for the app; one more is
 * refused. A fixed table of 4 ran out beside RGB sync + OLED on a rig image. */
ZTEST(hid_state, test_services_keep_the_app_slots_free)
{
	const uint8_t first = 0xF0; /* verb types nothing delivers here */
	int i;

	for (i = 0; i < CONFIG_REMAPPR_NODE_BUS_CTRL_HANDLERS; i++) {
		zassert_ok(remappr_node_bus_add_control_handler(first + i,
								on_app_verb, NULL),
			   "app handler %d refused", i);
	}
	zassert_equal(remappr_node_bus_add_control_handler(first + i,
							   on_app_verb, NULL),
		      -ENOMEM, "table larger than services + app slots");
}

ZTEST_SUITE(hid_state, NULL, hs_setup, NULL, NULL, NULL);
