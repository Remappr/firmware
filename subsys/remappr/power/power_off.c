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
 * The plan holds exactly the inputs the image has: room for the keys is
 * reserved here from the devicetree, room for each wake part by its adapter
 * (remappr/off_wake_room.h), and the linker gathers both.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/sys/poweroff.h>
#include <zephyr/sys/util.h>

#include <remappr/off_wake.h>
#include <remappr/off_wake_room.h>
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

/* The keys' room: one input and one wake pin each (the safe-boot button's
 * goes unused). The wake parts reserve theirs in their adapters. */
BUILD_ASSERT(KEY_COUNT <= UINT8_MAX, "more gpio-keys buttons than a plan can name");
REMAPPR_OFF_WAKE_ROOM(gpio_keys, KEY_COUNT, KEY_COUNT);

/* The room every reservation adds up to (power_off_sections.ld): per input a
 * ref, an input and its verdict; per wake pin the pin and its spec. */
extern struct remappr_off_ref _remappr_off_ref_list_start[];
extern struct remappr_off_ref _remappr_off_ref_list_end[];
extern struct remappr_off_input _remappr_off_input_list_start[];
extern bool _remappr_off_ok_list_start[];
extern struct remappr_off_pin _remappr_off_pin_list_start[];
extern struct remappr_off_pin _remappr_off_pin_list_end[];
extern const struct gpio_dt_spec *_remappr_off_spec_list_start[];

#define INPUTS_MAX ((size_t)(_remappr_off_ref_list_end - _remappr_off_ref_list_start))
#define PINS_MAX   ((size_t)(_remappr_off_pin_list_end - _remappr_off_pin_list_start))

static struct {
	bool made;
	bool capable;
	bool left_out; /* a wake input with no room: it cannot wake the device */
	size_t n_in;
	size_t n_pins;
} plan;

#define REF      _remappr_off_ref_list_start
#define IN       _remappr_off_input_list_start
#define OK       _remappr_off_ok_list_start
#define PINS     _remappr_off_pin_list_start
#define PIN_SPEC _remappr_off_spec_list_start

static bool same_pin(const struct gpio_dt_spec *a, const struct gpio_dt_spec *b)
{
	return a->port == b->port && a->pin == b->pin;
}

/* A number for the physical pin: the same pin twice gets the same key. */
static uint16_t pin_key(const struct gpio_dt_spec *spec)
{
	for (size_t i = 0; i < plan.n_pins; i++) {
		if (same_pin(PIN_SPEC[i], spec)) {
			return PINS[i].pin_key;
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

/* Add input @p ref with its wake pins; false when the room is full (a part
 * that reserved none, or names more pins than it reserved). */
static bool add_input(const struct remappr_off_ref *ref, bool dead)
{
	const struct remappr_part_off_wake *w = &ref->pins_of;

	if (plan.n_in >= INPUTS_MAX || plan.n_pins + w->wake_count > PINS_MAX ||
	    plan.n_pins + w->wake_count > UINT8_MAX) {
		plan.left_out = true;
		return false;
	}
	struct remappr_off_input *in = &IN[plan.n_in];

	*in = (struct remappr_off_input){.first = (uint8_t)plan.n_pins,
					 .count = w->wake_count,
					 .needs_hold = w->hold_count > 0U,
					 .dead = dead};
	for (uint8_t i = 0; i < w->wake_count; i++) {
		const struct gpio_dt_spec *spec = &w->wake[i];
		struct remappr_off_pin *p = &PINS[plan.n_pins];

		remappr_wake_backend_pin(spec, p);
		p->pin_key = pin_key(spec);
		p->preferred = is_first(spec);
		PIN_SPEC[plan.n_pins++] = spec;
	}
	REF[plan.n_in++] = *ref;
	return true;
}

static void add_parts(void)
{
#if defined(CONFIG_REMAPPR_PART)
	for (uint8_t i = 0; i < remappr_part_count(); i++) {
		const struct remappr_part *p = remappr_part_at(i);
		struct remappr_off_ref ref = {.part = p};

		if (!remappr_part_has_wake_input(p)) {
			continue;
		}
		const bool says = p->api->off_wake != NULL &&
				  p->api->off_wake(p->dev, &ref.pins_of) == 0;

		if (!add_input(&ref, !says)) {
			LOG_WRN("Power off: no room for %s's wake input (REMAPPR_OFF_WAKE_ROOM); "
				"left out", p->desc->name);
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
		const struct remappr_off_ref ref = {.key = &keys[i],
					      .pins_of = {.wake = &keys[i], .wake_count = 1U}};

		if (!is_safe_boot(&keys[i])) {
			(void)add_input(&ref, false);
		}
	}
	add_parts();

	const struct remappr_off_policy policy = {.partial = PARTIAL_WAKE,
						  .can_hold = remappr_wake_backend_can_hold()};

	/* A wake input left out cannot wake the device: like a dead one, it
	 * allows power off only with partial wake. */
	plan.capable = remappr_off_wake_plan(IN, plan.n_in, PINS, plan.n_pins, &policy, OK) &&
		       (!plan.left_out || PARTIAL_WAKE);
	plan.made = true;

	size_t waking = 0U;

	for (size_t i = 0; i < plan.n_in; i++) {
		waking += OK[i] ? 1U : 0U;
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
	return REF[i].part != NULL;
#else
	ARG_UNUSED(i);
	return false;
#endif
}

static void cancel_parts(size_t upto)
{
#if defined(CONFIG_REMAPPR_PART)
	for (size_t i = 0; i < upto; i++) {
		const struct remappr_part *p = REF[i].part;

		if (OK[i] && p != NULL && p->api->cancel_off != NULL) {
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
		if (!OK[i]) {
			continue;
		}
		int err = 0;

		if (!part_input(i)) {
			err = (gpio_pin_get_dt(REF[i].key) > 0) ? -EBUSY : 0;
		}
#if defined(CONFIG_REMAPPR_PART)
		else if (REF[i].part->api->prepare_off != NULL) {
			err = REF[i].part->api->prepare_off(REF[i].part->dev);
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
		const struct remappr_part_off_wake *w = &REF[i].pins_of;

		if (!OK[i]) {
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
