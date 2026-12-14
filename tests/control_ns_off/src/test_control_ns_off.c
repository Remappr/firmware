/*
 * Control core with every optional verb family built out
 * (CONFIG_REMAPPR_CONTROL_NS_* = n; universal device model invariant 1). The
 * setters are inline no-ops, so wiring a handler changes nothing; every verb of
 * a built-out family answers ERR_CMD, exactly as it did with nothing wired, and
 * is absent from the capability bits, the feature bits, the personality map and
 * the manifest. tests/control covers the same verbs with every family built in.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/control.h>
#include <zephyr/ztest.h>
#include <zephyr/sys/byteorder.h>

#include <string.h>

#define SLOT_SZ 1024

static uint8_t ram[REMAPPR_CONFIG_SLOTS][SLOT_SZ];
static uint8_t scratch[SLOT_SZ];
static struct remappr_config_store store;
static struct remappr_control ctrl;

static int r_read(void *c, uint8_t s, uint32_t o, void *d, size_t n)
{ ARG_UNUSED(c); memcpy(d, &ram[s][o], n); return 0; }
static int r_erase(void *c, uint8_t s)
{ ARG_UNUSED(c); memset(ram[s], 0xFF, SLOT_SZ); return 0; }
static int r_write(void *c, uint8_t s, uint32_t o, const void *d, size_t n)
{ ARG_UNUSED(c); memcpy(&ram[s][o], d, n); return 0; }

static const struct remappr_flash_backend be = {
	.slot_size = SLOT_SZ, .read = r_read, .erase = r_erase, .write = r_write,
};

static int calls; /* any wired handler that runs bumps this */

static int activate(void *u, const uint8_t *b, size_t n)
{ ARG_UNUSED(u); ARG_UNUSED(b); ARG_UNUSED(n); return 0; }
static int rgb(void *u, uint8_t e, uint8_t h, uint8_t s, uint8_t v, uint8_t sp)
{ ARG_UNUSED(u); ARG_UNUSED(e); ARG_UNUSED(h); ARG_UNUSED(s); ARG_UNUSED(v);
  ARG_UNUSED(sp); calls++; return 0; }
static int haptic(void *u, uint8_t e, uint8_t i, uint16_t d)
{ ARG_UNUSED(u); ARG_UNUSED(e); ARG_UNUSED(i); ARG_UNUSED(d); calls++; return 0; }
static int display(void *u, const uint8_t *b, uint16_t n)
{ ARG_UNUSED(u); ARG_UNUSED(b); ARG_UNUSED(n); calls++; return 0; }
static int unpair(void *u)
{ ARG_UNUSED(u); calls++; return 0; }
static int cluster_diag(void *u, struct remappr_control_cluster_diag *out)
{ ARG_UNUSED(u); memset(out, 0, sizeof(*out)); calls++; return 0; }

/* Zeroed ops tables: the address is what a wiring call hands over. */
static const struct remappr_control_layer_ops layer_ops;
static const struct remappr_control_keymap_ops keymap_ops;
static const struct remappr_control_unicode_ops unicode_ops;
static const struct remappr_control_mouse_ops mouse_ops;
static const struct remappr_control_joystick_ops joystick_ops;

/* Init, then make every wiring call an image with the features would make. */
static void setup_wired(void)
{
	memset(ram, 0xFF, sizeof(ram));
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);

	struct remappr_device_info info = {.schema_version = 2};

	remappr_control_init(&ctrl, &info, &store, activate, NULL);
	remappr_control_set_rgb_handler(&ctrl, rgb, NULL);
	remappr_control_set_haptic_handler(&ctrl, haptic, NULL);
	remappr_control_set_display_handler(&ctrl, display, NULL);
	remappr_control_set_unpair(&ctrl, unpair, NULL);
	remappr_control_set_cluster_diag_source(&ctrl, cluster_diag, NULL);
	remappr_control_set_layer_ops(&ctrl, &layer_ops, NULL);
	remappr_control_set_keymap_ops(&ctrl, &keymap_ops, NULL);
	remappr_control_set_unicode_ops(&ctrl, &unicode_ops, NULL);
	remappr_control_set_mouse_ops(&ctrl, &mouse_ops, NULL);
	remappr_control_set_joystick_ops(&ctrl, &joystick_ops, NULL);
	calls = 0;
}

/* Flat (legacy) frame [cmd][seq][u16 arg_len][arg]. */
static size_t req(uint8_t cmd, const uint8_t *arg, uint16_t arg_len,
		  uint8_t *resp, size_t cap)
{
	uint8_t buf[64];

	buf[0] = cmd;
	buf[1] = 0x42;
	sys_put_le16(arg_len, &buf[2]);
	if (arg_len != 0U) {
		memcpy(&buf[4], arg, arg_len);
	}
	return remappr_control_dispatch(&ctrl, buf, 4U + arg_len, resp, cap);
}

/* Universal frame [0xE2][UCH ns,rid=1][inner cmd|seq|arg_len|arg]. */
static size_t req_uch(uint8_t ns, uint8_t cmd, const uint8_t *arg,
		      uint16_t arg_len, uint8_t *resp, size_t cap)
{
	uint8_t buf[64] = {0};

	buf[0] = REMAPPR_CONTROL_UNIVERSAL_TAG;
	buf[1] = REMAPPR_UCH_VERSION;
	buf[2] = ns;
	buf[4] = 0x01; /* request_id */
	buf[9] = cmd;
	buf[10] = 0x42;
	sys_put_le16(arg_len, &buf[11]);
	if (arg_len != 0U) {
		memcpy(&buf[13], arg, arg_len);
	}
	return remappr_control_dispatch_universal(&ctrl, buf, 13U + arg_len, resp,
						  cap);
}

#define URESP_INNER (1 + REMAPPR_UCH_LEN)
#define URESP_DATA  (URESP_INNER + REMAPPR_CONTROL_RESP_HDR_LEN)

static const uint8_t big_arg[16]; /* long enough for every verb's minimum */

ZTEST(control_ns_off, test_flat_verbs_answer_err_cmd)
{
	static const uint8_t cmds[] = {
		REMAPPR_CMD_SET_RGB, REMAPPR_CMD_HAPTIC_PULSE,
		REMAPPR_CMD_SET_DISPLAY, REMAPPR_CMD_SET_BASE_LAYER,
		REMAPPR_CMD_GET_LAYER_STATE, REMAPPR_CMD_GET_UNICODE_MODE,
		REMAPPR_CMD_SET_UNICODE_MODE, REMAPPR_CMD_UNPAIR_RADIO,
		REMAPPR_CMD_GET_CLUSTER_DIAG,
	};
	uint8_t resp[64];

	setup_wired();
	for (size_t i = 0; i < ARRAY_SIZE(cmds); i++) {
		size_t n = req(cmds[i], big_arg, sizeof(big_arg), resp, sizeof(resp));

		zassert_equal(n, REMAPPR_CONTROL_RESP_HDR_LEN, "cmd 0x%02x", cmds[i]);
		zassert_equal(resp[0], cmds[i], "cmd echoed");
		zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD, "cmd 0x%02x", cmds[i]);
	}
	zassert_equal(calls, 0, "no wired handler ran");
}

ZTEST(control_ns_off, test_universal_verbs_answer_err_cmd)
{
	static const struct {
		uint8_t ns;
		uint8_t cmd;
	} v[] = {
		{REMAPPR_NS_MOUSE, REMAPPR_MOUSE_GET_MOTION_CONFIG},
		{REMAPPR_NS_MOUSE, REMAPPR_MOUSE_SET_DPI},
		{REMAPPR_NS_JOYSTICK, REMAPPR_JOYSTICK_GET_AXIS_STATE},
		{REMAPPR_NS_JOYSTICK, REMAPPR_JOYSTICK_SET_DEADZONE},
		{REMAPPR_NS_KEYBOARD, REMAPPR_CMD_GET_KEY_LAYOUT},
		{REMAPPR_NS_KEYBOARD, REMAPPR_CMD_GET_KEYMAP_BOUNDS},
		{REMAPPR_NS_KEYBOARD, REMAPPR_CMD_SET_BASE_LAYER},
		{REMAPPR_NS_KEYBOARD, REMAPPR_CMD_GET_UNICODE_MODE},
		{REMAPPR_NS_LIGHTING, REMAPPR_CMD_SET_RGB},
		{REMAPPR_NS_LIGHTING, REMAPPR_CMD_HAPTIC_PULSE},
		{REMAPPR_NS_LIGHTING, REMAPPR_CMD_SET_DISPLAY},
		{REMAPPR_NS_COMMON, REMAPPR_CMD_UNPAIR_RADIO},
		{REMAPPR_NS_COMMON, REMAPPR_CMD_GET_CLUSTER_DIAG},
	};
	uint8_t resp[64];

	setup_wired();
	for (size_t i = 0; i < ARRAY_SIZE(v); i++) {
		size_t n = req_uch(v[i].ns, v[i].cmd, big_arg, sizeof(big_arg), resp,
				   sizeof(resp));

		zassert_equal(n, URESP_DATA, "ns %u cmd 0x%02x", v[i].ns, v[i].cmd);
		zassert_equal(resp[2], v[i].ns, "namespace echoed");
		zassert_equal(resp[URESP_INNER + 2], REMAPPR_CTRL_ERR_CMD,
			      "ns %u cmd 0x%02x", v[i].ns, v[i].cmd);
	}
	zassert_equal(calls, 0, "no wired handler ran");
}

ZTEST(control_ns_off, test_capabilities_carry_no_built_out_bit)
{
	uint8_t resp[64];

	setup_wired();
	req(REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK);
	zassert_equal(sys_get_le32(&resp[REMAPPR_CONTROL_RESP_HDR_LEN]),
		      REMAPPR_CTRL_VERB_CAP_CONFIG, "only the always-on CONFIG bit");
}

ZTEST(control_ns_off, test_limits_carry_no_engine_or_unpair_feature)
{
	uint8_t resp[64];

	setup_wired();
	req_uch(REMAPPR_NS_COMMON, REMAPPR_CMD_GET_LIMITS, NULL, 0, resp,
		sizeof(resp));
	zassert_equal(resp[URESP_INNER + 2], REMAPPR_CTRL_OK);

	uint32_t f = sys_get_le32(&resp[URESP_DATA + 12]);

	zassert_equal(f & REMAPPR_FEAT_UNPAIR_ACTION, 0U, "no unpair action");
	zassert_equal(f & REMAPPR_CONTROL_FEATURES, 0U, "no engine features");
	zassert_equal(f & REMAPPR_FEAT_FAMILY_MASK, 0U, "no behavior-family bits");
}

ZTEST(control_ns_off, test_personality_map_serves_common_only)
{
	uint8_t resp[64];

	setup_wired();
	req_uch(REMAPPR_NS_COMMON, REMAPPR_CMD_GET_PERSONALITY_MAP, NULL, 0, resp,
		sizeof(resp));
	zassert_equal(resp[URESP_INNER + 2], REMAPPR_CTRL_OK);

	const uint8_t *d = &resp[URESP_DATA];

	zassert_equal(d[3], 1U, "one namespace");
	zassert_equal(d[4], REMAPPR_NS_COMMON, "COMMON");
}

ZTEST(control_ns_off, test_manifest_lists_common_without_built_out_verbs)
{
	uint8_t resp[512];

	setup_wired();
	size_t n = req_uch(REMAPPR_NS_COMMON, REMAPPR_CMD_GET_MANIFEST, NULL, 0,
			   resp, sizeof(resp));

	zassert_equal(resp[URESP_INNER + 2], REMAPPR_CTRL_OK);

	const uint8_t *d = &resp[URESP_DATA];
	size_t len = n - URESP_DATA;
	size_t off = 0;
	unsigned int ns_descs = 0;

	while (off + 4U <= len) {
		uint16_t type = sys_get_le16(&d[off]);
		uint16_t vlen = sys_get_le16(&d[off + 2]);
		const uint8_t *val = &d[off + 4];

		zassert_true(off + 4U + vlen <= len, "TLV in bounds");
		off += 4U + vlen;
		if (type != 1U) { /* not NS_DESC */
			continue;
		}
		ns_descs++;
		zassert_equal(val[0], REMAPPR_NS_COMMON, "only COMMON is served");

		uint16_t vc = sys_get_le16(&val[2]);

		for (uint16_t i = 0; i < vc; i++) {
			uint8_t verb = val[4 + 4 * i];

			zassert_not_equal(verb, REMAPPR_CMD_UNPAIR_RADIO, "no UNPAIR");
			zassert_not_equal(verb, REMAPPR_CMD_GET_CLUSTER_DIAG,
					  "no CLUSTER_DIAG");
		}
	}
	zassert_equal(ns_descs, 1U, "one NS_DESC");
}

ZTEST_SUITE(control_ns_off, NULL, NULL, NULL, NULL, NULL);
