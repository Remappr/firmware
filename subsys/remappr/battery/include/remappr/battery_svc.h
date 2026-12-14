// Pattern check: Observer (Tier 1) — applied — one battery sampler notifies a link-time list of listeners (radio, BLE, OLED, LEDs) so the sampler names none of them, as the power listener section already does.
/*
 * Remappr battery service (sleep / wake design, phase 3): the one sampler of
 * the device's battery, and the battery part.
 *
 * Every report period the service reads the devicetree-selected source
 * (remappr_battery_read) plus the optional `charging-gpios` of the
 * `remappr,battery` node, keeps the reading, and hands it to every listener:
 * the radio (REPORT_BATTERY), BLE BAS, whatever else. It also tracks the low
 * threshold and asks the listeners that can show something (OLED, RGB, status
 * LEDs) to show the charge: when it gets low and on demand (the show-battery
 * key), as the part's "Show on device" setting allows.
 *
 * The part (class BATTERY) carries the settings (low %, report period, show
 * on device) and the metrics (level, mV, charging).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_BATTERY_SVC_H_
#define REMAPPR_BATTERY_SVC_H_

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <zephyr/sys/iterable_sections.h>

#include <remappr/battery.h>

#ifdef __cplusplus
extern "C" {
#endif

/** A subsystem that follows the battery. Both hooks are optional; they run on
 *  the system work queue. */
struct remappr_battery_listener {
	/** A new reading (every report period). */
	void (*reading)(const struct remappr_battery_reading *r);
	/** Show the charge on the device for @p ms (@p low: it is low). */
	void (*show)(const struct remappr_battery_reading *r, bool low, uint32_t ms);
};

/** Register a battery listener (file scope). */
#define REMAPPR_BATTERY_LISTENER_DEFINE(_name, ...)                                                \
	static const STRUCT_SECTION_ITERABLE(remappr_battery_listener, _name) = {__VA_ARGS__}

#if defined(CONFIG_REMAPPR_BATTERY_SVC)

/** The last reading. @return 0, or -ENODATA before the first one. */
int remappr_battery_svc_get(struct remappr_battery_reading *out);

/** Is the battery low now (at or below the threshold, not charging)? */
bool remappr_battery_svc_low(void);

/** Show the charge on the device now (the show-battery key), unless the
 *  part's "Show on device" setting is never. */
void remappr_battery_svc_show(void);

/** Take a reading now instead of at the next period. */
void remappr_battery_svc_sample(void);

#else

static inline int remappr_battery_svc_get(struct remappr_battery_reading *out)
{
	(void)out;
	return -ENOTSUP;
}

static inline bool remappr_battery_svc_low(void)
{
	return false;
}

static inline void remappr_battery_svc_show(void)
{
}

static inline void remappr_battery_svc_sample(void)
{
}

#endif /* CONFIG_REMAPPR_BATTERY_SVC */

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_BATTERY_SVC_H_ */
