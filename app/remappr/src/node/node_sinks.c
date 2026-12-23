/*
 * Node sinks (see node_sinks.h): the system verbs, the BLE host choice and the
 * haptic actuator, behind the engine callbacks and the direct actions of every
 * function of the node. The lights are node_lighting.c.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h> /* runtime log level for the &debug verb */
#include <zephyr/sys/reboot.h>
#if defined(CONFIG_POWEROFF)
#include <zephyr/sys/poweroff.h>
#endif
#if defined(CONFIG_RETENTION_BOOT_MODE)
#include <zephyr/retention/bootmode.h>
#endif

#if defined(CONFIG_REMAPPR_BLE)
#include <remappr/ble.h>
#endif
#if defined(CONFIG_REMAPPR_BOOTLOADER)
#include <remappr/bootloader.h>
#endif
#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
#include <remappr/config_store.h>
#include <remappr/device_config.h>
#endif
#if defined(CONFIG_REMAPPR_HAPTIC_SVC)
#include <remappr/haptic_svc.h>
#endif
#if defined(CONFIG_REMAPPR_HID)
#include <remappr/hid.h>
#endif
#if defined(CONFIG_REMAPPR_POWER)
#include <remappr/power_svc.h>
#endif

#include "node_sinks.h"

LOG_MODULE_REGISTER(remappr_node_sinks, LOG_LEVEL_INF);

#if NODE_HAVE_EXT_POWER
static const struct gpio_dt_spec ext_power = GPIO_DT_SPEC_GET(DT_NODELABEL(ext_power), gpios);
static bool ext_power_on;

void node_ext_power_init(void)
{
	if (!gpio_is_ready_dt(&ext_power)) {
		LOG_WRN("ext-power GPIO not ready");
		return;
	}
	if (gpio_pin_configure_dt(&ext_power, GPIO_OUTPUT_ACTIVE) == 0) {
		ext_power_on = true;
	}
}
#endif /* NODE_HAVE_EXT_POWER */

#if defined(CONFIG_LOG_RUNTIME_FILTERING)
/* §5.2-I &debug: flip verbose logging at runtime. */
static void debug_toggle(void)
{
	static bool on;
	uint32_t n = log_src_cnt_get(Z_LOG_LOCAL_DOMAIN_ID);

	on = !on;
	for (uint32_t i = 0; i < n; i++) {
		(void)log_filter_set(NULL, Z_LOG_LOCAL_DOMAIN_ID, (int16_t)i,
				     on ? LOG_LEVEL_DBG : LOG_LEVEL_INF);
	}
	LOG_INF("Debug logging %s", on ? "on" : "off");
}
#endif

void node_system_action(void *user, enum remappr_system_action action)
{
	ARG_UNUSED(user);

	/* The device runtime's own verbs: the battery gauge, unpair, peer pairing,
	 * factory reset. */
	if (remappr_device_runtime_system_action((uint8_t)action)) {
		return;
	}
	switch (action) {
	case REMAPPR_SYS_RESET:
		LOG_INF("System action: reset");
		sys_reboot(SYS_REBOOT_COLD);
		break;
	case REMAPPR_SYS_BOOTLOADER:
		LOG_INF("System action: bootloader");
#if defined(CONFIG_REMAPPR_BOOTLOADER)
		/* The board's first update route that software can enter (firmware
		 * update plan, phase 1a); TBL_UPDATE picks another in phase 2. */
		if (remappr_bootloader_enter(0U) == 0) {
			break;
		}
#endif
#if defined(CONFIG_RETENTION_BOOT_MODE)
		(void)bootmode_set(BOOT_MODE_TYPE_BOOTLOADER);
#endif
		sys_reboot(SYS_REBOOT_COLD);
		break;
#if defined(CONFIG_POWEROFF)
	case REMAPPR_SYS_SOFT_OFF:
		LOG_INF("System action: soft-off");
#if defined(CONFIG_REMAPPR_POWER)
		/* With its wake inputs armed, where the device can wake from off. */
		if (remappr_power_svc_off_now() == 0) {
			break;
		}
#endif
		sys_poweroff(); /* does not return */
		break;
#endif
#if NODE_HAVE_EXT_POWER
	case REMAPPR_SYS_EXT_POWER_TOGGLE:
	case REMAPPR_SYS_EXT_POWER_ON:
	case REMAPPR_SYS_EXT_POWER_OFF:
		ext_power_on = (action == REMAPPR_SYS_EXT_POWER_TOGGLE)
				       ? !ext_power_on
				       : (action == REMAPPR_SYS_EXT_POWER_ON);
		(void)gpio_pin_set_dt(&ext_power, ext_power_on ? 1 : 0);
		LOG_INF("System action: ext-power %s", ext_power_on ? "on" : "off");
		break;
#endif
#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
	case REMAPPR_SYS_CLEAR_STORAGE: {
		int rc = remappr_config_store_wipe(remappr_device_config_store());

		if (rc == REMAPPR_STORE_OK) {
			rc = kb_base_layer_forget();
		}
		LOG_INF("System action: clear storage (%d); defaults apply on next boot", rc);
		break;
	}
#endif
#if defined(CONFIG_LOG_RUNTIME_FILTERING)
	case REMAPPR_SYS_DEBUG_TOGGLE:
		debug_toggle();
		break;
#endif
#if defined(CONFIG_REMAPPR_HID)
	case REMAPPR_SYS_NKRO_TOGGLE:
		remappr_hid_set_nkro(!remappr_hid_nkro_enabled());
		break;
#endif
	default: /* swap keys has no table to swap by, on any image */
		LOG_INF("System action %d: nothing here does it", (int)action);
		break;
	}
}

#if defined(CONFIG_REMAPPR_BLE)
/* The host-link arbiter picks the transport, so what is left to choose is the BLE
 * host: the BT_* verbs drive the profile-slot manager. */
void node_output_action(void *user, enum remappr_output_action action, uint8_t profile)
{
	ARG_UNUSED(user);

	switch (action) {
	case REMAPPR_OUT_BLE:
		if (profile != REMAPPR_OUTPUT_NO_PROFILE) {
			(void)remappr_ble_select_profile(profile);
		}
		break;
	case REMAPPR_OUT_BT_NEXT:
		(void)remappr_ble_next_profile();
		break;
	case REMAPPR_OUT_BT_PREV:
		(void)remappr_ble_prev_profile();
		break;
	case REMAPPR_OUT_BT_CLEAR:
		(void)remappr_ble_clear_profile(
			profile == REMAPPR_OUTPUT_NO_PROFILE ? 0U : profile);
		break;
	default: /* no transport choice, no host disconnect */
		LOG_INF("Output action %d (profile %u): nothing here does it", (int)action,
			profile);
		break;
	}
}
#endif /* CONFIG_REMAPPR_BLE */

/* HAPTIC: the code is the effect (enum remappr_haptic_effect), at full intensity
 * and its own length, cluster-wide like HAPTIC_PULSE. No other kind has a driver,
 * and the store gate refuses a config that binds one (NODE_PERIPHERAL_KINDS). */
void node_peripheral_action(void *user, enum remappr_peripheral_kind kind, uint16_t code)
{
	ARG_UNUSED(user);
#if defined(CONFIG_REMAPPR_HAPTIC_SVC)
	if (kind == REMAPPR_PERIPH_HAPTIC) {
		struct remappr_haptic_trigger t;
		int err = remappr_haptic_from_key(code, &t);

		err = (err != 0) ? err : remappr_haptic_fire(&t);

		if (err != 0) {
			LOG_WRN("Haptic effect %u not fired (%d)", (unsigned int)code, err);
		}
		return;
	}
#endif
	LOG_WRN("Peripheral kind %u has no driver on this build; ignored",
		(unsigned int)kind);
}

bool node_local_route(uint16_t pos, const struct remappr_output_descriptor *d)
{
	ARG_UNUSED(pos);

	switch (d->kind) {
	case REMAPPR_ACT_SYSTEM:
		if (d->pressed) {
			node_system_action(NULL, (enum remappr_system_action)d->u.system.action);
		}
		return true;
#if defined(CONFIG_REMAPPR_BLE)
	case REMAPPR_ACT_OUTPUT:
		if (d->pressed) {
			node_output_action(NULL, (enum remappr_output_action)d->u.output.action,
					   d->u.output.profile);
		}
		return (NODE_OUTPUT_ACTIONS & BIT(d->u.output.action)) != 0U;
#endif
#if defined(CONFIG_REMAPPR_RGB_LED)
	case REMAPPR_ACT_LIGHTING:
		if (d->pressed) {
			node_lighting_action(NULL, &d->u.lighting);
		}
		return true;
#endif
	default:
		return false;
	}
}
