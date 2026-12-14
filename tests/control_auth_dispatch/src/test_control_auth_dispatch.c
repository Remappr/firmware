/*
 * Control-plane auth GLUE suite (§19, Phase I): the auth session wired into the
 * control dispatch core. Proves the seam end-to-end on native_sim —
 *
 *   - reads + the handshake stay open in the clear;
 *   - mutating verbs are rejected on the plaintext path (ERR_AUTH) even AFTER a
 *     session is established (a plaintext frame proves no possession);
 *   - a sealed, possession-proven envelope routes the full config-push pipeline
 *     (begin -> chunk -> validate -> commit -> activate);
 *   - tamper and replay on the sealed path are rejected;
 *   - with no auth wired the core is byte-for-byte the legacy behavior
 *     (mutating verbs open, handshake verbs report ERR_CMD).
 *
 * The test plays the HOST (static identity key, initiator), driving the device
 * through the dispatch entry points exactly as a transport would.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#include <remappr/control.h>
#include <remappr/control_auth.h>
#include <remappr/crypto_core.h>
#include <remappr/config_blob.h>
#include <remappr/behavior.h>
#include "blob_builder.h" /* from tests/config_blob/src (see CMakeLists) */
#include <zephyr/ztest.h>
#include <string.h>

#define U_A 0x04
#define U_Z 0x1d
#define SLOT_SZ 4096
#define PK 32U
#define TAG 16U
#define NONCE 13U

/* ---- RAM-backed config store (mirrors tests/control) ---- */
static uint8_t ram[REMAPPR_CONFIG_SLOTS][SLOT_SZ];
static uint8_t scratch[SLOT_SZ];
static struct remappr_config_store store;

static int r_read(void *c, uint8_t s, uint32_t o, void *d, size_t n)
{ ARG_UNUSED(c); memcpy(d, &ram[s][o], n); return 0; }
static int r_erase(void *c, uint8_t s)
{ ARG_UNUSED(c); memset(ram[s], 0xFF, SLOT_SZ); return 0; }
static int r_write(void *c, uint8_t s, uint32_t o, const void *d, size_t n)
{ ARG_UNUSED(c); memcpy(&ram[s][o], d, n); return 0; }

static const struct remappr_flash_backend be = {
	.slot_size = SLOT_SZ, .read = r_read, .erase = r_erase, .write = r_write,
};

/* ---- engine + activation ---- */
static struct remappr_behavior dec_behaviors[8];
static struct remappr_behavior dec_cells[16];
static struct remappr_combo dec_combos[4];
static uint16_t dec_combo_pos[16];
static const struct remappr_config_pools pools = {
	.behaviors = dec_behaviors, .behaviors_cap = 8,
	.cells = dec_cells, .cells_cap = 16,
	.combos = dec_combos, .combos_cap = 4,
	.combo_positions = dec_combo_pos, .combo_positions_cap = 16,
};
static struct remappr_keymap active_km;
static struct remappr_pos_state eng_pos[REMAPPR_BEHAVIOR_POSITIONS_MAX];
static struct remappr_engine eng;
static uint8_t last_report[REMAPPR_KBD_NKRO_LEN];
static int activate_calls;

static void report_cb(void *u, const struct remappr_kbd_state *st)
{ ARG_UNUSED(u); remappr_kbd_build_nkro(st, last_report); }

static int activate(void *user, const uint8_t *blob, size_t len)
{
	ARG_UNUSED(user);
	if (remappr_config_decode_keymap(blob, len, &pools, &active_km) !=
	    REMAPPR_CONFIG_OK) {
		return -1;
	}
	remappr_engine_set_keymap(&eng, &active_km);
	activate_calls++;
	return 0;
}

static bool key_down(uint8_t usage)
{ return (last_report[1 + (usage >> 3)] & (1U << (usage & 0x7))) != 0; }

static struct remappr_control ctrl;
static struct remappr_control_auth dev;

static void setup_all(void)
{
	memset(ram[0], 0xFF, SLOT_SZ);
	memset(ram[1], 0xFF, SLOT_SZ);
	memset(last_report, 0, sizeof(last_report));
	activate_calls = 0;
	(void)remappr_config_store_init(&store, &be, scratch, SLOT_SZ);

	struct remappr_device_info info = {
		.schema_version = 2, .fw_major = 0, .fw_minor = 1,
		.fw_patch = 0, .hw_rev = 1,
	};
	remappr_control_init(&ctrl, &info, &store, activate, NULL);

	static struct remappr_behavior boot_cell;
	static struct remappr_keymap boot_km;

	boot_cell = (struct remappr_behavior){.type = REMAPPR_BH_KEY, .tap = U_Z};
	boot_km = (struct remappr_keymap){
		.cells = &boot_cell, .num_layers = 1, .num_positions = 1,
		.default_tapping_term_ms = 200,
	};
	remappr_engine_set_positions(&eng, eng_pos, REMAPPR_BEHAVIOR_POSITIONS_MAX);
	remappr_engine_init(&eng, &boot_km, report_cb, NULL);

	remappr_control_auth_reset(&dev);
}

/* Build a blob: 1 layer, 1 position -> KEY A, config_version = ver. */
static void build_blob(struct bb *b, uint32_t ver)
{
	static const uint16_t binds[1] = {0};

	bb_init(b);
	bb_layer(b, 1, 1, 200, 0);
	bb_behaviors_begin(b, 1);
	bb_behavior(b, REMAPPR_BH_KEY, 0, 0, U_A, 0, 0, 0, 0);
	bb_behaviors_end(b);
	bb_bindings(b, binds, 1);
	bb_finalize(b, 2, 1, ver);
}

static uint16_t rd16(const uint8_t *p)
{ return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t rd32(const uint8_t *p)
{ return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
	 ((uint32_t)p[3] << 24); }

/* Plaintext dispatch through the auth-aware entry (what a transport uses): the
 * gate applies here, while remappr_control_dispatch() stays the raw router. */
static size_t req(uint8_t cmd, const uint8_t *arg, uint16_t arg_len,
		  uint8_t *resp, size_t cap)
{
	uint8_t buf[512];

	buf[0] = cmd;
	buf[1] = 0x42; /* seq */
	buf[2] = (uint8_t)(arg_len & 0xFF);
	buf[3] = (uint8_t)(arg_len >> 8);
	if (arg_len) {
		memcpy(&buf[4], arg, arg_len);
	}
	return remappr_control_dispatch_gated(&ctrl, buf, 4U + arg_len, resp, cap);
}

/* ---- host side (mirrors tests/control_auth) ---- */
struct host {
	psa_key_id_t id;
	uint8_t pub[PK];
	psa_key_id_t session;
	uint32_t tx;
};
static struct host h;
static uint8_t g_dev_pub[PK]; /* this session's device pubkey, from BEGIN */

#define HOST_INFO_SESSION "remappr-ctrl-auth session v1"

static void host_make(struct host *host)
{
	memset(host, 0, sizeof(*host));
	zassert_equal(remappr_crypto_init(), REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_gen_x25519(&host->id), REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_export_x25519_public(host->id, host->pub),
		      REMAPPR_CRYPTO_OK);
}

/* Derive the session key from an arbitrary private key @p id over the device's
 * transcript (dev_pub || host->pub). With id == host->id this matches what the
 * device derived; with an imposter id it does NOT (possession test). */
static void host_derive_with(struct host *host, psa_key_id_t id,
			     const uint8_t dev_pub[PK])
{
	uint8_t salt[2 * PK];
	uint8_t raw[16];

	memcpy(&salt[0], dev_pub, PK);
	memcpy(&salt[PK], host->pub, PK);
	zassert_equal(remappr_crypto_ecdh_hkdf(id, dev_pub, salt, sizeof(salt),
					       HOST_INFO_SESSION, raw,
					       sizeof(raw)),
		      REMAPPR_CRYPTO_OK);
	zassert_equal(remappr_crypto_import_aes128_ccm(raw, TAG, &host->session),
		      REMAPPR_CRYPTO_OK);
	remappr_crypto_zeroize(raw, sizeof(raw));
	host->tx = 0;
}

static void host_derive(struct host *host, const uint8_t dev_pub[PK])
{
	host_derive_with(host, host->id, dev_pub);
}

static void make_nonce(uint8_t n[NONCE], uint8_t dir, uint32_t ctr)
{
	memset(n, 0, NONCE);
	n[0] = dir;
	n[1] = (uint8_t)(ctr & 0xFF);
	n[2] = (uint8_t)((ctr >> 8) & 0xFF);
	n[3] = (uint8_t)((ctr >> 16) & 0xFF);
	n[4] = (uint8_t)((ctr >> 24) & 0xFF);
}

/* Host seals an inner control frame -> envelope (counter | ct | tag). */
static size_t host_seal(struct host *host, const uint8_t *plain, size_t len,
			uint8_t *env, size_t cap)
{
	uint8_t nonce[NONCE];
	size_t n = 0;

	zassert_true(cap >= len + 4 + TAG);
	env[0] = (uint8_t)(host->tx & 0xFF);
	env[1] = (uint8_t)((host->tx >> 8) & 0xFF);
	env[2] = (uint8_t)((host->tx >> 16) & 0xFF);
	env[3] = (uint8_t)((host->tx >> 24) & 0xFF);
	make_nonce(nonce, 0U, host->tx);
	zassert_equal(remappr_crypto_aead_ccm_seal(host->session, TAG, nonce,
						   NONCE, env, 4, plain, len,
						   &env[4], cap - 4, &n),
		      REMAPPR_CRYPTO_OK);
	host->tx++;
	return 4 + n;
}

/* Host opens a device->host sealed response (dir=1), returning plaintext len. */
static size_t host_open_resp(const uint8_t *renv, size_t rlen, uint8_t *out,
			     size_t cap)
{
	uint8_t nonce[NONCE];
	uint32_t ctr = rd32(renv);
	size_t n = 0;

	make_nonce(nonce, 1U, ctr);
	zassert_equal(remappr_crypto_aead_ccm_open(h.session, TAG, nonce, NONCE,
						   renv, 4, &renv[4], rlen - 4,
						   out, cap, &n),
		      REMAPPR_CRYPTO_OK);
	return n;
}

static void teardown_host(struct host *host)
{
	remappr_crypto_destroy_key(host->id);
	remappr_crypto_destroy_key(host->session);
	host->id = PSA_KEY_ID_NULL;
	host->session = PSA_KEY_ID_NULL;
}

/* Wire the auth seam and drive the plaintext handshake to ESTABLISHED. */
static void do_handshake(void)
{
	uint8_t resp[64];

	remappr_control_set_auth(&ctrl, &dev);
	host_make(&h);

	size_t n = req(REMAPPR_CMD_CONTROL_AUTH_BEGIN, NULL, 0, resp,
		       sizeof(resp));

	zassert_true(n >= REMAPPR_CONTROL_RESP_HDR_LEN + PK, "begin reply len");
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "begin status");
	zassert_equal(rd16(&resp[4]), PK, "begin returns 32-byte pubkey");

	memcpy(g_dev_pub, &resp[REMAPPR_CONTROL_RESP_HDR_LEN], PK);
	host_derive(&h, g_dev_pub);

	req(REMAPPR_CMD_CONTROL_AUTH_FINISH, h.pub, PK, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "finish status");
	zassert_true(remappr_control_auth_established(&dev), "established");
}

/* Build a PLAINTEXT universal frame [0xE2][UCH][inner] and dispatch it — the
 * framing the dongle relays (§6 handshake-over-relay). target_node = 0 (the node
 * normalizes a relayed target to 0 before dispatch). Returns the reply length;
 * the inner status byte is at resp[1 + REMAPPR_UCH_LEN + 2]. */
static size_t uni_plain_dispatch(uint8_t request_id, uint8_t cmd,
				 const uint8_t *arg, uint16_t arg_len,
				 uint8_t *resp, size_t cap)
{
	uint8_t frame[256];

	frame[0] = REMAPPR_CONTROL_UNIVERSAL_TAG;
	frame[1] = REMAPPR_UCH_VERSION;
	frame[2] = REMAPPR_NS_COMMON;
	frame[3] = 0;                /* flags */
	frame[4] = request_id;
	frame[5] = 0; frame[6] = 0;  /* target_node = 0 */
	frame[7] = 0; frame[8] = 0;  /* reserved */
	frame[1 + REMAPPR_UCH_LEN + 0] = cmd;
	frame[1 + REMAPPR_UCH_LEN + 1] = 0x42; /* inner seq */
	frame[1 + REMAPPR_UCH_LEN + 2] = (uint8_t)(arg_len & 0xFF);
	frame[1 + REMAPPR_UCH_LEN + 3] = (uint8_t)(arg_len >> 8);
	if (arg_len) {
		memcpy(&frame[1 + REMAPPR_UCH_LEN + 4], arg, arg_len);
	}
	return remappr_control_dispatch_universal(
		&ctrl, frame, 1U + REMAPPR_UCH_LEN + 4U + arg_len, resp, cap);
}

/* Drive the §19 handshake to ESTABLISHED entirely over the PLAINTEXT universal
 * (0xE2) path — handshake-over-relay (§6). Mirrors do_handshake() but each
 * BEGIN/FINISH is UCH-wrapped, as a dongle delivers it to the node. */
static void do_handshake_universal(void)
{
	uint8_t resp[64];
	const size_t hdr = 1U + REMAPPR_UCH_LEN + REMAPPR_CONTROL_RESP_HDR_LEN;

	remappr_control_set_auth(&ctrl, &dev);
	host_make(&h);

	size_t n = uni_plain_dispatch(0x10, REMAPPR_CMD_CONTROL_AUTH_BEGIN, NULL, 0,
				      resp, sizeof(resp));

	zassert_true(n >= hdr + PK, "universal begin reply len");
	zassert_equal(resp[0], REMAPPR_CONTROL_UNIVERSAL_TAG, "begin 0xE2 reply tag");
	zassert_true(resp[3] & REMAPPR_UCH_FLAG_RESP, "begin RESP flag");
	zassert_equal(resp[4], 0x10, "begin request_id echoed");
	zassert_equal(resp[1 + REMAPPR_UCH_LEN + 2], REMAPPR_CTRL_OK, "begin status");
	zassert_equal(rd16(&resp[1 + REMAPPR_UCH_LEN + 4]), PK, "begin pubkey len");

	memcpy(g_dev_pub, &resp[hdr], PK);
	host_derive(&h, g_dev_pub);

	(void)uni_plain_dispatch(0x11, REMAPPR_CMD_CONTROL_AUTH_FINISH, h.pub, PK,
				 resp, sizeof(resp));
	zassert_equal(resp[1 + REMAPPR_UCH_LEN + 2], REMAPPR_CTRL_OK, "finish status");
	zassert_true(remappr_control_auth_established(&dev),
		     "session established over the 0xE2 path");
}

/* Seal an inner verb, dispatch it, open the reply, return the inner status. */
static uint8_t sealed_status(uint8_t cmd, const uint8_t *arg, uint16_t arg_len)
{
	uint8_t inner[256];
	uint8_t env[256];
	uint8_t resp[256];
	uint8_t got[256];

	inner[0] = cmd;
	inner[1] = 0x42;
	inner[2] = (uint8_t)(arg_len & 0xFF);
	inner[3] = (uint8_t)(arg_len >> 8);
	if (arg_len) {
		memcpy(&inner[4], arg, arg_len);
	}

	size_t env_len = host_seal(&h, inner, 4U + arg_len, env, sizeof(env));
	size_t rlen = remappr_control_dispatch_sealed(&ctrl, env, env_len, resp,
						      sizeof(resp));

	zassert_true(rlen > 0, "sealed reply produced");

	size_t ilen = host_open_resp(resp, rlen, got, sizeof(got));

	zassert_true(ilen >= REMAPPR_CONTROL_RESP_HDR_LEN, "inner resp header");
	return got[2];
}

/* ---- FINISH bond-policy hooks (slice 4 core seam) -------------------- */
static uint8_t hook_bond[PK];
static enum remappr_control_bond_verdict hook_verdict;
static bool hook_on_bound_called;
static uint8_t hook_peer[PK];

static uint8_t hook_presented[PK];

static enum remappr_control_bond_verdict fake_bond_policy(void *ctx,
							  const uint8_t presented[32],
							  uint8_t out[32])
{
	ARG_UNUSED(ctx);
	memcpy(hook_presented, presented, PK);
	if (hook_verdict == REMAPPR_CONTROL_BOND_ENFORCE) {
		memcpy(out, hook_bond, PK);
	}
	return hook_verdict;
}

static void fake_on_bound(void *ctx, const uint8_t peer[32])
{
	ARG_UNUSED(ctx);
	hook_on_bound_called = true;
	memcpy(hook_peer, peer, PK);
}

static const struct remappr_control_auth_hooks fake_hooks = {
	.bond_policy = fake_bond_policy,
	.on_bound = fake_on_bound,
	.ctx = NULL,
};

/* ---- capabilities ---------------------------------------------------- */

ZTEST(control_auth_dispatch, test_capability_bit_reflects_wiring)
{
	uint8_t resp[64];

	setup_all();

	/* Unwired: no AUTH cap bit. */
	req(REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK);
	zassert_false(rd32(&resp[REMAPPR_CONTROL_RESP_HDR_LEN]) &
		      REMAPPR_CTRL_VERB_CAP_AUTH, "no AUTH cap when unwired");

	/* Wired: AUTH cap bit set. */
	remappr_control_set_auth(&ctrl, &dev);
	req(REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp, sizeof(resp));
	zassert_true(rd32(&resp[REMAPPR_CONTROL_RESP_HDR_LEN]) &
		     REMAPPR_CTRL_VERB_CAP_AUTH, "AUTH cap when wired");
}

/* ---- reads stay open ------------------------------------------------- */

ZTEST(control_auth_dispatch, test_reads_open_without_session)
{
	uint8_t resp[64];

	setup_all();
	remappr_control_set_auth(&ctrl, &dev); /* wired, no handshake */

	req(REMAPPR_CMD_GET_DEVICE_INFO, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "device info open");
	req(REMAPPR_CMD_GET_SCHEMA_VERSION, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "schema open");
	req(REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "caps open");

	/* A read with no active config fails its own way (ERR_STATE), never the
	 * auth gate. */
	uint8_t rd_arg[6] = {0};

	req(REMAPPR_CMD_READ_CONFIG_CHUNK, rd_arg, sizeof(rd_arg), resp,
	    sizeof(resp));
	zassert_not_equal(resp[2], REMAPPR_CTRL_ERR_AUTH, "read never gated");
}

/* ---- plaintext mutating verbs are gated ------------------------------ */

ZTEST(control_auth_dispatch, test_mutating_gated_on_plaintext)
{
	uint8_t resp[64];

	setup_all();
	remappr_control_set_auth(&ctrl, &dev); /* wired, no session */

	req(REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_AUTH, "write begin gated");
	req(REMAPPR_CMD_COMMIT_CONFIG, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_AUTH, "commit gated");

	uint8_t rgb[5] = {1, 2, 3, 4, 5};

	req(REMAPPR_CMD_SET_RGB, rgb, sizeof(rgb), resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_AUTH, "set rgb gated");
	req(REMAPPR_CMD_SET_BASE_LAYER, (uint8_t[]){0}, 1, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_AUTH, "set base layer gated");
	req(REMAPPR_CMD_SELECT_PROFILE, (uint8_t[]){0}, 1, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_AUTH, "select profile gated");
}

/* The KEY property: a session existing is NOT enough — a plaintext mutating
 * verb is still rejected after the handshake, because it proves no possession
 * of the bonded private key. Only the sealed path carries mutating verbs. */
ZTEST(control_auth_dispatch, test_mutating_gated_even_when_established)
{
	uint8_t resp[64];

	setup_all();
	do_handshake();

	req(REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_AUTH,
		      "plaintext mutating gated despite established session");

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* ---- sealed mutating pipeline ---------------------------------------- */

ZTEST(control_auth_dispatch, test_sealed_pipeline_activates)
{
	struct bb b;

	setup_all();
	do_handshake();

	build_blob(&b, 1);
	zassert_equal(sealed_status(REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0),
		      REMAPPR_CTRL_OK, "sealed begin");
	zassert_equal(sealed_status(REMAPPR_CMD_WRITE_CONFIG_CHUNK, b.buf,
				    (uint16_t)b.len),
		      REMAPPR_CTRL_OK, "sealed chunk");
	zassert_equal(sealed_status(REMAPPR_CMD_VALIDATE_CONFIG, NULL, 0),
		      REMAPPR_CTRL_OK, "sealed validate");
	zassert_equal(sealed_status(REMAPPR_CMD_COMMIT_CONFIG, NULL, 0),
		      REMAPPR_CTRL_OK, "sealed commit");

	zassert_equal(activate_calls, 1, "config activated through sealed path");

	/* The new keymap is live: position 0 now emits A, not the boot Z. */
	remappr_engine_key(&eng, 0, true, 0);
	zassert_true(key_down(U_A), "remapped key A active");

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* ---- UNPAIR_RADIO is owner-sealed (P1 node re-pair) ------------------- */

static int unpair_calls;
static int unpair_ret;

static int fake_unpair(void *u)
{
	ARG_UNUSED(u);
	unpair_calls++;
	return unpair_ret;
}

/* The security property: forgetting the dongle bond is mutating, so a plaintext
 * UNPAIR_RADIO is refused (ERR_AUTH) and never reaches the hook even with a live
 * session — only a sealed envelope (possession-proven) carries it. */
ZTEST(control_auth_dispatch, test_unpair_owner_sealed_only)
{
	uint8_t resp[64];

	setup_all();
	unpair_calls = 0;
	unpair_ret = 0;
	remappr_control_set_unpair(&ctrl, fake_unpair, NULL);
	do_handshake();

	/* Plaintext, even after the handshake established a session: gated. */
	req(REMAPPR_CMD_UNPAIR_RADIO, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_AUTH, "plaintext unpair gated");
	zassert_equal(unpair_calls, 0, "hook never reached in plaintext");

	/* Sealed: possession proven -> the hook fires and replies OK. */
	zassert_equal(sealed_status(REMAPPR_CMD_UNPAIR_RADIO, NULL, 0),
		      REMAPPR_CTRL_OK, "sealed unpair ok");
	zassert_equal(unpair_calls, 1, "hook fired once via the sealed path");

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* The PAIRING capability bit reflects the wired hook. */
ZTEST(control_auth_dispatch, test_unpair_capability_bit)
{
	uint8_t resp[64];

	setup_all();
	remappr_control_set_auth(&ctrl, &dev);

	req(REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp, sizeof(resp));
	zassert_false(rd32(&resp[REMAPPR_CONTROL_RESP_HDR_LEN]) &
		      REMAPPR_CTRL_VERB_CAP_PAIRING, "no PAIRING cap when unwired");

	remappr_control_set_unpair(&ctrl, fake_unpair, NULL);
	req(REMAPPR_CMD_GET_CAPABILITIES, NULL, 0, resp, sizeof(resp));
	zassert_true(rd32(&resp[REMAPPR_CONTROL_RESP_HDR_LEN]) &
		     REMAPPR_CTRL_VERB_CAP_PAIRING, "PAIRING cap when wired");
}

/* ---- tamper + replay on the sealed path ------------------------------ */

ZTEST(control_auth_dispatch, test_sealed_tamper_rejected)
{
	uint8_t inner[4] = {REMAPPR_CMD_WRITE_CONFIG_BEGIN, 0x42, 0, 0};
	uint8_t env[64];
	uint8_t resp[64];

	setup_all();
	do_handshake();

	size_t env_len = host_seal(&h, inner, sizeof(inner), env, sizeof(env));

	env[6] ^= 0x80; /* flip a ciphertext byte (past the 4-byte counter) */

	size_t rlen = remappr_control_dispatch_sealed(&ctrl, env, env_len, resp,
						      sizeof(resp));

	zassert_equal(rlen, (size_t)REMAPPR_CONTROL_RESP_HDR_LEN,
		      "short plaintext error frame");
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_AUTH, "tamper -> ERR_AUTH");

	/* The config store never advanced. */
	zassert_false(remappr_config_store_has_active(&store), "no commit");

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

ZTEST(control_auth_dispatch, test_sealed_replay_rejected)
{
	uint8_t inner[4] = {REMAPPR_CMD_WRITE_CONFIG_BEGIN, 0x42, 0, 0};
	uint8_t env[64];
	uint8_t resp[64];
	uint8_t got[64];

	setup_all();
	do_handshake();

	/* First frame (counter 0) is accepted. */
	size_t env_len = host_seal(&h, inner, sizeof(inner), env, sizeof(env));
	size_t r1 = remappr_control_dispatch_sealed(&ctrl, env, env_len, resp,
						    sizeof(resp));

	zassert_true(r1 > 0, "first sealed frame accepted");
	(void)host_open_resp(resp, r1, got, sizeof(got));
	zassert_equal(got[2], REMAPPR_CTRL_OK, "first frame status OK");

	/* Replaying the very same envelope (counter 0 again) is rejected. */
	size_t r2 = remappr_control_dispatch_sealed(&ctrl, env, env_len, resp,
						    sizeof(resp));

	zassert_equal(r2, (size_t)REMAPPR_CONTROL_RESP_HDR_LEN, "error frame");
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_AUTH, "replay -> ERR_AUTH");

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* The possession property at the dispatch layer: an attacker who completes the
 * handshake knowing only the (public) bonded key, but seals with a DIFFERENT
 * private key, is rejected — the device's session key was derived from the real
 * host's private half, so the imposter's MIC fails to open. */
ZTEST(control_auth_dispatch, test_sealed_wrong_private_key_rejected)
{
	uint8_t inner[4] = {REMAPPR_CMD_WRITE_CONFIG_BEGIN, 0x42, 0, 0};
	uint8_t env[64];
	uint8_t resp[64];
	psa_key_id_t imposter = PSA_KEY_ID_NULL;

	setup_all();
	do_handshake(); /* dev established, bound to h.pub; h.session is correct */

	/* Re-derive the host session from an imposter private key (the salt still
	 * uses the real h.pub, as the device did — only the ECDH secret differs). */
	zassert_equal(remappr_crypto_gen_x25519(&imposter), REMAPPR_CRYPTO_OK);
	host_derive_with(&h, imposter, g_dev_pub);

	size_t env_len = host_seal(&h, inner, sizeof(inner), env, sizeof(env));
	size_t rlen = remappr_control_dispatch_sealed(&ctrl, env, env_len, resp,
						      sizeof(resp));

	zassert_equal(rlen, (size_t)REMAPPR_CONTROL_RESP_HDR_LEN, "error frame");
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_AUTH, "no possession -> ERR_AUTH");
	zassert_false(remappr_config_store_has_active(&store), "no mutation");

	remappr_crypto_destroy_key(imposter);
	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* A sealed reply too large to seal into the transport frame must come back as a
 * sealed ERR_ARG, not a silent zero-length drop, so the host learns to retry
 * with a smaller request instead of hanging (§19 review finding). Drive it with
 * a sealed READ_CONFIG_CHUNK whose reply cannot fit a deliberately tight reply
 * cap (the minimum that still holds an error frame). */
ZTEST(control_auth_dispatch, test_sealed_oversized_reply_errors_not_silent)
{
	struct bb b;
	uint8_t inner[10];
	uint8_t env[64];
	uint8_t resp[64];
	uint8_t got[64];

	setup_all();
	do_handshake();

	/* Commit a config so READ_CONFIG_CHUNK has active bytes to return. */
	build_blob(&b, 1);
	zassert_equal(sealed_status(REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0),
		      REMAPPR_CTRL_OK);
	zassert_equal(sealed_status(REMAPPR_CMD_WRITE_CONFIG_CHUNK, b.buf,
				    (uint16_t)b.len), REMAPPR_CTRL_OK);
	zassert_equal(sealed_status(REMAPPR_CMD_VALIDATE_CONFIG, NULL, 0),
		      REMAPPR_CTRL_OK);
	zassert_equal(sealed_status(REMAPPR_CMD_COMMIT_CONFIG, NULL, 0),
		      REMAPPR_CTRL_OK);

	/* Sealed READ_CONFIG_CHUNK: off = 0, want = 64. */
	inner[0] = REMAPPR_CMD_READ_CONFIG_CHUNK;
	inner[1] = 0x42;
	inner[2] = 6; inner[3] = 0;                       /* arg_len = 6 */
	inner[4] = 0; inner[5] = 0; inner[6] = 0; inner[7] = 0; /* off = 0 */
	inner[8] = 64; inner[9] = 0;                      /* want = 64 */

	size_t env_len = host_seal(&h, inner, sizeof(inner), env, sizeof(env));
	/* Tightest reply cap that can still hold a sealed error frame: any non-empty
	 * read reply needs more, so the seal fails and the error path is exercised. */
	size_t cap = REMAPPR_CTRL_AUTH_ENVELOPE_OVERHEAD + REMAPPR_CONTROL_RESP_HDR_LEN;
	size_t rlen = remappr_control_dispatch_sealed(&ctrl, env, env_len, resp, cap);

	zassert_equal(rlen, cap, "oversized sealed reply -> a sealed error, not silence");

	size_t ilen = host_open_resp(resp, rlen, got, sizeof(got));

	zassert_equal(ilen, (size_t)REMAPPR_CONTROL_RESP_HDR_LEN, "error frame opens");
	zassert_equal(got[0], REMAPPR_CMD_READ_CONFIG_CHUNK, "echoes the inner cmd");
	zassert_equal(got[2], REMAPPR_CTRL_ERR_ARG, "oversized read -> sealed ERR_ARG");

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* ---- handshake arg validation ---------------------------------------- */

ZTEST(control_auth_dispatch, test_finish_rejects_bad_pubkey_len)
{
	uint8_t resp[64];
	uint8_t shortpub[PK - 1] = {0};

	setup_all();
	remappr_control_set_auth(&ctrl, &dev);

	req(REMAPPR_CMD_CONTROL_AUTH_BEGIN, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "begin");

	req(REMAPPR_CMD_CONTROL_AUTH_FINISH, shortpub, sizeof(shortpub), resp,
	    sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_ARG, "short pubkey -> ERR_ARG");
	zassert_false(remappr_control_auth_established(&dev), "not established");

	remappr_control_auth_reset(&dev);
}

/* ---- off-path: nothing wired ----------------------------------------- */

ZTEST(control_auth_dispatch, test_unwired_is_legacy_behavior)
{
	uint8_t resp[64];
	uint8_t env[32] = {0};

	setup_all(); /* no remappr_control_set_auth -> c->auth == NULL */

	/* Mutating verbs are NOT gated when auth is unwired (legacy behavior). */
	req(REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "write begin open when unwired");

	/* Handshake verbs report ERR_CMD like any unwired optional verb. */
	req(REMAPPR_CMD_CONTROL_AUTH_BEGIN, NULL, 0, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_CMD, "begin unwired -> ERR_CMD");

	/* The sealed entry refuses outright (no session machinery). */
	zassert_equal(remappr_control_dispatch_sealed(&ctrl, env, sizeof(env),
						      resp, sizeof(resp)),
		      0, "sealed dispatch no-op when unwired");
}

/* ---- FINISH bond gate via injected hooks (slice 4) ------------------- */

/* A bonded device pins the session to the trusted identity: a FINISH carrying
 * the wrong host key is rejected before any ECDH, and a matching one is not a
 * (re)bind so on_bound never fires. */
ZTEST(control_auth_dispatch, test_finish_hook_enforces_bond)
{
	uint8_t resp[64];
	uint8_t wrong[PK];

	setup_all();
	remappr_control_set_auth(&ctrl, &dev);
	host_make(&h);

	memcpy(hook_bond, h.pub, PK);
	hook_verdict = REMAPPR_CONTROL_BOND_ENFORCE;
	hook_on_bound_called = false;
	remappr_control_set_auth_hooks(&ctrl, &fake_hooks);

	/* Matching bonded key -> established, and NOT counted as a TOFU bind. */
	req(REMAPPR_CMD_CONTROL_AUTH_BEGIN, NULL, 0, resp, sizeof(resp));
	req(REMAPPR_CMD_CONTROL_AUTH_FINISH, h.pub, PK, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "matching bonded key -> OK");
	zassert_true(remappr_control_auth_established(&dev), "established");
	zassert_false(hook_on_bound_called, "enforced finish is not a TOFU bind");

	/* Wrong key against the enforced bond -> ERR_AUTH (bond check before ECDH). */
	remappr_control_auth_reset(&dev);
	memcpy(wrong, h.pub, PK);
	wrong[0] ^= 0xFF;
	req(REMAPPR_CMD_CONTROL_AUTH_BEGIN, NULL, 0, resp, sizeof(resp));
	req(REMAPPR_CMD_CONTROL_AUTH_FINISH, wrong, PK, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_AUTH, "wrong key vs bond -> ERR_AUTH");
	zassert_false(remappr_control_auth_established(&dev), "not established");

	remappr_control_set_auth_hooks(&ctrl, NULL);
	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* A TOFU verdict (no bond yet, or a presence-authorized rebind) establishes
 * against any key and hands the captured peer to on_bound to persist. */
ZTEST(control_auth_dispatch, test_finish_hook_tofu_calls_on_bound)
{
	uint8_t resp[64];

	setup_all();
	remappr_control_set_auth(&ctrl, &dev);
	host_make(&h);

	hook_verdict = REMAPPR_CONTROL_BOND_TOFU;
	hook_on_bound_called = false;
	remappr_control_set_auth_hooks(&ctrl, &fake_hooks);

	req(REMAPPR_CMD_CONTROL_AUTH_BEGIN, NULL, 0, resp, sizeof(resp));
	req(REMAPPR_CMD_CONTROL_AUTH_FINISH, h.pub, PK, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "tofu finish OK");
	zassert_true(remappr_control_auth_established(&dev), "established");
	zassert_true(hook_on_bound_called, "on_bound fired for a TOFU bind");
	zassert_mem_equal(hook_peer, h.pub, PK, "on_bound got the captured peer key");

	remappr_control_set_auth_hooks(&ctrl, NULL);
	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* A DENY verdict (e.g. the bond store can't be read) fails the gate CLOSED: the
 * handshake is refused outright rather than downgraded to accept-any-host. */
ZTEST(control_auth_dispatch, test_finish_hook_deny_fails_closed)
{
	uint8_t resp[64];

	setup_all();
	remappr_control_set_auth(&ctrl, &dev);
	host_make(&h);

	hook_verdict = REMAPPR_CONTROL_BOND_DENY;
	hook_on_bound_called = false;
	remappr_control_set_auth_hooks(&ctrl, &fake_hooks);

	req(REMAPPR_CMD_CONTROL_AUTH_BEGIN, NULL, 0, resp, sizeof(resp));
	req(REMAPPR_CMD_CONTROL_AUTH_FINISH, h.pub, PK, resp, sizeof(resp));
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_AUTH, "deny -> ERR_AUTH");
	zassert_false(remappr_control_auth_established(&dev), "not established");
	zassert_false(hook_on_bound_called, "no bind on a denied handshake");

	remappr_control_set_auth_hooks(&ctrl, NULL);
	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* ---- cross-transport owner guard: pure predicates (§19) --------------
 *
 * keyboard_node shares ONE auth session across every control transport, and a
 * BEGIN resets it unconditionally. The dispatch glue tracks which transport owns
 * the live session by an opaque token (a distinct sentinel address per
 * transport) so a handshake on one transport cannot tear down a session another
 * established. These two predicates ARE that decision — split out of the app so
 * they are unit-tested here, not merely link-verified in firmware. */

static const char tok_usb; /* mirrors keyboard_node's CTRL_OWNER_USB sentinel */
static const char tok_ble; /* mirrors CTRL_OWNER_BLE */
#define T_USB (&tok_usb)
#define T_BLE (&tok_ble)

ZTEST(control_auth_dispatch, test_owner_guard_blocks_truth_table)
{
	/* Idle session (nothing owned): no handshake is ever blocked. */
	zassert_false(remappr_ctrl_owner_guard_blocks(NULL, T_USB, false, true),
		      "idle: USB BEGIN passes");
	zassert_false(remappr_ctrl_owner_guard_blocks(NULL, T_BLE, false, true),
		      "idle: BLE BEGIN passes");

	/* USB owns a live session: a foreign (BLE) handshake is blocked; the
	 * owner's own handshake is not. */
	zassert_true(remappr_ctrl_owner_guard_blocks(T_USB, T_BLE, true, true),
		     "USB-owned: foreign BLE handshake blocked");
	zassert_false(remappr_ctrl_owner_guard_blocks(T_USB, T_USB, true, true),
		      "USB-owned: owner's own handshake passes");

	/* A non-handshake frame is never blocked here — it cannot claim ownership,
	 * and a foreign sealed frame fails to open without the key regardless. */
	zassert_false(remappr_ctrl_owner_guard_blocks(T_USB, T_BLE, true, false),
		      "USB-owned: foreign non-handshake not blocked here");

	/* No active session: a foreign handshake is fine even if a stale owner
	 * token still lingers (after_dispatch clears it on the next frame). */
	zassert_false(remappr_ctrl_owner_guard_blocks(T_USB, T_BLE, false, true),
		      "inactive: foreign handshake passes");

	/* Total-function row: an active session with a NULL owner (unreachable in
	 * the real FSM — after_dispatch only claims to a non-NULL token — but the
	 * predicate must still pass it, never block on the owner==NULL short-circuit). */
	zassert_false(remappr_ctrl_owner_guard_blocks(NULL, T_USB, true, true),
		      "active+unowned: handshake passes (no owner to protect)");
}

ZTEST(control_auth_dispatch, test_owner_after_dispatch_transitions)
{
	/* A handshake that left the session active claims it for its transport. */
	zassert_equal_ptr(remappr_ctrl_owner_after_dispatch(NULL, T_USB, true, true),
			  T_USB, "active handshake claims for USB");
	zassert_equal_ptr(remappr_ctrl_owner_after_dispatch(T_USB, T_BLE, true, true),
			  T_BLE, "active handshake re-claims for BLE");

	/* An inactive session releases the owner regardless of frame kind. */
	zassert_equal_ptr(remappr_ctrl_owner_after_dispatch(T_USB, T_USB, false, true),
			  NULL, "inactive releases owner (handshake)");
	zassert_equal_ptr(remappr_ctrl_owner_after_dispatch(T_USB, T_BLE, false, false),
			  NULL, "inactive releases owner (non-handshake)");

	/* A non-handshake frame on a live session leaves the owner unchanged. */
	zassert_equal_ptr(remappr_ctrl_owner_after_dispatch(T_USB, T_BLE, true, false),
			  T_USB, "active non-handshake keeps owner");
}

/* ---- cross-transport owner guard: integration vs a REAL session ------
 *
 * Mirror the device runtime's control glue (subsys/remappr/device_runtime,
 * remappr_device_runtime_control_serve()/_poll()). The only
 * part NOT covered by the pure predicate tests above is the surrounding
 * transport plumbing (msgq poll, which send fn) — the DECISION points below call
 * the SAME extracted helpers the firmware uses, driving a REAL auth session
 * through real handshakes, so the guard is proven on the production code path
 * rather than against a replica that could silently drift from the runtime. */

static const void *g_owner; /* mirrors ctrl_session_owner in main.c */

/* One transport tick through the firmware glue: applies the owner guard, then
 * dispatches plaintext (handshake/read) against the real core, then resyncs the
 * owner. Writes the reply to @p resp / returns its length; sets *refused when
 * the guard blocked the frame pre-dispatch (no dispatch happened). */
static size_t glue_tick(uint8_t cmd, const uint8_t *arg, uint16_t arg_len,
			const void *token, uint8_t *resp, size_t cap,
			bool *refused)
{
	uint8_t buf[512];
	bool is_handshake = (cmd == REMAPPR_CMD_CONTROL_AUTH_BEGIN ||
			     cmd == REMAPPR_CMD_CONTROL_AUTH_FINISH);
	size_t rlen;

	*refused = false;
	if (remappr_ctrl_owner_guard_blocks(g_owner, token,
					    remappr_control_auth_active(&dev),
					    is_handshake)) {
		*refused = true;
		return 0;
	}

	buf[0] = cmd;
	buf[1] = 0x42;
	buf[2] = (uint8_t)(arg_len & 0xFF);
	buf[3] = (uint8_t)(arg_len >> 8);
	if (arg_len) {
		memcpy(&buf[4], arg, arg_len);
	}

	rlen = remappr_control_dispatch_gated(&ctrl, buf, 4U + arg_len, resp, cap);

	g_owner = remappr_ctrl_owner_after_dispatch(
		g_owner, token, remappr_control_auth_active(&dev), is_handshake);
	return rlen;
}

/* Drive a full plaintext handshake to ESTABLISHED on transport @p token via the
 * glue (so the owner state advances exactly as the firmware's would). Assumes
 * remappr_control_set_auth() + host_make() were already done by the test. */
static void glue_handshake(const void *token)
{
	uint8_t resp[64];
	bool refused;

	(void)glue_tick(REMAPPR_CMD_CONTROL_AUTH_BEGIN, NULL, 0, token, resp,
			sizeof(resp), &refused);
	zassert_false(refused, "BEGIN not refused on owning transport");
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "BEGIN ok");
	memcpy(g_dev_pub, &resp[REMAPPR_CONTROL_RESP_HDR_LEN], PK);
	host_derive(&h, g_dev_pub);

	(void)glue_tick(REMAPPR_CMD_CONTROL_AUTH_FINISH, h.pub, PK, token, resp,
			sizeof(resp), &refused);
	zassert_false(refused, "FINISH not refused on owning transport");
	zassert_equal(resp[2], REMAPPR_CTRL_OK, "FINISH ok");
	zassert_true(remappr_control_auth_established(&dev), "established");
}

/* Mirror control_poll()'s BLE-disconnect handling: a dropped BLE transport tears
 * down the shared session ONLY if BLE actually owned it. */
static void glue_ble_dropped(void)
{
	if (g_owner == T_BLE) {
		remappr_control_auth_reset(&dev);
		g_owner = NULL;
	}
}

/* USB owns the live session; a BLE BEGIN is refused and must NOT reset it; the
 * owner may re-handshake; once the session ends the owner releases and BLE may
 * then claim the freed session. */
ZTEST(control_auth_dispatch, test_owner_guard_cross_transport_session)
{
	uint8_t resp[64];
	bool refused;

	setup_all();
	remappr_control_set_auth(&ctrl, &dev);
	host_make(&h);
	g_owner = NULL;

	/* USB establishes and claims ownership. */
	glue_handshake(T_USB);
	zassert_equal_ptr(g_owner, T_USB, "USB owns the live session");

	/* A foreign BLE BEGIN is refused while USB owns — and does not tear the
	 * USB session down (the whole point of the guard). */
	(void)glue_tick(REMAPPR_CMD_CONTROL_AUTH_BEGIN, NULL, 0, T_BLE, resp,
			sizeof(resp), &refused);
	zassert_true(refused, "foreign BLE BEGIN refused");
	zassert_true(remappr_control_auth_established(&dev),
		     "USB session survives the foreign BEGIN");
	zassert_equal_ptr(g_owner, T_USB, "ownership unchanged by the refusal");

	/* The owner (USB) may still re-handshake its own session. */
	glue_handshake(T_USB);
	zassert_equal_ptr(g_owner, T_USB, "USB still owns after its own re-handshake");

	/* Session ends (host went away -> reset). The next frame on any transport
	 * observes the inactive session and releases the owner, exactly as the
	 * firmware's resync does. */
	remappr_control_auth_reset(&dev);
	(void)glue_tick(REMAPPR_CMD_GET_DEVICE_INFO, NULL, 0, T_USB, resp,
			sizeof(resp), &refused);
	zassert_false(refused, "a read is never refused");
	zassert_equal_ptr(g_owner, NULL, "idle session released the owner");

	/* BLE now claims the freed session. */
	glue_handshake(T_BLE);
	zassert_equal_ptr(g_owner, T_BLE, "BLE claims the released session");

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* A dropped BLE transport resets the shared session only when BLE OWNED it: a
 * USB-owned session survives a BLE disconnect (a co-connected BLE peer that
 * merely held the transport slot cannot tear USB down). */
ZTEST(control_auth_dispatch, test_ble_drop_only_resets_when_ble_owns)
{
	setup_all();
	remappr_control_set_auth(&ctrl, &dev);
	host_make(&h);
	g_owner = NULL;

	/* USB owns; a BLE disconnect must NOT reset the USB session. */
	glue_handshake(T_USB);
	glue_ble_dropped();
	zassert_true(remappr_control_auth_established(&dev),
		     "USB session survives a BLE disconnect");
	zassert_equal_ptr(g_owner, T_USB, "USB still owns");

	/* Hand the session to BLE; now a BLE disconnect tears it down. */
	remappr_control_auth_reset(&dev);
	g_owner = NULL;
	glue_handshake(T_BLE);
	glue_ble_dropped();
	zassert_false(remappr_control_auth_active(&dev),
		      "BLE-owned session reset on BLE disconnect");
	zassert_equal_ptr(g_owner, NULL, "ownership released on the BLE-owned reset");

	teardown_host(&h);
}

/* ---- sealed UNIVERSAL (RUCP §6.3/§8) path, direct attach ---------------- */

/* Seal a universal inner verb: AEAD plaintext = UCH(8) || inner request; wire
 * frame = [0xE2][0xE1][ctr]ct[tag]. Dispatch via the 0xE2 router, open the reply
 * (skipping its [0xE2][0xE1] prefix), and return the INNER status byte. */
static uint8_t uni_sealed_status(uint8_t ns, uint8_t request_id, uint8_t cmd,
				 const uint8_t *arg, uint16_t arg_len)
{
	uint8_t plain[256];
	uint8_t env[256];
	uint8_t frame[260];
	uint8_t resp[256];
	uint8_t got[256];

	plain[0] = REMAPPR_UCH_VERSION;
	plain[1] = ns;
	plain[2] = 0;                /* flags */
	plain[3] = request_id;
	plain[4] = 0; plain[5] = 0;  /* target_node = 0 (direct) */
	plain[6] = 0; plain[7] = 0;  /* reserved */
	plain[8] = cmd;
	plain[9] = 0x42;             /* inner seq */
	plain[10] = (uint8_t)(arg_len & 0xFF);
	plain[11] = (uint8_t)(arg_len >> 8);
	if (arg_len) {
		memcpy(&plain[12], arg, arg_len);
	}

	size_t env_len = host_seal(&h, plain, 12U + arg_len, env, sizeof(env));

	frame[0] = REMAPPR_CONTROL_UNIVERSAL_TAG;
	frame[1] = REMAPPR_CONTROL_SEALED_TAG;
	memcpy(&frame[2], env, env_len);

	size_t rlen = remappr_control_dispatch_universal(&ctrl, frame, 2U + env_len,
							 resp, sizeof(resp));

	zassert_true(rlen > 2, "sealed universal reply produced");
	zassert_equal(resp[0], REMAPPR_CONTROL_UNIVERSAL_TAG, "0xE2 reply tag");
	zassert_equal(resp[1], REMAPPR_CONTROL_SEALED_TAG, "0xE1 sealed reply");

	size_t ilen = host_open_resp(&resp[2], rlen - 2, got, sizeof(got));

	zassert_true(ilen >= REMAPPR_UCH_LEN + REMAPPR_CONTROL_RESP_HDR_LEN,
		     "resp UCH + inner header");
	zassert_equal(got[0], REMAPPR_UCH_VERSION, "resp UCH version");
	zassert_equal(got[1], ns, "resp UCH namespace echoed");
	zassert_true(got[2] & REMAPPR_UCH_FLAG_RESP, "RESP flag set");
	zassert_equal(got[3], request_id, "request_id echoed");
	return got[REMAPPR_UCH_LEN + 2]; /* inner status byte */
}

/* The full config-push pipeline over the SEALED universal (0xE2) path. */
ZTEST(control_auth_dispatch, test_sealed_uch_direct_attach_config_write)
{
	struct bb b;

	setup_all();
	do_handshake();

	build_blob(&b, 1);
	zassert_equal(uni_sealed_status(REMAPPR_NS_COMMON, 0x01,
					REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0),
		      REMAPPR_CTRL_OK, "sealed-universal begin");
	zassert_equal(uni_sealed_status(REMAPPR_NS_COMMON, 0x02,
					REMAPPR_CMD_WRITE_CONFIG_CHUNK, b.buf,
					(uint16_t)b.len),
		      REMAPPR_CTRL_OK, "sealed-universal chunk");
	zassert_equal(uni_sealed_status(REMAPPR_NS_COMMON, 0x03,
					REMAPPR_CMD_VALIDATE_CONFIG, NULL, 0),
		      REMAPPR_CTRL_OK, "sealed-universal validate");
	zassert_equal(uni_sealed_status(REMAPPR_NS_COMMON, 0x04,
					REMAPPR_CMD_COMMIT_CONFIG, NULL, 0),
		      REMAPPR_CTRL_OK, "sealed-universal commit");

	zassert_equal(activate_calls, 1, "activated via the sealed universal path");

	remappr_engine_key(&eng, 0, true, 0);
	zassert_true(key_down(U_A), "sealed-universal-pushed config types A");

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* Handshake-over-relay (§6): establish the §19 session ENTIRELY over the
 * PLAINTEXT universal (0xE2) path — the framing the dongle relays — then push and
 * activate a config over the SEALED universal path. Proves the relayed-
 * provisioning lifecycle end to end: BEGIN/FINISH no longer need the legacy
 * byte-0 framing to reach the auth handlers. */
ZTEST(control_auth_dispatch, test_universal_handshake_then_sealed_push)
{
	struct bb b;

	setup_all();
	do_handshake_universal();

	build_blob(&b, 1);
	zassert_equal(uni_sealed_status(REMAPPR_NS_COMMON, 0x01,
					REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0),
		      REMAPPR_CTRL_OK, "begin after 0xE2 handshake");
	zassert_equal(uni_sealed_status(REMAPPR_NS_COMMON, 0x02,
					REMAPPR_CMD_WRITE_CONFIG_CHUNK, b.buf,
					(uint16_t)b.len),
		      REMAPPR_CTRL_OK, "chunk after 0xE2 handshake");
	zassert_equal(uni_sealed_status(REMAPPR_NS_COMMON, 0x03,
					REMAPPR_CMD_VALIDATE_CONFIG, NULL, 0),
		      REMAPPR_CTRL_OK, "validate after 0xE2 handshake");
	zassert_equal(uni_sealed_status(REMAPPR_NS_COMMON, 0x04,
					REMAPPR_CMD_COMMIT_CONFIG, NULL, 0),
		      REMAPPR_CTRL_OK, "commit after 0xE2 handshake");
	zassert_equal(activate_calls, 1, "activated via the 0xE2-handshook session");

	remappr_engine_key(&eng, 0, true, 0);
	zassert_true(key_down(U_A), "config pushed after 0xE2 handshake types A");

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* As uni_sealed_status(), but hands back the opened reply plaintext (UCH ||
 * inner response) and the on-wire reply length. The reply buffer is the
 * keyboard_node dispatch buffer's size (CONTROL_DISPATCH_CAP, 320 B), not one
 * frame: the CORE must keep a direct sealed reply inside one transport frame,
 * because the transport would §9.2-fragment anything longer as if its bytes 1..8
 * were a UCH — stamping FRAG flags/seq into the AEAD counter and ciphertext. */
static size_t uni_sealed_xfer(uint8_t ns, uint8_t request_id, uint8_t cmd,
			      const uint8_t *arg, uint16_t arg_len, uint8_t *got,
			      size_t got_cap, size_t *wire_len)
{
	uint8_t plain[64];
	uint8_t env[96];
	uint8_t frame[100];
	uint8_t resp[320];

	zassert_true(12U + arg_len <= sizeof(plain));
	plain[0] = REMAPPR_UCH_VERSION;
	plain[1] = ns;
	plain[2] = 0;                /* flags */
	plain[3] = request_id;
	plain[4] = 0; plain[5] = 0;  /* target_node = 0 (direct) */
	plain[6] = 0; plain[7] = 0;  /* reserved */
	plain[8] = cmd;
	plain[9] = 0x42;             /* inner seq */
	plain[10] = (uint8_t)(arg_len & 0xFF);
	plain[11] = (uint8_t)(arg_len >> 8);
	if (arg_len) {
		memcpy(&plain[12], arg, arg_len);
	}

	size_t env_len = host_seal(&h, plain, 12U + arg_len, env, sizeof(env));

	frame[0] = REMAPPR_CONTROL_UNIVERSAL_TAG;
	frame[1] = REMAPPR_CONTROL_SEALED_TAG;
	memcpy(&frame[2], env, env_len);

	size_t rlen = remappr_control_dispatch_universal(&ctrl, frame, 2U + env_len,
							 resp, sizeof(resp));

	zassert_true(rlen > 2, "sealed universal reply produced");
	zassert_equal(resp[0], REMAPPR_CONTROL_UNIVERSAL_TAG, "0xE2 reply tag");
	zassert_equal(resp[1], REMAPPR_CONTROL_SEALED_TAG, "0xE1 sealed reply");
	*wire_len = rlen;
	return host_open_resp(&resp[2], rlen - 2, got, got_cap);
}

/* Offsets into an opened sealed-universal reply: UCH, then the inner response
 * header (cmd | seq | status | pad | u16 dlen), then its data. */
#define UREPLY_STATUS (REMAPPR_UCH_LEN + 2U)
#define UREPLY_DLEN   (REMAPPR_UCH_LEN + 4U)
#define UREPLY_DATA   (REMAPPR_UCH_LEN + REMAPPR_CONTROL_RESP_HDR_LEN)

/* A sealed direct-attach reply that would not fit one 64 B frame comes back as a
 * sealed ERR_ARG that does — never as an oversized sealed frame for the
 * transport to fragment (and corrupt). The largest read that fits is served. */
ZTEST(control_auth_dispatch, test_sealed_uch_reply_capped_to_one_frame)
{
	struct bb b;
	uint8_t got[128];
	size_t wire = 0;

	setup_all();
	do_handshake();

	build_blob(&b, 1);
	zassert_true(b.len >= 48U, "blob long enough to over-ask");
	zassert_equal(uni_sealed_status(REMAPPR_NS_COMMON, 0x01,
					REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0),
		      REMAPPR_CTRL_OK);
	zassert_equal(uni_sealed_status(REMAPPR_NS_COMMON, 0x02,
					REMAPPR_CMD_WRITE_CONFIG_CHUNK, b.buf,
					(uint16_t)b.len),
		      REMAPPR_CTRL_OK);
	zassert_equal(uni_sealed_status(REMAPPR_NS_COMMON, 0x03,
					REMAPPR_CMD_VALIDATE_CONFIG, NULL, 0),
		      REMAPPR_CTRL_OK);
	zassert_equal(uni_sealed_status(REMAPPR_NS_COMMON, 0x04,
					REMAPPR_CMD_COMMIT_CONFIG, NULL, 0),
		      REMAPPR_CTRL_OK);

	/* off = 0, want = 48: a 84 B sealed frame — too big, so a sealed ERR_ARG. */
	uint8_t arg[6] = {0, 0, 0, 0, 48, 0};
	size_t ilen = uni_sealed_xfer(REMAPPR_NS_COMMON, 0x05,
				      REMAPPR_CMD_READ_CONFIG_CHUNK, arg, sizeof(arg),
				      got, sizeof(got), &wire);

	zassert_true(wire <= REMAPPR_CONTROL_FRAME_CAP, "reply fits one frame (%zu)",
		     wire);
	zassert_equal(ilen, (size_t)UREPLY_DATA, "error frame only");
	zassert_equal(got[REMAPPR_UCH_LEN], REMAPPR_CMD_READ_CONFIG_CHUNK,
		      "echoes the inner cmd");
	zassert_equal(got[UREPLY_STATUS], REMAPPR_CTRL_ERR_ARG,
		      "oversized sealed read -> sealed ERR_ARG");

	/* want = 28: exactly one 64 B frame — served. */
	arg[4] = 28;
	ilen = uni_sealed_xfer(REMAPPR_NS_COMMON, 0x06, REMAPPR_CMD_READ_CONFIG_CHUNK,
			       arg, sizeof(arg), got, sizeof(got), &wire);
	zassert_equal(wire, (size_t)REMAPPR_CONTROL_FRAME_CAP, "a full frame");
	zassert_equal(got[UREPLY_STATUS], REMAPPR_CTRL_OK);
	zassert_equal(rd16(&got[UREPLY_DLEN]), 28);
	zassert_equal(ilen, (size_t)UREPLY_DATA + 28U);
	zassert_mem_equal(&got[UREPLY_DATA], b.buf, 28, "active blob bytes");

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* ---- keymap ops for sealed GET_KEY_LAYOUT ---- */
#define KL_TOTAL 3U

static uint16_t kl_count(void *user)
{
	ARG_UNUSED(user);
	return KL_TOTAL;
}

static int kl_get(void *user, uint16_t idx, struct remappr_keymap_pos *out)
{
	ARG_UNUSED(user);
	if (idx >= KL_TOTAL) {
		return -1;
	}
	*out = (struct remappr_keymap_pos){
		.keycode = (uint16_t)(0x04U + idx), .x = (uint16_t)(idx * 100U),
		.w = 100U, .h = 100U,
	};
	return 0;
}

static const struct remappr_control_keymap_ops kl_ops = {
	.count = kl_count, .get = kl_get,
};

/* Sealed GET_KEY_LAYOUT cannot fragment, so the core budgets the AEAD envelope
 * and ships ONE position per round-trip (two used to slip through: a 73 B
 * sealed frame). The host walks start += count until start >= total. */
ZTEST(control_auth_dispatch, test_sealed_uch_key_layout_one_entry_per_frame)
{
	uint8_t got[128];
	size_t wire = 0;
	uint16_t start = 0;
	int trips = 0;

	setup_all();
	remappr_control_set_keymap_ops(&ctrl, &kl_ops, NULL);
	do_handshake();

	while (start < KL_TOTAL) {
		uint8_t arg[2] = {(uint8_t)start, (uint8_t)(start >> 8)};
		size_t ilen = uni_sealed_xfer(REMAPPR_NS_KEYBOARD,
					      (uint8_t)(0x10 + trips),
					      REMAPPR_CMD_GET_KEY_LAYOUT, arg,
					      sizeof(arg), got, sizeof(got), &wire);
		const uint8_t *d = &got[UREPLY_DATA];

		zassert_true(wire <= REMAPPR_CONTROL_FRAME_CAP,
			     "sealed layout reply fits one frame (%zu)", wire);
		zassert_equal(got[UREPLY_STATUS], REMAPPR_CTRL_OK);
		zassert_equal(rd16(&d[0]), KL_TOTAL, "total");
		zassert_equal(rd16(&d[2]), start, "start echoed");
		zassert_equal(d[4], 1, "one entry per sealed round-trip");
		zassert_equal(ilen, (size_t)UREPLY_DATA +
				    REMAPPR_CONTROL_KEY_LAYOUT_HDR_LEN +
				    REMAPPR_CONTROL_KEY_LAYOUT_ENTRY_LEN);
		zassert_equal(rd16(&d[REMAPPR_CONTROL_KEY_LAYOUT_HDR_LEN]),
			      0x04U + start, "keycode of position start");
		start += d[4];
		trips++;
	}
	zassert_equal(trips, (int)KL_TOTAL, "one round-trip per position");

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* Sealed GET_INPUT_LAYOUT (input-layout plan §2) shares the layout budget: one
 * 20-B entry per sealed round-trip, each reply within one frame. */
static const struct remappr_input_def il_defs[] = {
	{ .cls = REMAPPR_INPUT_CLASS_BUTTON, .position = 0, .w = 100, .h = 100 },
	{ .cls = REMAPPR_INPUT_CLASS_BUTTON, .position = 1, .x = 100, .w = 100,
	  .h = 100 },
};

static const struct remappr_input_table il_table = {
	.form = REMAPPR_INPUT_FORM_MOUSE,
	.defs = il_defs,
	.def_count = ARRAY_SIZE(il_defs),
};

ZTEST(control_auth_dispatch, test_sealed_uch_input_layout_one_entry_per_frame)
{
	uint8_t got[128];
	size_t wire = 0;
	uint16_t start = 0;
	int trips = 0;

	setup_all();
	remappr_control_set_input_ops(&ctrl, &remappr_input_table_ops,
				      (void *)&il_table);
	do_handshake();

	while (start < ARRAY_SIZE(il_defs)) {
		uint8_t arg[2] = {(uint8_t)start, (uint8_t)(start >> 8)};

		uni_sealed_xfer(REMAPPR_NS_INPUT, (uint8_t)(0x20 + trips),
				REMAPPR_INPUT_GET_INPUT_LAYOUT, arg, sizeof(arg),
				got, sizeof(got), &wire);
		const uint8_t *d = &got[UREPLY_DATA];

		zassert_true(wire <= REMAPPR_CONTROL_FRAME_CAP,
			     "sealed input-layout reply fits one frame (%zu)", wire);
		zassert_equal(got[UREPLY_STATUS], REMAPPR_CTRL_OK);
		zassert_equal(rd16(&d[4]), start, "start echoed");
		zassert_equal(d[6], 1, "one entry per sealed round-trip");
		zassert_equal(rd16(&d[REMAPPR_INPUT_LAYOUT_HDR_LEN + 4]), start,
			      "position of entry start");
		start += d[6];
		trips++;
	}
	zassert_equal(trips, (int)ARRAY_SIZE(il_defs));

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* The pure owner-guard peek (remappr_ctrl_frame_is_handshake): it must see a
 * handshake in BOTH the legacy byte-0 framing and the universal-wrapped framing,
 * and must NOT mistake either sealed universal form for a handshake. */
ZTEST(control_auth_dispatch, test_frame_is_handshake_predicate)
{
	uint8_t f[16] = {0};

	/* legacy / direct plaintext: verb is the first byte */
	f[0] = REMAPPR_CMD_CONTROL_AUTH_BEGIN;
	zassert_true(remappr_ctrl_frame_is_handshake(f, 4), "legacy BEGIN");
	f[0] = REMAPPR_CMD_CONTROL_AUTH_FINISH;
	zassert_true(remappr_ctrl_frame_is_handshake(f, 4), "legacy FINISH");
	f[0] = REMAPPR_CMD_GET_DEVICE_INFO;
	zassert_false(remappr_ctrl_frame_is_handshake(f, 4), "legacy read not hs");

	/* universal plaintext wrapping a handshake: [0xE2][UCH ver=2][inner 0x60/61] */
	f[0] = REMAPPR_CONTROL_UNIVERSAL_TAG;
	f[1] = REMAPPR_UCH_VERSION;
	f[1 + REMAPPR_UCH_LEN] = REMAPPR_CMD_CONTROL_AUTH_BEGIN;
	zassert_true(remappr_ctrl_frame_is_handshake(f, 1 + REMAPPR_UCH_LEN + 1),
		     "universal BEGIN");
	f[1 + REMAPPR_UCH_LEN] = REMAPPR_CMD_CONTROL_AUTH_FINISH;
	zassert_true(remappr_ctrl_frame_is_handshake(f, 1 + REMAPPR_UCH_LEN + 1),
		     "universal FINISH");
	f[1 + REMAPPR_UCH_LEN] = REMAPPR_CMD_GET_DEVICE_INFO;
	zassert_false(remappr_ctrl_frame_is_handshake(f, 1 + REMAPPR_UCH_LEN + 1),
		      "universal read not hs");

	/* sealed direct form [0xE2][0xE1]… — req[1] is the 0xE1 tag, not version 2 */
	f[1] = REMAPPR_CONTROL_SEALED_TAG;
	f[1 + REMAPPR_UCH_LEN] = REMAPPR_CMD_CONTROL_AUTH_BEGIN;
	zassert_false(remappr_ctrl_frame_is_handshake(f, 1 + REMAPPR_UCH_LEN + 1),
		      "sealed-direct not hs");

	/* sealed relay form [0xE2][UCH][0xE1]… — inner byte is the 0xE1 tag */
	f[1] = REMAPPR_UCH_VERSION;
	f[1 + REMAPPR_UCH_LEN] = REMAPPR_CONTROL_SEALED_TAG;
	zassert_false(remappr_ctrl_frame_is_handshake(f, 1 + REMAPPR_UCH_LEN + 1),
		      "sealed-relay not hs");

	/* too short to carry an inner verb, and the null/empty guard */
	f[1] = REMAPPR_UCH_VERSION;
	f[1 + REMAPPR_UCH_LEN] = REMAPPR_CMD_CONTROL_AUTH_BEGIN;
	zassert_false(remappr_ctrl_frame_is_handshake(f, 1 + REMAPPR_UCH_LEN),
		      "universal too short for inner verb");
	zassert_false(remappr_ctrl_frame_is_handshake(NULL, 0), "null/empty");
}

/* A tampered sealed universal frame fails to open -> short plaintext ERR_AUTH. */
ZTEST(control_auth_dispatch, test_sealed_uch_tamper_rejected)
{
	uint8_t plain[12];
	uint8_t env[64];
	uint8_t frame[80];
	uint8_t resp[64];

	setup_all();
	do_handshake();

	plain[0] = REMAPPR_UCH_VERSION;
	plain[1] = REMAPPR_NS_COMMON;
	plain[2] = 0;
	plain[3] = 0x01;
	plain[4] = 0; plain[5] = 0; plain[6] = 0; plain[7] = 0;
	plain[8] = REMAPPR_CMD_WRITE_CONFIG_BEGIN;
	plain[9] = 0x42;
	plain[10] = 0; plain[11] = 0;

	size_t env_len = host_seal(&h, plain, sizeof(plain), env, sizeof(env));

	frame[0] = REMAPPR_CONTROL_UNIVERSAL_TAG;
	frame[1] = REMAPPR_CONTROL_SEALED_TAG;
	memcpy(&frame[2], env, env_len);
	frame[2 + 4 + 1] ^= 0x80; /* corrupt a ciphertext byte (past the counter) */

	size_t rlen = remappr_control_dispatch_universal(&ctrl, frame,
							 2U + env_len, resp,
							 sizeof(resp));

	zassert_equal(rlen, (size_t)REMAPPR_CONTROL_RESP_HDR_LEN,
		      "tamper -> short plaintext error frame (no UCH)");
	zassert_equal(resp[2], REMAPPR_CTRL_ERR_AUTH, "tamper -> ERR_AUTH");
	zassert_false(remappr_config_store_has_active(&store), "no mutation");

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* A PLAINTEXT universal mutating verb is gated exactly like the legacy path. */
ZTEST(control_auth_dispatch, test_plaintext_universal_mutating_is_err_auth)
{
	uint8_t buf[16];
	uint8_t resp[64];

	setup_all();
	do_handshake();

	buf[0] = REMAPPR_CONTROL_UNIVERSAL_TAG;
	buf[1] = REMAPPR_UCH_VERSION;
	buf[2] = REMAPPR_NS_COMMON;
	buf[3] = 0;                  /* flags */
	buf[4] = 0x01;               /* request_id */
	buf[5] = 0; buf[6] = 0; buf[7] = 0; buf[8] = 0;
	buf[9] = REMAPPR_CMD_WRITE_CONFIG_BEGIN;
	buf[10] = 0x42;
	buf[11] = 0; buf[12] = 0;

	size_t n = remappr_control_dispatch_universal(&ctrl, buf, 13, resp,
						      sizeof(resp));

	zassert_true(n >= (size_t)(1 + REMAPPR_UCH_LEN + REMAPPR_CONTROL_RESP_HDR_LEN));
	zassert_equal(resp[0], REMAPPR_CONTROL_UNIVERSAL_TAG, "0xE2 reply");
	zassert_equal(resp[1 + REMAPPR_UCH_LEN + 2], REMAPPR_CTRL_ERR_AUTH,
		      "plaintext universal mutating verb -> ERR_AUTH");
	zassert_false(remappr_config_store_has_active(&store), "no mutation");

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* JOYSTICK (input-layout plan §4): the reads stay open in plaintext, the live
 * tweaks and CALIBRATE need the sealed envelope. */
static uint8_t joy_inner;

static int joy_state(void *u, struct remappr_control_joy_state *out)
{
	ARG_UNUSED(u);
	out->count = 0;
	return 0;
}

static int joy_deadzone(void *u, uint8_t axis, uint8_t inner, uint8_t outer)
{
	ARG_UNUSED(u);
	ARG_UNUSED(axis);
	ARG_UNUSED(outer);
	joy_inner = inner;
	return 0;
}

static const struct remappr_control_joystick_ops joy_ops = {
	.get_axis_state = joy_state,
	.set_deadzone = joy_deadzone,
};

static uint8_t joy_plain_status(uint8_t cmd, const uint8_t *arg, uint8_t arg_len)
{
	uint8_t buf[24] = {
		REMAPPR_CONTROL_UNIVERSAL_TAG, REMAPPR_UCH_VERSION, REMAPPR_NS_JOYSTICK,
		0, 0x07, 0, 0, 0, 0, cmd, 0x42, arg_len, 0,
	};
	uint8_t resp[64];

	if (arg_len > 0U) { /* memcpy from NULL is undefined even for 0 bytes (UBSan) */
		memcpy(&buf[13], arg, arg_len);
	}
	zassert_true(remappr_control_dispatch_universal(&ctrl, buf, 13U + arg_len,
							resp, sizeof(resp)) > 0);
	return resp[1 + REMAPPR_UCH_LEN + 2];
}

ZTEST(control_auth_dispatch, test_joystick_mutating_needs_seal)
{
	static const uint8_t dz[3] = {0, 12, 4};

	setup_all();
	remappr_control_set_joystick_ops(&ctrl, &joy_ops, NULL);
	do_handshake();
	joy_inner = 0;

	zassert_equal(joy_plain_status(REMAPPR_JOYSTICK_GET_AXIS_STATE, NULL, 0),
		      REMAPPR_CTRL_OK, "the read stays open");
	zassert_equal(joy_plain_status(REMAPPR_JOYSTICK_SET_DEADZONE, dz, 3),
		      REMAPPR_CTRL_ERR_AUTH, "plaintext tweak refused");
	zassert_equal(joy_inner, 0, "no mutation");
	zassert_equal(uni_sealed_status(REMAPPR_NS_JOYSTICK, 0x08,
					REMAPPR_JOYSTICK_SET_DEADZONE, dz, 3),
		      REMAPPR_CTRL_OK, "sealed tweak served");
	zassert_equal(joy_inner, 12);

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* ---- §6.3 RELAY sealed form (outer cleartext UCH + sealed inner UCH) -------- */

/* Build [0xE2][UCH_outer:8][0xE1][ctr]AEAD(UCH_inner||inner)[tag]. outer and
 * inner UCH are identical; the caller may corrupt frame[1..8] (the outer UCH) to
 * exercise the §6.3 equality gate. target_node may be nonzero (a node short-id).
 * Returns the frame length. */
static size_t build_relay_sealed(uint8_t ns, uint8_t request_id, uint16_t target,
				 uint8_t cmd, const uint8_t *arg, uint16_t arg_len,
				 uint8_t *frame, size_t cap)
{
	uint8_t uch[8];
	uint8_t plain[256];
	uint8_t env[256];

	uch[0] = REMAPPR_UCH_VERSION;
	uch[1] = ns;
	uch[2] = 0;
	uch[3] = request_id;
	uch[4] = (uint8_t)(target & 0xFF);
	uch[5] = (uint8_t)(target >> 8);
	uch[6] = 0;
	uch[7] = 0;

	memcpy(plain, uch, 8);          /* UCH_inner == UCH_outer */
	plain[8] = cmd;
	plain[9] = 0x42;
	plain[10] = (uint8_t)(arg_len & 0xFF);
	plain[11] = (uint8_t)(arg_len >> 8);
	if (arg_len) {
		memcpy(&plain[12], arg, arg_len);
	}

	size_t env_len = host_seal(&h, plain, 12U + arg_len, env, sizeof(env));
	size_t pos = 0;

	zassert_true(cap >= 1 + 8 + 1 + env_len, "relay frame fits");
	frame[pos++] = REMAPPR_CONTROL_UNIVERSAL_TAG;
	memcpy(&frame[pos], uch, 8);    /* cleartext outer UCH */
	pos += 8;
	frame[pos++] = REMAPPR_CONTROL_SEALED_TAG;
	memcpy(&frame[pos], env, env_len);
	pos += env_len;
	return pos;
}

/* Dispatch a relay sealed frame, open the reply (skip [0xE2][outer:8][0xE1]),
 * return the inner status byte. */
static uint8_t relay_sealed_status(uint8_t ns, uint8_t request_id, uint16_t target,
				   uint8_t cmd, const uint8_t *arg, uint16_t arg_len)
{
	uint8_t frame[300];
	uint8_t resp[256];
	uint8_t got[256];

	size_t flen = build_relay_sealed(ns, request_id, target, cmd, arg, arg_len,
					 frame, sizeof(frame));
	size_t rlen = remappr_control_dispatch_universal(&ctrl, frame, flen, resp,
							 sizeof(resp));

	zassert_true(rlen > (size_t)(1 + 8 + 1), "relay reply produced");
	zassert_equal(resp[0], REMAPPR_CONTROL_UNIVERSAL_TAG, "0xE2 reply");
	zassert_equal(resp[1 + 8], REMAPPR_CONTROL_SEALED_TAG, "0xE1 after outer UCH");

	size_t ilen = host_open_resp(&resp[1 + 8 + 1], rlen - (1 + 8 + 1), got,
				     sizeof(got));

	zassert_true(ilen >= (size_t)(8 + REMAPPR_CONTROL_RESP_HDR_LEN), "inner header");
	return got[8 + 2];
}

ZTEST(control_auth_dispatch, test_relay_sealed_match_dispatches)
{
	uint8_t frame[300];
	uint8_t resp[256];
	uint8_t got[256];

	setup_all();
	do_handshake();

	size_t flen = build_relay_sealed(REMAPPR_NS_COMMON, 0x11, 7,
					 REMAPPR_CMD_GET_DEVICE_INFO, NULL, 0, frame,
					 sizeof(frame));
	size_t rlen = remappr_control_dispatch_universal(&ctrl, frame, flen, resp,
							 sizeof(resp));

	zassert_equal(resp[0], REMAPPR_CONTROL_UNIVERSAL_TAG, "0xE2");
	zassert_equal(resp[1], REMAPPR_UCH_VERSION, "outer UCH version");
	zassert_true(resp[3] & REMAPPR_UCH_FLAG_RESP, "outer RESP flag");
	zassert_equal(resp[4], 0x11, "request_id echoed in cleartext outer UCH");
	zassert_equal(resp[5] | (resp[6] << 8), 7, "target_node echoed in outer UCH");
	zassert_equal(resp[1 + 8], REMAPPR_CONTROL_SEALED_TAG, "0xE1 follows outer");

	size_t ilen = host_open_resp(&resp[1 + 8 + 1], rlen - (1 + 8 + 1), got,
				     sizeof(got));

	zassert_true(ilen >= (size_t)(8 + REMAPPR_CONTROL_RESP_HDR_LEN), "inner header");
	zassert_equal(got[8 + 2], REMAPPR_CTRL_OK, "inner status OK");
	const uint8_t *d = &got[8 + REMAPPR_CONTROL_RESP_HDR_LEN];

	zassert_equal(d[2] | (d[3] << 8), REMAPPR_CONTROL_PROTO_MAX, "device-info proto_max");

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* The §6.3 load-bearing test: flip EACH of the 8 outer-UCH bytes; every one must
 * break the outer==inner equality and yield ERR_AUTH (a relay cannot lie about
 * target/namespace/flags/request_id/reserved without failing the AEAD). */
ZTEST(control_auth_dispatch, test_relay_sealed_uch_mismatch_per_byte)
{
	for (int b = 0; b < 8; b++) {
		uint8_t frame[300];
		uint8_t resp[256];
		uint8_t got[256];

		setup_all();
		do_handshake();

		size_t flen = build_relay_sealed(REMAPPR_NS_COMMON, 0x11, 7,
						 REMAPPR_CMD_GET_DEVICE_INFO, NULL, 0,
						 frame, sizeof(frame));

		frame[1 + b] ^= 0xFF; /* corrupt outer UCH byte b -> outer != inner */

		size_t rlen = remappr_control_dispatch_universal(&ctrl, frame, flen,
								 resp, sizeof(resp));

		zassert_true(rlen > (size_t)(1 + 8 + 1), "reply for byte %d", b);

		size_t ilen = host_open_resp(&resp[1 + 8 + 1], rlen - (1 + 8 + 1), got,
					     sizeof(got));

		zassert_true(ilen >= (size_t)(8 + REMAPPR_CONTROL_RESP_HDR_LEN),
			     "inner header for byte %d", b);
		zassert_equal(got[8 + 2], REMAPPR_CTRL_ERR_AUTH,
			      "outer/inner UCH byte %d mismatch -> ERR_AUTH", b);

		remappr_control_auth_reset(&dev);
		teardown_host(&h);
	}
}

/* §6.3 relay path, AEAD-OPEN failure (corrupt the CIPHERTEXT, not the cleartext
 * outer UCH like the per-byte test above — that one opens then mismatches). On the
 * relay the reply MUST be a universal frame echoing the cleartext outer UCH
 * (request_id/ns) so the dongle can correlate + forward it; a bare unframed status
 * would be dropped and the host would see a relay TIMEOUT instead of ERR_AUTH. The
 * reply is PLAINTEXT (no trust established) — no 0xE1 after the outer UCH. */
ZTEST(control_auth_dispatch, test_relay_sealed_open_fail_is_framed)
{
	uint8_t frame[300];
	uint8_t resp[256];

	setup_all();
	do_handshake();

	size_t flen = build_relay_sealed(REMAPPR_NS_COMMON, 0x33, 7,
					 REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0,
					 frame, sizeof(frame));

	/* First ciphertext byte sits after [0xE2][outer UCH:8][0xE1][ctr:4]. */
	frame[1 + 8 + 1 + 4] ^= 0x80; /* break the AEAD -> open fails */

	size_t rlen = remappr_control_dispatch_universal(&ctrl, frame, flen, resp,
							 sizeof(resp));

	zassert_true(rlen >= (size_t)(1 + 8 + REMAPPR_CONTROL_RESP_HDR_LEN),
		     "open-fail reply produced");
	zassert_equal(resp[0], REMAPPR_CONTROL_UNIVERSAL_TAG, "0xE2 outer tag");
	zassert_equal(resp[1], REMAPPR_UCH_VERSION, "outer UCH version echoed");
	zassert_true(resp[3] & REMAPPR_UCH_FLAG_RESP, "outer RESP flag set");
	zassert_equal(resp[4], 0x33, "request_id echoed so the dongle correlates");
	zassert_equal(resp[5] | (resp[6] << 8), 7, "target echoed in outer UCH");
	zassert_not_equal(resp[1 + 8], REMAPPR_CONTROL_SEALED_TAG,
			  "open-fail reply is plaintext, not a sealed envelope");
	zassert_equal(resp[1 + 8 + 2], REMAPPR_CTRL_ERR_AUTH, "inner status ERR_AUTH");

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

/* A mutating config-push pipeline over the relay sealed path (target_node != 0,
 * routed ungated since the AEAD proves possession). */
ZTEST(control_auth_dispatch, test_relay_sealed_config_write)
{
	struct bb b;

	setup_all();
	do_handshake();

	build_blob(&b, 1);
	zassert_equal(relay_sealed_status(REMAPPR_NS_COMMON, 0x01, 7,
					  REMAPPR_CMD_WRITE_CONFIG_BEGIN, NULL, 0),
		      REMAPPR_CTRL_OK, "relay begin");
	zassert_equal(relay_sealed_status(REMAPPR_NS_COMMON, 0x02, 7,
					  REMAPPR_CMD_WRITE_CONFIG_CHUNK, b.buf,
					  (uint16_t)b.len),
		      REMAPPR_CTRL_OK, "relay chunk");
	zassert_equal(relay_sealed_status(REMAPPR_NS_COMMON, 0x03, 7,
					  REMAPPR_CMD_VALIDATE_CONFIG, NULL, 0),
		      REMAPPR_CTRL_OK, "relay validate");
	zassert_equal(relay_sealed_status(REMAPPR_NS_COMMON, 0x04, 7,
					  REMAPPR_CMD_COMMIT_CONFIG, NULL, 0),
		      REMAPPR_CTRL_OK, "relay commit");
	zassert_equal(activate_calls, 1, "relay-sealed config activated");

	remappr_control_auth_reset(&dev);
	teardown_host(&h);
}

ZTEST_SUITE(control_auth_dispatch, NULL, NULL, NULL, NULL, NULL);
