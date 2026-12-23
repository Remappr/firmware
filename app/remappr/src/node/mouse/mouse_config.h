/*
 * Remappr mouse — what the config and the app set: the motion settings the
 * report loop transforms raw sensor samples with, and the control plane that
 * reaches them (device-config plan, step 3).
 *
 * Everything here runs on the report loop (main.c): init, the control poll and
 * the COMMIT it may carry, so the settings need no locking.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_MOUSE_CONFIG_H_
#define REMAPPR_MOUSE_CONFIG_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <remappr/mouse.h>

#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD) /* else the keyboard's */
/** The boot path's config-load hook (remappr/boot.h): open the store (the
 *  live overrides first) and hand back the active config, or -ENOENT. */
int mouse_config_boot_load(const uint8_t **blob, size_t *len);
#endif

/** Load the stored config (or the defaults) and wire the MOUSE verbs. Call
 *  after the USB control interface is registered and before the loop starts.
 *  In a node that is a keyboard too: only the live overrides, to call before the
 *  keyboard loads the config, which reaches the pointer as a config consumer. */
int mouse_config_init(void);

/** The motion settings in force: config values with any live override on top. */
const struct remappr_mouse_motion *mouse_config_motion(void);

/** TBL_MOUSE auto_layer_timeout_ms (0 = the build default). */
uint16_t mouse_config_auto_layer_ms(void);

/** Changes whenever mouse_config_motion() does (a COMMIT or a live verb). */
uint32_t mouse_config_generation(void);

/** Changes with each config applied (a COMMIT), so a button held under the old
 *  button map or actions can be released. */
uint32_t mouse_config_applied(void);

struct remappr_action;

#if !defined(CONFIG_REMAPPR_NODE_KEYBOARD)
/** The action the config binds to physical @p button (TBL_ACTION_BINDING), or
 *  NULL: the button map applies. */
const struct remappr_action *mouse_config_binding(uint8_t button);
#endif

/** One edge of a DEVICE action (DPI stages, sniper; input-layout plan §3). */
void mouse_config_device_action(uint8_t action, uint16_t value, bool pressed);

#if defined(CONFIG_REMAPPR_REPORT_RATE) && defined(CONFIG_REMAPPR_DEVICE_CONFIG)
struct remappr_control;

/** Load the stored report rate and wire GET_RATE_LIMITS / SET_REPORT_RATE into
 *  @p control (mouse_rate.c). */
void mouse_rate_init(struct remappr_control *control);

/** The report rate the loop paces to, Hz; 0 = unpaced (every report at once). */
uint16_t mouse_rate_hz(void);

/** The active config's rate (TBL_MOUSE report_rate_hz; 0 = unpaced). A rate
 *  stored on the unit over SET_REPORT_RATE wins over it. */
void mouse_rate_config(uint16_t hz);
#else
static inline uint16_t mouse_rate_hz(void)
{
	return 0U;
}

static inline void mouse_rate_config(uint16_t hz)
{
	(void)hz;
}
#endif

#endif /* REMAPPR_MOUSE_CONFIG_H_ */
