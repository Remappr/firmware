/*
 * Remappr dongle — applies the settings of a pushed config (TBL_DONGLE): the
 * pairing window, the PAIR_DONE replay grace, the HID failsafe and roster
 * horizons, the USB report-buffer wait and the NKRO routing. A setting the
 * config leaves out keeps the image's Kconfig value, so a dongle with no config
 * behaves exactly as before. Without CONFIG_REMAPPR_DEVICE_CONFIG every setting
 * stays at its Kconfig value.
 *
 * Runs on the receiver loop (init, and COMMIT through the relay), which owns
 * the hub, so nothing here needs locking.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/logging/log.h>

#include <remappr/board_caps.h>

#include "dongle_config.h"
#include "dongle_internal.h"
#include "usb.h"

LOG_MODULE_DECLARE(remappr_dongle_hub, CONFIG_REMAPPR_DONGLE_LOG_LEVEL);

static uint32_t pair_window_ms = CONFIG_REMAPPR_DONGLE_PAIR_WINDOW_MS;
static uint32_t pair_done_replay_ms = CONFIG_REMAPPR_DONGLE_PAIR_DONE_REPLAY_MS;

uint32_t dongle_config_pair_window_ms(void)
{
	return pair_window_ms;
}

uint32_t dongle_config_pair_done_replay_ms(void)
{
	return pair_done_replay_ms;
}

#if defined(CONFIG_REMAPPR_DEVICE_CONFIG)

#include <app_version.h>

#include <remappr/byte_order.h>
#include <remappr/config_blob.h>
#include <remappr/device_config.h>

static int check(const uint8_t *blob, size_t len)
{
	struct remappr_dongle_settings s;

	return remappr_config_decode_dongle(blob, len, &s);
}

/* Value the config sets, else the image default. */
static uint32_t pick(const struct remappr_dongle_settings *s, uint16_t bit,
		     uint32_t value, uint32_t dflt)
{
	return (s->set & bit) ? value : dflt;
}

static int apply(const uint8_t *blob, size_t len)
{
	struct remappr_dongle_settings s = {0};

	if (blob != NULL) {
		int rc = remappr_config_decode_dongle(blob, len, &s);

		if (rc != REMAPPR_CONFIG_OK) {
			return rc;
		}
	}

	pair_window_ms = pick(&s, REMAPPR_DONGLE_SET_PAIR_WINDOW,
			      s.pair_window_ms, CONFIG_REMAPPR_DONGLE_PAIR_WINDOW_MS);
	pair_done_replay_ms = pick(&s, REMAPPR_DONGLE_SET_PAIR_DONE_REPLAY,
				   s.pair_done_replay_ms,
				   CONFIG_REMAPPR_DONGLE_PAIR_DONE_REPLAY_MS);
	/* 0 = the radio_proto default horizon. */
	remappr_failsafe_set_timeouts(
		&hub.failsafe,
		pick(&s, REMAPPR_DONGLE_SET_FAILSAFE, s.failsafe_ms * 1000U, 0U),
		pick(&s, REMAPPR_DONGLE_SET_ROSTER_LIVE, s.roster_live_ms * 1000U,
		     0U));
	remappr_dongle_usb_set_submit_timeout_ms(
		pick(&s, REMAPPR_DONGLE_SET_HID_SUBMIT, s.hid_submit_timeout_ms,
		     CONFIG_REMAPPR_DONGLE_HID_SUBMIT_TIMEOUT_MS));
	if (s.set & REMAPPR_DONGLE_SET_NKRO) {
		remappr_dongle_usb_nkro_from_config(s.nkro, rd_u32(&blob[8]));
	}

	LOG_INF("Settings: pair window %u ms, failsafe %u us, roster %u us",
		pair_window_ms, hub.failsafe.timeout_us,
		hub.failsafe.roster_live_us);
	return 0;
}

int dongle_config_init(void)
{
	static struct remappr_device_config_desc desc = {
		.info = {
			.schema_version = REMAPPR_BLOB_READER_VERSION,
			.fw_major = APP_VERSION_MAJOR,
			.fw_minor = APP_VERSION_MINOR,
			.fw_patch = APP_PATCHLEVEL,
			.role = REMAPPR_ROLE_DONGLE,
			.personality = REMAPPR_PERSONALITY_DONGLE,
		},
		.personality = REMAPPR_PERSONALITY_DONGLE,
		.check = check,
		.apply = apply,
	};

#if defined(CONFIG_REMAPPR_CAPABILITIES_DT)
	/* The identity block's hw_caps, the same bits GET_DEVICE_INFO reports. */
	desc.info.hw_caps = remappr_caps_runtime();
#endif
	return remappr_device_config_init(&desc);
}

#else /* !CONFIG_REMAPPR_DEVICE_CONFIG */

int dongle_config_init(void)
{
	return 0; /* Kconfig values only */
}

#endif /* CONFIG_REMAPPR_DEVICE_CONFIG */
