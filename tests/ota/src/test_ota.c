/*
 * OTA device-side model (§22, M11): BOOTLOADER_COMMAND codec (round-trip,
 * golden byte layout FROZEN, unknown-command rejection) and the update-status
 * state machine (happy path, illegal-transition rejection, abort, fail, percent,
 * UX hint mapping).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/ztest.h>

#include <remappr/ota.h>

#include <errno.h>
#include <stddef.h>

/* ---- BOOTLOADER_COMMAND codec ------------------------------------------- */

ZTEST_SUITE(ota_codec, NULL, NULL, NULL, NULL, NULL);

ZTEST(ota_codec, test_roundtrip)
{
	struct remappr_bootloader_command c = {
		.command = REMAPPR_BL_ENTER_DFU,
		.flags = REMAPPR_BL_FLAG_ATOMIC_PAIR | REMAPPR_BL_FLAG_FORCE,
		.image = 1,
		.delay_ms = 0x1234,
	};
	struct remappr_bootloader_command got;
	uint8_t buf[REMAPPR_BOOTLOADER_COMMAND_LEN];

	zassert_equal(remappr_bootloader_command_encode(&c, buf),
		      (int)REMAPPR_BOOTLOADER_COMMAND_LEN);
	zassert_equal(remappr_bootloader_command_decode(buf, &got), 0);
	zassert_equal(got.command, c.command);
	zassert_equal(got.flags, c.flags);
	zassert_equal(got.image, c.image);
	zassert_equal(got.delay_ms, c.delay_ms);
}

ZTEST(ota_codec, test_golden_layout)
{
	/* FROZEN wire body — editing this array is a protocol break. */
	static const uint8_t golden[REMAPPR_BOOTLOADER_COMMAND_LEN] = {
		0x01,       /* command = ENTER_DFU */
		0x03,       /* flags   = ATOMIC_PAIR | FORCE */
		0x00,       /* image   = main app */
		0xD0, 0x07, /* delay_ms = 2000, little-endian */
	};
	struct remappr_bootloader_command c = {
		.command = REMAPPR_BL_ENTER_DFU,
		.flags = REMAPPR_BL_FLAG_ATOMIC_PAIR | REMAPPR_BL_FLAG_FORCE,
		.image = 0,
		.delay_ms = 2000,
	};
	uint8_t buf[REMAPPR_BOOTLOADER_COMMAND_LEN];

	zassert_equal(remappr_bootloader_command_encode(&c, buf),
		      (int)REMAPPR_BOOTLOADER_COMMAND_LEN);
	zassert_mem_equal(buf, golden, sizeof(golden));
}

ZTEST(ota_codec, test_decode_rejects_unknown)
{
	uint8_t buf[REMAPPR_BOOTLOADER_COMMAND_LEN] = {
		REMAPPR_BL_COMMAND_COUNT, 0, 0, 0, 0,
	};
	struct remappr_bootloader_command c;

	zassert_equal(remappr_bootloader_command_decode(buf, &c), -EINVAL);
}

ZTEST(ota_codec, test_codec_null)
{
	struct remappr_bootloader_command c = {0};
	uint8_t buf[REMAPPR_BOOTLOADER_COMMAND_LEN];

	zassert_equal(remappr_bootloader_command_encode(NULL, buf), -EINVAL);
	zassert_equal(remappr_bootloader_command_encode(&c, NULL), -EINVAL);
	zassert_equal(remappr_bootloader_command_decode(NULL, &c), -EINVAL);
	zassert_equal(remappr_bootloader_command_decode(buf, NULL), -EINVAL);
}

/* ---- OTA status state machine ------------------------------------------- */

ZTEST_SUITE(ota_state, NULL, NULL, NULL, NULL, NULL);

/* Full successful update: idle -> ... -> confirming -> idle. */
ZTEST(ota_state, test_happy_path)
{
	struct remappr_ota_status s;

	remappr_ota_init(&s);
	zassert_equal(s.state, REMAPPR_OTA_IDLE);

	zassert_equal(remappr_ota_begin(&s, 1000), 0);
	zassert_equal(s.state, REMAPPR_OTA_DOWNLOADING);

	zassert_equal(remappr_ota_progress(&s, 500), 0);
	zassert_equal(remappr_ota_percent(&s), 50);

	zassert_equal(remappr_ota_download_done(&s), 0);
	zassert_equal(s.state, REMAPPR_OTA_VERIFYING);
	zassert_equal(remappr_ota_verify_ok(&s), 0);
	zassert_equal(s.state, REMAPPR_OTA_APPLYING);
	zassert_equal(remappr_ota_apply_done(&s), 0);
	zassert_equal(s.state, REMAPPR_OTA_REBOOTING);
	zassert_equal(remappr_ota_booted_test(&s), 0);
	zassert_equal(s.state, REMAPPR_OTA_CONFIRMING);
	zassert_equal(remappr_ota_confirmed(&s), 0);
	zassert_equal(s.state, REMAPPR_OTA_IDLE);
	zassert_equal(s.total_bytes, 0);
}

/* Illegal transitions are rejected and leave the state unchanged. */
ZTEST(ota_state, test_illegal_transitions)
{
	struct remappr_ota_status s;

	remappr_ota_init(&s);

	/* No download in flight. */
	zassert_equal(remappr_ota_download_done(&s), -EINVAL);
	zassert_equal(remappr_ota_verify_ok(&s), -EINVAL);
	zassert_equal(remappr_ota_progress(&s, 1), -EINVAL);
	zassert_equal(s.state, REMAPPR_OTA_IDLE);

	zassert_equal(remappr_ota_begin(&s, 100), 0);
	/* Can't skip verify. */
	zassert_equal(remappr_ota_verify_ok(&s), -EINVAL);
	zassert_equal(remappr_ota_apply_done(&s), -EINVAL);
	zassert_equal(s.state, REMAPPR_OTA_DOWNLOADING);

	/* Can't begin twice. */
	zassert_equal(remappr_ota_begin(&s, 200), -EINVAL);
	zassert_equal(s.total_bytes, 100);
}

/* booted_test is reachable from a fresh boot (IDLE), not mid-download. */
ZTEST(ota_state, test_booted_from_fresh_boot)
{
	struct remappr_ota_status s;

	remappr_ota_init(&s);
	zassert_equal(remappr_ota_booted_test(&s), 0);
	zassert_equal(s.state, REMAPPR_OTA_CONFIRMING);

	remappr_ota_init(&s);
	zassert_equal(remappr_ota_begin(&s, 100), 0);
	zassert_equal(remappr_ota_booted_test(&s), -EINVAL);
}

/* Abort from any active state returns to idle and clears progress. */
ZTEST(ota_state, test_abort)
{
	struct remappr_ota_status s;

	remappr_ota_init(&s);
	zassert_equal(remappr_ota_begin(&s, 1000), 0);
	zassert_equal(remappr_ota_progress(&s, 400), 0);

	zassert_equal(remappr_ota_abort(&s), 0);
	zassert_equal(s.state, REMAPPR_OTA_IDLE);
	zassert_equal(s.recv_bytes, 0);
	zassert_equal(s.total_bytes, 0);

	/* Abort when already idle is a no-op success. */
	zassert_equal(remappr_ota_abort(&s), 0);
	zassert_equal(s.state, REMAPPR_OTA_IDLE);
}

/* fail() moves to ERROR with the reason, from any state. */
ZTEST(ota_state, test_fail)
{
	struct remappr_ota_status s;

	remappr_ota_init(&s);
	zassert_equal(remappr_ota_begin(&s, 1000), 0);
	zassert_equal(remappr_ota_download_done(&s), 0);

	remappr_ota_fail(&s, REMAPPR_OTA_ERR_VERIFY);
	zassert_equal(s.state, REMAPPR_OTA_ERROR);
	zassert_equal(s.error, REMAPPR_OTA_ERR_VERIFY);
	zassert_equal(remappr_ota_ux_hint(&s), REMAPPR_OTA_UX_ERROR);

	/* Recover via abort. */
	zassert_equal(remappr_ota_abort(&s), 0);
	zassert_equal(s.state, REMAPPR_OTA_IDLE);
	zassert_equal(s.error, REMAPPR_OTA_ERR_NONE);
}

/* percent: clamps to total, 0 when total unknown or not downloading. */
ZTEST(ota_state, test_percent)
{
	struct remappr_ota_status s;

	remappr_ota_init(&s);
	zassert_equal(remappr_ota_percent(&s), 0); /* idle */

	/* Unknown total stays at 0%. */
	zassert_equal(remappr_ota_begin(&s, 0), 0);
	zassert_equal(remappr_ota_progress(&s, 9999), 0);
	zassert_equal(remappr_ota_percent(&s), 0);

	remappr_ota_init(&s);
	zassert_equal(remappr_ota_begin(&s, 200), 0);
	zassert_equal(remappr_ota_progress(&s, 100), 0);
	zassert_equal(remappr_ota_percent(&s), 50);

	/* Over-report clamps to 100, not >100. */
	zassert_equal(remappr_ota_progress(&s, 999), 0);
	zassert_equal(s.recv_bytes, 200);
	zassert_equal(remappr_ota_percent(&s), 100);

	/* Once verifying, percent is no longer a download metric. */
	zassert_equal(remappr_ota_download_done(&s), 0);
	zassert_equal(remappr_ota_percent(&s), 0);
}

/* UX hint maps each state to its display-agnostic cue. */
ZTEST(ota_state, test_ux_hint)
{
	struct remappr_ota_status s;

	remappr_ota_init(&s);
	zassert_equal(remappr_ota_ux_hint(&s), REMAPPR_OTA_UX_NONE);
	zassert_equal(remappr_ota_begin(&s, 100), 0);
	zassert_equal(remappr_ota_ux_hint(&s), REMAPPR_OTA_UX_PROGRESS);
	zassert_equal(remappr_ota_download_done(&s), 0);
	zassert_equal(remappr_ota_ux_hint(&s), REMAPPR_OTA_UX_BUSY);
	zassert_equal(remappr_ota_verify_ok(&s), 0);
	zassert_equal(remappr_ota_ux_hint(&s), REMAPPR_OTA_UX_BUSY);
	zassert_equal(remappr_ota_apply_done(&s), 0);
	zassert_equal(remappr_ota_ux_hint(&s), REMAPPR_OTA_UX_BUSY);
	zassert_equal(remappr_ota_booted_test(&s), 0);
	zassert_equal(remappr_ota_ux_hint(&s), REMAPPR_OTA_UX_CONFIRM);
}

/* NULL arguments are tolerated. */
ZTEST(ota_state, test_null_safety)
{
	remappr_ota_init(NULL);
	zassert_equal(remappr_ota_begin(NULL, 1), -EINVAL);
	zassert_equal(remappr_ota_progress(NULL, 1), -EINVAL);
	zassert_equal(remappr_ota_download_done(NULL), -EINVAL);
	zassert_equal(remappr_ota_abort(NULL), -EINVAL);
	remappr_ota_fail(NULL, REMAPPR_OTA_ERR_FLASH);
	zassert_equal(remappr_ota_percent(NULL), 0);
	zassert_equal(remappr_ota_ux_hint(NULL), REMAPPR_OTA_UX_NONE);
}
