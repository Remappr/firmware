/*
 * Remappr power off (sleep-wake design, phase 5): the deepest level. The SoC
 * enters system off; RAM is lost and a wake is a reboot (about half a second
 * back to a linked radio, the bond and channels are in flash).
 *
 * Universal: the inputs are every gpio-keys button (devicetree; not the
 * board's safe-boot button, whose wake press would start safe mode) and every
 * part that declares a wake input (its off_wake op names the pins: a matrix's
 * sense lines with its drive lines held, a sensor's IRQ). The chip's wake
 * backend (remappr/wake_backend.h, one per chip family) says which pins can
 * wake it and on which line; the plan (remappr/off_wake.h) decides which
 * inputs wake the device. The board's devicetree may set a remappr,power-off
 * node: partial-wake (power off even when only some inputs can wake it) and
 * wake-first-gpios (the pin that gets a contested wake line). Without a
 * backend, or with no input that wakes it, the deepest level stays sleep.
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

#include <remappr/off_wake.h>
#include <remappr/power_svc.h>
#include <remappr/wake_backend.h>
#if defined(CONFIG_REMAPPR_PART)
#include <remappr/part_registry.h>
#endif

LOG_MODULE_DECLARE(remappr_power, CONFIG_REMAPPR_POWER_LOG_LEVEL);

/* ---- the board: buttons and its power-off choices (devicetree) ---------------------------- */

#define KEY_SPEC(node) GPIO_DT_SPEC_GET(node, gpios),
#define KEYS_OF(node)  DT_FOREACH_CHILD_STATUS_OKAY(node, KEY_SPEC)

#if DT_HAS_COMPAT_STATUS_OKAY(gpio_keys)
static const struct gpio_dt_spec keys[] = {DT_FOREACH_STATUS_OKAY(gpio_keys, KEYS_OF)};
#define KEY_COUNT ARRAY_SIZE(keys)
#else
static const struct gpio_dt_spec keys[1];
#define KEY_COUNT 0U
#endif

#define POLICY_NODE DT_COMPAT_GET_ANY_STATUS_OKAY(remappr_power_off)

#if DT_NODE_EXISTS(POLICY_NODE) && DT_NODE_HAS_PROP(POLICY_NODE, wake_first_gpios)
#define FIRST_SPEC(node, prop, idx) GPIO_DT_SPEC_GET_BY_IDX(node, prop, idx),
static const struct gpio_dt_spec wake_first[] = {
	DT_FOREACH_PROP_ELEM(POLICY_NODE, wake_first_gpios, FIRST_SPEC)};
#define FIRST_COUNT ARRAY_SIZE(wake_first)
#else
static const struct gpio_dt_spec wake_first[1];
#define FIRST_COUNT 0U
#endif

#define PARTIAL_WAKE COND_CODE_1(DT_NODE_EXISTS(POLICY_NODE),                                      \
				 (DT_PROP(POLICY_NODE, partial_wake)), (false))

/* ---- the plan, made once (inputs are fixed at build time) -------------------------------- */

#define INPUTS_MAX CONFIG_REMAPPR_POWER_OFF_INPUTS_MAX
#define PINS_MAX   CONFIG_REMAPPR_POWER_OFF_PINS_MAX

struct input_ref {
	const struct gpio_dt_spec *key; /* a button, or */
#if defined(CONFIG_REMAPPR_PART)
	const struct remappr_part *part; /* a part */
#endif
	struct remappr_part_off_wake pins_of; /* wake / hold pins */
};

static struct {
	bool made;
	bool capable;
	size_t n_in;
	size_t n_pins;
	struct input_ref ref[INPUTS_MAX];
	struct remappr_off_input in[INPUTS_MAX];
	struct remappr_off_pin pins[PINS_MAX];
	const struct gpio_dt_spec *pin_spec[PINS_MAX];
	bool ok[INPUTS_MAX];
} plan;

static bool same_pin(const struct gpio_dt_spec *a, const struct gpio_dt_spec *b)
{
	return a->port == b->port && a->pin == b->pin;
}

/* A number for the physical pin: the same pin twice gets the same key. */
static uint16_t pin_key(const struct gpio_dt_spec *spec)
{
	for (size_t i = 0; i < plan.n_pins; i++) {
		if (same_pin(plan.pin_spec[i], spec)) {
			return plan.pins[i].pin_key;
		}
	}
	return (uint16_t)plan.n_pins;
}

/* The board's safe-boot button (alias safe-boot) never wakes the device: the
 * press that woke it would still be held as it boots and start safe mode. */
static bool is_safe_boot(const struct gpio_dt_spec *spec)
{
#if DT_NODE_EXISTS(DT_ALIAS(safe_boot))
	static const struct gpio_dt_spec safe_boot = GPIO_DT_SPEC_GET(DT_ALIAS(safe_boot), gpios);

	return same_pin(spec, &safe_boot);
#else
	ARG_UNUSED(spec);
	return false;
#endif
}

static bool is_first(const struct gpio_dt_spec *spec)
{
	for (size_t i = 0; i < FIRST_COUNT; i++) {
		if (same_pin(&wake_first[i], spec)) {
			return true;
		}
	}
	return false;
}

/* Add input @p ref with its wake pins; false when the tables are full. */
static bool add_input(const struct input_ref *ref, bool dead)
{
	const struct remappr_part_off_wake *w = &ref->pins_of;

	if (plan.n_in >= INPUTS_MAX || plan.n_pins + w->wake_count > PINS_MAX) {
		return false;
	}
	struct remappr_off_input *in = &plan.in[plan.n_in];

	*in = (struct remappr_off_input){.first = (uint8_t)plan.n_pins,
					 .count = w->wake_count,
					 .needs_hold = w->hold_count > 0U,
					 .dead = dead};
	for (uint8_t i = 0; i < w->wake_count; i++) {
		const struct gpio_dt_spec *spec = &w->wake[i];
		struct remappr_off_pin *p = &plan.pins[plan.n_pins];

		remappr_wake_backend_pin(spec, p);
		p->pin_key = pin_key(spec);
		p->preferred = is_first(spec);
		plan.pin_spec[plan.n_pins++] = spec;
	}
	plan.ref[plan.n_in++] = *ref;
	return true;
}

static void add_parts(void)
{
#if defined(CONFIG_REMAPPR_PART)
	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		const struct remappr_part *p = remappr_part_at(i);
		struct input_ref ref = {.part = p};

		if (!remappr_part_has_wake_input(p)) {
			continue;
		}
		const bool says = p->api->off_wake != NULL &&
				  p->api->off_wake(p->dev, &ref.pins_of) == 0;

		if (!add_input(&ref, !says)) {
			LOG_WRN("Power off: too many wake inputs; %s left out", p->desc->name);
		}
	}
#endif
}

static void plan_make(void)
{
	if (plan.made) {
		return;
	}
	for (size_t i = 0; i < KEY_COUNT; i++) {
		const struct input_ref ref = {.key = &keys[i],
					      .pins_of = {.wake = &keys[i], .wake_count = 1U}};

		if (!is_safe_boot(&keys[i])) {
			(void)add_input(&ref, false);
		}
	}
	add_parts();

	const struct remappr_off_policy policy = {.partial = PARTIAL_WAKE,
						  .can_hold = remappr_wake_backend_can_hold()};

	plan.capable = remappr_off_wake_plan(plan.in, plan.n_in, plan.pins, plan.n_pins,
					     &policy, plan.ok);
	plan.made = true;

	size_t waking = 0U;

	for (size_t i = 0; i < plan.n_in; i++) {
		waking += plan.ok[i] ? 1U : 0U;
	}
	LOG_INF("Power off: %s (%u of %u inputs wake it%s)",
		plan.capable ? "available" : "not available", (unsigned int)waking,
		(unsigned int)plan.n_in, PARTIAL_WAKE ? ", partial wake allowed" : "");
}

bool remappr_power_off_capable(void)
{
	static bool reported;

	if (!reported) {
		reported = true;
		remappr_wake_backend_report();
	}
	plan_make();
	return plan.capable;
}

/* ---- powering off ------------------------------------------------------------------------- */

static bool part_input(size_t i)
{
#if defined(CONFIG_REMAPPR_PART)
	return plan.ref[i].part != NULL;
#else
	ARG_UNUSED(i);
	return false;
#endif
}

static void cancel_parts(size_t upto)
{
#if defined(CONFIG_REMAPPR_PART)
	for (size_t i = 0; i < upto; i++) {
		const struct remappr_part *p = plan.ref[i].part;

		if (plan.ok[i] && p != NULL && p->api->cancel_off != NULL) {
			p->api->cancel_off(p->dev);
		}
	}
#else
	ARG_UNUSED(upto);
#endif
}

/* Every waking input stops; -EBUSY while one is in use (pressed, moving). */
static int prepare_all(void)
{
	for (size_t i = 0; i < plan.n_in; i++) {
		if (!plan.ok[i]) {
			continue;
		}
		int err = 0;

		if (!part_input(i)) {
			err = (gpio_pin_get_dt(plan.ref[i].key) > 0) ? -EBUSY : 0;
		}
#if defined(CONFIG_REMAPPR_PART)
		else if (plan.ref[i].part->api->prepare_off != NULL) {
			err = plan.ref[i].part->api->prepare_off(plan.ref[i].part->dev);
		}
#endif
		if (err != 0) {
			cancel_parts(i);
			return err;
		}
	}
	return 0;
}

/* Hold and arm the waking inputs' pins. A pin that does not arm fails the
 * whole power-off: off with a dead wake source, the device could only be woken
 * by a power cycle or a reset. */
static int arm_all(void)
{
	for (size_t i = 0; i < plan.n_in; i++) {
		const struct remappr_part_off_wake *w = &plan.ref[i].pins_of;

		if (!plan.ok[i]) {
			continue;
		}
		for (uint8_t h = 0; h < w->hold_count; h++) {
			(void)remappr_wake_backend_hold(&w->hold[h]);
		}
		for (uint8_t a = 0; a < w->wake_count; a++) {
			int err = remappr_wake_backend_arm(&w->wake[a]);

			if (err != 0) {
				LOG_ERR("Power off cancelled: a wake pin did not arm (%d)", err);
				return err;
			}
		}
	}
	return 0;
}

int remappr_power_off(void)
{
	if (!remappr_power_off_capable()) {
		return -ENOTSUP;
	}

	int err = prepare_all();

	if (err != 0) {
		return err;
	}
	err = arm_all();
	if (err != 0) {
		cancel_parts(plan.n_in); /* the inputs run again; the device stays on */
		return err;
	}
	LOG_INF("Powering off");
	LOG_PANIC();
	sys_poweroff();
	CODE_UNREACHABLE;
}
