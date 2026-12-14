/*
 * Remappr power service: the device idle clock (remappr/power.h) on a timer,
 * fed by every input event, applied to every part (remappr_part_power) and to
 * the subsystems that registered a listener (the radio).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_POWER_SVC_H_
#define REMAPPR_POWER_SVC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/sys/iterable_sections.h>

#include <remappr/power.h>

#ifdef __cplusplus
extern "C" {
#endif

/** A subsystem that follows the power level but is not a part. Called from
 *  the system work queue on every level change, lightest-to-deepest order is
 *  not guaranteed between listeners. */
struct remappr_power_listener {
	void (*changed)(enum remappr_power_level level);
};

/** Register @p _fn as a power-level listener (file scope). */
#define REMAPPR_POWER_LISTENER_DEFINE(_name, _fn)                                                  \
	static const STRUCT_SECTION_ITERABLE(remappr_power_listener, _name) = {.changed = (_fn)}

/** An input device that judges its own activity: its ABS events are not
 *  counted as activity (an analog axis reports ADC noise while untouched), and
 *  its driver calls remappr_power_svc_activity() when the user really moved
 *  it. Its key and relative events still count. */
struct remappr_power_quiet_input {
	const struct device *dev;
};

/** Register @p _dev as a quiet input (file scope). */
#define REMAPPR_POWER_QUIET_INPUT_DEFINE(_name, _dev)                                              \
	static const STRUCT_SECTION_ITERABLE(remappr_power_quiet_input, _name) = {.dev = (_dev)}

/** Start the clock with the build defaults. Idempotent. */
int remappr_power_svc_start(void);

/** A config's TBL_POWER: its set fields over the defaults (NULL = defaults). */
void remappr_power_svc_apply(const struct remappr_power_settings *s);

/** A config's TBL_POWER is valid (absent = valid). @return 0 or a negative
 *  remappr_config_result. */
int remappr_power_svc_config_check(const uint8_t *blob, size_t len);

/** Apply a config's TBL_POWER (NULL / absent / unreadable = the defaults). */
void remappr_power_svc_config_apply(const uint8_t *blob, size_t len);

/** Something the user did (any input). Cheap, any context. */
void remappr_power_svc_activity(void);

/** An input is held off its rest (true) or back at it (false): a stick or
 *  trigger held steady sends nothing, so while any hold stands the level goes
 *  no deeper than IDLE. Each hold is released once; the release does not count
 *  as activity by itself (the move back to rest does). Any context. */
void remappr_power_svc_hold(bool on);

/** External power came (true) or went: on external power nothing sleeps. */
void remappr_power_svc_set_external(bool present);

/** The level the device is at now. */
enum remappr_power_level remappr_power_svc_level(void);

/** An input is held now (a key or another hold source). Any context. */
bool remappr_power_svc_held(void);

/** Follow a cluster leader's @p level, or stop (REMAPPR_POWER_NO_LEADER); own
 *  input keeps the device ACTIVE for @p grace_ms (remappr_power_set_leader).
 *  Any context. */
void remappr_power_svc_follow(uint8_t level, uint32_t grace_ms);

/** The deepest level allowed (REMAPPR_POWER_OFF = no cap). Any context. */
void remappr_power_svc_set_cap(enum remappr_power_level cap);

#if defined(CONFIG_REMAPPR_POWER_OFF)
/** Something can wake the device from power off (a button, a part's wake
 *  input), so it may enter it. */
bool remappr_power_off_capable(void);

/** Arm every wake input and enter system off now; does not return on
 *  success. @return -ENOTSUP (nothing would wake it), -EBUSY (an input is
 *  active now), or a driver error. */
int remappr_power_off(void);
#else
static inline bool remappr_power_off_capable(void)
{
	return false;
}
#endif

/** Power off now (a soft-off key) when the device can wake from it, retrying
 *  while an input is held. @return 0 when it will power off, -ENOTSUP when
 *  it cannot. */
int remappr_power_svc_off_now(void);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_POWER_SVC_H_ */
