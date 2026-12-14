/*
 * OLED service tests on uart_emul (§7, M10c). The test process plays a peer node
 * on a single downstream node-bus port: it reads the firmware's flooded TX and
 * injects DISPLAY_DATA frames as RX. State-only (no chosen zephyr,display) — the
 * per-slot text cache is the observable surface (remappr_oled_slot_text).
 *
 *   - remappr_oled_show() floods a DISPLAY_DATA verb and self-applies (latches);
 *   - a DISPLAY_DATA arriving as RX updates the addressed slot;
 *   - the CLEAR flag wipes the other slots before the new text lands.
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
#include <remappr/display.h>
#include <remappr/oled.h>

#define OLED_UART DEVICE_DT_GET(DT_NODELABEL(oled_uart))

/* ---- TX frame parsing ---------------------------------------------------- */

static bool tx_has_control(uint8_t type)
{
	uint8_t raw[512];
	uint32_t n = uart_emul_get_tx_data(OLED_UART, raw, sizeof(raw));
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
				return true;
			}
		}
		start = i + 1;
	}
	return false;
}

/* ---- peer frame injection ------------------------------------------------ */

static void inject_display(uint16_t dst, const struct remappr_display_data *d)
{
	uint8_t body[REMAPPR_CTRL_MAX_PAYLOAD];
	int blen = remappr_display_encode(d, body, sizeof(body));
	struct remappr_ctrl_header h = {
		.len = (uint16_t)blen, .type = REMAPPR_PKT_DISPLAY_DATA,
		.src = 0, .dst = dst, .hop_limit = 8,
	};
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
	int n;

	zassert_true(blen > 0, "display encode (%d)", blen);
	n = remappr_ctrl_frame(&h, body, frame, sizeof(frame));
	zassert_true(n > 0, "frame build (%d)", n);
	uart_emul_put_rx_data(OLED_UART, frame, (size_t)n);
}

static void mk(struct remappr_display_data *d, uint8_t slot, uint8_t flags,
	       const char *s)
{
	d->slot = slot;
	d->flags = flags;
	d->len = (uint8_t)strlen(s);
	memcpy(d->text, s, d->len);
}

/* ---- shared setup -------------------------------------------------------- */

static void *oled_setup(void)
{
	zassert_ok(remappr_node_bus_init(), "node_bus init failed");
	zassert_ok(remappr_oled_init(), "oled init failed");
	return NULL;
}

ZTEST(oled_svc, test_show_floods_and_latches)
{
	struct remappr_display_data d;
	char buf[REMAPPR_DISPLAY_TEXT_MAX + 1];

	mk(&d, 0, 0, "Profile A");
	zassert_ok(remappr_oled_show(&d), "show failed");
	k_sleep(K_MSEC(20));

	zassert_true(tx_has_control(REMAPPR_PKT_DISPLAY_DATA),
		     "show did not flood DISPLAY_DATA");
	zassert_equal(remappr_oled_slot_text(0, buf, sizeof(buf)), 9, "slot len");
	zassert_str_equal(buf, "Profile A", "latched text");
}

ZTEST(oled_svc, test_rx_updates_slot)
{
	struct remappr_display_data d;
	char buf[REMAPPR_DISPLAY_TEXT_MAX + 1];

	mk(&d, 2, 0, "BAT 80%");
	inject_display(REMAPPR_CTRL_BROADCAST, &d);
	k_sleep(K_MSEC(20));

	zassert_equal(remappr_oled_slot_text(2, buf, sizeof(buf)), 7, "slot 2 len");
	zassert_str_equal(buf, "BAT 80%", "slot 2 text");
}

ZTEST(oled_svc, test_clear_flag_wipes_other_slots)
{
	struct remappr_display_data d;
	char buf[REMAPPR_DISPLAY_TEXT_MAX + 1];

	/* Seed slot 1, then a CLEAR-flagged write to slot 0 wipes slot 1. */
	mk(&d, 1, 0, "stale");
	inject_display(REMAPPR_CTRL_BROADCAST, &d);
	k_sleep(K_MSEC(20));
	zassert_equal(remappr_oled_slot_text(1, buf, sizeof(buf)), 5, "seeded");

	mk(&d, 0, REMAPPR_DISPLAY_FLAG_CLEAR, "fresh");
	inject_display(REMAPPR_CTRL_BROADCAST, &d);
	k_sleep(K_MSEC(20));

	zassert_equal(remappr_oled_slot_text(1, buf, sizeof(buf)), 0,
		      "CLEAR did not wipe slot 1");
	zassert_equal(remappr_oled_slot_text(0, buf, sizeof(buf)), 5, "slot 0 set");
	zassert_str_equal(buf, "fresh", "slot 0 text");
}

ZTEST_SUITE(oled_svc, NULL, oled_setup, NULL, NULL, NULL);
