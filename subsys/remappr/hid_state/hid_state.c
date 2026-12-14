/*
 * Remappr downstream host-state plane (§5.4). See subsys/remappr/hid_state/include/remappr/hid_state.h.
 *
 * The coordinator originates two downstream CONTROL verbs over the node bus:
 *   REMAPPR_PKT_HID_LED_STATE  — 1 byte, the host keyboard LED bitmap
 *   REMAPPR_PKT_LAYER_STATE    — 4 bytes LE, the active-layer mask
 * Every node latches the value and fires a change callback so a follower can
 * drive its own Caps-Lock LED / layer indicator. Structurally identical to the
 * RGB_SYNC sink (ui/rgb_led/rgb_led.c): flood via remappr_node_bus_send_control,
 * receive via a remappr_node_bus_add_control_handler sink. State-only,
 * drop-oldest; a repeated value is suppressed so an idle host does not spam the
 * bus.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <remappr/hid_state.h>
#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#if defined(CONFIG_REMAPPR_SCREEN)
#include <remappr/screen_svc.h>
#endif

LOG_MODULE_REGISTER(remappr_hid_state, CONFIG_REMAPPR_HID_STATE_LOG_LEVEL);

static struct k_spinlock hs_lock;
static uint8_t  hs_leds;
static uint32_t hs_layers;
static bool     hs_inited;
static remappr_hid_state_cb hs_cb;
static void    *hs_cb_user;

static void hs_notify(void)
{
	remappr_hid_state_cb cb;
	void *user;

	K_SPINLOCK(&hs_lock) {
		cb = hs_cb;
		user = hs_cb_user;
	}
	if (cb != NULL) {
		cb(user);
	}
}

/* Latch @p leds; return true if it changed. */
static bool hs_latch_leds(uint8_t leds)
{
	bool changed;

	K_SPINLOCK(&hs_lock) {
		changed = (hs_leds != leds);
		hs_leds = leds;
	}
#if defined(CONFIG_REMAPPR_SCREEN)
	if (changed) {
		remappr_screen_changed();
	}
#endif
	return changed;
}

static bool hs_latch_layers(uint32_t layers)
{
	bool changed;

	K_SPINLOCK(&hs_lock) {
		changed = (hs_layers != layers);
		hs_layers = layers;
	}
	return changed;
}

#if IS_ENABLED(CONFIG_REMAPPR_HID_STATE_SYNC)
static void hs_on_leds(const struct remappr_ctrl_header *h,
		       const uint8_t *payload, void *user)
{
	ARG_UNUSED(user);

	if (payload == NULL || h->len < 1) {
		return;
	}
	if (hs_latch_leds(payload[0])) {
		hs_notify();
	}
}

static void hs_on_layers(const struct remappr_ctrl_header *h,
			 const uint8_t *payload, void *user)
{
	ARG_UNUSED(user);

	if (payload == NULL || h->len < 4) {
		return;
	}

	uint32_t layers = (uint32_t)payload[0] | ((uint32_t)payload[1] << 8) |
			  ((uint32_t)payload[2] << 16) |
			  ((uint32_t)payload[3] << 24);

	if (hs_latch_layers(layers)) {
		hs_notify();
	}
}
#endif /* CONFIG_REMAPPR_HID_STATE_SYNC */

int remappr_hid_state_init(void)
{
	if (hs_inited) {
		return 0;
	}

#if IS_ENABLED(CONFIG_REMAPPR_HID_STATE_SYNC)
	int rc = remappr_node_bus_add_control_handler(REMAPPR_PKT_HID_LED_STATE,
						      hs_on_leds, NULL);

	if (rc == 0) {
		rc = remappr_node_bus_add_control_handler(REMAPPR_PKT_LAYER_STATE,
							  hs_on_layers, NULL);
	}
	if (rc != 0) {
		LOG_WRN("control-handler register failed (%d)", rc);
		return rc;
	}
#endif

	hs_inited = true;
	return 0;
}

int remappr_hid_state_publish_leds(uint8_t leds)
{
	if (!hs_latch_leds(leds)) {
		return 0; /* unchanged — suppress a redundant flood */
	}
	hs_notify(); /* the originator's own indicator reflects it too */

#if IS_ENABLED(CONFIG_REMAPPR_HID_STATE_SYNC)
	uint8_t body = leds;

	/* send_control floods downstream AND re-delivers to our own sink; the
	 * sink's latch is now idempotent (already set) so it will not re-notify. */
	return remappr_node_bus_send_control(REMAPPR_PKT_HID_LED_STATE,
					     REMAPPR_CTRL_BROADCAST, &body, 1);
#else
	return 0;
#endif
}

int remappr_hid_state_publish_layers(uint32_t layers)
{
	if (!hs_latch_layers(layers)) {
		return 0;
	}
	hs_notify();

#if IS_ENABLED(CONFIG_REMAPPR_HID_STATE_SYNC)
	uint8_t body[4] = {
		(uint8_t)layers, (uint8_t)(layers >> 8),
		(uint8_t)(layers >> 16), (uint8_t)(layers >> 24),
	};

	return remappr_node_bus_send_control(REMAPPR_PKT_LAYER_STATE,
					     REMAPPR_CTRL_BROADCAST, body,
					     sizeof(body));
#else
	return 0;
#endif
}

uint8_t remappr_hid_state_leds(void)
{
	uint8_t v;

	K_SPINLOCK(&hs_lock) {
		v = hs_leds;
	}
	return v;
}

uint32_t remappr_hid_state_layers(void)
{
	uint32_t v;

	K_SPINLOCK(&hs_lock) {
		v = hs_layers;
	}
	return v;
}

void remappr_hid_state_set_cb(remappr_hid_state_cb cb, void *user)
{
	K_SPINLOCK(&hs_lock) {
		hs_cb = cb;
		hs_cb_user = user;
	}
}

#if defined(CONFIG_REMAPPR_SCREEN)
/* Caps / Num Lock as a screen shows them (display part design §3.1). */
static int screen_read(uint8_t id, struct remappr_screen_value *v)
{
	const uint8_t bit = (id == REMAPPR_SCREEN_SRC_CAPS_LOCK) ? REMAPPR_HID_LED_CAPS_LOCK
								  : REMAPPR_HID_LED_NUM_LOCK;

	v->num = (remappr_hid_state_leds() & bit) ? 1 : 0;
	return 0;
}

REMAPPR_SCREEN_SOURCE_DEFINE(hid_state_screen, REMAPPR_SCREEN_SRC_CAPS_LOCK,
			     REMAPPR_SCREEN_SRC_NUM_LOCK, screen_read);
#endif
