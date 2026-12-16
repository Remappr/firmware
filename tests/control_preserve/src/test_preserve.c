/*
 * Guarded config writes and protected data (behavior-editing plan v3 §5): the
 * read-back view and its revision, the refusal of a replayed redacted
 * read-back, carrying private macro steps and the cluster key into a new blob
 * on the device (with CALL renumbering), revision conflicts, misplaced and
 * missing placeholders, and an interrupted guarded write.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/control.h>
#include <remappr/config_blob.h>
#include <remappr/config_store.h>
#include <remappr/behavior_table.h>
#if defined(CONFIG_REMAPPR_CONTROL_PRESERVE)
#include <remappr/config_preserve.h>
#endif
#include "blob_builder.h"
#include <zephyr/ztest.h>
#include <zephyr/sys/byteorder.h>

#define SLOT_SZ 4096
#define CHUNK   16U /* the sealed chunk: shorter than the header */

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

static void init_ctrl(void)
{
	struct remappr_device_info info = {.schema_version = 2, .fw_minor = 1};

	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);
	remappr_control_init(&ctrl, &info, &store, NULL, NULL);
}

static void setup_all(void)
{
	memset(ram, 0xFF, sizeof(ram));
	init_ctrl();
}

static size_t req(uint8_t cmd, const void *arg, uint16_t arg_len, uint8_t *resp,
		  size_t cap)
{
	uint8_t buf[256];

	buf[0] = cmd;
	buf[1] = 0x42;
	sys_put_le16(arg_len, &buf[2]);
	if (arg_len) {
		memcpy(&buf[4], arg, arg_len);
	}
	return remappr_control_dispatch(&ctrl, buf, 4U + arg_len, resp, cap);
}

static uint8_t st(uint8_t cmd, const void *arg, uint16_t arg_len)
{
	uint8_t resp[64];

	req(cmd, arg, arg_len, resp, sizeof(resp));
	return resp[2];
}

ZTEST(control_preserve, test_off_build_answers_err_cmd)
{
	Z_TEST_SKIP_IFDEF(CONFIG_REMAPPR_CONTROL_PRESERVE);
	setup_all();
	zassert_equal(st(REMAPPR_CMD_GET_CONFIG_REVISION, NULL, 0), REMAPPR_CTRL_ERR_CMD);
}

#if defined(CONFIG_REMAPPR_CONTROL_PRESERVE)

static const uint8_t psk[16] = {0xA1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 0xB6};

/* Offsets of the secrets in a built blob. */
struct layout {
	uint32_t priv;  /* first step byte of the private macro */
	uint32_t pub;   /* first step byte of the public macro  */
	uint32_t key;   /* cluster key payload                  */
};

static void keymap(struct bb *b)
{
	static const uint16_t binds[1] = {0};

	bb_layer(b, 1, 1, 200, 0);
	bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, 0x04, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, binds, 1);
}

/* The original: macro 0 public (TAP X, TAP Y), macro 1 private (TAP P, CALL 0,
 * TAP W), macro 2 public (TAP Z), then the cluster key. */
static void build_orig(struct bb *b, uint32_t ver, struct layout *l)
{
	bb_init(b);
	keymap(b);
	bb_macros_begin_v2(b, 3);
	bb_macro_begin_v2(b, 2, 0);
	l->pub = b->len;
	bb_macro_step(b, REMAPPR_MACRO_TAP, 0x1b);
	bb_macro_step(b, REMAPPR_MACRO_TAP, 0x1c);
	bb_macro_begin_v2(b, 3, REMAPPR_MACRO_FLAG_PRIVATE);
	l->priv = b->len;
	bb_macro_step(b, REMAPPR_MACRO_TAP, 0x13);
	bb_macro_step(b, REMAPPR_MACRO_CALL, 2);
	bb_macro_step(b, REMAPPR_MACRO_TAP, 0x1a);
	bb_macro_begin_v2(b, 1, 0);
	bb_macro_step(b, REMAPPR_MACRO_TAP, 0x1d);
	bb_macros_end(b);
	l->key = b->len + REMAPPR_BLOB_TABLE_HDR_LEN;
	bb_cluster_psk(b, psk);
	bb_finalize(b, 2, 1, ver);
}

/* The edit a host makes after deleting macro 0: old 1 (private, zeros) -> new
 * 0, old 2 -> new 1, key zeros. @p priv_flag lets a test misplace the secret. */
static void build_edit(struct bb *b, uint32_t ver, struct layout *l, uint8_t priv_flag)
{
	static const uint8_t zeros[16];

	bb_init(b);
	keymap(b);
	bb_macros_begin_v2(b, 2);
	bb_macro_begin_v2(b, 3, priv_flag);
	l->priv = b->len;
	for (int i = 0; i < 3; i++) {
		bb_macro_step(b, 0, 0);
	}
	bb_macro_begin_v2(b, 1, 0);
	bb_macro_step(b, REMAPPR_MACRO_TAP, 0x1d);
	bb_macros_end(b);
	l->key = b->len + REMAPPR_BLOB_TABLE_HDR_LEN;
	bb_cluster_psk(b, zeros);
	bb_finalize(b, 2, 1, ver);
}

static uint8_t push_legacy(const struct bb *b)
{
	zassert_equal(st(REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0), REMAPPR_CTRL_OK);
	for (uint32_t off = 0; off < b->len; off += CHUNK) {
		uint16_t n = (uint16_t)MIN(CHUNK, b->len - off);

		zassert_equal(st(REMAPPR_CMD_WRITE_CONFIG_CHUNK, &b->buf[off], n),
			      REMAPPR_CTRL_OK);
	}
	return st(REMAPPR_CMD_COMMIT_CONFIG, NULL, 0);
}

/* The whole active blob as READ_CONFIG_CHUNK returns it. */
static size_t read_back(uint8_t *out)
{
	uint8_t resp[64], arg[6];
	size_t total = 0;

	for (;;) {
		sys_put_le32(total, &arg[0]);
		sys_put_le16(40, &arg[4]);
		size_t n = req(REMAPPR_CMD_READ_CONFIG_CHUNK, arg, 6, resp, sizeof(resp));

		zassert_equal(resp[2], REMAPPR_CTRL_OK);
		n -= REMAPPR_CONTROL_RESP_HDR_LEN;
		if (n == 0U) {
			return total;
		}
		memcpy(&out[total], &resp[REMAPPR_CONTROL_RESP_HDR_LEN], n);
		total += n;
	}
}

static bool all_zero(const uint8_t *p, size_t n)
{
	while (n-- > 0U) {
		if (*p++ != 0U) {
			return false;
		}
	}
	return true;
}


static void active_orig(struct layout *l)
{
	struct bb b;

	setup_all();
	build_orig(&b, 1, l);
	zassert_equal(push_legacy(&b), REMAPPR_CTRL_OK);
}

static void revision(uint8_t *flags, uint32_t *ver, uint32_t *crc)
{
	uint8_t resp[64];

	req(REMAPPR_CMD_GET_CONFIG_REVISION, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK);
	const uint8_t *d = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];

	zassert_equal(d[0], 1U);
	*flags = d[1];
	*ver = sys_get_le32(&d[2]);
	*crc = sys_get_le32(&d[6]);
}

ZTEST(control_preserve, test_crc_linearity)
{
	struct bb b;
	struct layout l;
	uint8_t red[BB_CAP];

	build_orig(&b, 1, &l);
	memcpy(red, b.buf, b.len);
	memset(&red[l.priv], 0, 12);
	memset(&red[l.key], 0, 16);
	zassert_equal(remappr_config_view_crc(b.buf, b.len),
		      remappr_crc32(&red[REMAPPR_BLOB_HEADER_LEN], b.len - REMAPPR_BLOB_HEADER_LEN));
	zassert_true(remappr_config_has_secret(b.buf, b.len));
	zassert_false(remappr_config_has_blanked_secret(b.buf, b.len));
	zassert_true(remappr_config_has_blanked_secret(red, b.len));
}

ZTEST(control_preserve, test_read_back_view_is_self_consistent)
{
	struct layout l;
	uint8_t rb[SLOT_SZ], flags;
	uint32_t ver, crc;

	active_orig(&l);
	size_t n = read_back(rb);

	zassert_true(all_zero(&rb[l.priv], 12), "private steps hidden");
	zassert_true(all_zero(&rb[l.key], 16), "key hidden");
	zassert_false(all_zero(&rb[l.pub], 8), "public steps shown");
	zassert_equal(sys_get_le32(&rb[16]),
		      remappr_crc32(&rb[REMAPPR_BLOB_HEADER_LEN], n - REMAPPR_BLOB_HEADER_LEN),
		      "header CRC is the view's, not the secret-bearing one");

	revision(&flags, &ver, &crc);
	zassert_equal(flags, REMAPPR_CONFIG_REV_ACTIVE | REMAPPR_CONFIG_REV_GUARDED |
				     REMAPPR_CONFIG_REV_PROTECTED);
	zassert_equal(ver, 1U);
	zassert_equal(crc, sys_get_le32(&rb[16]));
}

ZTEST(control_preserve, test_legacy_replay_of_redacted_blob_refused)
{
	struct layout l;
	struct bb b;

	active_orig(&l);
	b.len = read_back(b.buf);
	sys_put_le32(2, &b.buf[8]); /* a newer version, content as read */
	zassert_equal(push_legacy(&b), REMAPPR_CTRL_ERR_PROTECTED);
	zassert_equal(remappr_config_store_active_version(&store), 1U, "old config kept");
}

static void add(uint8_t kind, uint16_t src, uint32_t dst, uint16_t len, uint8_t want)
{
	uint8_t a[10] = {kind, 0};

	sys_put_le16(src, &a[2]);
	sys_put_le32(dst, &a[4]);
	sys_put_le16(len, &a[8]);
	zassert_equal(st(REMAPPR_CMD_PRESERVE_ADD, a, sizeof(a)), want);
}

static void begin(uint32_t ver, uint32_t crc, uint8_t want)
{
	uint8_t a[8];

	sys_put_le32(ver, &a[0]);
	sys_put_le32(crc, &a[4]);
	zassert_equal(st(REMAPPR_CMD_WRITE_CONFIG_BEGIN_GUARDED, a, sizeof(a)), want);
}

static uint8_t chunks(const struct bb *b)
{
	for (uint32_t off = 0; off < b->len; off += CHUNK) {
		uint16_t n = (uint16_t)MIN(CHUNK, b->len - off);
		uint8_t s = st(REMAPPR_CMD_WRITE_CONFIG_CHUNK, &b->buf[off], n);

		if (s != REMAPPR_CTRL_OK) {
			return s;
		}
	}
	return REMAPPR_CTRL_OK;
}

/* Old macro 0 deleted, 1 -> 0, 2 -> 1. */
static void send_map(void)
{
	uint8_t m[8];

	sys_put_le16(0, &m[0]);
	sys_put_le16(REMAPPR_PRESERVE_MAP_DELETED, &m[2]);
	sys_put_le16(0, &m[4]);
	sys_put_le16(1, &m[6]);
	zassert_equal(st(REMAPPR_CMD_PRESERVE_MAP, m, sizeof(m)), REMAPPR_CTRL_OK);
}

ZTEST(control_preserve, test_guarded_write_carries_secrets)
{
	struct layout l, n;
	struct bb b;
	uint8_t flags;
	uint32_t ver, crc;
	const uint8_t *act;
	size_t alen;

	active_orig(&l);
	revision(&flags, &ver, &crc);
	build_edit(&b, 2, &n, REMAPPR_MACRO_FLAG_PRIVATE);

	begin(ver, crc, REMAPPR_CTRL_OK);
	add(REMAPPR_SECRET_MACRO, 1, n.priv, 12, REMAPPR_CTRL_OK);
	add(REMAPPR_SECRET_KEY, 0, n.key, 16, REMAPPR_CTRL_OK);
	send_map();
	zassert_equal(chunks(&b), REMAPPR_CTRL_OK);
	zassert_equal(st(REMAPPR_CMD_VALIDATE_CONFIG, NULL, 0), REMAPPR_CTRL_OK);
	zassert_equal(st(REMAPPR_CMD_COMMIT_CONFIG, NULL, 0), REMAPPR_CTRL_OK);

	zassert_ok(remappr_config_store_active(&store, &act, &alen));
	zassert_equal(remappr_config_store_active_version(&store), 2U);
	/* TAP P, CALL old 2 -> new 1, TAP W. */
	static const uint8_t steps[12] = {REMAPPR_MACRO_TAP, 0, 0x13, 0,
					  REMAPPR_MACRO_CALL, 0, 1, 0,
					  REMAPPR_MACRO_TAP, 0, 0x1a, 0};
	zassert_mem_equal(&act[n.priv], steps, sizeof(steps));
	zassert_mem_equal(&act[n.key], psk, sizeof(psk));

	/* Survives a reboot (the stored CRC is the real one). */
	init_ctrl();
	zassert_equal(remappr_config_store_active_version(&store), 2U);
}

ZTEST(control_preserve, test_deleted_call_becomes_noop)
{
	uint8_t in[4] = {REMAPPR_MACRO_CALL, 0, 3, 0}, out[4];
	static const uint16_t map[4] = {0, 1, 2, REMAPPR_PRESERVE_MAP_DELETED};
	static const uint8_t noop[4] = {REMAPPR_MACRO_WAIT, 0, 0, 0};

	remappr_preserve_step(in, out, map, 4);
	zassert_mem_equal(out, noop, 4);
}

ZTEST(control_preserve, test_private_calls_summary)
{
	struct layout l;
	uint8_t resp[64], a[2];

	active_orig(&l);
	sys_put_le16(1, a);
	req(REMAPPR_CMD_GET_PRIVATE_CALLS, a, 2, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK);
	zassert_equal(resp[REMAPPR_CONTROL_RESP_HDR_LEN], 1U);
	zassert_equal(sys_get_le16(&resp[REMAPPR_CONTROL_RESP_HDR_LEN + 1]), 2U);
	sys_put_le16(0, a);
	zassert_equal(st(REMAPPR_CMD_GET_PRIVATE_CALLS, a, 2), REMAPPR_CTRL_ERR_ARG,
		      "a public macro is not answered here");
}

ZTEST(control_preserve, test_stale_base_conflicts)
{
	struct layout l;
	uint8_t flags;
	uint32_t ver, crc;

	active_orig(&l);
	revision(&flags, &ver, &crc);
	begin(ver, crc ^ 1U, REMAPPR_CTRL_ERR_CONFLICT);
	begin(ver - 1U, crc, REMAPPR_CTRL_ERR_CONFLICT);
	zassert_false(remappr_config_store_staging(&store), "nothing staged");
}

ZTEST(control_preserve, test_concurrent_commit_conflicts)
{
	struct layout l, n;
	struct bb b, other;
	uint8_t flags;
	uint32_t ver, crc;

	active_orig(&l);
	revision(&flags, &ver, &crc);
	begin(ver, crc, REMAPPR_CTRL_OK);

	/* Another writer commits on the same store in between. */
	build_orig(&other, 5, &n);
	zassert_ok(remappr_config_store_rollback(&store));
	zassert_ok(remappr_config_store_stage_begin(&store));
	zassert_ok(remappr_config_store_stage_write(&store, other.buf, other.len));
	zassert_ok(remappr_config_store_commit(&store));

	build_edit(&b, 6, &n, REMAPPR_MACRO_FLAG_PRIVATE);
	zassert_equal(chunks(&b), REMAPPR_CTRL_ERR_CONFLICT);
}

ZTEST(control_preserve, test_nonzero_placeholder_refused)
{
	struct layout l, n;
	struct bb b;
	uint8_t flags;
	uint32_t ver, crc;

	active_orig(&l);
	revision(&flags, &ver, &crc);
	build_edit(&b, 2, &n, REMAPPR_MACRO_FLAG_PRIVATE);
	b.buf[n.priv + 2] = 0x05;
	begin(ver, crc, REMAPPR_CTRL_OK);
	add(REMAPPR_SECRET_MACRO, 1, n.priv, 12, REMAPPR_CTRL_OK);
	zassert_equal(chunks(&b), REMAPPR_CTRL_ERR_INVALID);
}

ZTEST(control_preserve, test_secret_into_public_macro_refused_and_erased)
{
	struct layout l, n;
	struct bb b;
	uint8_t flags;
	uint32_t ver, crc;

	active_orig(&l);
	revision(&flags, &ver, &crc);
	build_edit(&b, 2, &n, 0); /* the target macro is NOT private */
	begin(ver, crc, REMAPPR_CTRL_OK);
	add(REMAPPR_SECRET_MACRO, 1, n.priv, 12, REMAPPR_CTRL_OK);
	add(REMAPPR_SECRET_KEY, 0, n.key, 16, REMAPPR_CTRL_OK);
	zassert_equal(chunks(&b), REMAPPR_CTRL_OK);

	int staged = remappr_config_store_active_index(&store) == 0 ? 1 : 0;

	zassert_equal(st(REMAPPR_CMD_COMMIT_CONFIG, NULL, 0), REMAPPR_CTRL_ERR_INVALID);
	zassert_equal(remappr_config_store_active_version(&store), 1U);
	zassert_true(ram[staged][0] == 0xFFU && ram[staged][n.priv] == 0xFFU,
		     "the refused stage is erased");
}

ZTEST(control_preserve, test_unmapped_secret_refused)
{
	struct layout l, n;
	struct bb b;
	uint8_t flags;
	uint32_t ver, crc;

	active_orig(&l);
	revision(&flags, &ver, &crc);
	build_edit(&b, 2, &n, REMAPPR_MACRO_FLAG_PRIVATE);
	begin(ver, crc, REMAPPR_CTRL_OK);
	add(REMAPPR_SECRET_MACRO, 1, n.priv, 12, REMAPPR_CTRL_OK);
	/* The key is not carried: its zeros would replace it. */
	zassert_equal(chunks(&b), REMAPPR_CTRL_OK);
	zassert_equal(st(REMAPPR_CMD_COMMIT_CONFIG, NULL, 0), REMAPPR_CTRL_ERR_PROTECTED);
	zassert_equal(remappr_config_store_active_version(&store), 1U);
}

ZTEST(control_preserve, test_bad_entries_refused)
{
	struct layout l, n;
	struct bb b;
	uint8_t flags;
	uint32_t ver, crc;

	active_orig(&l);
	revision(&flags, &ver, &crc);
	build_edit(&b, 2, &n, REMAPPR_MACRO_FLAG_PRIVATE);
	add(REMAPPR_SECRET_MACRO, 1, n.priv, 12, REMAPPR_CTRL_ERR_STATE); /* no session */
	begin(ver, crc, REMAPPR_CTRL_OK);
	add(REMAPPR_SECRET_MACRO, 0, n.priv, 8, REMAPPR_CTRL_ERR_INVALID);  /* public */
	add(REMAPPR_SECRET_MACRO, 1, n.priv, 8, REMAPPR_CTRL_ERR_INVALID);  /* length */
	add(REMAPPR_SECRET_MACRO, 1, 4, 12, REMAPPR_CTRL_ERR_ARG);          /* header */
	add(REMAPPR_SECRET_KEY, 0, n.key, 16, REMAPPR_CTRL_OK);
	add(REMAPPR_SECRET_MACRO, 1, n.priv, 12, REMAPPR_CTRL_ERR_ARG);     /* order */
	zassert_equal(chunks(&b), REMAPPR_CTRL_OK);
	add(REMAPPR_SECRET_MACRO, 1, n.priv, 12, REMAPPR_CTRL_ERR_STATE);   /* late */
}

ZTEST(control_preserve, test_interrupted_guarded_write_keeps_active)
{
	struct layout l, n;
	struct bb b;
	uint8_t flags;
	uint32_t ver, crc;

	active_orig(&l);
	revision(&flags, &ver, &crc);
	build_edit(&b, 2, &n, REMAPPR_MACRO_FLAG_PRIVATE);
	begin(ver, crc, REMAPPR_CTRL_OK);
	add(REMAPPR_SECRET_MACRO, 1, n.priv, 12, REMAPPR_CTRL_OK);
	add(REMAPPR_SECRET_KEY, 0, n.key, 16, REMAPPR_CTRL_OK);
	zassert_equal(chunks(&b), REMAPPR_CTRL_OK);

	/* Power lost before COMMIT: the staged blob has no commit marker. */
	init_ctrl();
	zassert_equal(remappr_config_store_active_version(&store), 1U);
}

#endif /* CONFIG_REMAPPR_CONTROL_PRESERVE */

ZTEST_SUITE(control_preserve, NULL, NULL, NULL, NULL, NULL);
