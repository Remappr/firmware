/*
 * Host-link arbiter contract test (universal node system plan §4.2). Drives the
 * real subsys/remappr/host_link arbiter against mock remappr_hid_sink strategies
 * on native_sim — no USB/BLE/radio hardware. Proves the behavior the keyboard_node
 * app used to hand-roll: highest-priority ready sink wins, a switch releases every
 * key on the outgoing sink, the settled bitmap fans out verbatim, media keys
 * follow the active link, and the priority order matches the §6 election ranking.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <string.h>

#include <remappr/host_link.h>
#include <remappr/hid_report.h>
#include <remappr/node_election.h>
#include <remappr/radio_proto.h> /* struct remappr_radio_mouse (pointer report) */
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>
#include <errno.h>

/* Test-only seam in host_link.c: clears the registry + active/observer state. */
extern void remappr_host_link_reset_for_test(void);

/* One recorder per mock transport. Function pointers carry no context, so each
 * mock index gets its own set of trampolines (DEFINE_MOCK) over rec[i]. */
struct mock_rec {
	bool ready;
	uint8_t modifiers;
	uint8_t bitmap[REMAPPR_KBD_BITMAP_BYTES];
	int submit_count;
	int submit_ret;    /* value submit() returns (0 = delivered); default 0 */
	uint8_t sent_bitmap[REMAPPR_KBD_BITMAP_BYTES]; /* last bitmap the host took */
	int last_consumer; /* -1 = never called */
	int consumer_calls;
	int consumer_ret;  /* value consumer() returns; default 0 */
	int mouse_ret;     /* value mouse() returns; default 0 */
	int last_sysctrl;  /* -1 = never called */
	int mouse_submits; /* count of mouse() calls */
	uint8_t last_mouse_buttons; /* button byte of the last routed report */
	int gamepad_submits; /* count of gamepad() calls */
	uint8_t last_gamepad[REMAPPR_RADIO_GAMEPAD_PAYLOAD]; /* last routed report */
	int set_key_calls;   /* per-usage set_key() calls */
	int set_state_calls; /* whole-state set_state() calls (fast path) */
};

static struct mock_rec rec[3];

#define DEFINE_MOCK(i)                                                          \
	static bool mock##i##_ready(void) { return rec[i].ready; }              \
	static void mock##i##_set_key(uint8_t u, bool p)                        \
	{                                                                      \
		rec[i].set_key_calls++;                                        \
		if (u == 0U || u > REMAPPR_KBD_USAGE_MAX) {                     \
			return;                                                \
		}                                                              \
		if (p) {                                                       \
			rec[i].bitmap[u >> 3] |= (uint8_t)(1U << (u & 0x7U));   \
		} else {                                                       \
			rec[i].bitmap[u >> 3] &= (uint8_t)~(1U << (u & 0x7U));  \
		}                                                              \
	}                                                                      \
	static void mock##i##_set_modifiers(uint8_t m) { rec[i].modifiers = m; }\
	static int mock##i##_submit(void)                                      \
	{                                                                      \
		rec[i].submit_count++;                                         \
		if (rec[i].submit_ret == 0) {                                  \
			memcpy(rec[i].sent_bitmap, rec[i].bitmap,              \
			       sizeof(rec[i].sent_bitmap));                    \
		}                                                              \
		return rec[i].submit_ret;                                      \
	}                                                                      \
	/* consumer/sysctrl are optional ops — a sink may leave them NULL, so the \
	 * generated stub can be unreferenced. */                              \
	static __maybe_unused int mock##i##_consumer(uint16_t u)               \
	{                                                                      \
		rec[i].last_consumer = (int)u;                                 \
		rec[i].consumer_calls++;                                       \
		return rec[i].consumer_ret;                                    \
	}                                                                      \
	static __maybe_unused int mock##i##_sysctrl(uint16_t u)                \
	{                                                                      \
		rec[i].last_sysctrl = (int)u;                                  \
		return 0;                                                      \
	}

DEFINE_MOCK(0)
DEFINE_MOCK(1)
DEFINE_MOCK(2)

/* Pointer op (N7) — only the USB(0) and dongle(1) sinks carry it, matching the
 * real builtins; BLE(2) has no pointer transport. Kept out of DEFINE_MOCK so
 * that macro stays focused on the keyboard triplet. */
static int mock0_mouse(const struct remappr_radio_mouse *m)
{
	rec[0].mouse_submits++;
	rec[0].last_mouse_buttons = m ? m->buttons : 0xFFU;
	return rec[0].mouse_ret;
}
static int mock1_mouse(const struct remappr_radio_mouse *m)
{
	rec[1].mouse_submits++;
	rec[1].last_mouse_buttons = m ? m->buttons : 0xFFU;
	return 0;
}

/* Gamepad op (input-layout plan §7) — on the USB(0) and dongle(1) sinks only,
 * like the pointer op. */
static int mock0_gamepad(const uint8_t *r)
{
	rec[0].gamepad_submits++;
	memcpy(rec[0].last_gamepad, r, sizeof(rec[0].last_gamepad));
	return 0;
}
static int mock1_gamepad(const uint8_t *r)
{
	rec[1].gamepad_submits++;
	memcpy(rec[1].last_gamepad, r, sizeof(rec[1].last_gamepad));
	return 0;
}

/* Whole-state fast path (optional set_state op) for the USB mock: copies the
 * state verbatim so a test can see exactly what the arbiter handed over. */
static void mock0_set_state(const struct remappr_kbd_state *st)
{
	rec[0].set_state_calls++;
	rec[0].modifiers = st->modifiers;
	memcpy(rec[0].bitmap, st->bitmap, sizeof(rec[0].bitmap));
}

/* Mirror the real builtins' shapes: USB has consumer+sysctrl, radio has consumer
 * only, BLE has neither (so the arbiter must skip a NULL op, not crash). */
static const struct remappr_hid_sink sink_usb = {
	.name = "USB", .priority = REMAPPR_XPORT_USB,
	.ready = mock0_ready, .set_key = mock0_set_key,
	.set_modifiers = mock0_set_modifiers, .submit = mock0_submit,
	.consumer = mock0_consumer, .sysctrl = mock0_sysctrl,
	.mouse = mock0_mouse, .gamepad = mock0_gamepad,
};
static const struct remappr_hid_sink sink_radio = {
	.name = "2.4 GHz dongle", .priority = REMAPPR_XPORT_DONGLE,
	.ready = mock1_ready, .set_key = mock1_set_key,
	.set_modifiers = mock1_set_modifiers, .submit = mock1_submit,
	.consumer = mock1_consumer, .sysctrl = NULL,
	.mouse = mock1_mouse, .gamepad = mock1_gamepad,
};
static const struct remappr_hid_sink sink_ble = {
	.name = "BLE", .priority = REMAPPR_XPORT_BLE,
	.ready = mock2_ready, .set_key = mock2_set_key,
	.set_modifiers = mock2_set_modifiers, .submit = mock2_submit,
	.consumer = NULL, .sysctrl = NULL,
};

/* USB again, with the set_state fast path wired (the real USB/BLE sinks have it). */
static const struct remappr_hid_sink sink_usb_fast = {
	.name = "USB", .priority = REMAPPR_XPORT_USB,
	.ready = mock0_ready, .set_key = mock0_set_key,
	.set_modifiers = mock0_set_modifiers, .set_state = mock0_set_state,
	.submit = mock0_submit,
};

static void register_all(void)
{
	zassert_ok(remappr_host_link_register(&sink_usb));
	zassert_ok(remappr_host_link_register(&sink_radio));
	zassert_ok(remappr_host_link_register(&sink_ble));
}

static bool bit_set(const uint8_t *bitmap, uint8_t usage)
{
	return (bitmap[usage >> 3] & (1U << (usage & 0x7U))) != 0U;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	memset(rec, 0, sizeof(rec));
	for (int i = 0; i < 3; i++) {
		rec[i].last_consumer = -1;
		rec[i].last_sysctrl = -1;
	}
	remappr_host_link_reset_for_test();
}

ZTEST_SUITE(host_link, NULL, NULL, before, NULL, NULL);

/* USB(3) > dongle(2) > BLE(1): with all three ready the report goes to USB. */
ZTEST(host_link, test_pick_highest_priority)
{
	struct remappr_kbd_state s = {0};

	register_all();
	rec[0].ready = rec[1].ready = rec[2].ready = true;
	remappr_kbd_set_key(&s, 0x04, true);

	(void)remappr_host_link_submit(&s);

	zassert_equal_ptr(remappr_host_link_active(), &sink_usb);
	zassert_equal(rec[0].submit_count, 1);
	zassert_true(bit_set(rec[0].bitmap, 0x04));
	zassert_equal(rec[1].submit_count, 0, "radio must not be driven");
	zassert_equal(rec[2].submit_count, 0, "BLE must not be driven");
}

/* Losing the top link releases every key on it before driving the next. */
ZTEST(host_link, test_switch_releases_outgoing_link)
{
	struct remappr_kbd_state s = {0};

	register_all();
	remappr_kbd_set_modifiers(&s, 0x02);
	remappr_kbd_set_key(&s, 0x04, true);

	rec[0].ready = true; /* USB up */
	(void)remappr_host_link_submit(&s);
	zassert_true(bit_set(rec[0].bitmap, 0x04));

	rec[0].ready = false; /* USB drops */
	rec[1].ready = true;  /* dongle up */
	(void)remappr_host_link_submit(&s);

	/* USB was scrubbed: modifiers cleared, key released, extra submit. */
	zassert_equal(rec[0].modifiers, 0, "modifiers not released on old link");
	zassert_false(bit_set(rec[0].bitmap, 0x04), "key stranded on old link");
	zassert_equal(rec[0].submit_count, 2);
	/* Report now on the dongle. */
	zassert_equal_ptr(remappr_host_link_active(), &sink_radio);
	zassert_equal(rec[1].modifiers, 0x02);
	zassert_true(bit_set(rec[1].bitmap, 0x04));
}

/* §5.4: a switch to or from an isolated sink (the cluster uplink) keeps keys
 * held across it off the new link until they are released and pressed again,
 * so a key the old path already typed never types twice. */
static const struct remappr_hid_sink sink_uplink = {
	.name = "cluster", .priority = REMAPPR_XPORT_USB + 1U,
	.ready = mock1_ready, .set_key = mock1_set_key,
	.set_modifiers = mock1_set_modifiers, .submit = mock1_submit,
	.isolated = true,
};

/* D6 BLE HIL: an idle node with a ready host link has one of its own, though
 * no report moved active_sink yet; the cluster uplink does not count. */
static const struct remappr_hid_sink sink_cluster = {
	.name = "cluster", .priority = REMAPPR_HID_SINK_PRIO_CLUSTER_UPLINK,
	.ready = mock1_ready, .set_key = mock1_set_key,
	.set_modifiers = mock1_set_modifiers, .submit = mock1_submit,
	.isolated = true,
};

ZTEST(host_link, test_own_ready_without_report)
{
	zassert_ok(remappr_host_link_register(&sink_ble));
	zassert_ok(remappr_host_link_register(&sink_cluster));
	zassert_false(remappr_host_link_own_ready(), "nothing ready");
	rec[1].ready = true;
	zassert_false(remappr_host_link_own_ready(), "the uplink is not a host link");
	rec[2].ready = true;
	zassert_true(remappr_host_link_own_ready(), "BLE ready, no report sent");
	zassert_is_null(remappr_host_link_active(), "active_sink untouched");
}

ZTEST(host_link, test_isolated_switch_suppresses_held_keys)
{
	struct remappr_kbd_state s = {0};

	zassert_ok(remappr_host_link_register(&sink_usb));
	zassert_ok(remappr_host_link_register(&sink_uplink));
	rec[0].ready = true; /* alone: typing on the node's own USB */
	remappr_kbd_set_modifiers(&s, 0x02);
	remappr_kbd_set_key(&s, 0x04, true);
	(void)remappr_host_link_submit(&s);
	zassert_true(bit_set(rec[0].bitmap, 0x04));

	rec[1].ready = true; /* the uplink comes up: coordinated */
	remappr_kbd_set_key(&s, 0x05, true); /* a fresh press on the same report */
	(void)remappr_host_link_submit(&s);
	zassert_equal_ptr(remappr_host_link_active(), &sink_uplink);
	zassert_false(bit_set(rec[0].bitmap, 0x04), "released on the link it left");
	zassert_false(bit_set(rec[1].bitmap, 0x04), "held across the switch: not re-pressed");
	zassert_equal(rec[1].modifiers, 0, "a held modifier is suppressed too");
	zassert_true(bit_set(rec[1].bitmap, 0x05), "a key pressed after the switch goes");

	/* Release 0x04, press it again: now it goes out. */
	remappr_kbd_set_key(&s, 0x04, false);
	(void)remappr_host_link_submit(&s);
	zassert_false(bit_set(rec[1].bitmap, 0x04));
	remappr_kbd_set_key(&s, 0x04, true);
	(void)remappr_host_link_submit(&s);
	zassert_true(bit_set(rec[1].bitmap, 0x04), "re-pressed after the switch");
	zassert_equal(rec[1].modifiers, 0, "the modifier is still held from before");

	/* The uplink drops back to alone: everything held stays off USB. */
	rec[1].ready = false;
	(void)remappr_host_link_submit(&s);
	zassert_equal_ptr(remappr_host_link_active(), &sink_usb);
	zassert_false(bit_set(rec[0].bitmap, 0x04));
	zassert_false(bit_set(rec[0].bitmap, 0x05));
	zassert_false(bit_set(rec[1].bitmap, 0x04), "released on the uplink it left");
}

/* An ordinary switch (no isolated sink) still carries held keys over. */
ZTEST(host_link, test_plain_switch_carries_held_keys)
{
	struct remappr_kbd_state s = {0};

	register_all();
	rec[0].ready = true;
	remappr_kbd_set_key(&s, 0x04, true);
	(void)remappr_host_link_submit(&s);
	rec[0].ready = false;
	rec[1].ready = true;
	(void)remappr_host_link_submit(&s);
	zassert_true(bit_set(rec[1].bitmap, 0x04), "USB -> dongle keeps the key held");
}

/* The settled modifiers + bitmap fan out verbatim to the active sink. */
ZTEST(host_link, test_fanout_matches_state)
{
	struct remappr_kbd_state s = {0};

	register_all();
	rec[0].ready = true;
	remappr_kbd_set_modifiers(&s, 0x02);
	remappr_kbd_set_key(&s, 0x04, true);
	remappr_kbd_set_key(&s, 0x1D, true);

	(void)remappr_host_link_submit(&s);

	zassert_equal(rec[0].modifiers, 0x02);
	zassert_true(bit_set(rec[0].bitmap, 0x04));
	zassert_true(bit_set(rec[0].bitmap, 0x1D));
	zassert_false(bit_set(rec[0].bitmap, 0x05), "unset key must stay clear");
}

/* Media keys follow the active link, and a sink with no consumer op is skipped. */
ZTEST(host_link, test_consumer_follows_active_link)
{
	register_all();

	/* Only BLE ready — it has no consumer op, so this is a silent no-op. */
	rec[2].ready = true;
	remappr_host_link_consumer(0xEA);
	zassert_equal(rec[2].last_consumer, -1, "BLE has no consumer transport");

	/* Dongle up (outranks BLE) — its consumer op receives the usage. */
	rec[1].ready = true;
	remappr_host_link_consumer(0xEB);
	zassert_equal(rec[1].last_consumer, 0xEB);

	/* USB up (outranks all) — routes there instead. */
	rec[0].ready = true;
	remappr_host_link_consumer(0xE9);
	zassert_equal(rec[0].last_consumer, 0xE9);
}

/* System-control keys route like consumer keys; a NULL sysctrl op is skipped. */
ZTEST(host_link, test_sysctrl_follows_active_link)
{
	register_all();

	/* Dongle up — its sysctrl op is NULL (radio uses a different verb): no-op. */
	rec[1].ready = true;
	remappr_host_link_sysctrl(0x82);
	zassert_equal(rec[1].last_sysctrl, -1, "radio has no u16 sysctrl transport");

	/* USB up (outranks) — sysctrl reaches it. */
	rec[0].ready = true;
	remappr_host_link_sysctrl(0x82);
	zassert_equal(rec[0].last_sysctrl, 0x82);
}

/* A media/system key held across a link switch is released on the outgoing link
 * (the §4.1 "release covers all report kinds" contract), not stranded there. */
ZTEST(host_link, test_held_aux_released_on_switch)
{
	struct remappr_kbd_state s = {0};

	register_all();
	rec[0].ready = true; /* USB active */
	(void)remappr_host_link_submit(&s);

	remappr_host_link_consumer(0xE9); /* hold a media key on USB */
	remappr_host_link_sysctrl(0x82);  /* hold a system key on USB */
	zassert_equal(rec[0].last_consumer, 0xE9);
	zassert_equal(rec[0].last_sysctrl, 0x82);

	rec[0].ready = false; /* USB drops */
	rec[1].ready = true;  /* dongle up */
	(void)remappr_host_link_submit(&s); /* switch releases held aux on USB */

	zassert_equal(rec[0].last_consumer, 0, "held media key not released on switch");
	zassert_equal(rec[0].last_sysctrl, 0, "held system key not released on switch");
	zassert_equal(rec[1].last_consumer, -1, "new link must not receive the old key");
}

/* An already-released aux key is not released a second time on a later switch. */
ZTEST(host_link, test_no_spurious_aux_release)
{
	struct remappr_kbd_state s = {0};

	register_all();
	rec[0].ready = true;
	(void)remappr_host_link_submit(&s);

	remappr_host_link_consumer(0xE9);
	remappr_host_link_consumer(0);  /* released on USB by the caller */
	rec[0].last_consumer = 999;     /* sentinel: any further call overwrites it */

	rec[0].ready = false;
	rec[1].ready = true;
	(void)remappr_host_link_submit(&s);

	zassert_equal(rec[0].last_consumer, 999, "consumer must not be re-released");
}

/* With nothing ready the report is dropped: no submit, no active link. */
ZTEST(host_link, test_no_ready_link_drops_report)
{
	struct remappr_kbd_state s = {0};
	int rc;

	register_all();
	remappr_kbd_set_key(&s, 0x04, true);

	rc = remappr_host_link_submit(&s);

	zassert_equal(rc, 0);
	zassert_is_null(remappr_host_link_active());
	zassert_equal(rec[0].submit_count, 0);
	zassert_equal(rec[1].submit_count, 0);
	zassert_equal(rec[2].submit_count, 0);
}

/* The observer fires on every active-link change, including down to NULL. */
static const struct remappr_hid_sink *obs_last;
static int obs_calls;
static void observer(const struct remappr_hid_sink *active)
{
	obs_last = active;
	obs_calls++;
}

ZTEST(host_link, test_observer_fires_on_change)
{
	struct remappr_kbd_state s = {0};

	register_all();
	remappr_host_link_set_observer(observer);
	obs_last = NULL;
	obs_calls = 0;

	rec[0].ready = true;
	(void)remappr_host_link_submit(&s);
	zassert_equal(obs_calls, 1);
	zassert_equal_ptr(obs_last, &sink_usb);

	rec[0].ready = false;
	rec[1].ready = true;
	(void)remappr_host_link_submit(&s);
	zassert_equal(obs_calls, 2);
	zassert_equal_ptr(obs_last, &sink_radio);

	/* Same active link twice in a row must not re-fire. */
	(void)remappr_host_link_submit(&s);
	zassert_equal(obs_calls, 2, "observer must fire only on change");

	rec[1].ready = false;
	(void)remappr_host_link_submit(&s);
	zassert_equal(obs_calls, 3);
	zassert_is_null(obs_last);
}

/* Registration rejects NULL / incomplete sinks and is idempotent per instance. */
ZTEST(host_link, test_register_validation)
{
	static const struct remappr_hid_sink incomplete = {
		.name = "bad", .priority = 1, .ready = mock0_ready,
		/* missing set_key/set_modifiers/submit */
	};

	zassert_equal(remappr_host_link_register(NULL), -EINVAL);
	zassert_equal(remappr_host_link_register(&incomplete), -EINVAL);

	struct remappr_kbd_state s = {0};

	zassert_ok(remappr_host_link_register(&sink_usb));
	zassert_ok(remappr_host_link_register(&sink_usb)); /* idempotent */

	rec[0].ready = true;
	(void)remappr_host_link_submit(&s);
	zassert_equal_ptr(remappr_host_link_active(), &sink_usb);
}

/* The registry is bounded and reports -ENOMEM rather than overflowing. */
ZTEST(host_link, test_registry_capacity)
{
	/* Distinct valid instances beyond the 4-slot registry. */
	static const struct remappr_hid_sink extra[5] = {
		[0 ... 4] = { .name = "x", .priority = 1, .ready = mock0_ready,
			      .set_key = mock0_set_key,
			      .set_modifiers = mock0_set_modifiers,
			      .submit = mock0_submit },
	};
	int accepted = 0;

	for (int i = 0; i < 5; i++) {
		if (remappr_host_link_register(&extra[i]) == 0) {
			accepted++;
		}
	}
	zassert_equal(accepted, 4, "registry should accept exactly its capacity");
	zassert_equal(remappr_host_link_register(&sink_usb), -ENOMEM);
}

/* A pointer report rides the single highest-priority ready sink that has a mouse
 * op, exactly like the keyboard report; a sink with no mouse op is skipped. */
ZTEST(host_link, test_mouse_follows_active_link)
{
	struct remappr_radio_mouse m = { .buttons = 0x01, .dx = 5 };

	register_all();

	/* Only BLE ready — it has no mouse op, so this is a silent no-op. */
	rec[2].ready = true;
	remappr_host_link_mouse(&m);
	zassert_equal(rec[2].mouse_submits, 0, "BLE has no pointer transport");

	/* Dongle up (outranks BLE) — its mouse op receives the report. */
	rec[1].ready = true;
	remappr_host_link_mouse(&m);
	zassert_equal(rec[1].mouse_submits, 1);
	zassert_equal(rec[1].last_mouse_buttons, 0x01);

	/* USB up (outranks all) — routes there instead. */
	rec[0].ready = true;
	remappr_host_link_mouse(&m);
	zassert_equal(rec[0].mouse_submits, 1);
	zassert_equal(rec[0].last_mouse_buttons, 0x01);
}

/* A held mouse button is released (report zeroed) on the outgoing link when the
 * active pointer link switches, so it cannot stick on a transport the host is no
 * longer reading — the §4.1 "release covers all report kinds" contract. */
ZTEST(host_link, test_mouse_released_on_switch)
{
	struct remappr_radio_mouse m = { .buttons = 0x01 };

	register_all();
	rec[0].ready = true; /* USB active */
	remappr_host_link_mouse(&m);
	zassert_equal(rec[0].mouse_submits, 1);
	zassert_equal(rec[0].last_mouse_buttons, 0x01);

	rec[0].ready = false; /* USB drops */
	rec[1].ready = true;  /* dongle up */
	remappr_host_link_mouse(&m);

	/* USB got a zeroed report on the way out; the dongle now carries it. */
	zassert_equal(rec[0].last_mouse_buttons, 0x00, "held button not released on old link");
	zassert_equal(rec[1].mouse_submits, 1);
	zassert_equal(rec[1].last_mouse_buttons, 0x01);
}

/* A pointer-only sink (no keyboard triplet, mouse set) is accepted; sinks with
 * no output kind or a partial keyboard triplet are still rejected. */
ZTEST(host_link, test_register_pointer_only_sink)
{
	static const struct remappr_hid_sink mouse_only = {
		.name = "USB mouse", .priority = REMAPPR_XPORT_USB,
		.ready = mock0_ready, .mouse = mock0_mouse,
	};
	static const struct remappr_hid_sink neither = {
		.name = "bad", .priority = 1, .ready = mock0_ready,
	};
	static const struct remappr_hid_sink partial_kbd = {
		.name = "half", .priority = 1, .ready = mock0_ready,
		.set_key = mock0_set_key, /* missing set_modifiers/submit */
	};
	struct remappr_radio_mouse m = { .buttons = 0x02 };

	zassert_ok(remappr_host_link_register(&mouse_only));
	zassert_equal(remappr_host_link_register(&neither), -EINVAL);
	zassert_equal(remappr_host_link_register(&partial_kbd), -EINVAL);

	/* The registered pointer sink receives a routed report. */
	rec[0].ready = true;
	remappr_host_link_mouse(&m);
	zassert_equal(rec[0].mouse_submits, 1);
	zassert_equal(rec[0].last_mouse_buttons, 0x02);
}

/* A sink with the set_state fast path gets the whole state in ONE call (no
 * per-usage set_key loop), minus the reserved usage-0 bit the loop never
 * carried; a switch away releases it the same way. */
ZTEST(host_link, test_set_state_fast_path)
{
	struct remappr_kbd_state s = {0};

	zassert_ok(remappr_host_link_register(&sink_usb_fast));
	zassert_ok(remappr_host_link_register(&sink_radio));
	rec[0].ready = true;
	rec[1].ready = true;
	remappr_kbd_set_key(&s, 0x04, true);
	remappr_kbd_set_key(&s, REMAPPR_KBD_USAGE_MAX, true);
	remappr_kbd_set_modifiers(&s, 0x22);
	s.bitmap[0] |= 0x01U; /* usage 0: e.g. merged in from a remote bitmap */

	zassert_ok(remappr_host_link_submit(&s));
	zassert_equal(rec[0].set_state_calls, 1, "one whole-state copy");
	zassert_equal(rec[0].set_key_calls, 0, "no per-usage loop on the fast path");
	zassert_equal(rec[0].modifiers, 0x22);
	zassert_true(bit_set(rec[0].bitmap, 0x04));
	zassert_true(bit_set(rec[0].bitmap, REMAPPR_KBD_USAGE_MAX));
	zassert_false(bit_set(rec[0].bitmap, 0x00), "usage 0 must not ride the fast path");
	zassert_equal(rec[0].submit_count, 1);

	/* The loop-only sink still gets the same keys via set_key. */
	rec[0].ready = false;
	zassert_ok(remappr_host_link_submit(&s));
	zassert_equal_ptr(remappr_host_link_active(), &sink_radio);
	zassert_true(bit_set(rec[1].bitmap, 0x04));
	zassert_false(bit_set(rec[1].bitmap, 0x00));
	zassert_true(rec[1].set_key_calls > 0);

	/* ...and the switch released the fast sink with one zeroed state. */
	zassert_equal(rec[0].set_state_calls, 2, "release via set_state");
	zassert_equal(rec[0].modifiers, 0);
	zassert_false(bit_set(rec[0].bitmap, 0x04), "key stranded on the old link");
	zassert_equal(rec[0].submit_count, 2, "release submitted");
}

/* Stale-host replay: a release no host took must be re-driven once a link can
 * take it, instead of the key staying held on the host until the next event. */
ZTEST(host_link, test_replay_dropped_release)
{
	struct remappr_kbd_state s = {0};

	register_all();
	rec[0].ready = true;
	remappr_kbd_set_key(&s, 0x04, true);
	zassert_ok(remappr_host_link_submit(&s)); /* the host now holds 'a' */

	rec[0].ready = false; /* the link drops... */
	remappr_kbd_set_key(&s, 0x04, false);
	zassert_ok(remappr_host_link_submit(&s)); /* ...and the release is lost */
	zassert_false(remappr_host_link_replay_due(), "replay must wait its backoff");

	k_msleep(CONFIG_REMAPPR_HOST_LINK_REPLAY_MS + 5);
	zassert_true(remappr_host_link_replay_due(), "host still holds 'a'");

	rec[0].ready = true; /* the link is back: the app re-drives its state */
	zassert_ok(remappr_host_link_submit(&s));
	zassert_false(bit_set(rec[0].bitmap, 0x04), "release not re-driven");
	zassert_false(remappr_host_link_replay_due(), "a delivery clears the replay");
}

/* A refused report the host already shows costs nothing: no host link at all and
 * nothing held never arms a replay. */
ZTEST(host_link, test_no_replay_when_host_current)
{
	struct remappr_kbd_state s = {0};

	register_all(); /* nothing ready */
	zassert_ok(remappr_host_link_submit(&s));
	k_msleep(CONFIG_REMAPPR_HOST_LINK_REPLAY_MS + 5);
	zassert_false(remappr_host_link_replay_due());

	/* A press then its release, both refused: the host never saw either. */
	remappr_kbd_set_key(&s, 0x04, true);
	(void)remappr_host_link_submit(&s);
	remappr_kbd_set_key(&s, 0x04, false);
	(void)remappr_host_link_submit(&s);
	k_msleep(CONFIG_REMAPPR_HOST_LINK_REPLAY_MS + 5);
	zassert_false(remappr_host_link_replay_due(), "the host never saw the press");
}

/* A link that keeps refusing is re-tried with a doubling backoff, not hammered. */
ZTEST(host_link, test_replay_backoff_doubles)
{
	struct remappr_kbd_state s = {0};

	register_all();
	rec[0].ready = true;
	/* Ready, but every submit fails. -EIO, not the link-health stall signal
	 * (-EAGAIN/-ENOMEM): a stalled link's cooldown re-probe would pace the
	 * retries instead, and this case is about the replay backoff alone. */
	rec[0].submit_ret = -EIO;
	remappr_kbd_set_key(&s, 0x04, true);

	(void)remappr_host_link_submit(&s);
	k_msleep(CONFIG_REMAPPR_HOST_LINK_REPLAY_MS + 5);
	zassert_true(remappr_host_link_replay_due());

	(void)remappr_host_link_submit(&s); /* the replay fails too */
	k_msleep(CONFIG_REMAPPR_HOST_LINK_REPLAY_MS + 5);
	zassert_false(remappr_host_link_replay_due(), "second wait must be doubled");
	k_msleep(CONFIG_REMAPPR_HOST_LINK_REPLAY_MS);
	zassert_true(remappr_host_link_replay_due());
}

#if defined(CONFIG_REMAPPR_HOST_LINK_HEALTH)
/* §N5a link-health failover. A "ready" sink whose host is not draining its
 * endpoint reports the failure through submit() (-EAGAIN from the non-blocking
 * HID credit meter). The arbiter must then cool that link down, fall through to
 * the next-ready transport, and re-probe the cooled link after the window. */

/* USB ready but not delivering -> the report falls through to the dongle, and
 * the key is not stranded on the link we left. */
ZTEST(host_link, test_health_stalled_link_falls_through)
{
	struct remappr_kbd_state s = {0};

	register_all();
	rec[0].ready = true;          /* USB enumerated... */
	rec[1].ready = true;          /* ...dongle ready too */
	rec[0].submit_ret = -EAGAIN;  /* ...but the USB host is not draining */
	remappr_kbd_set_key(&s, 0x04, true);

	int rc = remappr_host_link_submit(&s);

	zassert_equal(rc, 0, "report should ride the fallback link");
	zassert_equal_ptr(remappr_host_link_active(), &sink_radio);
	zassert_true(bit_set(rec[1].bitmap, 0x04), "report not delivered on dongle");
	zassert_true(rec[0].submit_count >= 1, "USB must have been attempted first");
	zassert_false(bit_set(rec[0].bitmap, 0x04), "key stranded on the stalled link");
	/* The release scrubs the stalled link's pending state but does not submit
	 * it: that submit could only stall the switch for another full timeout. */
	zassert_equal(rec[0].submit_count, 1, "no release submit on a stalled link");
}

/* A USB host asleep with remote wakeup pending refuses the report (-EAGAIN)
 * while it wakes. That is owed to USB, not a stall: no fall-through to the
 * dongle, no cooldown, and the replay delivers it on USB once the bus is up. */
static bool usb_waking;
static bool mock0_waking(void)
{
	return usb_waking;
}
static const struct remappr_hid_sink sink_usb_wake = {
	.name = "USB", .priority = REMAPPR_XPORT_USB,
	.ready = mock0_ready, .set_key = mock0_set_key,
	.set_modifiers = mock0_set_modifiers, .submit = mock0_submit,
	.waking = mock0_waking,
};

ZTEST(host_link, test_health_waking_usb_holds_report)
{
	struct remappr_kbd_state s = {0};

	zassert_ok(remappr_host_link_register(&sink_usb_wake));
	zassert_ok(remappr_host_link_register(&sink_radio));
	rec[0].ready = true; /* reachable: a wakeup is pending */
	rec[1].ready = true;
	rec[0].submit_ret = -EAGAIN;
	usb_waking = true;
	remappr_kbd_set_key(&s, 0x04, true);

	zassert_equal(remappr_host_link_submit(&s), -EAGAIN, "owed while the host wakes");
	zassert_equal_ptr(remappr_host_link_active(), &sink_usb_wake, "no failover");
	zassert_equal(rec[1].submit_count, 0, "nothing typed on the dongle host");
	zassert_false(bit_set(rec[1].bitmap, 0x04));

	/* The bus resumes: the next drive reaches USB at once (no 1 s cooldown). */
	usb_waking = false;
	rec[0].submit_ret = 0;
	zassert_ok(remappr_host_link_submit(&s));
	zassert_equal_ptr(remappr_host_link_active(), &sink_usb_wake);
	zassert_true(bit_set(rec[0].sent_bitmap, 0x04), "key delivered on USB");
	zassert_equal(rec[1].submit_count, 0);
	usb_waking = false;
}

/* Audit #59: a transient -ENOMEM (BLE TX buffers full for a connection event)
 * keeps the link — the report is refused and replayed, typing is not blanked
 * for a cooldown — and only a run of CONFIG_REMAPPR_HOST_LINK_BUSY_TRIES of
 * them counts as a stall. */
ZTEST(host_link, test_health_enomem_is_busy_not_stalled)
{
	struct remappr_kbd_state s = {0};

	register_all();
	rec[2].ready = true;          /* only BLE */
	rec[2].submit_ret = -ENOMEM;  /* one busy connection event */
	remappr_kbd_set_key(&s, 0x04, true);

	zassert_equal(remappr_host_link_submit(&s), -EAGAIN, "busy is a refusal");
	zassert_equal_ptr(remappr_host_link_active(), &sink_ble, "link kept");

	rec[2].submit_ret = 0;        /* buffers free again */
	k_msleep(CONFIG_REMAPPR_HOST_LINK_REPLAY_MS + 5);
	zassert_true(remappr_host_link_replay_due(), "the refused press is owed");
	zassert_ok(remappr_host_link_submit(&s));
	zassert_true(bit_set(rec[2].bitmap, 0x04), "press delivered on the retry");
	zassert_false(remappr_host_link_replay_due());
}

ZTEST(host_link, test_health_enomem_run_stalls)
{
	struct remappr_kbd_state s = {0};

	register_all();
	rec[2].ready = true;          /* only BLE, and it keeps refusing */
	rec[2].submit_ret = -ENOMEM;
	remappr_kbd_set_key(&s, 0x04, true);

	for (int i = 0; i + 1 < CONFIG_REMAPPR_HOST_LINK_BUSY_TRIES; i++) {
		zassert_equal(remappr_host_link_submit(&s), -EAGAIN);
		zassert_equal_ptr(remappr_host_link_active(), &sink_ble);
	}
	rec[1].ready = true;          /* the dongle comes up as a fallback */
	(void)remappr_host_link_submit(&s); /* the run ends: BLE cools down */
	zassert_equal_ptr(remappr_host_link_active(), &sink_radio,
			  "a run of -ENOMEM falls through like a stall");
	zassert_true(bit_set(rec[1].bitmap, 0x04));
}

/* With no healthy fallback the report is dropped (not hung), and the cooling
 * link is not re-hammered on the next report. */
ZTEST(host_link, test_health_all_stalled_drops)
{
	struct remappr_kbd_state s = {0};

	register_all();
	rec[0].ready = true;          /* only USB ready */
	rec[0].submit_ret = -EAGAIN;  /* and it cannot deliver */
	remappr_kbd_set_key(&s, 0x04, true);

	(void)remappr_host_link_submit(&s);
	zassert_is_null(remappr_host_link_active(), "no healthy link — must drop");

	int attempts = rec[0].submit_count;

	(void)remappr_host_link_submit(&s);
	zassert_equal(rec[0].submit_count, attempts,
		      "a cooling link must not be re-attempted every report");
}

/* Every ready link stalled on the release: it is re-driven once the cooled link
 * is re-probed, so the key does not stay held on that host. */
ZTEST(host_link, test_health_stalled_release_replayed)
{
	struct remappr_kbd_state s = {0};

	register_all();
	rec[0].ready = true; /* only USB */
	remappr_kbd_set_key(&s, 0x04, true);
	zassert_ok(remappr_host_link_submit(&s));

	rec[0].submit_ret = -EAGAIN; /* the host stops draining on the release */
	remappr_kbd_set_key(&s, 0x04, false);
	(void)remappr_host_link_submit(&s);
	zassert_is_null(remappr_host_link_active(), "no healthy link — dropped");

	rec[0].submit_ret = 0; /* the host drains again */
	k_msleep(MAX(CONFIG_REMAPPR_HOST_LINK_STALL_MS,
		     CONFIG_REMAPPR_HOST_LINK_REPLAY_MS) + 20);
	zassert_true(remappr_host_link_replay_due(), "the release is still owed");

	int before = rec[0].submit_count;

	zassert_ok(remappr_host_link_submit(&s));
	zassert_true(rec[0].submit_count > before, "cooled link not re-probed");
	zassert_false(bit_set(rec[0].bitmap, 0x04), "release not delivered");
	zassert_false(remappr_host_link_replay_due());
}

/* A cooled link is skipped until the window elapses, then re-probed; a recovered
 * host wins it back. */
ZTEST(host_link, test_health_reprobe_after_cooldown)
{
	struct remappr_kbd_state s = {0};

	register_all();
	rec[0].ready = true;
	rec[1].ready = true;
	rec[0].submit_ret = -EAGAIN; /* USB dead */

	(void)remappr_host_link_submit(&s);
	zassert_equal_ptr(remappr_host_link_active(), &sink_radio, "fell to dongle");

	rec[0].submit_ret = 0; /* USB host recovers... */
	(void)remappr_host_link_submit(&s);
	zassert_equal_ptr(remappr_host_link_active(), &sink_radio,
			  "still cooling — must stay on the fallback");

	k_msleep(CONFIG_REMAPPR_HOST_LINK_STALL_MS + 20);
	(void)remappr_host_link_submit(&s);
	zassert_equal_ptr(remappr_host_link_active(), &sink_usb,
			  "USB must be re-probed and win once the cooldown elapses");
}

/* A momentary stall does not permanently condemn a link: once it delivers again
 * the stall is cleared, so a later failure gets a fresh full cooldown. */
ZTEST(host_link, test_health_success_clears_stall)
{
	struct remappr_kbd_state s = {0};

	register_all();
	rec[0].ready = true;
	rec[1].ready = true;

	/* Deliver fine first: no stall recorded. */
	(void)remappr_host_link_submit(&s);
	zassert_equal_ptr(remappr_host_link_active(), &sink_usb);

	/* USB stalls once -> dongle; recovers; re-probe returns to USB. */
	rec[0].submit_ret = -EAGAIN;
	(void)remappr_host_link_submit(&s);
	zassert_equal_ptr(remappr_host_link_active(), &sink_radio);

	rec[0].submit_ret = 0;
	k_msleep(CONFIG_REMAPPR_HOST_LINK_STALL_MS + 20);
	(void)remappr_host_link_submit(&s);
	zassert_equal_ptr(remappr_host_link_active(), &sink_usb, "stall not cleared on success");
}

/* The release stalls on USB and rides the dongle instead. The dongle host took
 * it, so nothing is stale there — but the USB host still shows the key held.
 * Once USB cools down, the owed release is due on its own (no new key event)
 * and is delivered to USB, which wins the link back. */
ZTEST(host_link, test_health_fallthrough_release_owed)
{
	struct remappr_kbd_state s = {0};

	register_all();
	rec[0].ready = rec[1].ready = true;
	remappr_kbd_set_key(&s, 0x04, true);
	zassert_ok(remappr_host_link_submit(&s));
	zassert_true(bit_set(rec[0].sent_bitmap, 0x04));

	rec[0].submit_ret = -EAGAIN; /* the USB host stops draining on the release */
	remappr_kbd_set_key(&s, 0x04, false);
	zassert_ok(remappr_host_link_submit(&s));
	zassert_equal_ptr(remappr_host_link_active(), &sink_radio);
	zassert_true(bit_set(rec[0].sent_bitmap, 0x04), "USB host still shows the key");
	zassert_false(remappr_host_link_replay_due(), "nothing due while USB cools down");
	zassert_true(remappr_host_link_replay_pending(), "but owed");

	rec[0].submit_ret = 0; /* the USB host drains again */
	k_msleep(CONFIG_REMAPPR_HOST_LINK_STALL_MS + 20);
	zassert_true(remappr_host_link_replay_due(), "USB is owed the release");

	zassert_ok(remappr_host_link_submit(&s));
	zassert_false(bit_set(rec[0].sent_bitmap, 0x04), "owed release not delivered");
	zassert_equal_ptr(remappr_host_link_active(), &sink_usb, "recovered USB not won back");
	zassert_false(remappr_host_link_replay_due(), "the debt must be cleared");
	zassert_false(remappr_host_link_replay_pending());
}

/* A cooled link that still cannot deliver keeps the debt and is cooled again,
 * without bouncing the fallback link through a release-all on the way. */
ZTEST(host_link, test_health_owed_reprobe_fails_keeps_fallback)
{
	struct remappr_kbd_state s = {0};

	register_all();
	rec[0].ready = rec[1].ready = true;
	remappr_kbd_set_key(&s, 0x04, true);
	zassert_ok(remappr_host_link_submit(&s));

	rec[0].submit_ret = -EAGAIN; /* USB dead from here on */
	zassert_ok(remappr_host_link_submit(&s));
	zassert_equal_ptr(remappr_host_link_active(), &sink_radio);

	k_msleep(CONFIG_REMAPPR_HOST_LINK_STALL_MS + 20);
	zassert_true(remappr_host_link_replay_due());

	int usb_before = rec[0].submit_count;
	int dongle_before = rec[1].submit_count;

	zassert_ok(remappr_host_link_submit(&s));
	zassert_equal(rec[0].submit_count, usb_before + 1, "one re-probe of USB");
	zassert_equal(rec[1].submit_count, dongle_before + 1,
		      "the dongle must only get the state, not a release first");
	zassert_true(bit_set(rec[1].sent_bitmap, 0x04), "held key dropped on the dongle");
	zassert_equal_ptr(remappr_host_link_active(), &sink_radio);
	zassert_false(remappr_host_link_replay_due(), "USB cooling again");

	rec[0].submit_ret = 0;
	k_msleep(CONFIG_REMAPPR_HOST_LINK_STALL_MS + 20);
	zassert_true(remappr_host_link_replay_due(), "the debt survives a failed re-probe");
}

/* A held mouse button and media key skipped on the stalled link are released
 * there too, once its keyboard re-probe proves the host drains again. */
ZTEST(host_link, test_health_owed_mouse_and_media_release)
{
	struct remappr_kbd_state s = {0};
	struct remappr_radio_mouse m = {.buttons = 0x01};

	register_all();
	rec[0].ready = rec[1].ready = true;
	zassert_ok(remappr_host_link_submit(&s));
	remappr_host_link_mouse(&m);
	remappr_host_link_consumer(0xE9);
	zassert_equal(rec[0].last_mouse_buttons, 0x01);

	rec[0].submit_ret = -EAGAIN;
	remappr_kbd_set_key(&s, 0x04, true);
	zassert_ok(remappr_host_link_submit(&s));
	zassert_equal_ptr(remappr_host_link_active(), &sink_radio);
	zassert_equal(rec[0].last_mouse_buttons, 0x01, "no pointer submit to a cooling link");
	zassert_equal(rec[0].last_consumer, 0xE9, "no media submit to a cooling link");

	rec[0].submit_ret = 0;
	k_msleep(CONFIG_REMAPPR_HOST_LINK_STALL_MS + 20);
	zassert_ok(remappr_host_link_submit(&s));
	zassert_equal(rec[0].last_mouse_buttons, 0x00, "mouse button left held on USB");
	zassert_equal(rec[0].last_consumer, 0, "media key left held on USB");
}
#endif /* CONFIG_REMAPPR_HOST_LINK_HEALTH */

/* ---- gamepad (input-layout plan §7) ------------------------------------------- */

static const uint8_t pad_neutral[] = REMAPPR_RADIO_GAMEPAD_NEUTRAL;

/* A gamepad report rides the highest-priority ready sink with a gamepad op;
 * BLE has none, so it is skipped. */
ZTEST(host_link, test_gamepad_follows_active_link)
{
	uint8_t pad[REMAPPR_RADIO_GAMEPAD_PAYLOAD] = REMAPPR_RADIO_GAMEPAD_NEUTRAL;

	pad[0] = 0x01;
	register_all();

	zassert_equal(remappr_host_link_gamepad(pad), -EAGAIN, "no link at all");

	rec[2].ready = true;
	zassert_equal(remappr_host_link_gamepad(pad), -EAGAIN,
		      "BLE has no gamepad transport");
	zassert_equal(rec[2].gamepad_submits, 0);

	rec[1].ready = true;
	zassert_ok(remappr_host_link_gamepad(pad));
	zassert_equal(rec[1].gamepad_submits, 1);
	zassert_mem_equal(rec[1].last_gamepad, pad, sizeof(pad));

	rec[0].ready = true;
	remappr_host_link_gamepad(pad);
	zassert_equal(rec[0].gamepad_submits, 1);
	zassert_mem_equal(rec[0].last_gamepad, pad, sizeof(pad));
}

/* Switching links puts the gamepad back to neutral on the link left behind,
 * so a deflected stick cannot stay deflected on a host no longer read. */
ZTEST(host_link, test_gamepad_neutral_on_switch)
{
	uint8_t pad[REMAPPR_RADIO_GAMEPAD_PAYLOAD] = REMAPPR_RADIO_GAMEPAD_NEUTRAL;

	pad[5] = 0xFF; /* X = 32767 */
	pad[6] = 0x7F;
	register_all();
	rec[0].ready = true;
	remappr_host_link_gamepad(pad);
	zassert_equal(rec[0].gamepad_submits, 1);

	rec[0].ready = false;
	rec[1].ready = true;
	remappr_host_link_gamepad(pad);
	zassert_equal(rec[0].gamepad_submits, 2, "neutral sent to the old link");
	zassert_mem_equal(rec[0].last_gamepad, pad_neutral, sizeof(pad_neutral));
	zassert_equal(rec[1].gamepad_submits, 1);
	zassert_mem_equal(rec[1].last_gamepad, pad, sizeof(pad));
}

/* A mouse with media keys and no USB keyboard: a keyboard report (the engine
 * sends one on each new config) is dropped there, and nothing is owed. */
ZTEST(host_link, test_keyboard_report_on_a_link_without_keyboard)
{
	static const struct remappr_hid_sink mouse_media = {
		.name = "USB mouse", .priority = REMAPPR_XPORT_USB,
		.ready = mock0_ready, .mouse = mock0_mouse, .consumer = mock0_consumer,
	};
	struct remappr_kbd_state s = {0};

	zassert_ok(remappr_host_link_register(&mouse_media));
	rec[0].ready = true;
	zassert_ok(remappr_host_link_submit(&s));
	remappr_kbd_set_key(&s, 0x04, true);
	zassert_ok(remappr_host_link_submit(&s));
	k_msleep(2 * CONFIG_REMAPPR_HOST_LINK_REPLAY_MS);
	zassert_false(remappr_host_link_replay_due());
	remappr_host_link_consumer(0xE9);
	zassert_equal(rec[0].last_consumer, 0xE9);
}

/* A gamepad-only sink (the joystick's USB) registers like a pointer-only one. */
ZTEST(host_link, test_register_gamepad_only_sink)
{
	static const struct remappr_hid_sink pad_only = {
		.name = "USB gamepad", .priority = REMAPPR_XPORT_USB,
		.ready = mock0_ready, .gamepad = mock0_gamepad,
	};
	uint8_t pad[REMAPPR_RADIO_GAMEPAD_PAYLOAD] = REMAPPR_RADIO_GAMEPAD_NEUTRAL;

	zassert_ok(remappr_host_link_register(&pad_only));
	rec[0].ready = true;
	pad[4] = 0U; /* hat up */
	remappr_host_link_gamepad(pad);
	zassert_equal(rec[0].gamepad_submits, 1);
	zassert_mem_equal(rec[0].last_gamepad, pad, sizeof(pad));
}

/* Audit 2026-11 #47: a media-key release the active link failed to take is
 * retried (and makes the keyboard loop re-submit), instead of leaving the
 * usage held on the host. A newer press supersedes the owed release. */
ZTEST(host_link, test_lost_consumer_release_retried)
{
	struct remappr_kbd_state s = {0};

	register_all();
	rec[0].ready = true;
	remappr_host_link_consumer(0xE9);
	rec[0].consumer_ret = -EAGAIN;
	remappr_host_link_consumer(0); /* release lost */
	zassert_true(remappr_host_link_replay_due(), "a lost release must be retried");

	rec[0].consumer_ret = 0;
	rec[0].last_consumer = 999;
	zassert_ok(remappr_host_link_submit(&s));
	zassert_equal(rec[0].last_consumer, 0, "release re-sent on the next entry");
	zassert_false(remappr_host_link_replay_due(), "nothing owed once delivered");

	/* A press after a lost release clears the debt. */
	remappr_host_link_consumer(0xE9);
	rec[0].consumer_ret = -EAGAIN;
	remappr_host_link_consumer(0);
	rec[0].consumer_ret = 0;
	remappr_host_link_consumer(0xEA);
	zassert_false(remappr_host_link_replay_due(), "a newer press supersedes it");
}

/* A release the link refuses for good (no such interface on this board) is
 * not owed: owing it would keep the replay due and re-send every tick. */
ZTEST(host_link, test_permanent_release_error_not_owed)
{
	register_all();
	rec[0].ready = true;
	remappr_host_link_consumer(0xE9);
	rec[0].consumer_ret = -ENODEV;
	remappr_host_link_consumer(0);
	zassert_false(remappr_host_link_replay_due(), "-ENODEV never clears: not owed");
	rec[0].consumer_ret = -ENOTSUP;
	remappr_host_link_consumer(0);
	zassert_false(remappr_host_link_replay_due(), "-ENOTSUP neither");
}

ZTEST(host_link, test_lost_mouse_release_retried)
{
	struct remappr_radio_mouse held = {.buttons = 1U};
	struct remappr_radio_mouse up = {0};

	register_all();
	rec[0].ready = true;
	remappr_host_link_mouse(&held);
	rec[0].mouse_ret = -EAGAIN;
	remappr_host_link_mouse(&up);
	zassert_true(remappr_host_link_replay_due());
	rec[0].mouse_ret = 0;
	rec[0].last_mouse_buttons = 0xAAU;
	remappr_host_link_consumer(0); /* any entry retries */
	zassert_equal(rec[0].last_mouse_buttons, 0U, "button release re-sent");
}
