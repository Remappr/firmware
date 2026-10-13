/*
 * Remappr bootloader entry (see remappr/bootloader.h): reboot into the board's
 * own bootloader the way its remappr,bootloader-entry node says — write the
 * marker the bootloader looks for, and/or pull the reset line.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/retained_mem.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/reboot.h>

#include <remappr/bootloader.h>

LOG_MODULE_REGISTER(remappr_bootloader, CONFIG_REMAPPR_BOOTLOADER_LOG_LEVEL);

#define ENTRY_NODE DT_COMPAT_GET_ANY_STATUS_OKAY(remappr_bootloader_entry)

#if DT_NODE_EXISTS(ENTRY_NODE)

#define HAS_MARKER    DT_NODE_HAS_PROP(ENTRY_NODE, retained_mem)
#define HAS_RESET_PIN DT_NODE_HAS_PROP(ENTRY_NODE, reset_gpios)

BUILD_ASSERT(HAS_MARKER || HAS_RESET_PIN,
	     "remappr,bootloader-entry needs retained-mem or reset-gpios");
BUILD_ASSERT(!HAS_MARKER || DT_NODE_HAS_PROP(ENTRY_NODE, value),
	     "remappr,bootloader-entry: retained-mem needs a value");

#if HAS_MARKER
static const struct device *const marker_mem =
	DEVICE_DT_GET(DT_PHANDLE(ENTRY_NODE, retained_mem));

static bool marker_ready(void)
{
	return device_is_ready(marker_mem);
}

static int write_marker(void)
{
	uint8_t marker = DT_PROP(ENTRY_NODE, value);

	return retained_mem_write(marker_mem, DT_PROP(ENTRY_NODE, offset),
				  &marker, sizeof(marker));
}
#else
static bool marker_ready(void)
{
	return true;
}

static int write_marker(void)
{
	return 0;
}
#endif

#if HAS_RESET_PIN
static const struct gpio_dt_spec reset_pin =
	GPIO_DT_SPEC_GET(ENTRY_NODE, reset_gpios);

static bool reset_pin_ready(void)
{
	return gpio_is_ready_dt(&reset_pin);
}

/* Pull the reset line: the chip resets by pin, which the bootloader takes as
 * "stay in update mode". Returns only if driving the pin failed. */
static int reset(void)
{
	return gpio_pin_configure_dt(&reset_pin, GPIO_OUTPUT_ACTIVE);
}
#else
static bool reset_pin_ready(void)
{
	return true;
}

static int reset(void)
{
	sys_reboot(SYS_REBOOT_WARM);
	return 0;
}
#endif

static void enter_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);

	int err = write_marker();

	if (err) {
		/* Rebooting without the marker would just restart the app. */
		LOG_ERR("Bootloader marker not written (%d)", err);
		return;
	}
	LOG_INF("Rebooting into the bootloader");
	err = reset();
	LOG_ERR("Reset line not driven (%d)", err);
}

static K_WORK_DELAYABLE_DEFINE(enter_work, enter_work_fn);

bool remappr_bootloader_available(void)
{
	return marker_ready() && reset_pin_ready();
}

int remappr_bootloader_enter(uint32_t delay_ms)
{
	if (!remappr_bootloader_available()) {
		return -ENOTSUP;
	}
	(void)k_work_reschedule(&enter_work, K_MSEC(delay_ms));
	return 0;
}

#else /* no remappr,bootloader-entry node */

bool remappr_bootloader_available(void)
{
	return false;
}

int remappr_bootloader_enter(uint32_t delay_ms)
{
	ARG_UNUSED(delay_ms);
	return -ENOTSUP;
}

#endif
