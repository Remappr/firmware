/*
 * Remappr Firmware — keyboard_node entry point.
 *
 * M1: hand-wired matrix (remappr_proto_matrix shield) -> Zephyr input subsystem
 * -> fixed keymap -> USB boot keyboard. "It types." The M2 behavior engine
 * later intercepts between the input callback and the HID report builder.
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
 * Fixed M1 keymap: input codes -> HID usage IDs.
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

struct kb_event {
	uint16_t code;
	int32_t value;
};

K_MSGQ_DEFINE(kb_msgq, sizeof(struct kb_event), 8, 4);

static uint8_t input_to_hid(uint16_t code)
{
	for (size_t i = 0; i < ARRAY_SIZE(keymap); i++) {
		if (keymap[i].input_code == code) {
			return keymap[i].hid_key;
		}
	}
	return 0;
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
		uint8_t hid_key;

		k_msgq_get(&kb_msgq, &kb_evt, K_FOREVER);

		hid_key = input_to_hid(kb_evt.code);
		if (hid_key == 0) {
			LOG_DBG("Unmapped input code %u", kb_evt.code);
			continue;
		}

		remappr_hid_set_key(hid_key, kb_evt.value != 0);

		err = remappr_hid_submit();
		if (err == -EAGAIN) {
			continue; /* host not ready yet */
		} else if (err) {
			LOG_WRN("HID report submit failed (%d)", err);
		}
	}

	return 0;
}

#else /* !CONFIG_REMAPPR_HID */

int main(void)
{
	LOG_INF("Remappr keyboard_node boot");
	return 0;
}

#endif /* CONFIG_REMAPPR_HID */
