/*
 * What a cluster member sends its coordinator and what it sends down its own USB
 * cable (docs/plans/universal-device-model.md §5.4, §9.2, §9.3). The arbiter, the
 * uplink sink and the forwarder are the real ones; the node bus records what it is
 * given, and the coordinator is the capability bits it shows.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/ztest.h>

#include <remappr/behavior_table.h>
#include <remappr/cluster_fwd.h>
#include <remappr/hid_report.h>
#include <remappr/hid_sink.h>
#include <remappr/host_link.h>
#include <remappr/node_bus.h>
#include <remappr/node_proto.h>
#include <remappr/radio_proto.h>

LOG_MODULE_REGISTER(remappr_cluster, LOG_LEVEL_INF);

#define KEY_A  0x04U
#define VOL_UP 0xE9U
#define SLEEP  0x82U
#define BUTTON(b) ((uint16_t)((REMAPPR_MOUSE_KEY << 8) | (b)))

/* ---- the node bus -------------------------------------------------------- */

static bool joined;
static uint32_t coord_caps;
static struct remappr_input_event rec[64];
static size_t recs;

int remappr_node_bus_submit_input_aged(const struct remappr_input_event *ev, uint32_t age_us)
{
	ARG_UNUSED(age_us);
	if (!joined) {
		return -EAGAIN;
	}
	zassert_true(recs < ARRAY_SIZE(rec));
	rec[recs++] = *ev;
	return 0;
}

bool remappr_node_bus_is_main(void)
{
	return false;
}

uint16_t remappr_node_bus_my_short_id(void)
{
	return joined ? 5U : 0U;
}

uint32_t remappr_node_bus_upstream_caps(void)
{
	return coord_caps;
}

bool remappr_cluster_coordinator_major_ok(void)
{
	return true;
}

int remappr_config_decode_cluster_mode(const uint8_t *buf, size_t len, uint8_t *out)
{
	ARG_UNUSED(buf);
	ARG_UNUSED(len);
	ARG_UNUSED(out);
	return -1;
}

/* Records of @p kind the coordinator got, and what the last of them said. */
static size_t got(uint8_t kind)
{
	size_t n = 0U;

	for (size_t i = 0U; i < recs; i++) {
		n += (rec[i].kind == kind) ? 1U : 0U;
	}
	return n;
}

static bool last_is(uint8_t kind, uint16_t id, bool pressed)
{
	for (size_t i = recs; i-- > 0U;) {
		if (rec[i].kind == kind) {
			return rec[i].input_id == id && rec[i].pressed == pressed;
		}
	}
	return false;
}

static size_t pointer_records(void)
{
	return got(REMAPPR_INPUT_POINTER) + got(REMAPPR_INPUT_MOTION) + got(REMAPPR_INPUT_SCROLL);
}

/* The x motion the coordinator got. */
static int32_t moved(void)
{
	int32_t dx = 0;

	for (size_t i = 0U; i < recs; i++) {
		int8_t hi;
		int8_t lo;

		if (rec[i].kind == REMAPPR_INPUT_MOTION) {
			zassert_equal(remappr_input_pair_unpack(&rec[i], &hi, &lo), REMAPPR_NP_OK);
			dx += hi;
		}
	}
	return dx;
}

/* ---- the member's own USB cable ------------------------------------------- */

static struct {
	struct remappr_kbd_state keys;
	uint32_t pressed;  /* reports with a key down */
	uint32_t usages;   /* media and system usages, releases left out */
	uint8_t buttons;
	int32_t dx;
} usb;

static bool usb_ready(void)
{
	return true;
}

static void usb_set_key(uint8_t usage, bool pressed)
{
	remappr_kbd_set_key(&usb.keys, usage, pressed);
}

static void usb_set_modifiers(uint8_t modifiers)
{
	remappr_kbd_set_modifiers(&usb.keys, modifiers);
}

static int usb_submit(void)
{
	static const struct remappr_kbd_state none;

	usb.pressed += (memcmp(&usb.keys, &none, sizeof(none)) != 0) ? 1U : 0U;
	return 0;
}

static int usb_usage(uint16_t usage)
{
	usb.usages += (usage != 0U) ? 1U : 0U;
	return 0;
}

static int usb_mouse(const struct remappr_radio_mouse *r)
{
	usb.buttons = r->buttons;
	usb.dx += r->dx;
	return 0;
}

static const struct remappr_hid_sink usb_sink = {
	.name = "USB",
	.priority = 3U,
	.ready = usb_ready,
	.set_key = usb_set_key,
	.set_modifiers = usb_set_modifiers,
	.submit = usb_submit,
	.consumer = usb_usage,
	.sysctrl = usb_usage,
	.mouse = usb_mouse,
};

/* ---- the member ------------------------------------------------------------- */

static struct remappr_kbd_state held; /* the engine's settled report */

/* One pass of the node's loop: the uplink, then what is still owed. */
static void pass(void)
{
	if (remappr_cluster_uplink_poll() && IS_ENABLED(CONFIG_REMAPPR_CLUSTER_FWD_COMPOSITE)) {
		(void)remappr_host_link_submit(&held); /* a keyboard at NODE_UPLINK_SWITCHED */
	}
	remappr_cluster_fwd_retry();
}

static void settle(void)
{
	for (int i = 0; i < 10; i++) {
		pass();
	}
	zassert_false(remappr_cluster_fwd_pending(), "the loop never rests");
}

static void key(uint8_t usage, bool pressed)
{
	remappr_kbd_set_key(&held, usage, pressed);
	(void)remappr_host_link_submit(&held);
}

static void pointer(uint8_t buttons, int16_t dx)
{
	const struct remappr_radio_mouse r = {.buttons = buttons, .dx = dx};

	remappr_host_link_mouse(&r);
}

static void greet(uint32_t caps)
{
	coord_caps = caps;
	settle();
}

static void *setup(void)
{
	zassert_ok(remappr_host_link_register(&usb_sink));
	remappr_cluster_uplink_register();
	return NULL;
}

/* Joined to a coordinator that takes a pointer, nothing held anywhere. */
static void before(void *f)
{
	ARG_UNUSED(f);
	joined = true;
	greet(REMAPPR_NODE_CAP_MOTION);
	key(KEY_A, false);
	remappr_host_link_consumer(0U);
	remappr_host_link_sysctrl(0U);
	pointer(0U, 0);
	settle();
	zassert_true(remappr_cluster_uplink_active());
	memset(&usb, 0, sizeof(usb));
	recs = 0U;
}

ZTEST(cluster_uplink, test_a_coordinator_with_a_pointer_takes_everything)
{
	key(KEY_A, true);
	zassert_true(last_is(REMAPPR_INPUT_KEY, KEY_A, true));
	key(KEY_A, false);
	zassert_true(last_is(REMAPPR_INPUT_KEY, KEY_A, false));
	remappr_host_link_consumer(VOL_UP);
	zassert_true(last_is(REMAPPR_INPUT_CONSUMER, VOL_UP, true));
	remappr_host_link_sysctrl(SLEEP);
	zassert_true(last_is(REMAPPR_INPUT_SYSCTRL, SLEEP, true));

	pointer(BIT(0), 300);
	settle();
	zassert_true(last_is(REMAPPR_INPUT_POINTER, BUTTON(0U), true));
	zassert_equal(moved(), 300);
	pointer(0U, 0);
	settle();
	zassert_true(last_is(REMAPPR_INPUT_POINTER, BUTTON(0U), false));

	zassert_equal(usb.pressed + usb.usages, 0U, "typed on its own cable too");
	zassert_equal(usb.dx, 0, "moved on its own cable too");
}

#if defined(CONFIG_REMAPPR_CLUSTER_FWD_COMPOSITE)
ZTEST(cluster_uplink, test_keys_go_to_a_coordinator_without_a_pointer)
{
	greet(0U);
	zassert_true(remappr_cluster_uplink_active(), "the whole node is alone");
	recs = 0U;

	key(KEY_A, true);
	zassert_true(last_is(REMAPPR_INPUT_KEY, KEY_A, true));
	key(KEY_A, false);
	zassert_true(last_is(REMAPPR_INPUT_KEY, KEY_A, false));
	remappr_host_link_consumer(VOL_UP);
	zassert_true(last_is(REMAPPR_INPUT_CONSUMER, VOL_UP, true));
	remappr_host_link_consumer(0U);
	zassert_true(last_is(REMAPPR_INPUT_CONSUMER, 0U, false));
	remappr_host_link_sysctrl(SLEEP);
	zassert_true(last_is(REMAPPR_INPUT_SYSCTRL, SLEEP, true));

	zassert_equal(usb.pressed + usb.usages, 0U, "typed on its own cable too");
}

ZTEST(cluster_uplink, test_the_pointer_does_nothing_and_saves_nothing_up)
{
	greet(0U);
	recs = 0U;

	pointer(BIT(1), 300);
	pointer(BIT(1), 300);
	settle();
	pointer(0U, 300);
	settle();
	zassert_equal(pointer_records(), 0U, "sent what the coordinator cannot take");
	zassert_equal(usb.dx, 0, "its own cable has the pointer while the keys go upstream");
	zassert_equal(usb.buttons, 0U);

	greet(REMAPPR_NODE_CAP_MOTION);
	zassert_equal(moved(), 0, "the pointer jumps");
	zassert_false(last_is(REMAPPR_INPUT_POINTER, BUTTON(1U), true), "a button nobody holds");
	pointer(0U, 7);
	settle();
	zassert_equal(moved(), 7);
}

/* The coordinator greets again, as one without a pointer and then as one with. */
ZTEST(cluster_uplink, test_what_is_held_when_the_capability_goes_and_comes)
{
	key(KEY_A, true);
	pointer(BIT(0) | BIT(1), 300); /* the rest of the motion is still owed */
	const int32_t before_it = moved();

	recs = 0U;
	greet(0U);
	zassert_equal(got(REMAPPR_INPUT_KEY), 0U, "the held key was let go or pressed again");
	zassert_equal(pointer_records(), 0U);
	pointer(BIT(0), 5); /* button 1 up, 0 still down */
	settle();
	zassert_equal(pointer_records(), 0U);

	/* The one still down is pressed, for a coordinator that never saw it. The one
	 * that went up is released, for one that remembers it. */
	greet(REMAPPR_NODE_CAP_MOTION);
	bool pressed = false;
	bool released = false;

	for (size_t i = 0U; i < recs; i++) {
		if (rec[i].kind != REMAPPR_INPUT_POINTER) {
			continue;
		}
		pressed |= rec[i].input_id == BUTTON(0U) && rec[i].pressed;
		released |= rec[i].input_id == BUTTON(1U) && !rec[i].pressed;
	}
	zassert_true(pressed, "the held button is lost");
	zassert_true(released, "a button stays down for good");
	zassert_equal(got(REMAPPR_INPUT_POINTER), 2U);
	zassert_equal(moved(), 0, "motion from before (%d sent) came late", before_it);
	zassert_equal(got(REMAPPR_INPUT_KEY), 0U);

	key(KEY_A, false);
	zassert_true(last_is(REMAPPR_INPUT_KEY, KEY_A, false));
	pointer(0U, 0);
	settle();
	zassert_true(last_is(REMAPPR_INPUT_POINTER, BUTTON(0U), false));
	zassert_equal(usb.pressed, 0U);
}

/* The report that brings the change along with the capability. */
ZTEST(cluster_uplink, test_a_button_let_go_as_the_capability_comes)
{
	pointer(BIT(0), 0);
	settle();
	greet(0U);
	recs = 0U;
	coord_caps = REMAPPR_NODE_CAP_MOTION;
	pointer(0U, 0);
	zassert_true(last_is(REMAPPR_INPUT_POINTER, BUTTON(0U), false), "it stays down for good");
}

/* The coordinator is lost: both parts work on the member's own cable again. */
ZTEST(cluster_uplink, test_alone_the_pointer_is_back_on_its_own_cable)
{
	greet(0U);
	joined = false;
	pass();
	zassert_false(remappr_cluster_uplink_active());
	key(KEY_A, true);
	pointer(BIT(0), 9);
	zassert_equal(usb.pressed, 1U);
	zassert_equal(usb.buttons, BIT(0));
	zassert_equal(usb.dx, 9);
}

static bool usb_has(uint8_t usage)
{
	return (usb.keys.bitmap[usage >> 3] & BIT(usage & 7U)) != 0U;
}

/* A media key in the pass in which the coordinator comes: its report asks the uplink
 * first, before the loop does. The held key goes up on the cable the member leaves, and
 * is not pressed on the coordinator (ruling 2026-11-19). */
ZTEST(cluster_uplink, test_a_media_key_as_the_coordinator_comes)
{
	joined = false;
	pass();
	key(KEY_A, true);
	zassert_true(usb_has(KEY_A));
	recs = 0U;

	joined = true;
	remappr_host_link_consumer(VOL_UP);
	zassert_true(last_is(REMAPPR_INPUT_CONSUMER, VOL_UP, true));
	pass();
	zassert_false(usb_has(KEY_A),
		      "the key stays down on the host the member left");
	zassert_equal(got(REMAPPR_INPUT_KEY), 0U);
	key(KEY_A, false);
	key(KEY_A, true);
	zassert_true(last_is(REMAPPR_INPUT_KEY, KEY_A, true));
}

/* And as it goes, then it comes back with nothing touched. */
ZTEST(cluster_uplink, test_a_media_key_as_the_coordinator_goes)
{
	key(KEY_A, true);
	recs = 0U;

	joined = false;
	remappr_host_link_consumer(VOL_UP);
	zassert_equal(usb.usages, 1U);
	pass();
	zexpect_equal_ptr(remappr_host_link_active(), &usb_sink, "the arbiter is still on the uplink");
	joined = true;
	settle();
	zassert_equal(got(REMAPPR_INPUT_KEY), 0U, "a key from before the time alone");
	zassert_equal(usb.pressed, 0U);
}
#else
ZTEST(cluster_uplink, test_a_mouse_stays_alone_without_the_capability)
{
	greet(0U);
	zassert_false(remappr_cluster_uplink_active());
	recs = 0U;

	pointer(BIT(0), 50);
	key(KEY_A, true); /* a button bound to a key */
	settle();
	zassert_equal(got(REMAPPR_INPUT_KEY) + pointer_records(), 0U, "sent to the coordinator");
	zassert_equal(usb.dx, 50);
	zassert_equal(usb.buttons, BIT(0));
	zassert_equal(usb.pressed, 1U);

	/* It comes: the member leaves its own cable with nothing held there. */
	greet(REMAPPR_NODE_CAP_MOTION);
	zassert_true(remappr_cluster_uplink_active());
	pointer(BIT(0), 7);
	settle();
	zassert_equal(usb.buttons, 0U);
	zassert_equal(usb.dx, 50);
	zassert_true(last_is(REMAPPR_INPUT_POINTER, BUTTON(0U), true));
	zassert_equal(moved(), 7);
}
#endif

ZTEST_SUITE(cluster_uplink, NULL, setup, before, NULL, NULL);
