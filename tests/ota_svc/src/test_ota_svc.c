/*
 * OTA service tests on uart_emul (§7/§22, M11b). The test process plays a peer
 * node on a single downstream node-bus port and exercises the BOOTLOADER_COMMAND
 * handler:
 *
 *   - remappr_ota_command() floods the verb and self-applies (prepare runs, the
 *     DFU entry fires after the delay via mock ops);
 *   - a BOOTLOADER_COMMAND arriving as RX drives the same path;
 *   - ABORT cancels a scheduled DFU entry;
 *   - CONFIRM invokes the confirm hook;
 *   - dfu_pending() reflects the scheduled window.
 *
 * The board actions are mocked — nothing reboots.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/serial/uart_emul.h>

#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#include <remappr/ota.h>
#include <remappr/ota_svc.h>

#define OTA_UART DEVICE_DT_GET(DT_NODELABEL(ota_uart))

/* ---- mock board ops ------------------------------------------------------ */

static volatile int prepare_calls;
static volatile int enter_dfu_calls;
static volatile int confirm_calls;
static volatile uint8_t last_image;
static volatile uint8_t last_flags;

static void mock_prepare(void *user)
{
	ARG_UNUSED(user);
	prepare_calls++;
}

static void mock_enter_dfu(uint8_t image, uint8_t flags, void *user)
{
	ARG_UNUSED(user);
	last_image = image;
	last_flags = flags;
	enter_dfu_calls++;
}

static void mock_confirm(void *user)
{
	ARG_UNUSED(user);
	confirm_calls++;
}

static const struct remappr_ota_svc_ops mock_ops = {
	.prepare = mock_prepare,
	.enter_dfu = mock_enter_dfu,
	.confirm_image = mock_confirm,
};

static void reset_counts(void)
{
	prepare_calls = 0;
	enter_dfu_calls = 0;
	confirm_calls = 0;
	last_image = 0xFF;
	last_flags = 0xFF;
}

/* ---- TX frame parsing ---------------------------------------------------- */

static bool tx_has_control(uint8_t type)
{
	uint8_t raw[512];
	uint32_t n = uart_emul_get_tx_data(OTA_UART, raw, sizeof(raw));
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

static void inject_bl(uint16_t dst, const struct remappr_bootloader_command *c)
{
	uint8_t body[REMAPPR_BOOTLOADER_COMMAND_LEN];
	struct remappr_ctrl_header h = {
		.len = REMAPPR_BOOTLOADER_COMMAND_LEN,
		.type = REMAPPR_PKT_BOOTLOADER_COMMAND,
		.src = 0, .dst = dst, .hop_limit = 8,
	};
	uint8_t frame[REMAPPR_CTRL_FRAME_MAX];
	int n;

	zassert_equal(remappr_bootloader_command_encode(c, body),
		      (int)REMAPPR_BOOTLOADER_COMMAND_LEN);
	n = remappr_ctrl_frame(&h, body, frame, sizeof(frame));
	zassert_true(n > 0, "peer control frame build failed (%d)", n);
	uart_emul_put_rx_data(OTA_UART, frame, (size_t)n);
}

/* ---- setup --------------------------------------------------------------- */

static void *ota_setup(void)
{
	zassert_ok(remappr_node_bus_init(), "node_bus init failed");
	zassert_ok(remappr_ota_svc_init(), "ota svc init failed");
	return NULL;
}

static void ota_before(void *f)
{
	ARG_UNUSED(f);
	reset_counts();
	remappr_ota_svc_set_ops(&mock_ops, NULL);
}

/* remappr_ota_command floods the verb and self-applies (prepare + DFU entry). */
ZTEST(ota_svc, test_command_floods_and_enters_dfu)
{
	struct remappr_bootloader_command c = {
		.command = REMAPPR_BL_ENTER_DFU,
		.flags = REMAPPR_BL_FLAG_ATOMIC_PAIR,
		.image = 1,
		.delay_ms = 200,
	};

	zassert_ok(remappr_ota_command(&c), "command failed");
	k_sleep(K_MSEC(30)); /* let node_bus deliver the self-applied frame */

	zassert_true(tx_has_control(REMAPPR_PKT_BOOTLOADER_COMMAND),
		     "command did not flood BOOTLOADER_COMMAND");
	zassert_equal(prepare_calls, 1, "prepare (all-keys-released) not called");
	zassert_true(remappr_ota_svc_dfu_pending(), "DFU should be pending in the delay window");
	zassert_equal(enter_dfu_calls, 0, "DFU entered before the delay elapsed");

	k_sleep(K_MSEC(220));
	zassert_equal(enter_dfu_calls, 1, "DFU did not enter after the delay");
	zassert_equal(last_image, 1, "wrong image");
	zassert_equal(last_flags, REMAPPR_BL_FLAG_ATOMIC_PAIR, "wrong flags");
	zassert_false(remappr_ota_svc_dfu_pending(), "DFU still pending after entry");
}

/* A received ENTER_DFU drives the same path. */
ZTEST(ota_svc, test_rx_enter_dfu)
{
	struct remappr_bootloader_command c = {
		.command = REMAPPR_BL_ENTER_DFU, .image = 0, .delay_ms = 5,
	};

	inject_bl(REMAPPR_CTRL_BROADCAST, &c);
	k_sleep(K_MSEC(40));
	zassert_equal(prepare_calls, 1, "prepare not called on RX");
	zassert_equal(enter_dfu_calls, 1, "DFU not entered on RX");
}

/* ABORT cancels a scheduled DFU entry. */
ZTEST(ota_svc, test_abort_cancels)
{
	struct remappr_bootloader_command enter = {
		.command = REMAPPR_BL_ENTER_DFU, .delay_ms = 300,
	};
	struct remappr_bootloader_command abort = {
		.command = REMAPPR_BL_ABORT,
	};

	inject_bl(REMAPPR_CTRL_BROADCAST, &enter);
	k_sleep(K_MSEC(40));
	zassert_true(remappr_ota_svc_dfu_pending(), "should be pending");

	inject_bl(REMAPPR_CTRL_BROADCAST, &abort);
	k_sleep(K_MSEC(40));
	zassert_false(remappr_ota_svc_dfu_pending(), "abort left it pending");
	zassert_equal(enter_dfu_calls, 0, "abort did not cancel the DFU entry");
}

/* CONFIRM invokes the confirm hook and schedules no reboot. */
ZTEST(ota_svc, test_confirm)
{
	struct remappr_bootloader_command c = {
		.command = REMAPPR_BL_CONFIRM,
	};

	inject_bl(REMAPPR_CTRL_BROADCAST, &c);
	k_sleep(K_MSEC(40));
	zassert_equal(confirm_calls, 1, "confirm hook not called");
	zassert_equal(enter_dfu_calls, 0, "confirm wrongly entered DFU");
	zassert_false(remappr_ota_svc_dfu_pending(), "confirm scheduled a reboot");
}

/* Missing ops: the service still logs/tracks without crashing. */
ZTEST(ota_svc, test_no_ops_safe)
{
	struct remappr_bootloader_command c = {
		.command = REMAPPR_BL_ENTER_DFU, .delay_ms = 5,
	};

	remappr_ota_svc_set_ops(NULL, NULL);
	inject_bl(REMAPPR_CTRL_BROADCAST, &c);
	k_sleep(K_MSEC(40));
	/* No hooks fired, but the pending flag still cleared after the window. */
	zassert_equal(enter_dfu_calls, 0, "no-ops should not call enter_dfu");
	zassert_false(remappr_ota_svc_dfu_pending(), "pending not cleared");
}

/* originating a malformed command is rejected before flooding. */
ZTEST(ota_svc, test_command_validates)
{
	struct remappr_bootloader_command bad = {
		.command = REMAPPR_BL_COMMAND_COUNT, /* unknown */
	};

	zassert_equal(remappr_ota_command(&bad), -EINVAL);
	zassert_equal(remappr_ota_command(NULL), -EINVAL);
}

ZTEST_SUITE(ota_svc, NULL, ota_setup, ota_before, NULL, NULL);
