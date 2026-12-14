/*
 * Remappr power service: the idle clock on the system work queue.
 *
 * Every Zephyr input event (any device: matrix, sensor, encoder, buttons) is
 * activity, so no personality has to report it. A level change is applied to
 * every part (their power op) and to the registered listeners (the radio).
 * Waking does not wait for this work item: the radio wakes on the input it has
 * to send, and an input part wakes itself; this only brings the rest back.
 * OFF is system off (power_off.c), entered only when something can wake the
 * device from it; otherwise the deepest level is SLEEP.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include <remappr/config_blob.h>
#include <remappr/part_registry.h>
#include <remappr/power_svc.h>

LOG_MODULE_REGISTER(remappr_power, CONFIG_REMAPPR_POWER_LOG_LEVEL);

static struct remappr_power clock;
/* The timeouts in force: a config may apply them before the clock starts. */
static const struct remappr_power_timeouts build_defaults = {
	.idle_ms = CONFIG_REMAPPR_POWER_IDLE_MS,
	.sleep_ms = CONFIG_REMAPPR_POWER_SLEEP_MS,
	.off_ms = CONFIG_REMAPPR_POWER_OFF_MS,
};
static struct remappr_power_timeouts timeouts = build_defaults;
static struct k_spinlock lock;
static atomic_t last_activity_ms;
/* Keys (and buttons) down now. A held key sends no events, so the idle clock
 * would sleep under it (audit 2026-11 #63). A count, not a set: a key matrix
 * reports every key with one code (INPUT_BTN_TOUCH) and its row and column. */
static atomic_t held_keys;
static atomic_t applied = REMAPPR_POWER_ACTIVE;
/* An off request from another thread (the control verb). apply() runs only on
 * tick_work, so two threads never run the level change side effects at once. */
static atomic_t off_requested;
/* Hold sources other than keys: an input that stays off its rest sends no
 * events while it stays there (a stick or trigger held steady), so the idle
 * clock would sleep under it. A count: each source holds and releases once. */
static atomic_t held_inputs;
static struct k_work_delayable tick_work;
#if defined(CONFIG_REMAPPR_POWER_OFF)
static struct k_work_delayable off_work;
#endif
static bool started;

static const char *const level_names[] = {"active", "idle", "sleep", "off"};

static uint32_t now_ms(void)
{
	return k_uptime_get_32();
}

#if defined(CONFIG_REMAPPR_POWER_OFF)
/* Power off now; an input held right now puts it off for a moment (the
 * input's own activity usually wakes the clock first). */
static void off_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	if (atomic_get(&applied) != REMAPPR_POWER_OFF) {
		return;
	}

	int err = remappr_power_off(); /* returns only when it could not */

	LOG_INF("Power off held back (%d); again in %d ms", err,
		CONFIG_REMAPPR_POWER_OFF_RETRY_MS);
	(void)k_work_reschedule(&off_work, K_MSEC(CONFIG_REMAPPR_POWER_OFF_RETRY_MS));
}
#endif

static void apply(enum remappr_power_level level)
{
	/* OFF only where something wakes the device from it; else SLEEP. */
	const enum remappr_power_level eff =
		(level == REMAPPR_POWER_OFF && !remappr_power_off_capable()) ? REMAPPR_POWER_SLEEP
									      : level;

	const enum remappr_power_level was = (enum remappr_power_level)atomic_get(&applied);

	if (was == eff) {
		return;
	}
	atomic_set(&applied, eff);
	/* Active <-> idle follows every pause in typing: debug only. Sleep and
	 * off (and coming back from them) are rare enough to log. */
	if (MAX(was, eff) >= REMAPPR_POWER_SLEEP) {
		LOG_INF("Power level: %s", level_names[eff]);
	} else {
		LOG_DBG("Power level: %s", level_names[eff]);
	}
	if (IS_ENABLED(CONFIG_REMAPPR_PART)) {
		(void)remappr_part_power(eff);
	}
	STRUCT_SECTION_FOREACH(remappr_power_listener, l) {
		l->changed(eff);
	}
#if defined(CONFIG_REMAPPR_POWER_OFF)
	if (eff == REMAPPR_POWER_OFF) {
		(void)k_work_reschedule(&off_work, K_NO_WAIT);
	}
#endif
}

static void tick_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	if (atomic_cas(&off_requested, 1, 0)) {
		apply(REMAPPR_POWER_OFF);
		return;
	}

	const uint32_t now = now_ms();
	const uint32_t last = (uint32_t)atomic_get(&last_activity_ms);
	k_spinlock_key_t key = k_spin_lock(&lock);

	if (last != clock.last_activity_ms) {
		(void)remappr_power_activity(&clock, last);
	}
	remappr_power_set_held(&clock, atomic_get(&held_keys) > 0 || atomic_get(&held_inputs) > 0);

	const enum remappr_power_level level = remappr_power_tick(&clock, now);
	const uint32_t next = remappr_power_next_ms(&clock, now);

	k_spin_unlock(&lock, key);

	apply(level);
	if (next != UINT32_MAX) {
		(void)k_work_reschedule(&tick_work, K_MSEC(next));
	}
}

void remappr_power_svc_activity(void)
{
	atomic_set(&last_activity_ms, (atomic_val_t)now_ms());
	if (started && atomic_get(&applied) != REMAPPR_POWER_ACTIVE) {
		(void)k_work_reschedule(&tick_work, K_NO_WAIT);
	}
}

void remappr_power_svc_hold(bool on)
{
	if (on) {
		(void)atomic_inc(&held_inputs);
		return;
	}
	atomic_val_t n = atomic_get(&held_inputs);

	while (n > 0 && !atomic_cas(&held_inputs, n, n - 1)) { /* none held: ignored */
		n = atomic_get(&held_inputs);
	}
	/* The clock stopped at IDLE under the hold: let it run on from now. */
	if (started) {
		(void)k_work_reschedule(&tick_work, K_NO_WAIT);
	}
}

void remappr_power_svc_set_external(bool present)
{
	if (IS_ENABLED(CONFIG_REMAPPR_POWER_BATTERY_ONLY)) {
		return;
	}

	k_spinlock_key_t key = k_spin_lock(&lock);

	(void)remappr_power_set_external(&clock, present, now_ms());
	atomic_set(&last_activity_ms, (atomic_val_t)clock.last_activity_ms);
	k_spin_unlock(&lock, key);
	LOG_INF("External power %s", present ? "present: no sleep" : "gone");
	if (started) {
		(void)k_work_reschedule(&tick_work, K_NO_WAIT);
	}
}

void remappr_power_svc_apply(const struct remappr_power_settings *s)
{
	struct remappr_power_timeouts t = build_defaults;

	/* The config's set fields over the build defaults. */
	if (s != NULL && (s->set & REMAPPR_POWER_SET_IDLE)) {
		t.idle_ms = s->t.idle_ms;
	}
	if (s != NULL && (s->set & REMAPPR_POWER_SET_SLEEP)) {
		t.sleep_ms = s->t.sleep_ms;
	}
	if (s != NULL && (s->set & REMAPPR_POWER_SET_OFF)) {
		t.off_ms = s->t.off_ms;
	}

	k_spinlock_key_t key = k_spin_lock(&lock);

	timeouts = t;
	remappr_power_set_timeouts(&clock, &t);
	k_spin_unlock(&lock, key);
	LOG_INF("Timeouts: idle %u ms, sleep %u ms, off %u ms (0 = never)", t.idle_ms,
		t.sleep_ms, t.off_ms);
	if (started) {
		(void)k_work_reschedule(&tick_work, K_NO_WAIT);
	}
}

int remappr_power_svc_config_check(const uint8_t *blob, size_t len)
{
	struct remappr_power_settings s;

	return (blob != NULL) ? remappr_config_decode_power(blob, len, &s) : 0;
}

void remappr_power_svc_config_apply(const uint8_t *blob, size_t len)
{
	struct remappr_power_settings s = {0};
	int rc = (blob != NULL) ? remappr_config_decode_power(blob, len, &s) : 0;

	if (rc != 0) {
		LOG_WRN("Power settings unreadable (%d); defaults", rc);
		s = (struct remappr_power_settings){0};
	}
	remappr_power_svc_apply(&s);
}

int remappr_power_svc_off_now(void)
{
	if (!remappr_power_off_capable() || !started) {
		return -ENOTSUP;
	}
	atomic_set(&off_requested, 1);
	(void)k_work_reschedule(&tick_work, K_NO_WAIT);
	return 0;
}

enum remappr_power_level remappr_power_svc_level(void)
{
	return (enum remappr_power_level)atomic_get(&applied);
}

bool remappr_power_svc_held(void)
{
	return atomic_get(&held_keys) > 0 || atomic_get(&held_inputs) > 0;
}

void remappr_power_svc_follow(uint8_t level, uint32_t grace_ms)
{
	k_spinlock_key_t key = k_spin_lock(&lock);
	const bool same = (clock.leader == level);

	remappr_power_set_leader(&clock, level, grace_ms, now_ms());
	atomic_set(&last_activity_ms, (atomic_val_t)clock.last_activity_ms);
	k_spin_unlock(&lock, key);
	if (started && !same) {
		(void)k_work_reschedule(&tick_work, K_NO_WAIT);
	}
}

void remappr_power_svc_set_cap(enum remappr_power_level cap)
{
	k_spinlock_key_t key = k_spin_lock(&lock);

	remappr_power_set_cap(&clock, cap);
	k_spin_unlock(&lock, key);
	if (started) {
		(void)k_work_reschedule(&tick_work, K_NO_WAIT);
	}
}

int remappr_power_svc_start(void)
{
	if (started) {
		return 0;
	}

	const uint32_t now = now_ms();

	remappr_power_init(&clock, &timeouts, now);
	atomic_set(&last_activity_ms, (atomic_val_t)now);
	/* A device that measures no battery runs on external power: it never
	 * sleeps, unless the bench says to treat it as a battery device. */
	if (!IS_ENABLED(CONFIG_REMAPPR_POWER_BATTERY_ONLY) &&
	    !IS_ENABLED(CONFIG_REMAPPR_BATTERY_SOURCE_FUEL_GAUGE) &&
	    !IS_ENABLED(CONFIG_REMAPPR_BATTERY_SOURCE_ADC)) {
		(void)remappr_power_set_external(&clock, true, now);
	}
	k_work_init_delayable(&tick_work, tick_handler);
#if defined(CONFIG_REMAPPR_POWER_OFF)
	k_work_init_delayable(&off_work, off_handler);
#endif
	started = true;
	(void)k_work_reschedule(&tick_work, K_NO_WAIT);
	return 0;
}

#if defined(CONFIG_INPUT)
/* An ABS event from a quiet input is its driver's to judge (ADC noise on an
 * untouched stick would keep the device awake forever). */
static bool quiet(const struct input_event *evt)
{
	if (evt->type != INPUT_EV_ABS) {
		return false;
	}
	STRUCT_SECTION_FOREACH(remappr_power_quiet_input, q) {
		if (q->dev == evt->dev) {
			return true;
		}
	}
	return false;
}

/* Follow how many keys are down; a release with none counted (pressed before
 * the clock started) is ignored. */
static void track_held(const struct input_event *evt)
{
	if (evt->type != INPUT_EV_KEY) {
		return;
	}
	if (evt->value != 0) {
		(void)atomic_inc(&held_keys);
		return;
	}
	atomic_val_t n = atomic_get(&held_keys);

	while (n > 0 && !atomic_cas(&held_keys, n, n - 1)) {
		n = atomic_get(&held_keys);
	}
}

static void input_cb(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);
	if (quiet(evt)) {
		return;
	}
	track_held(evt);
	remappr_power_svc_activity();
}

INPUT_CALLBACK_DEFINE(NULL, input_cb, NULL);
#endif
