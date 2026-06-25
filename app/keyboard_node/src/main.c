/*
 * Remappr Firmware — keyboard_node entry point.
 *
 * M1: hand-wired matrix (remappr_proto_matrix shield) -> Zephyr input subsystem
 * -> config-driven keymap -> USB keyboard. "It types."
 *
 * M2: the behavior engine (lib/behavior) now sits between the input callback
 * and the HID report builder. Raw key events are posted by physical position
 * into the engine; the engine applies the §28 pipeline (debounce, combos,
 * tap-hold, sticky, layers, keymap) and emits settled HID keyboard states,
 * which this file forwards to the HID interface. The keymap is config-driven,
 * not hardcoded: geometry + layers come from the board's `remappr,keymap`
 * devicetree node (keymap-dsl, per-board overlay), and a stored RMBC config
 * blob overrides them at boot (load_stored_config) — there is no fixed keymap
 * baked into this file.
 *
 * On boards without the HID path (e.g. native_sim, which has no USB controller
 * and no shield), this compiles down to the boot log only — keeping the CI
 * smoke build/run green.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(remappr_node, LOG_LEVEL_INF);

#if defined(CONFIG_REMAPPR_HID)

#include <remappr/hid.h>

#if defined(CONFIG_REMAPPR_BLE)
#include <remappr/ble.h>
#endif

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
#include <remappr/radio.h>
#endif

#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
#include <remappr/personality_adapter.h>
#endif

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
#include <remappr/safe_mode.h>
#include <remappr/safe_blob.h>
/* Recovery verdict, set by the boot path's pipelines phase (§G): read by
 * load_stored_config() to load the compiled-in safe blob instead of the suspect
 * stored config, and by the run loop to keep recovery sticky (no auto mark-good
 * until a host commits a new config or the device is power-cycled). */
bool kb_safe_mode; /* owned here (boot resolves it); read by kb_config + run loop */
#endif

#include <zephyr/input/input.h>
#include <zephyr/input/input_hid.h>
#include <zephyr/usb/class/hid.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/byteorder.h>
#include <dt-bindings/remappr/layout.h>   /* REMAPPR_PLACE_* token discriminators */
#include <dt-bindings/remappr/behavior.h> /* RBH_* action behavior-type mirrors */
#include <dt-bindings/remappr/actions.h>  /* RO_ RMS_ RL_ RMAC_ value mirrors */
#include <remappr/keymap_parse.h>         /* pure parser: layout/actions/composites */

#include "kb_internal.h"                  /* keymap[], code_to_position, DT geometry macros */

/* Onboard link-status LED, mirroring the dongle (app/dongle/src/led.c): a
 * k_timer blinks LD1 (~1 Hz) while the radio link is down — which doubles as a
 * "powered, alive" sign — and holds it solid once the link is up. Guarded so
 * boards without the alias (native_sim) still build. */
#if DT_NODE_EXISTS(DT_ALIAS(led0))
static const struct gpio_dt_spec status_led_link =
	GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
#define HAVE_LINK_LED 1
#endif

#define LINK_BLINK_PERIOD_MS CONFIG_REMAPPR_KB_LINK_BLINK_MS

#ifdef HAVE_LINK_LED
/* Runs in the timer ISR; remappr_radio_ready() is a tearing-free read and nRF
 * GPIO writes are register-direct, so both are ISR-safe (as on the dongle). */
static void status_led_expiry(struct k_timer *t)
{
	ARG_UNUSED(t);

	bool linked = false;

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	linked = remappr_radio_ready();
#endif
	if (gpio_is_ready_dt(&status_led_link)) {
		if (linked) {
			(void)gpio_pin_set_dt(&status_led_link, 1); /* solid */
		} else {
			(void)gpio_pin_toggle_dt(&status_led_link); /* blink */
		}
	}
}

K_TIMER_DEFINE(status_led_timer, status_led_expiry, NULL);
#endif /* HAVE_LINK_LED */

static void status_leds_init(void)
{
#ifdef HAVE_LINK_LED
	if (gpio_is_ready_dt(&status_led_link)) {
		(void)gpio_pin_configure_dt(&status_led_link,
					    GPIO_OUTPUT_INACTIVE);
		k_timer_start(&status_led_timer, K_MSEC(LINK_BLINK_PERIOD_MS),
			      K_MSEC(LINK_BLINK_PERIOD_MS));
	}
#endif
}

#if defined(CONFIG_REMAPPR_BEHAVIOR)

#include <remappr/behavior.h>
#if defined(CONFIG_REMAPPR_RGB_LED)
#include <remappr/rgb_led.h> /* run-loop active-layer follow + kb_rgb_boot_seed effect */
#endif

/* Built-in fallback keymap: position -> plain KEY behavior. Used when no valid
 * stored config is present — the keyboard always types (§24). */
struct remappr_behavior eng_cells[KB_MAX_LAYERS * KB_NUM_POSITIONS]; /* shared: control_keymap_get reads layer-0 labels */
struct remappr_engine engine; /* shared: kb_sinks register/report, control, run loop */

#if defined(CONFIG_REMAPPR_DIAGNOSTICS_SVC) && defined(CONFIG_REMAPPR_BOOT_SEQUENCE)
#include <remappr/boot.h>
/* Captured boot verdict (role/personality/config flags) so GET_DIAGNOSTICS can
 * report what the spine resolved at boot (§20). */
struct remappr_boot_state kb_boot_state; /* shared: kb_control kb_diag_fill reads it */
#define KB_BOOT_STATE_OUT (&kb_boot_state)
#else
#define KB_BOOT_STATE_OUT NULL
#endif

#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)

#include <remappr/config_store.h>
#include <remappr/config_blob.h>

#endif /* CONFIG_REMAPPR_CONFIG_STORE_FLASH */

/* Poll cadence so tap-hold / debounce deadlines fire without a new key. */
#define KB_TICK_MS CONFIG_REMAPPR_KB_TICK_MS

uint32_t now_us(void) /* shared: kb_control control_emit_input timestamps */
{
	return (uint32_t)k_uptime_get_32() * 1000U;
}

/* ---- Tier 1 HIL bench: ADC slide fader (§44 sensor bring-up) -------------
 *
 * A linear slide potentiometer (e.g. B10K: wiper -> Arduino A5 / PC0 = adc1
 * channel 1, the two ends -> 3V3 and GND) drives the RGB master brightness, so
 * an analog input is proven end-to-end on real hardware. Compiled only when the
 * bench overlay defines a zephyr,user io-channels phandle (a normal build has
 * none, so this is inert). */
#if defined(CONFIG_ADC) && \
	DT_NODE_HAS_PROP(DT_PATH(zephyr_user), io_channels)
#define BENCH_ADC_FADER 1
#endif

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)
/* The input pump thread lives in kb_input.c, but the run-loop fader poll and the
 * boot-time service init below still call the shared UI input API directly. */
#include <remappr/ui_input.h>
#include <remappr/ui_input_svc.h>
#endif

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC) && defined(CONFIG_REMAPPR_RGB_LED)

/* svc mode: the shared subsys/remappr/ui/input ADC poller reads the wiper
 * through the pure remappr_ui_slider normalizer; this sink applies each
 * published 0..255 value to the RGB master brightness (the bench fader path,
 * with the read + deadband math now lifted out of this file). */
#include <remappr/rgb_led.h>

#define KB_SVC_FADER_POLL_MS 50U /* ~20 Hz, matching the legacy fader cadence */

static void kb_fader_sink(uint8_t val, void *user)
{
	struct remappr_rgb_sync s;

	ARG_UNUSED(user);

	if (remappr_rgb_led_current(&s)) {
		s.val = val;
		(void)remappr_rgb_led_set(&s);
	}
	LOG_INF("Fader -> brightness=%u", val);
}

#elif defined(BENCH_ADC_FADER) && !defined(CONFIG_REMAPPR_UI_INPUT_SVC)

/* legacy: poll the wiper inline (default). */
#include <zephyr/drivers/adc.h>
#if defined(CONFIG_REMAPPR_RGB_LED)
#include <remappr/rgb_led.h>
#endif

#define FADER_POLL_MS  50U  /* ~20 Hz: smooth without flooding the RGB set */
#define FADER_DEADBAND 4    /* ignore <4/255 jitter so the strip is steady */

static const struct adc_dt_spec fader_adc =
	ADC_DT_SPEC_GET(DT_PATH(zephyr_user));

static int fader_init(void)
{
	if (!adc_is_ready_dt(&fader_adc)) {
		LOG_ERR("ADC fader channel not ready");
		return -ENODEV;
	}
	return adc_channel_setup_dt(&fader_adc);
}

/* Read the wiper, map full-scale -> 0..255, and push it to RGB brightness when
 * it moves past the deadband. */
static void fader_poll(void)
{
	static int last_val = -1;
	uint16_t raw = 0;
	struct adc_sequence seq = {
		.buffer = &raw,
		.buffer_size = sizeof(raw),
		/* 16x hardware oversampling + per-read self-calibration smooth the
		 * analog jitter a breadboarded wiper picks up (result is averaged
		 * back to `resolution` bits). */
		.oversampling = 4U,
		.calibrate = true,
	};
	int max, val, delta;

	(void)adc_sequence_init_dt(&fader_adc, &seq);
	if (adc_read_dt(&fader_adc, &seq) != 0) {
		return;
	}

	max = (1 << fader_adc.resolution) - 1;
	val = ((int)raw * 255) / (max > 0 ? max : 4095);
	delta = (val > last_val) ? (val - last_val) : (last_val - val);

	if (last_val >= 0 && delta < FADER_DEADBAND) {
		return;
	}
	last_val = val;
	LOG_INF("Fader raw=%u -> brightness=%d", raw, val);

#if defined(CONFIG_REMAPPR_RGB_LED)
	{
		struct remappr_rgb_sync s;

		if (remappr_rgb_led_current(&s)) {
			s.val = (uint8_t)val;
			(void)remappr_rgb_led_set(&s);
		}
	}
#endif
}
#endif /* fader path */

/* The settled-event loop: pull queued key events into the engine, fire due
 * deadlines, follow the active layer for per-key RGB, and service control +
 * bench inputs. Shared verbatim by the legacy and unified-boot entry points. */
static void kb_run_loop(void)
{
	while (true) {
		struct kb_event kb_evt;
		int ret = k_msgq_get(&kb_msgq, &kb_evt, K_MSEC(KB_TICK_MS));

		if (ret == 0) {
			int pos = code_to_position(kb_evt.code);

			if (pos < 0) {
				LOG_DBG("Unmapped input code %u", kb_evt.code);
			} else {
				struct remappr_key_event ev = {
					.position = (uint16_t)pos,
					.pressed = kb_evt.value != 0,
					.time_us = now_us(),
				};
				(void)remappr_engine_post(&engine, &ev);
#if defined(REMAPPR_HAVE_LOCAL_CONTROL_TX)
				/* Mirror the physical press to the app's live view. */
				control_emit_input((uint16_t)pos, kb_evt.value != 0);
#endif
			}
		}

		/* Drain the queue and fire any due deadlines. */
		remappr_engine_pump(&engine, now_us());

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
		/* Mark this boot good once it has run stably for a while — but NEVER in
		 * recovery (recovery stays sticky until a host commits a new config or
		 * the device is power-cycled), so a persistently bad config cannot
		 * auto-clear its own trip. "Stable" is a delayed uptime milestone, not
		 * "transports came up", so a config that faults seconds after boot is
		 * still caught by the counter on the next reboot. */
		{
			static bool kb_marked_good;

			if (!kb_safe_mode && !kb_marked_good &&
			    k_uptime_get_32() >= CONFIG_REMAPPR_SAFE_MODE_MARK_GOOD_MS) {
#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
				uint32_t good_ver = cfg_store.active_version;
#else
				uint32_t good_ver = 0U;
#endif
				(void)remappr_safe_mode_mark_good(
					remappr_safe_mode_retained_backend(),
					good_ver);
				kb_marked_good = true;
			}
		}
#endif

#if defined(CONFIG_REMAPPR_RGB_LED)
		/* Follow the engine's active layer so per-key colors track layer
		 * changes (momentary holds, app SET_BASE_LAYER, etc.). */
		{
			uint8_t al = remappr_engine_active_layer(&engine);

			if (al != rgb_last_layer) {
				rgb_last_layer = al;
				remappr_rgb_led_set_layer(al);
			}
		}
#endif

#if defined(BENCH_ADC_FADER) && !defined(CONFIG_REMAPPR_UI_INPUT_SVC)
		/* Sample the slide fader at ~20 Hz, decoupled from the key tick. */
		{
			static uint32_t last_poll_ms;
			uint32_t now_ms = k_uptime_get_32();

			if (now_ms - last_poll_ms >= FADER_POLL_MS) {
				last_poll_ms = now_ms;
				fader_poll();
			}
		}
#elif defined(CONFIG_REMAPPR_UI_INPUT_SVC) && defined(CONFIG_REMAPPR_RGB_LED)
		/* svc mode: poll the shared ADC normalizer on THIS (engine)
		 * thread at the same ~20 Hz cadence, so the brightness sink's
		 * RGB read-modify-write stays serialized with engine lighting
		 * (the read is a no-op -ENOTSUP on a board without a fader). */
		{
			static uint32_t last_poll_ms;
			uint32_t now_ms = k_uptime_get_32();

			if (now_ms - last_poll_ms >= KB_SVC_FADER_POLL_MS) {
				last_poll_ms = now_ms;
				(void)remappr_ui_input_adc_poll(kb_fader_sink,
								NULL);
			}
		}
#endif

#if defined(REMAPPR_HAVE_CONTROL)
		/* Service any app control request between events (same thread as
		 * the engine, so a COMMIT can activate a keymap safely). */
		control_poll();
#endif
	}
}

/* Bring up the control plane + output transports in the order the shared usbd
 * device requires: the control vendor-HID interface must register BEFORE
 * remappr_hid_init() enables the device. BLE/radio are non-fatal (the wired USB
 * path still types). Shared by both entry points. */
static int kb_start_transports(void)
{
#if defined(REMAPPR_HAVE_CONTROL)
	control_setup();
#endif

	/* Bring the board's switched peripheral rail up before anything that may
	 * sit behind it (no-op where the board declares no ext_power node). */
	extpower_init();

	int err = remappr_hid_init();

	if (err) {
		LOG_ERR("HID init failed (%d)", err);
		return err;
	}

#if defined(CONFIG_REMAPPR_BLE)
	err = remappr_ble_init();
	if (err) {
		LOG_ERR("BLE init failed (%d)", err);
		/* Non-fatal: the wired (USB) path still types. */
	}
#endif

#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	err = remappr_radio_init();
	if (err) {
		LOG_ERR("Radio link init failed (%d)", err);
		/* Non-fatal: the wired (USB) path still types. */
	}
#endif

	return 0;
}

#if defined(CONFIG_REMAPPR_RGB_LED)
/* Start the LED render loop, apply the per-key map from the stored config, and
 * seed a visible boot effect. Must run after the engine is up (reads the active
 * layer) and after cfg_store is initialized (read by rgb_apply_from_store).
 * remappr_rgb_led_init() is idempotent, so a prior module-manager init is fine.
 * Shared by both entry points. */
static void kb_rgb_boot_seed(void)
{
	(void)remappr_rgb_led_init();
	rgb_apply_from_store();
	rgb_last_layer = remappr_engine_active_layer(&engine);
	remappr_rgb_led_set_layer(rgb_last_layer);

	/* Seed a default effect so the strip is visibly alive on boot even with
	 * no pushed config. A per-key map (when present) takes render priority,
	 * so this only shows on a fresh / config-less node. */
	{
		const struct remappr_rgb_sync boot_fx = {
			.effect = REMAPPR_RGB_RAINBOW,
			.hue = 0U,
			.sat = 255U,
			.val = 24U, /* dim default — 14 WS2812 at full are bright/draw a lot */
			.speed = 2U, /* ~5 s per full hue cycle (phase = dt*(speed+1)>>6) */
		};

		(void)remappr_rgb_led_set(&boot_fx);
	}
}
#endif

#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)
/* Phase E svc mode: purge the shared input ingress and, when this board has a
 * fader channel + RGB, start the shared ADC slider poller feeding the
 * brightness sink. The input pump thread is already live (K_THREAD_DEFINE).
 * Shared by both entry points; idempotent. */
static void kb_input_start(void)
{
	(void)remappr_ui_input_svc_init();
#if defined(CONFIG_REMAPPR_RGB_LED)
	(void)remappr_ui_input_adc_init();
#endif
}
#endif

#if defined(CONFIG_REMAPPR_BOOT_SEQUENCE)

/* ---- Phase D: unified boot path (opt-in) --------------------------------
 *
 * keyboard_node is the reference migration to remappr_boot_run(): the same init
 * steps as the legacy path, but sequenced by the boot core (HAL -> caps ->
 * config -> role -> modules -> pipelines -> transports). The personality is the
 * app's KEYBOARD_NODE default (a stored config may declare it explicitly once
 * config_load is wired into boot). Enabled with CONFIG_REMAPPR_BOOT_SEQUENCE=y.
 */

#include <remappr/boot.h>
#include <remappr/capabilities.h>

static int kb_boot_hal(void)
{
	status_leds_init();
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* Latch a forced recovery before the boot path reads the counter, so holding
	 * the safe-boot button at power-on always lands in recovery. */
	if (remappr_safe_boot_button_pressed()) {
		(void)remappr_safe_mode_force_recovery(
			remappr_safe_mode_retained_backend());
	}
#endif
#if defined(BENCH_ADC_FADER) && !defined(CONFIG_REMAPPR_UI_INPUT_SVC)
	(void)fader_init();
#endif
	return 0;
}

/* Capabilities derived from the compiled feature set, until a board declares a
 * remappr,capabilities devicetree node (CONFIG_REMAPPR_CAPABILITIES_DT). */
static const struct remappr_capabilities *kb_boot_caps(void)
{
	static struct remappr_capabilities caps;

	caps.bits = REMAPPR_CAP_BUTTONS | REMAPPR_CAP_MATRIX;
#if defined(CONFIG_REMAPPR_HID)
	caps.bits |= REMAPPR_CAP_USB | REMAPPR_CAP_USB_HID;
#endif
#if defined(CONFIG_REMAPPR_BLE)
	caps.bits |= REMAPPR_CAP_BLE;
#endif
#if defined(CONFIG_REMAPPR_RADIO_LINK_SVC)
	caps.bits |= REMAPPR_CAP_RADIO_2G4;
#endif
#if defined(CONFIG_REMAPPR_RGB_LED)
	caps.bits |= REMAPPR_CAP_RGB;
#endif
#if defined(CONFIG_REMAPPR_CONFIG_STORE_FLASH)
	caps.bits |= REMAPPR_CAP_FLASH_STORAGE;
#endif
	return &caps;
}

static int kb_boot_pipelines(const struct remappr_role_output *role)
{
#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* The boot path resolved RECOVERY iff the safe-mode counter tripped (or a
	 * forced request latched); record it before engine_setup() so the engine
	 * loads the safe blob. */
	kb_safe_mode = (role->personality == REMAPPR_PERSONALITY_RECOVERY);
#endif
#if defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
	/* Label the output adapter with the personality the boot path resolved
	 * (RECOVERY in a recovery boot), so its action gate matches the keymap. */
	kb_adapter_personality = role->personality;
#endif
#if !defined(CONFIG_REMAPPR_SAFE_MODE_SVC) && !defined(CONFIG_REMAPPR_PERSONALITY_ADAPTER)
	ARG_UNUSED(role);
#endif
	engine_setup();
	return 0;
}

static int kb_boot_transports(const struct remappr_role_output *role)
{
	ARG_UNUSED(role);

	int err = kb_start_transports();

	if (err) {
		return err;
	}
#if defined(CONFIG_REMAPPR_RGB_LED)
	/* The module manager already brought rgb_led's core up in the modules
	 * phase; this adds the app-specific per-key map + boot effect. */
	kb_rgb_boot_seed();
#endif
#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)
	kb_input_start();
#endif
	return 0;
}

static const struct remappr_boot_ops kb_boot_ops = {
	.hal_init = kb_boot_hal,
	.board_caps = kb_boot_caps,
	.pipelines_start = kb_boot_pipelines,
	.transports_start = kb_boot_transports,
	.default_personality = REMAPPR_PERSONALITY_KEYBOARD_NODE,
};

int main(void)
{
	LOG_INF("Remappr keyboard_node boot (unified)");

#if defined(CONFIG_REMAPPR_SAFE_MODE_SVC)
	/* Wire the retained-RAM boot counter at runtime (the backend pointer is not
	 * a compile-time constant). boot_run then counts this attempt and resolves
	 * RECOVERY on a trip. */
	struct remappr_boot_ops ops = kb_boot_ops;

	ops.safe_mode_backend = remappr_safe_mode_retained_backend();
	(void)remappr_boot_run(&ops, KB_BOOT_STATE_OUT);
#else
	(void)remappr_boot_run(&kb_boot_ops, KB_BOOT_STATE_OUT);
#endif
	kb_run_loop();
	return 0;
}

#else /* legacy hand-rolled boot (default) */

int main(void)
{
	int err;

	LOG_INF("Remappr keyboard_node boot");

	/* Engine first: it initializes cfg_store (load_stored_config), which the
	 * control core needs, and must precede the control transport. */
	engine_setup();

	err = kb_start_transports();
	if (err) {
		return err;
	}

	status_leds_init();

#if defined(CONFIG_REMAPPR_RGB_LED)
	kb_rgb_boot_seed();
#endif

#if defined(BENCH_ADC_FADER) && !defined(CONFIG_REMAPPR_UI_INPUT_SVC)
	(void)fader_init();
#endif
#if defined(CONFIG_REMAPPR_UI_INPUT_SVC)
	kb_input_start();
#endif

	kb_run_loop();
	return 0;
}

#endif /* CONFIG_REMAPPR_BOOT_SEQUENCE */

#else /* !CONFIG_REMAPPR_BEHAVIOR — direct M1 path */

int main(void)
{
	int err;

	LOG_INF("Remappr keyboard_node boot");

	err = remappr_hid_init();
	if (err) {
		LOG_ERR("HID init failed (%d)", err);
		return err;
	}

	while (true) {
		struct kb_event kb_evt;
		int pos;

		k_msgq_get(&kb_msgq, &kb_evt, K_FOREVER);

		pos = code_to_position(kb_evt.code);
		if (pos < 0) {
			LOG_DBG("Unmapped input code %u", kb_evt.code);
			continue;
		}

		int16_t hid = input_to_hid_code(keymap[pos].input_code);

		remappr_hid_set_key((hid > 0) ? (uint8_t)hid : 0U, kb_evt.value != 0);

		err = remappr_hid_submit();
		if (err == -EAGAIN) {
			continue; /* host not ready yet */
		} else if (err) {
			LOG_WRN("HID report submit failed (%d)", err);
		}
	}

	return 0;
}

#endif /* CONFIG_REMAPPR_BEHAVIOR */

#else /* !CONFIG_REMAPPR_HID */

int main(void)
{
	LOG_INF("Remappr keyboard_node boot");
	return 0;
}

#endif /* CONFIG_REMAPPR_HID */
