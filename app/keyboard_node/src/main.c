/*
 * Remappr Firmware — keyboard_node entry point.
 *
 * M1: hand-wired matrix (remappr_proto_matrix shield) -> Zephyr input subsystem
 * -> fixed keymap -> USB keyboard. "It types."
 *
 * M2: the behavior engine (lib/behavior) now sits between the input callback
 * and the HID report builder. Raw key events are posted by physical position
 * into the engine; the engine applies the §28 pipeline (debounce, combos,
 * tap-hold, sticky, layers, keymap) and emits settled HID keyboard states,
 * which this file forwards to the HID interface. The default keymap below is a
 * plain pass-through (one KEY behavior per position) so M1 typing is preserved
 * until a runtime config blob arrives in M3.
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

#include <zephyr/input/input.h>
#include <zephyr/usb/class/hid.h>

/*
 * Fixed M1 keymap: input codes -> HID usage IDs. The array index doubles as the
 * physical "position" fed to the behavior engine.
 *  - proto_matrix shield (3x3):           Q W E / A S D / Z X C
 *  - onboard gpio-keys buttons (no wiring): INPUT_KEY_0..3 -> Q W E R
 *    (nRF52840 DK has 4 buttons; the Nucleo user button is INPUT_KEY_0 -> Q)
 */
struct keymap_entry {
	uint16_t input_code;
	uint8_t hid_key;
};

static const struct keymap_entry keymap[] = {
	{INPUT_KEY_Q, HID_KEY_Q}, {INPUT_KEY_W, HID_KEY_W}, {INPUT_KEY_E, HID_KEY_E},
	{INPUT_KEY_A, HID_KEY_A}, {INPUT_KEY_S, HID_KEY_S}, {INPUT_KEY_D, HID_KEY_D},
	{INPUT_KEY_Z, HID_KEY_Z}, {INPUT_KEY_X, HID_KEY_X}, {INPUT_KEY_C, HID_KEY_C},
	/* onboard buttons */
	{INPUT_KEY_0, HID_KEY_Q}, {INPUT_KEY_1, HID_KEY_W},
	{INPUT_KEY_2, HID_KEY_E}, {INPUT_KEY_3, HID_KEY_R},
};

#define KB_NUM_POSITIONS ARRAY_SIZE(keymap)

struct kb_event {
	uint16_t code;
	int32_t value;
};

K_MSGQ_DEFINE(kb_msgq, sizeof(struct kb_event), 8, 4);

static int code_to_position(uint16_t code)
{
	for (size_t i = 0; i < KB_NUM_POSITIONS; i++) {
		if (keymap[i].input_code == code) {
			return (int)i;
		}
	}
	return -1;
}

static void input_cb(struct input_event *evt, void *user_data)
{
	ARG_UNUSED(user_data);

	if (evt->type != INPUT_EV_KEY) {
		return;
	}

	struct kb_event kb_evt = {.code = evt->code, .value = evt->value};

	if (k_msgq_put(&kb_msgq, &kb_evt, K_NO_WAIT) != 0) {
		LOG_WRN("Input queue full, dropping event");
	}
}

INPUT_CALLBACK_DEFINE(NULL, input_cb, NULL);

#if defined(CONFIG_REMAPPR_BEHAVIOR)

#include <remappr/behavior.h>

/* Pass-through keymap: position -> plain KEY behavior (built once at boot). */
static struct remappr_behavior eng_cells[KB_NUM_POSITIONS];
static struct remappr_keymap eng_keymap;
static struct remappr_engine engine;

/* Poll cadence so tap-hold / debounce deadlines fire without a new key. */
#define KB_TICK_MS 5

static uint32_t now_us(void)
{
	return (uint32_t)k_uptime_get_32() * 1000U;
}

/* Engine output sink: forward the settled keyboard state to the HID interface. */
static void engine_report(void *user, const struct remappr_kbd_state *state)
{
	int err;

	ARG_UNUSED(user);

	remappr_hid_set_modifiers(state->modifiers);
	for (uint8_t usage = 1; usage <= REMAPPR_HID_USAGE_MAX; usage++) {
		bool down = (state->bitmap[usage >> 3] &
			     (1U << (usage & 0x7))) != 0;

		remappr_hid_set_key(usage, down);
	}

	err = remappr_hid_submit();
	if (err && err != -EAGAIN) {
		LOG_WRN("HID report submit failed (%d)", err);
	}
}

static void engine_setup(void)
{
	for (size_t i = 0; i < KB_NUM_POSITIONS; i++) {
		eng_cells[i].type = REMAPPR_BH_KEY;
		eng_cells[i].tap = keymap[i].hid_key;
	}
	eng_keymap.cells = eng_cells;
	eng_keymap.num_layers = 1;
	eng_keymap.num_positions = KB_NUM_POSITIONS;
	eng_keymap.default_tapping_term_ms = 200;
	eng_keymap.release_debounce_ms = 5; /* §28 defer-release default */

	remappr_engine_init(&engine, &eng_keymap, engine_report, NULL);
}

int main(void)
{
	int err;

	LOG_INF("Remappr keyboard_node boot");

	err = remappr_hid_init();
	if (err) {
		LOG_ERR("HID init failed (%d)", err);
		return err;
	}

	engine_setup();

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
			}
		}

		/* Drain the queue and fire any due deadlines. */
		remappr_engine_pump(&engine, now_us());
	}

	return 0;
}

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

		remappr_hid_set_key(keymap[pos].hid_key, kb_evt.value != 0);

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
