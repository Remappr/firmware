/*
 * Remappr haptic service (§7, M10d) — drives the pure lib/haptic envelope onto a
 * PWM actuator.
 *
 * A trigger is latched with a local start timestamp, and a periodic work item
 * samples the amplitude envelope onto the chosen `remappr,haptic` PWM channel
 * until the effect finishes. With REMAPPR_HAPTIC_SVC_SYNC it arrives as a
 * HAPTIC_TRIGGER verb flooded over the node-bus downstream CONTROL plane;
 * without it remappr_haptic_fire() plays on this device alone. The
 * actuator is optional: a node without one (or native_sim) still latches and
 * evaluates the envelope, it just skips the PWM push.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/logging/log.h>

#include <remappr/haptic_svc.h>
#include <remappr/module_mgr.h>
#include <remappr/haptic.h>
#if defined(CONFIG_REMAPPR_HAPTIC_SVC_SYNC)
#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#endif

LOG_MODULE_REGISTER(remappr_haptic, CONFIG_REMAPPR_HAPTIC_SVC_LOG_LEVEL);

/* Active trigger + its local start time, guarded against the firing thread. */
static struct k_spinlock        hap_lock;
static struct remappr_haptic_trigger hap_cur;
static uint32_t                 hap_start_ms;
static bool                     hap_active;
static uint8_t                  hap_last_amp;
static bool                     hap_inited;

static struct k_work_delayable  hap_dwork;

/* Optional PWM actuator: chosen via a `remappr,haptic` node carrying `pwms`. */
#if DT_HAS_COMPAT_STATUS_OKAY(remappr_haptic)
#define HAPTIC_HAVE_PWM 1
static const struct pwm_dt_spec hap_pwm =
	PWM_DT_SPEC_GET(DT_COMPAT_GET_ANY_STATUS_OKAY(remappr_haptic));
#else
#define HAPTIC_HAVE_PWM 0
#endif

/* ---- PWM output ---------------------------------------------------------- */

static void hap_drive(uint8_t amplitude)
{
	hap_last_amp = amplitude;
#if HAPTIC_HAVE_PWM
	if (device_is_ready(hap_pwm.dev)) {
		/* Duty = amplitude/255 of the channel period. */
		uint32_t pulse = (uint32_t)((uint64_t)hap_pwm.period * amplitude / 255U);

		(void)pwm_set_pulse_dt(&hap_pwm, pulse);
	}
#endif
}

/* Latch @p t as the playing effect, replacing any other. */
static void hap_play(const struct remappr_haptic_trigger *t)
{
	K_SPINLOCK(&hap_lock) {
		hap_cur = *t;
		hap_start_ms = k_uptime_get_32();
		hap_active = true;
	}
	k_work_reschedule(&hap_dwork, K_NO_WAIT); /* sample immediately */
}

#if defined(CONFIG_REMAPPR_HAPTIC_SVC_SYNC)
/* ---- HAPTIC_TRIGGER control-verb sink (§7) ------------------------------- */

static void hap_on_control(const struct remappr_ctrl_header *h,
			   const uint8_t *payload, void *user)
{
	struct remappr_haptic_trigger t;

	ARG_UNUSED(user);

	/* Registered for REMAPPR_PKT_HAPTIC_TRIGGER only; guard the body shape. */
	if (payload == NULL || h->len != REMAPPR_HAPTIC_TRIGGER_LEN) {
		return;
	}
	if (remappr_haptic_decode(payload, &t) != 0) {
		LOG_DBG("HAPTIC_TRIGGER decode rejected (bad effect?)");
		return;
	}

	hap_play(&t);
}
#endif /* CONFIG_REMAPPR_HAPTIC_SVC_SYNC */

/* ---- periodic render ----------------------------------------------------- */

static void hap_render_work(struct k_work *w)
{
	struct remappr_haptic_trigger t;
	uint32_t start;
	bool active;
	uint32_t elapsed;
	uint8_t amp;

	ARG_UNUSED(w);

	K_SPINLOCK(&hap_lock) {
		active = hap_active;
		t = hap_cur;
		start = hap_start_ms;
	}
	if (!active) {
		return;
	}

	elapsed = k_uptime_get_32() - start;
	amp = remappr_haptic_amplitude(&t, elapsed);
	hap_drive(amp);

	if (elapsed >= remappr_haptic_duration(&t)) {
		/* Envelope done — settle the actuator and go idle. */
		hap_drive(0);
		K_SPINLOCK(&hap_lock) {
			hap_active = false;
		}
		return;
	}
	k_work_reschedule(&hap_dwork, K_MSEC(CONFIG_REMAPPR_HAPTIC_TICK_MS));
}

/* ---- public API ---------------------------------------------------------- */

int remappr_haptic_fire(const struct remappr_haptic_trigger *t)
{
	if (t == NULL || t->effect >= REMAPPR_HAPTIC_EFFECT_COUNT) {
		return -EINVAL;
	}
#if defined(CONFIG_REMAPPR_HAPTIC_SVC_SYNC)
	uint8_t body[REMAPPR_HAPTIC_TRIGGER_LEN];
	int n = remappr_haptic_encode(t, body);

	if (n < 0) {
		return n;
	}
	/* Flood it; send_control self-applies via our own sink (latches + drives). */
	return remappr_node_bus_send_control(REMAPPR_PKT_HAPTIC_TRIGGER,
					     REMAPPR_CTRL_BROADCAST, body,
					     REMAPPR_HAPTIC_TRIGGER_LEN);
#else
	if (!hap_inited) {
		return -ENODEV; /* the module is not started (recovery) */
	}
	hap_play(t);
	return 0;
#endif
}

uint8_t remappr_haptic_current_amplitude(void)
{
	return hap_last_amp;
}

int remappr_haptic_init(void)
{
	if (hap_inited) {
		return 0;
	}

#if defined(CONFIG_REMAPPR_HAPTIC_SVC_SYNC)
	(void)remappr_node_bus_add_control_handler(REMAPPR_PKT_HAPTIC_TRIGGER,
						   hap_on_control, NULL);
#endif

#if HAPTIC_HAVE_PWM
	if (!device_is_ready(hap_pwm.dev)) {
		LOG_WRN("chosen remappr,haptic PWM not ready — output disabled");
	} else {
		LOG_INF("haptic PWM %s ch%u", hap_pwm.dev->name, hap_pwm.channel);
		(void)pwm_set_pulse_dt(&hap_pwm, 0); /* start silent */
	}
#else
	LOG_INF("no remappr,haptic actuator — envelope-only (output disabled)");
#endif

	k_work_init_delayable(&hap_dwork, hap_render_work);
	hap_inited = true;
	return 0;
}

/* Started by the module manager when the build has the service (REMAPPR_CAP_HAPTIC)
 * on any personality but recovery; never by hand from an app. */
REMAPPR_MODULE_DEFINE(haptic_module,
		      .name = "haptic",
		      .priority_class = REMAPPR_MODULE_P4,
		      .required_caps = REMAPPR_CAP_HAPTIC,
		      .request_bits = REMAPPR_CAP_HAPTIC,
		      .init = remappr_haptic_init);
