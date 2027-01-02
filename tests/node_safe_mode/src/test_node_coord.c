/*
 * A mouse as the coordinator of a cluster (docs/plans/universal-device-model.md §9.1):
 * the real node, node bus, coordinator service and host-link arbiter. The test is the
 * user and the USB host; the members are those of tests/node_traces (member.c), and
 * send resolved usages as a keyboard does.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <errno.h>

#include <zephyr/input/input.h>
#include <zephyr/ztest.h>

#include <remappr/behavior_table.h> /* REMAPPR_MOUSE_KEY */
#include <remappr/config_blob.h>
#include <remappr/control.h>
#include <remappr/hid.h>
#include <remappr/hid_mouse.h>
#include <remappr/node_proto.h>
#include <remappr/usbd.h>

#include "node_counts.h"
#include "node_run.h"
#include "trace.h"
#include "trace_internal.h"

#define A      0x04U
#define B      0x05U
#define SHIFT  0xE1U
#define VOL_UP 0xE9U
#define VOL_DN 0xEAU
#define SLEEP  0x82U

/* A member that leaves, by its plug or without a word, is noticed after that long. */
#define GONE_MS (CONFIG_REMAPPR_NODE_BUS_HEARTBEAT_TIMEOUT_MS * 2)

/* ---- the USB host --------------------------------------------------------- */

static struct remappr_kbd_state kbd;  /* the report being built */
static struct remappr_kbd_state host; /* the last one the host took */
static uint16_t media;
static uint16_t sys_key;
static bool host_refuses; /* the link stays ready */
static bool host_gone;    /* no link is ready */

int remappr_hid_init(void)
{
	return 0;
}

bool remappr_hid_ready(void)
{
	return !host_gone;
}

bool remappr_hid_mouse_ready(void)
{
	return !host_gone;
}

bool remappr_usbd_suspended(void)
{
	return false;
}

void remappr_hid_set_key(uint8_t usage, bool pressed)
{
	remappr_kbd_set_key(&kbd, usage, pressed);
}

void remappr_hid_set_modifiers(uint8_t modifiers)
{
	kbd.modifiers = modifiers;
}

void remappr_hid_set_state(const struct remappr_kbd_state *state)
{
	kbd = *state;
}

void remappr_hid_set_nkro(bool enabled)
{
	ARG_UNUSED(enabled);
}

bool remappr_hid_nkro_enabled(void)
{
	return false;
}

static int takes(void)
{
	return (host_refuses || host_gone) ? -EAGAIN : 0;
}

int remappr_hid_submit(void)
{
	if (takes() == 0) {
		host = kbd;
	}
	return takes();
}

int remappr_hid_consumer(uint16_t usage)
{
	if (takes() == 0) {
		media = usage;
	}
	return takes();
}

int remappr_hid_sysctrl(uint16_t usage)
{
	if (takes() == 0) {
		sys_key = usage;
	}
	return takes();
}

/* The host shows exactly these keys: up to two, 0 = none. */
static void shows(uint8_t modifiers, uint8_t key1, uint8_t key2)
{
	struct remappr_kbd_state want = {.modifiers = modifiers};

	remappr_kbd_set_key(&want, key1, key1 != 0U);
	remappr_kbd_set_key(&want, key2, key2 != 0U);
	zassert_mem_equal(&host, &want, sizeof(want), "modifiers %02x, keys %02x", host.modifiers,
			  host.bitmap[0]);
}

/* ---- the members (member.c), whose steps are not recorded here ------------- */

void trace_rec(const char *fmt, ...)
{
	ARG_UNUSED(fmt);
}

void trace_settle(void)
{
}

static void sends(unsigned int member, uint8_t kind, uint16_t id, bool pressed)
{
	member_sends(member, kind, id, pressed, 0U);
	k_msleep(10);
}

static void key(unsigned int member, uint8_t usage, bool pressed)
{
	sends(member, REMAPPR_INPUT_KEY, usage, pressed);
}

static void usage_of(unsigned int member, uint8_t kind, uint16_t usage)
{
	sends(member, kind, usage, usage != 0U);
}

/* ---- the mouse ------------------------------------------------------------- */

#define KEY_A INPUT_BTN_LEFT  /* the config binds it to A */
#define MEDIA INPUT_BTN_RIGHT /* and this one to VOL_DN */
#define PLAIN INPUT_BTN_MIDDLE

static void button(uint16_t code, bool pressed)
{
	(void)input_report_key(NULL, code, pressed ? 1 : 0, true, K_FOREVER);
	k_msleep(10);
}

static uint8_t push_config(void)
{
	static struct bb b;
	static uint32_t version;
	const uint16_t idx[NODE_POSITIONS] = {1, 2};

	bb_init(&b);
	bb_personality(&b, REMAPPR_PERSONALITY_MOUSE_NODE);
	bb_layer(&b, 1, NODE_POSITIONS, 200, 0);
	bb_behaviors_begin(&b, 3);
	bb_behavior(&b, REMAPPR_BH_TRANS, 0, 0, 0, 0, 0, 0, 0);
	bb_behavior(&b, REMAPPR_BH_KEY, 0, 0, A, 0, 0, 0, 0);
	bb_behavior(&b, REMAPPR_BH_CONSUMER, 0, 0, VOL_DN, 0, 0, 0, 0);
	bb_behaviors_end(&b);
	bb_bindings(&b, idx, ARRAY_SIZE(idx));
	node_blob_end(&b, ++version);
	return node_push(&b);
}

/* ---- the cases ------------------------------------------------------------- */

ZTEST(node_coord, test_a_member_types_through_the_mouse)
{
	key(0, SHIFT, true);
	key(0, B, true);
	shows(BIT(1), B, 0);
	button(PLAIN, true);
	zassert_equal(node_buttons, BIT(2), "the mouse is no mouse any more");
	shows(BIT(1), B, 0);
	button(PLAIN, false);
	key(0, B, false);
	shows(BIT(1), 0, 0);
	key(0, SHIFT, false);
	shows(0, 0, 0);

	usage_of(0, REMAPPR_INPUT_CONSUMER, VOL_UP);
	zassert_equal(media, VOL_UP);
	usage_of(0, REMAPPR_INPUT_CONSUMER, 0U);
	zassert_equal(media, 0U);
	usage_of(0, REMAPPR_INPUT_SYSCTRL, SLEEP);
	zassert_equal(sys_key, SLEEP);
	usage_of(0, REMAPPR_INPUT_SYSCTRL, 0U);
	zassert_equal(sys_key, 0U);
}

/* Whoever lets go last releases it. */
ZTEST(node_coord, test_one_key_on_the_mouse_and_a_member)
{
	button(KEY_A, true);
	shows(0, A, 0);
	key(0, A, true);
	button(KEY_A, false);
	shows(0, A, 0);
	key(0, A, false);
	shows(0, 0, 0);

	key(0, A, true);
	key(0, B, true);
	button(KEY_A, true);
	shows(0, A, B);
	key(0, A, false);
	shows(0, A, B);
	button(KEY_A, false);
	shows(0, B, 0);
	key(0, B, false);
	shows(0, 0, 0);
}

/* The last media key pressed is the one the host has. */
ZTEST(node_coord, test_media_on_the_mouse_and_a_member)
{
	usage_of(0, REMAPPR_INPUT_CONSUMER, VOL_UP);
	button(MEDIA, true);
	zassert_equal(media, VOL_DN);
	usage_of(0, REMAPPR_INPUT_CONSUMER, 0U);
	zassert_equal(media, VOL_DN, "the member's release took the mouse's key");
	button(MEDIA, false);
	zassert_equal(media, 0U);
}

ZTEST(node_coord, test_two_members)
{
	key(0, A, true);
	key(1, A, true);
	key(1, B, true);
	shows(0, A, B);
	key(0, A, false);
	shows(0, A, B);
	key(1, A, false);
	shows(0, B, 0);
	key(1, B, false);
	shows(0, 0, 0);
}

ZTEST(node_coord, test_the_cable_is_pulled_with_a_key_held)
{
	key(0, A, true);
	key(0, SHIFT, true);
	usage_of(0, REMAPPR_INPUT_CONSUMER, VOL_UP);
	key(1, B, true);
	button(KEY_A, true);
	member_unplug(0);
	k_msleep(GONE_MS);
	shows(0, A, B);
	zassert_equal(media, 0U);
	button(KEY_A, false);
	shows(0, B, 0);

	member_silent(1);
	k_msleep(GONE_MS);
	shows(0, 0, 0);
}

/* No input follows: the mouse sends the release by itself, then rests. */
static void lets_go_unheard(bool *const away)
{
	key(0, A, true);
	key(0, SHIFT, true);
	key(1, B, true);
	usage_of(0, REMAPPR_INPUT_CONSUMER, VOL_UP);
	k_msleep(1000);
	*away = true;
	key(0, A, false);
	key(0, SHIFT, false);
	usage_of(0, REMAPPR_INPUT_CONSUMER, 0U);
	k_msleep(500);
	shows(BIT(1), A, B);
	zassert_equal(media, VOL_UP);
	*away = false;
	k_msleep(1000);
	shows(0, B, 0);
	zassert_equal(media, 0U, "the media key stays down");

	const uint32_t passes = node_passes;

	k_msleep(10000);
	zassert_equal(node_passes, passes, "nothing is owed any more");
	key(1, B, false);
	shows(0, 0, 0);
}

ZTEST(node_coord, test_a_members_release_the_host_refuses)
{
	lets_go_unheard(&host_refuses);
}

ZTEST(node_coord, test_a_members_release_while_the_host_is_away)
{
	lets_go_unheard(&host_gone);
}

/* The bus lets go for a member that is gone; that may be refused as well. */
ZTEST(node_coord, test_the_cable_is_pulled_while_the_host_refuses)
{
	key(0, A, true);
	host_refuses = true;
	member_unplug(0);
	k_msleep(GONE_MS);
	shows(0, A, 0);
	host_refuses = false;
	k_msleep(1000);
	shows(0, 0, 0);
}

/* A new config lets go of the mouse's own keys only. */
ZTEST(node_coord, test_a_push_while_a_member_holds_a_key)
{
	key(0, B, true);
	button(KEY_A, true);
	shows(0, A, B);
	zassert_equal(push_config(), REMAPPR_CTRL_OK);
	shows(0, B, 0);
	button(KEY_A, false);
	key(0, B, false);
	shows(0, 0, 0);
}

/* The mouse takes keys, not a member's pointer or its raw positions. */
ZTEST(node_coord, test_what_the_mouse_offers_a_member)
{
	zassert_not_equal(member_hears_caps(0), 0U, "no greeting");
	zassert_equal(member_hears_caps(0) &
			      (REMAPPR_NODE_CAP_MOTION | REMAPPR_NODE_CAP_POSITION), 0U);

	sends(0, REMAPPR_INPUT_POINTER, REMAPPR_MOUSE_KEY << 8, true);
	zassert_equal(node_buttons, 0U, "a member's mouse key");
	sends(0, REMAPPR_INPUT_POINTER, REMAPPR_MOUSE_KEY << 8, false);
}

/* The bus starts once per image, so all cases share one power-on. */
static void *start_node(void)
{
	node_boot_for(GOOD_MS);
	zassert_equal(push_config(), REMAPPR_CTRL_OK);
	return NULL;
}

/* Both members plugged in, nothing held. */
static void before(void *f)
{
	ARG_UNUSED(f);
	host_refuses = false;
	host_gone = false;
	button(KEY_A, false);
	button(MEDIA, false);
	member_join_quietly(0);
	member_join_quietly(1);
	k_msleep(1000);
	shows(0, 0, 0);
	zassert_equal(media, 0U);
	zassert_equal(sys_key, 0U);
}

ZTEST_SUITE(node_coord, NULL, start_node, before, NULL, NULL);
