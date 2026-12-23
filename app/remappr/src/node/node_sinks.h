/*
 * What a node does itself when an input asks for it, the same on every function
 * of the node: the system verbs, the BLE host choice, the lights and the haptic
 * actuator. The engine callbacks and the direct actions (TBL_ACTION_BINDING)
 * both end here. Only what the image builds is compiled.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_APP_NODE_SINKS_H_
#define REMAPPR_APP_NODE_SINKS_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/devicetree.h>
#include <zephyr/sys/util.h>

#include <remappr/action.h>
#include <remappr/behavior.h>
#include <remappr/device_runtime.h>

/* The switched peripheral rail: a devicetree node labelled `ext_power` with a
 * `gpios` phandle. */
#define NODE_HAVE_EXT_POWER DT_NODE_HAS_PROP(DT_NODELABEL(ext_power), gpios)

/** The system verbs node_system_action() carries out in this image, 1 <<
 *  REMAPPR_SYS_*. Any other only logs. */
#define NODE_SYSTEM_VERBS                                                                          \
	(REMAPPR_DEVICE_RUNTIME_VERBS | BIT(REMAPPR_SYS_RESET) | BIT(REMAPPR_SYS_BOOTLOADER) |     \
	 (IS_ENABLED(CONFIG_POWEROFF) ? BIT(REMAPPR_SYS_SOFT_OFF) : 0U) |                          \
	 (NODE_HAVE_EXT_POWER ? BIT(REMAPPR_SYS_EXT_POWER_TOGGLE) |                                \
					 BIT(REMAPPR_SYS_EXT_POWER_ON) |                           \
					 BIT(REMAPPR_SYS_EXT_POWER_OFF)                            \
			      : 0U) |                                                              \
	 (IS_ENABLED(CONFIG_REMAPPR_CONFIG_STORE_FLASH) ? BIT(REMAPPR_SYS_CLEAR_STORAGE) : 0U) |   \
	 (IS_ENABLED(CONFIG_LOG_RUNTIME_FILTERING) ? BIT(REMAPPR_SYS_DEBUG_TOGGLE) : 0U) |         \
	 (IS_ENABLED(CONFIG_REMAPPR_HID) ? BIT(REMAPPR_SYS_NKRO_TOGGLE) : 0U))

/** The output actions node_output_action() carries out, 1 << REMAPPR_OUT_*.
 *  The host link itself is the arbiter's pick, so only a BLE host is chosen. */
#define NODE_OUTPUT_ACTIONS                                                                        \
	(IS_ENABLED(CONFIG_REMAPPR_BLE)                                                            \
		 ? BIT(REMAPPR_OUT_BLE) | BIT(REMAPPR_OUT_BT_CLEAR) | BIT(REMAPPR_OUT_BT_NEXT) |   \
			   BIT(REMAPPR_OUT_BT_PREV)                                                \
		 : 0U)

/** The &peripheral kinds this image drives, 1 << REMAPPR_PERIPH_*: what a config
 *  may bind (remappr_config_check_peripherals). */
#define NODE_PERIPHERAL_KINDS                                                                      \
	(IS_ENABLED(CONFIG_REMAPPR_HAPTIC_SVC) ? BIT(REMAPPR_PERIPH_HAPTIC) : 0U)

/** The action kinds node_local_route() carries out besides SYSTEM (struct
 *  remappr_action_caps services). */
#define NODE_ACTION_SERVICES                                                                       \
	((IS_ENABLED(CONFIG_REMAPPR_BLE) ? BIT(REMAPPR_ACT_OUTPUT) : 0U) |                         \
	 (IS_ENABLED(CONFIG_REMAPPR_RGB_LED) ? BIT(REMAPPR_ACT_LIGHTING) : 0U))

#if NODE_HAVE_EXT_POWER
/** Drive the rail on, before anything that may sit behind it. */
void node_ext_power_init(void);
#else
static inline void node_ext_power_init(void)
{
}
#endif

#if defined(CONFIG_REMAPPR_NODE_KEYBOARD) && defined(CONFIG_REMAPPR_NODE_ENGINE)
/** Forget the base layer &setbasesaved kept (kb_engine.c): it names a layer of the
 *  config, so it goes when that is cleared. The running keymap stays on it.
 *  @return 0, or a settings error: it is still kept. */
int kb_base_layer_forget(void);
#else
static inline int kb_base_layer_forget(void)
{
	return 0;
}
#endif

/** Engine system callback. */
void node_system_action(void *user, enum remappr_system_action action);

#if defined(CONFIG_REMAPPR_BLE)
/** Engine output callback. */
void node_output_action(void *user, enum remappr_output_action action, uint8_t profile);
#endif

#if defined(CONFIG_REMAPPR_RGB_LED)
/** Engine lighting callback (node_lighting.c). */
void node_lighting_action(void *user, const struct remappr_lighting_event *ev);
#endif

/** Engine peripheral callback. */
void node_peripheral_action(void *user, enum remappr_peripheral_kind kind, uint16_t code);

/** Run a resolved SYSTEM, OUTPUT or LIGHTING action, on its press (a
 *  node_route_fn, node_action.h). @return false when the image cannot. */
bool node_local_route(uint16_t pos, const struct remappr_output_descriptor *d);

#endif /* REMAPPR_APP_NODE_SINKS_H_ */
