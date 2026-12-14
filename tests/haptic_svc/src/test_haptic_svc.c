/*
 * Haptic service tests on uart_emul (§7, M10d). The test process plays a peer
 * node on a single downstream node-bus port. They exercise the haptic service
 * AND the reusable §7 multi-handler dispatcher:
 *
 *   - remappr_haptic_fire() floods a HAPTIC_TRIGGER verb and self-applies the
 *     envelope (amplitude goes nonzero);
 *   - a HAPTIC_TRIGGER arriving as RX drives the envelope;
 *   - a short CLICK envelope decays back to 0 after its pulse;
 *   - several control handlers coexist: a wildcard sees every verb, a per-type
 *     handler only its own, and the haptic handler ignores unrelated verbs.
 *
 * No `remappr,haptic` actuator is present, so the service is envelope-only;
 * remappr_haptic_current_amplitude() still reflects the sampled envelope.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/serial/uart_emul.h>

#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#include <remappr/haptic.h>
#include <remappr/haptic_svc.h>

#define HAP_UART DEVICE_DT_GET(DT_NODELABEL(hap_uart))

/* ---- TX frame parsing ---------------------------------------------------- */

static bool tx_has_control(uint8_t type)
{
	uint8_t raw[512];
	uint32_t n = uart_emul_get_tx_data(HAP_UART, raw, sizeof(raw));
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

static void inject_control(uint8_t type, uint16_t dst, const uint8_t *pl,
			   uint16_t len)
{
	struct remappr_ctrl_header h = {
		.len = len, .type = type, .src = 0, .dst = dst, .hop_limit = 8,
	};
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
	int n = remappr_ctrl_frame(&h, len ? pl : NULL, frame, sizeof(frame));

	zassert_true(n > 0, "peer control frame build failed (%d)", n);
	uart_emul_put_rx_data(HAP_UART, frame, (size_t)n);
}

static void inject_haptic(uint16_t dst, const struct remappr_haptic_trigger *t)
{
	uint8_t body[REMAPPR_HAPTIC_TRIGGER_LEN];
	int n = remappr_haptic_encode(t, body);

	zassert_equal(n, REMAPPR_HAPTIC_TRIGGER_LEN, "encode (%d)", n);
	inject_control(REMAPPR_PKT_HAPTIC_TRIGGER, dst, body,
		       REMAPPR_HAPTIC_TRIGGER_LEN);
}

/* ---- shared setup -------------------------------------------------------- */

static void *hap_setup(void)
{
	zassert_ok(remappr_node_bus_init(), "node_bus init failed");
	zassert_ok(remappr_haptic_init(), "haptic init failed");
	return NULL;
}

ZTEST(haptic_svc, test_fire_floods_and_drives)
{
	struct remappr_haptic_trigger t = {
		.effect = REMAPPR_HAPTIC_BUZZ, .intensity = 200,
		.duration_ms = 200,
	};

	zassert_ok(remappr_haptic_fire(&t), "fire failed");
	k_sleep(K_MSEC(20));

	zassert_true(tx_has_control(REMAPPR_PKT_HAPTIC_TRIGGER),
		     "fire did not flood HAPTIC_TRIGGER");
	zassert_equal(remappr_haptic_current_amplitude(), 200,
		      "self-applied buzz did not drive full amplitude");
}

ZTEST(haptic_svc, test_rx_broadcast_drives)
{
	struct remappr_haptic_trigger t = {
		.effect = REMAPPR_HAPTIC_BUZZ, .intensity = 123,
		.duration_ms = 200,
	};

	inject_haptic(REMAPPR_CTRL_BROADCAST, &t);
	k_sleep(K_MSEC(20));
	zassert_equal(remappr_haptic_current_amplitude(), 123,
		      "received buzz did not drive amplitude");
}

ZTEST(haptic_svc, test_click_decays_to_zero)
{
	struct remappr_haptic_trigger t = {
		.effect = REMAPPR_HAPTIC_CLICK, .intensity = 255,
	};

	inject_haptic(REMAPPR_CTRL_BROADCAST, &t);
	/* CLICK pulse is REMAPPR_HAPTIC_PULSE_MS; well past it the loop settles. */
	k_sleep(K_MSEC(REMAPPR_HAPTIC_PULSE_MS + 30));
	zassert_equal(remappr_haptic_current_amplitude(), 0,
		      "click envelope did not decay to 0");
}

/* ---- dispatcher: multiple handlers + wildcard ---------------------------- */

static volatile uint8_t wild_count;
static volatile uint8_t display_count;

static void on_wildcard(const struct remappr_ctrl_header *h,
			const uint8_t *payload, void *user)
{
	ARG_UNUSED(h);
	ARG_UNUSED(payload);
	ARG_UNUSED(user);
	wild_count++;
}

static void on_display(const struct remappr_ctrl_header *h,
		       const uint8_t *payload, void *user)
{
	ARG_UNUSED(h);
	ARG_UNUSED(payload);
	ARG_UNUSED(user);
	display_count++;
}

ZTEST(haptic_svc, test_dispatch_multi_and_wildcard)
{
	zassert_ok(remappr_node_bus_add_control_handler(REMAPPR_PKT_NONE,
							on_wildcard, NULL),
		   "wildcard register failed");
	zassert_ok(remappr_node_bus_add_control_handler(REMAPPR_PKT_DISPLAY_DATA,
							on_display, NULL),
		   "display register failed");

	/* A HAPTIC_TRIGGER: wildcard sees it, the DISPLAY_DATA handler does not. */
	wild_count = 0;
	display_count = 0;
	struct remappr_haptic_trigger t = {.effect = REMAPPR_HAPTIC_CLICK,
					   .intensity = 80};

	inject_haptic(REMAPPR_CTRL_BROADCAST, &t);
	k_sleep(K_MSEC(20));
	zassert_equal(wild_count, 1, "wildcard missed HAPTIC_TRIGGER");
	zassert_equal(display_count, 0, "DISPLAY handler wrongly saw HAPTIC");

	/* A DISPLAY_DATA verb: wildcard + the DISPLAY handler see it. */
	wild_count = 0;
	display_count = 0;
	uint8_t blob[2] = {0x01, 0x02};

	inject_control(REMAPPR_PKT_DISPLAY_DATA, REMAPPR_CTRL_BROADCAST, blob,
		       sizeof(blob));
	k_sleep(K_MSEC(20));
	zassert_equal(wild_count, 1, "wildcard missed DISPLAY_DATA");
	zassert_equal(display_count, 1, "DISPLAY handler missed its verb");
}

ZTEST_SUITE(haptic_svc, NULL, hap_setup, NULL, NULL, NULL);
