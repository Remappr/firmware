/*
 * A joystick as a member of a cluster (docs/plans/universal-device-model.md §9.2): the
 * real node, node bus, uplink and host-link arbiter. The test is the user, the USB host
 * and the coordinator (parent.c). What is held follows the link, with nothing touched.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <zephyr/drivers/adc/adc_emul.h>
#include <zephyr/input/input.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include <remappr/cluster_fwd.h>
#include <remappr/config_blob.h>
#include <remappr/control.h>
#include <remappr/function.h>
#include <remappr/hid_gamepad.h>
#include <remappr/joystick.h>

#include "node_counts.h"
#include "node_run.h"
#include "parent.h"

#define TAKES   REMAPPR_NODE_CAP_FN_REPORT
#define GAMEPAD (REMAPPR_FN_KBD | REMAPPR_FN_GAMEPAD)
#define VOL_UP  0xE9U

/* A link is up or down for this long before the member follows. */
#define SETTLE_MS (CONFIG_REMAPPR_CLUSTER_FALLBACK_MS + 100)
/* It takes that long to notice a silent coordinator. */
#define GONE_MS   (CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_TIMEOUT_MS + SETTLE_MS)

/* A gamepad as one of its two hosts sees it. */
struct shown {
	uint32_t buttons;
	int16_t x;
	uint32_t reports;
	uint32_t ever; /* the buttons any report had */
	int16_t x_max;
};
static struct shown usb;
static struct shown coord;
static uint16_t media; /* the coordinator's */

static void show(struct shown *s, const uint8_t *report)
{
	zassert_equal(report[4], REMAPPR_JOY_HAT_CENTRED, "there is no d-pad here");
	s->buttons = sys_get_le32(report);
	s->x = (int16_t)sys_get_le16(&report[5]);
	s->reports++;
	s->ever |= s->buttons;
	s->x_max = MAX(s->x_max, s->x);
}

bool remappr_hid_gamepad_ready(void)
{
	return true;
}

int remappr_hid_gamepad_submit(const uint8_t report[REMAPPR_JOY_REPORT_LEN])
{
	show(&usb, report);
	return 0;
}

void parent_got_pad(const uint8_t report[REMAPPR_FN_REPORT_GAMEPAD_LEN])
{
	show(&coord, report);
}

void parent_got_input(const struct remappr_input_event *ev)
{
	if (ev->kind == REMAPPR_INPUT_CONSUMER) {
		media = ev->input_id;
	}
}

static void button(uint16_t code, bool pressed)
{
	(void)input_report_key(NULL, code, pressed ? 1 : 0, true, K_FOREVER);
	k_msleep(10);
}

#define PAD_A INPUT_BTN_SOUTH /* gamepad button 1 */
#define PAD_B INPUT_BTN_EAST  /* 2 */
#define MEDIA INPUT_BTN_NORTH /* the config binds it to VOL_UP */

/* The stick, in per cent of its travel. */
static void stick(uint8_t percent)
{
	(void)adc_emul_const_value_set(DEVICE_DT_GET(DT_NODELABEL(adc0)), 0, 33U * percent);
	k_msleep(100);
}

/* Button 3 is a media key, the others are the gamepad's own. */
static uint8_t push(void)
{
	static struct bb b;
	static uint32_t version;
	const uint16_t idx[NODE_POSITIONS] = {0, 0, 1};

	bb_init(&b);
	bb_personality(&b, REMAPPR_PERSONALITY_JOYSTICK_NODE);
	bb_layer(&b, 1, NODE_POSITIONS, 200, 0);
	bb_behaviors_begin(&b, 2);
	bb_behavior(&b, REMAPPR_BH_TRANS, 0, 0, 0, 0, 0, 0, 0);
	bb_behavior(&b, REMAPPR_BH_CONSUMER, 0, 0, VOL_UP, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_bindings(&b, idx, ARRAY_SIZE(idx));
	node_blob_end(&b, ++version);
	return node_push(&b);
}

/* The bus starts once per image, so all cases share one power-on. */
static void *setup(void)
{
	(void)adc_emul_const_value_set(DEVICE_DT_GET(DT_NODELABEL(adc0)), 0, 1650);
	node_boot_for(GOOD_MS);
	zassert_equal(push(), REMAPPR_CTRL_OK);
	return NULL;
}

/* Alone, with nothing held. */
static void before(void *f)
{
	ARG_UNUSED(f);
	parent_gone();
	button(PAD_A, false);
	button(PAD_B, false);
	button(MEDIA, false);
	k_msleep(GONE_MS);
	zassert_false(remappr_cluster_uplink_active());
	zassert_equal(usb.buttons, 0U);
	usb.reports = 0U;
	coord = (struct shown){0};
	media = 0U;
}

ZTEST(node_member, test_a_coordinator_with_a_gamepad_has_it)
{
	parent_greets(TAKES, GAMEPAD);
	k_msleep(SETTLE_MS);
	zassert_true(remappr_cluster_uplink_active());

	usb.reports = 0U;
	button(PAD_A, true);
	zassert_equal(coord.buttons, BIT(0));
	button(PAD_B, true);
	zassert_equal(coord.buttons, BIT(0) | BIT(1));
	stick(75);
	zassert_within(coord.x, 16384, 400);
	button(MEDIA, true);
	zassert_equal(media, VOL_UP);
	button(MEDIA, false);
	button(PAD_A, false);
	button(PAD_B, false);
	stick(50);
	zassert_equal(coord.buttons, 0U);
	zassert_equal(coord.x, 0);
	zassert_equal(usb.reports, 0U, "its own USB cable has it too");
	zassert_false(remappr_cluster_fwd_pending(), "the loop never rests");
}

ZTEST(node_member, test_what_is_held_moves_to_the_coordinator_and_back)
{
	button(PAD_A, true);
	zassert_equal(usb.buttons, BIT(0), "alone it is on its own cable");

	parent_greets(TAKES, GAMEPAD);
	k_msleep(SETTLE_MS);
	zassert_equal(usb.buttons, 0U, "the button stays down on the host it left");
	zassert_equal(coord.buttons, BIT(0), "the coordinator does not know of the button");

	parent_gone();
	k_msleep(GONE_MS);
	zassert_equal(usb.buttons, BIT(0), "its own host does not know of the button");
}

/* What was let go, or put down, while the member was alone: no report the coordinator
 * gets may show the state from before, not even for a moment. */
ZTEST(node_member, test_nothing_from_before_a_time_alone)
{
	parent_greets(TAKES, GAMEPAD);
	k_msleep(SETTLE_MS);
	button(PAD_A, true);
	stick(75);
	zassert_equal(coord.ever, BIT(0));
	zassert_true(coord.x_max > 0);

	parent_gone();
	k_msleep(GONE_MS);
	button(PAD_A, false);
	button(PAD_B, true);
	stick(25);
	zassert_equal(usb.buttons, BIT(1));

	coord = (struct shown){0};
	parent_greets(TAKES, GAMEPAD);
	k_msleep(SETTLE_MS);
	zassert_equal(coord.ever, BIT(1), "a ghost press");
	zassert_equal(coord.x_max, 0, "the stick jumps");
	zassert_equal(coord.buttons, BIT(1), "what is held does not follow the link");
	zassert_true(coord.x < 0);

	/* The same with everything let go. */
	parent_gone();
	k_msleep(GONE_MS);
	button(PAD_B, false);
	stick(50);
	coord = (struct shown){0};
	parent_greets(TAKES, GAMEPAD);
	k_msleep(SETTLE_MS);
	zassert_true(coord.reports > 0U);
	zassert_equal(coord.ever, 0U, "a ghost press");
	zassert_equal(coord.x, 0);
}

/* It comes back so soon that the member never fell back to its own cable. */
ZTEST(node_member, test_a_coordinator_that_restarts_hears_what_is_held)
{
	parent_greets(TAKES, GAMEPAD);
	k_msleep(SETTLE_MS);
	button(PAD_A, true);
	usb.reports = 0U;

	parent_gone();
	k_msleep(20);
	coord = (struct shown){0};
	parent_greets(TAKES, GAMEPAD);
	k_msleep(100);
	zassert_equal(coord.buttons, BIT(0));
	zassert_equal(usb.reports, 0U);
}

/* Its port was closed for a moment, too short for the member to go alone: the bus has
 * forgotten the state. */
ZTEST(node_member, test_a_short_break_of_the_wire)
{
	parent_greets(TAKES, GAMEPAD);
	k_msleep(SETTLE_MS);
	button(PAD_A, true);
	usb.reports = 0U;

	parent_gone();
	k_msleep(CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_TIMEOUT_MS + 50);
	zassert_true(remappr_cluster_uplink_active(), "the break was too long for this test");
	coord = (struct shown){0};
	parent_greets(TAKES, GAMEPAD);
	k_msleep(SETTLE_MS);
	zassert_equal(coord.buttons, BIT(0));
	zassert_equal(usb.reports, 0U);
}

ZTEST(node_member, test_a_coordinator_without_a_gamepad_leaves_it_alone)
{
	button(PAD_A, true);
	parent_greets(TAKES, REMAPPR_FN_KBD);
	k_msleep(SETTLE_MS);
	zassert_false(remappr_cluster_uplink_active());
	button(PAD_B, true);
	zassert_equal(usb.buttons, BIT(0) | BIT(1));
	zassert_equal(coord.reports, 0U);

	/* It greets again, with a gamepad this time, and again without. */
	parent_greets(TAKES, GAMEPAD);
	k_msleep(SETTLE_MS);
	zassert_equal(coord.buttons, BIT(0) | BIT(1));
	zassert_equal(usb.buttons, 0U);
	parent_greets(0U, GAMEPAD);
	k_msleep(SETTLE_MS);
	zassert_equal(usb.buttons, BIT(0) | BIT(1));
}

/* A media key at any moment of the switch, which it may bring about itself. */
ZTEST(node_member, test_a_media_key_during_the_switch)
{
	button(PAD_A, true);
	for (int ms = 0; ms < 30; ms++) {
		parent_greets(TAKES, GAMEPAD);
		k_msleep(CONFIG_REMAPPR_CLUSTER_FALLBACK_MS - 10 + ms);
		button(MEDIA, true);
		button(MEDIA, false);
		k_msleep(100);
		zassert_equal(coord.buttons, BIT(0), "lost with a key %d ms into it", ms);
		zassert_equal(usb.buttons, 0U);
		parent_gone();
		k_msleep(GONE_MS);
		zassert_equal(usb.buttons, BIT(0));
		coord = (struct shown){0};
	}
}

/* A new config lets go of the buttons and reads the stick again: one report. */
ZTEST(node_member, test_a_push_lets_go_of_the_buttons)
{
	parent_greets(TAKES, GAMEPAD);
	k_msleep(SETTLE_MS);
	stick(75);
	button(PAD_A, true);
	zassert_equal(coord.buttons, BIT(0));
	const int16_t x = coord.x;

	zassert_equal(push(), REMAPPR_CTRL_OK);
	k_msleep(20);
	zassert_equal(coord.buttons, 0U);
	zassert_equal(coord.x, x, "the stick is still over");
	stick(50);
	zassert_equal(coord.x, 0);
}

ZTEST_SUITE(node_member, NULL, setup, before, NULL, NULL);
