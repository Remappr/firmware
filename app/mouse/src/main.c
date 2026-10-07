/*
 * Remappr Firmware — mouse_node entry point.
 *
 * M9b: bring up the USB HID mouse interface so the node enumerates as a pointer
 * device ("it enumerates").
 *
 * M9c: the Zephyr input subsystem now feeds the report path. Relative motion
 * (REL_X/Y), wheel (REL_WHEEL/HWHEEL) and mouse buttons (BTN_*) are coalesced
 * by the pure accumulator (lib/mouse) into one report per input report boundary
 * (the sync flag), which is fanned to every compiled output transport — USB HID
 * and the 2.4 GHz link — exactly like the keyboard node's engine sink. "It
 * moves."
 *
 * On boards without the HID path (e.g. native_sim, which has no USB
 * controller), this compiles down to the boot log only — keeping the CI smoke
 * build/run green.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(remappr_mouse, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_HID_MOUSE)

#include <remappr/hid_mouse.h>
#include <remappr/mouse.h>
#if defined(CONFIG_REMAPPR_HOST_LINK)
#include <remappr/host_link.h> /* single-active-transport arbiter (N7) */
#endif

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)

/* ---- Phase E: shared UI input service (opt-in) --------------------------
 *
 * The shared subsys/remappr/ui/input ingress owns the INPUT_CALLBACK + queue;
 * this thread drains a neutral remappr_ui_raw and routes it into the pure
 * lib/ui/input pointer normalizer. Enabled with CONFIG_REMAPPR_UI_INPUT_SVC=y;
 * the legacy hand-rolled path below is the default. */

#include <remappr/ui_input.h>
#include <remappr/ui_input_svc.h>

/* Route one neutral raw sample into the accumulator via the pure normalizer. */
static void apply_event(struct remappr_mouse_acc *acc,
			const struct remappr_ui_raw *ev)
{
	if (ev->type == REMAPPR_UI_EV_REL) {
		switch (remappr_ui_pointer_axis(ev->code)) {
		case REMAPPR_UI_AXIS_DX:
			remappr_mouse_move(acc, ev->value, 0);
			break;
		case REMAPPR_UI_AXIS_DY:
			remappr_mouse_move(acc, 0, ev->value);
			break;
		case REMAPPR_UI_AXIS_WHEEL:
			remappr_mouse_wheel(acc, ev->value, 0);
			break;
		case REMAPPR_UI_AXIS_HWHEEL:
			remappr_mouse_wheel(acc, 0, ev->value);
			break;
		default:
			break;
		}
	} else if (ev->type == REMAPPR_UI_EV_KEY) {
		int btn = remappr_ui_pointer_button_index(ev->code);

		if (btn >= 0) {
			remappr_mouse_button(acc, (uint8_t)btn,
					     remappr_ui_value_pressed(ev->value));
		}
	}
}

#else /* legacy hand-rolled ingress (default) */

#include <zephyr/input/input.h>
#include <zephyr/dt-bindings/input/input-event-codes.h>

/* Raw pointer event handed from the input callback to the report thread. The
 * sync flag marks an input report boundary — the cue to coalesce and submit. */
struct mouse_evt {
	int32_t  value; /* widest first: 8 bytes per queued sample, not 12 */
	uint16_t code;
	uint8_t  type;
	uint8_t  sync;
};

K_MSGQ_DEFINE(mouse_msgq, sizeof(struct mouse_evt), 16, 4);

static void input_cb(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);

	if (evt->type != INPUT_EV_REL && evt->type != INPUT_EV_KEY) {
		return;
	}

	struct mouse_evt me = {
		.type = evt->type,
		.code = evt->code,
		.value = evt->value,
		.sync = evt->sync,
	};
	/* A dropped motion sample is merely lost, but a dropped button RELEASE is
	 * a button stuck down on the host: a release that finds the queue full
	 * waits (bounded) for the report thread to drain it, unless reported from
	 * an ISR, which cannot block. */
	k_timeout_t wait = K_NO_WAIT;

	if (evt->type == INPUT_EV_KEY && evt->value == 0 && !k_is_in_isr()) {
		wait = K_MSEC(CONFIG_REMAPPR_MOUSE_RELEASE_WAIT_MS);
	}
	if (k_msgq_put(&mouse_msgq, &me, wait) != 0) {
		LOG_WRN("Input queue full, dropping event");
	}
}

INPUT_CALLBACK_DEFINE(NULL, input_cb, NULL);

/* Map a BTN_* code to its 0-based HID mouse button index, or -1 if unhandled.
 * Bit 0 left, 1 right, 2 middle, then back/forward/side/extra/task. */
static int button_index(uint16_t code)
{
	switch (code) {
	case INPUT_BTN_LEFT:    return 0;
	case INPUT_BTN_RIGHT:   return 1;
	case INPUT_BTN_MIDDLE:  return 2;
	case INPUT_BTN_BACK:    return 3;
	case INPUT_BTN_FORWARD: return 4;
	case INPUT_BTN_SIDE:    return 5;
	case INPUT_BTN_EXTRA:   return 6;
	case INPUT_BTN_TASK:    return 7;
	default:                return -1;
	}
}

static void apply_event(struct remappr_mouse_acc *acc, const struct mouse_evt *me)
{
	if (me->type == INPUT_EV_REL) {
		switch (me->code) {
		case INPUT_REL_X:      remappr_mouse_move(acc, me->value, 0); break;
		case INPUT_REL_Y:      remappr_mouse_move(acc, 0, me->value); break;
		case INPUT_REL_WHEEL:  remappr_mouse_wheel(acc, me->value, 0); break;
		case INPUT_REL_HWHEEL:
		case INPUT_REL_MISC:   remappr_mouse_wheel(acc, 0, me->value); break;
		default: break;
		}
	} else { /* INPUT_EV_KEY */
		int btn = button_index(me->code);

		if (btn >= 0) {
			remappr_mouse_button(acc, (uint8_t)btn, me->value != 0);
		}
	}
}

#endif /* CONFIG_REMAPPR_UI_INPUT_SVC */

/* Coalesced report sink. With the host-link arbiter compiled in, the report
 * rides the single highest-priority ready transport (USB -> 2.4 GHz -> BLE),
 * matching the keyboard node — no double-emit when a wired node is still paired
 * to a dongle. Without the arbiter it falls back to fanning to every compiled
 * transport directly (each submit no-ops with -EAGAIN when its host isn't ready). */
static void submit_report(const struct remappr_radio_mouse *m)
{
#if defined(CONFIG_REMAPPR_HOST_LINK)
	remappr_host_link_mouse(m);
#else
	int err = remappr_hid_mouse_submit(m);

	if (err && err != -EAGAIN) {
		LOG_WRN("HID mouse submit failed (%d)", err);
	}
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	err = remappr_radio_input_mouse(m);
	if (err && err != -EAGAIN) {
		LOG_WRN("Radio mouse submit failed (%d)", err);
	}
#endif
#endif /* CONFIG_REMAPPR_HOST_LINK */
}

int main(void)
{
	struct remappr_mouse_acc acc;
	int err;

	LOG_INF("Remappr mouse_node boot");

	err = remappr_hid_mouse_init();
	if (err) {
		LOG_ERR("HID mouse init failed (%d)", err);
		return err;
	}

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	err = remappr_radio_init();
	if (err) {
		LOG_ERR("Radio link init failed (%d)", err);
		/* Non-fatal: the wired (USB) path still moves. */
	}
#endif

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)
	(void)remappr_ui_input_svc_init();
#endif

#if defined(CONFIG_REMAPPR_HOST_LINK)
	/* Register the USB (+ 2.4 GHz) pointer sinks now that their transports are
	 * up, so the report rides one arbitrated host link (N7). */
	remappr_host_link_register_builtins();
#endif

	remappr_mouse_reset(&acc);

	while (true) {
#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)
		struct remappr_ui_raw ev;

		if (remappr_ui_input_get(&ev, K_FOREVER) != 0) {
			continue;
		}

		apply_event(&acc, &ev);

		/* Submit at the input report boundary so dx/dy/buttons of one
		 * physical sample land in a single HID report. */
		if (ev.sync) {
			struct remappr_radio_mouse report;

			if (remappr_mouse_snapshot(&acc, &report)) {
				submit_report(&report);
			}
		}
#else
		struct mouse_evt me;

		if (k_msgq_get(&mouse_msgq, &me, K_FOREVER) != 0) {
			continue;
		}

		apply_event(&acc, &me);

		/* Submit at the input report boundary so dx/dy/buttons of one
		 * physical sample land in a single HID report. */
		if (me.sync) {
			struct remappr_radio_mouse report;

			if (remappr_mouse_snapshot(&acc, &report)) {
				submit_report(&report);
			}
		}
#endif
	}

	return 0;
}

#else /* !CONFIG_REMAPPR_HID_MOUSE */

int main(void)
{
	LOG_INF("Remappr mouse boot");
	return 0;
}

#endif /* CONFIG_REMAPPR_HID_MOUSE */
