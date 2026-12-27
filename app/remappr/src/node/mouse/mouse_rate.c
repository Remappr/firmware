/*
 * Remappr mouse — the report rate (RUCP §7.4 GET_RATE_LIMITS / SET_REPORT_RATE;
 * docs/plans/input-layout-joystick-plan.md §1).
 *
 * With no rate set, every input report goes out at once: as fast as the
 * slowest transport takes them (the USB poll interval, or the dongle's own USB
 * leg on the radio). A lower rate paces the reports; the accumulator coalesces
 * what arrives in between (main.c).
 *
 * A rate set over the control plane belongs to this unit, not to the pushed
 * config: it is kept under its own settings key and survives a COMMIT, so
 * changing a button in the app does not reset it. Until one is set, the
 * config's TBL_MOUSE report_rate_hz (v4) is the rate.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */
// Pattern check: Strategy (Tier 1) — extended — fills struct remappr_control_rate_ops, the wired-handler idiom app/mouse already uses for remappr_control_mouse_ops.

#include <zephyr/devicetree.h>
#include <zephyr/logging/log.h>

#include <stdbool.h>

#include <remappr/control.h>
#include <remappr/report_rate.h>

#include "mouse_config.h"
#include "mouse_sensor.h"

LOG_MODULE_DECLARE(remappr_mouse_cfg, LOG_LEVEL_INF);

/* The pointer HID interface's IN polling period sets the USB ceiling. */
#define HID_NODE DT_NODELABEL(hid_mouse)
#if DT_NODE_HAS_STATUS_OKAY(HID_NODE)
#define USB_CAP_HZ ((uint16_t)(1000000U / DT_PROP_OR(HID_NODE, in_polling_period_us, 1000)))
#else
#define USB_CAP_HZ 0U
#endif

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#define RADIO_CAP_HZ ((uint16_t)CONFIG_REMAPPR_MOUSE_RADIO_RATE_CAP_HZ)
#else
#define RADIO_CAP_HZ 0U
#endif

static uint16_t rate_hz;   /* the stored (live) rate; 0 = unpaced */
static bool rate_stored;   /* rate_hz was set on this unit: it wins */
static uint16_t config_hz; /* TBL_MOUSE report_rate_hz; 0 = unpaced */

uint16_t mouse_rate_hz(void)
{
	return rate_stored ? rate_hz : config_hz;
}

/* What the mouse delivers unpaced: the highest step every transport takes. */
static uint16_t ceiling_hz(void)
{
	return remappr_report_rate_clamp(UINT16_MAX, USB_CAP_HZ, RADIO_CAP_HZ);
}

/* A rate at (or above) the ceiling is no pacing at all. */
static uint16_t effective(uint16_t hz)
{
	uint16_t clamped = remappr_report_rate_clamp(hz, USB_CAP_HZ, RADIO_CAP_HZ);

	return clamped >= ceiling_hz() ? 0U : clamped;
}

#if defined(CONFIG_SETTINGS)
#include <zephyr/settings/settings.h>

#define RATE_KEY "remappr/mouse/rate"

static int rate_load_cb(const char *key, size_t len, settings_read_cb read_cb,
			void *cb_arg, void *param)
{
	ARG_UNUSED(key);
	ARG_UNUSED(param);
	uint16_t stored = 0U;

	if (len != sizeof(stored) ||
	    read_cb(cb_arg, &stored, sizeof(stored)) != (ssize_t)sizeof(stored)) {
		return 0;
	}
	/* A rate this build can no longer deliver is re-clamped, not refused. */
	rate_hz = effective(stored);
	rate_stored = true;
	return 0;
}

static void rate_load(void)
{
	int err = settings_load_subtree_direct(RATE_KEY, rate_load_cb, NULL);

	if (err) {
		LOG_WRN("Report rate not loaded (%d)", err);
	}
}

static void rate_store(void)
{
	/* Unpaced (0) is stored too: it overrides a config rate like any other. */
	int err = settings_save_one(RATE_KEY, &rate_hz, sizeof(rate_hz));

	if (err) {
		LOG_WRN("Report rate not saved (%d)", err);
	}
}
#else
static void rate_load(void)
{
}

static void rate_store(void)
{
}
#endif /* CONFIG_SETTINGS */

static void get_caps(void *user, uint16_t *usb_cap_hz, uint16_t *radio_cap_hz,
		     uint16_t *current_hz)
{
	ARG_UNUSED(user);
	*usb_cap_hz = USB_CAP_HZ;
	*radio_cap_hz = RADIO_CAP_HZ;
	*current_hz = mouse_rate_hz() != 0U ? mouse_rate_hz() : ceiling_hz();
}

/* Read the sensor once per report: the set rate, else the unpaced ceiling. */
static void pace_sensor(void)
{
	const uint16_t hz = (mouse_rate_hz() != 0U) ? mouse_rate_hz() : ceiling_hz();

	mouse_sensor_set_period_us(hz != 0U ? 1000000U / hz : 0U);
}

/* @p applied_hz is already clamped to a supported step by the control core. */
static int apply_rate(void *user, uint16_t applied_hz)
{
	ARG_UNUSED(user);
	const uint16_t was = rate_hz;

	rate_hz = effective(applied_hz);
	if (rate_hz != was || !rate_stored) {
		rate_store(); /* only a change reaches flash */
	}
	rate_stored = true;
	pace_sensor();
	return 0;
}

static const struct remappr_control_rate_ops rate_ops = {
	.get_caps = get_caps,
	.apply_rate = apply_rate,
};

void mouse_rate_config(uint16_t hz)
{
	config_hz = effective(hz);
	pace_sensor();
}

void mouse_rate_init(struct remappr_control *control)
{
	rate_load();
	pace_sensor();
	remappr_control_set_rate_ops(control, &rate_ops, NULL);
}
