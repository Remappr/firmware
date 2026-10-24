/*
 * Remappr power off (sleep-wake design, phase 5): the deepest level. The SoC
 * enters system off; RAM is lost and a wake is a reboot (about a second back
 * to a linked radio, the bond and channels are in flash).
 *
 * A device powers off only when something can wake it from there: every
 * gpio-keys button on the board (devicetree), and every part with an
 * arm_off_wake op (a PAW3395 keeps MOTION armed in its rest modes). A part
 * whose wake input cannot wake it from off (a key matrix, for now) keeps the
 * device out of it: its keys would be dead. On a SoC
 * whose GPIO level interrupt does not wake it from system off, or with no
 * wake input, the device stays at sleep (REMAPPR_POWER_OFF is off or
 * remappr_power_off_capable() is false), so it can never be left unwakeable.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/sys/poweroff.h>
#include <zephyr/sys/util.h>

#include <remappr/part_registry.h>
#include <remappr/power_svc.h>

LOG_MODULE_DECLARE(remappr_power, CONFIG_REMAPPR_POWER_LOG_LEVEL);

#define KEY_SPEC(node) GPIO_DT_SPEC_GET(node, gpios),
#define KEYS_OF(node)  DT_FOREACH_CHILD_STATUS_OKAY(node, KEY_SPEC)

#if DT_HAS_COMPAT_STATUS_OKAY(gpio_keys)
static const struct gpio_dt_spec keys[] = {DT_FOREACH_STATUS_OKAY(gpio_keys, KEYS_OF)};
#define KEY_COUNT ARRAY_SIZE(keys)
#else
static const struct gpio_dt_spec keys[1];
#define KEY_COUNT 0U
#endif

/* Parts that wake the device from off; -1 when a part's wake input cannot. */
static int part_wakers(void)
{
	return IS_ENABLED(CONFIG_REMAPPR_PART) ? remappr_part_off_wake_count() : 0;
}

bool remappr_power_off_capable(void)
{
	const int parts = part_wakers();

	return parts >= 0 && (KEY_COUNT > 0U || parts > 0);
}

/* Back to what the gpio-keys driver set (both edges) after a refused off. */
static void keys_restore(size_t n)
{
	for (size_t i = 0; i < n; i++) {
		(void)gpio_pin_interrupt_configure_dt(&keys[i], GPIO_INT_EDGE_BOTH);
	}
}

/* Each button as a level interrupt: on nRF that is the pin's SENSE, the
 * system-off wake. -EBUSY when one is pressed now. */
static int keys_arm(void)
{
	for (size_t i = 0; i < KEY_COUNT; i++) {
		if (gpio_pin_get_dt(&keys[i]) > 0) {
			return -EBUSY;
		}
	}
	for (size_t i = 0; i < KEY_COUNT; i++) {
		int err = gpio_pin_interrupt_configure_dt(&keys[i], GPIO_INT_LEVEL_ACTIVE);

		if (err != 0) {
			keys_restore(i);
			return err;
		}
	}
	return 0;
}

int remappr_power_off(void)
{
	if (!remappr_power_off_capable()) {
		return -ENOTSUP;
	}

	int err = keys_arm();

	if (err != 0) {
		return err;
	}
	/* Parts last: a part's wake line is armed microseconds before the off. */
	err = IS_ENABLED(CONFIG_REMAPPR_PART) ? remappr_part_arm_off_wake() : 0;
	if (err != 0) {
		keys_restore(KEY_COUNT);
		return err;
	}
	LOG_INF("Powering off: %u button(s), %d part(s) wake it", (unsigned int)KEY_COUNT,
		part_wakers());
	LOG_PANIC();
	sys_poweroff();
	CODE_UNREACHABLE;
}
