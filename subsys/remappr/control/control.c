/*
 * Remappr control protocol — request/response dispatch core (see
 * include/remappr/control.h). Pure C, fully bounds-checked, so it is
 * unit-tested on native_sim end-to-end with a RAM-backed config store.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <remappr/control.h>
#include <remappr/config_blob.h> /* §17 private-macro redaction on read-back */

#include <string.h>

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
#include <remappr/control_auth.h>
#endif

static void wr_u16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)(v >> 8);
}

static void wr_u32(uint8_t *p, uint32_t v)
{
	wr_u16(&p[0], (uint16_t)(v & 0xFFFF));
	wr_u16(&p[2], (uint16_t)(v >> 16));
}

static uint16_t rd_u16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Map a config-store result to a control status. */
static uint8_t store_status(int rc)
{
	switch (rc) {
	case REMAPPR_STORE_OK:           return REMAPPR_CTRL_OK;
	case REMAPPR_STORE_ERR_IO:       return REMAPPR_CTRL_ERR_STORAGE;
	case REMAPPR_STORE_ERR_STATE:    return REMAPPR_CTRL_ERR_STATE;
	case REMAPPR_STORE_ERR_SIZE:     return REMAPPR_CTRL_ERR_ARG;
	case REMAPPR_STORE_ERR_INVALID:  return REMAPPR_CTRL_ERR_INVALID;
	case REMAPPR_STORE_ERR_VERSION:  return REMAPPR_CTRL_ERR_VERSION;
	case REMAPPR_STORE_ERR_NO_ACTIVE: return REMAPPR_CTRL_ERR_STATE;
	default:                         return REMAPPR_CTRL_ERR_STORAGE;
	}
}

void remappr_control_init(struct remappr_control *c,
			  const struct remappr_device_info *info,
			  struct remappr_config_store *store,
			  remappr_control_activate_fn activate,
			  void *activate_user)
{
	memset(c, 0, sizeof(*c));
	c->info = *info;
	c->store = store;
	c->activate = activate;
	c->activate_user = activate_user;
}

void remappr_control_set_profiles(struct remappr_control *c,
				  struct remappr_profile_mgr *profiles,
				  remappr_control_profile_action_fn action,
				  void *action_user)
{
	c->profiles = profiles;
	c->profile_action = action;
	c->profile_action_user = action_user;
}

void remappr_control_set_rgb_handler(struct remappr_control *c,
				     remappr_control_rgb_fn fn, void *user)
{
	c->rgb = fn;
	c->rgb_user = user;
}

void remappr_control_set_layer_ops(struct remappr_control *c,
				   const struct remappr_control_layer_ops *ops,
				   void *user)
{
	c->layer_ops = ops;
	c->layer_user = user;
}

#ifdef CONFIG_REMAPPR_DIAGNOSTICS
void remappr_control_set_diag_source(struct remappr_control *c,
				     remappr_control_diag_fn fn, void *user)
{
	c->diag = fn;
	c->diag_user = user;
}
#endif

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
void remappr_control_set_auth(struct remappr_control *c,
			      struct remappr_control_auth *auth)
{
	c->auth = auth;
}

void remappr_control_set_auth_hooks(struct remappr_control *c,
				    const struct remappr_control_auth_hooks *hooks)
{
	c->auth_hooks = hooks;
}
#endif

/* Handlers write payload into `data` (capacity dcap), returning data length via
 * *dlen and a status via the return value. */

static uint8_t h_device_info(struct remappr_control *c, uint8_t *data,
			     size_t dcap, uint16_t *dlen)
{
	bool has_active = remappr_config_store_has_active(c->store);
	uint32_t cfg_ver = 0;

	if (has_active) {
		const uint8_t *buf;
		size_t len;

		if (remappr_config_store_active(c->store, &buf, &len) ==
		    REMAPPR_STORE_OK && len >= 12) {
			cfg_ver = rd_u32(&buf[8]); /* header config_version */
		}
	}

	if (dcap < 17) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	wr_u16(&data[0], REMAPPR_CONTROL_PROTO_MIN);
	wr_u16(&data[2], REMAPPR_CONTROL_PROTO_MAX);
	wr_u16(&data[4], c->info.schema_version);
	data[6] = c->info.fw_major;
	data[7] = c->info.fw_minor;
	data[8] = c->info.fw_patch;
	wr_u16(&data[9], c->info.hw_rev);
	data[11] = has_active ? 1U : 0U;
	wr_u32(&data[12], cfg_ver);
	*dlen = 16;
	return REMAPPR_CTRL_OK;
}

static uint8_t h_commit(struct remappr_control *c)
{
	int rc = remappr_config_store_commit(c->store);

	if (rc != REMAPPR_STORE_OK) {
		return store_status(rc);
	}
	if (c->activate != NULL) {
		const uint8_t *buf;
		size_t len;

		if (remappr_config_store_active(c->store, &buf, &len) !=
		    REMAPPR_STORE_OK) {
			return REMAPPR_CTRL_ERR_STATE;
		}
		if (c->activate(c->activate_user, buf, len) != 0) {
			return REMAPPR_CTRL_ERR_ACTIVATE;
		}
	}
	return REMAPPR_CTRL_OK;
}

static uint8_t h_read_chunk(struct remappr_control *c, const uint8_t *arg,
			    uint16_t arg_len, uint8_t *data, size_t dcap,
			    uint16_t *dlen)
{
	const uint8_t *buf;
	size_t len;

	if (arg_len < 6) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	if (remappr_config_store_active(c->store, &buf, &len) !=
	    REMAPPR_STORE_OK) {
		return REMAPPR_CTRL_ERR_STATE;
	}

	uint32_t off = rd_u32(&arg[0]);
	uint16_t want = rd_u16(&arg[4]);

	if (off > len) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	uint32_t avail = (uint32_t)len - off;
	uint16_t n = want < avail ? want : (uint16_t)avail;

	if (n > dcap) {
		n = (uint16_t)dcap;
	}
	memcpy(data, &buf[off], n);
	/* §17 macro secrets: blank out any private (write-only) macro's step bytes
	 * in this chunk so a host can overwrite such a macro but never read it back. */
	remappr_config_redact_private_macros(buf, len, off, data, n);
	*dlen = n;
	return REMAPPR_CTRL_OK;
}

#ifdef CONFIG_REMAPPR_PROFILE_SLOTS
/* GET_PROFILE_STATUS data: u8 count | u8 active | count x u8 flags
 * (bit0 = bonded, bit1 = connected). */
static uint8_t h_profile_status(struct remappr_control *c, uint8_t *data,
				size_t dcap, uint16_t *dlen)
{
	if (c->profiles == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}

	uint8_t active = remappr_profile_active(c->profiles);
	uint8_t count = 0;

	/* Count is implicit in the slot array; probe until a slot is absent. */
	while (count < REMAPPR_PSLOT_MAX &&
	       remappr_profile_slot(c->profiles, count) != NULL) {
		count++;
	}

	if (dcap < (size_t)2 + count) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	data[0] = count;
	data[1] = active;
	for (uint8_t i = 0; i < count; i++) {
		const struct remappr_pslot *s = remappr_profile_slot(c->profiles, i);

		data[2 + i] = (uint8_t)((s->bonded ? 1U : 0U) |
					(s->connected ? 2U : 0U));
	}
	*dlen = (uint16_t)(2 + count);
	return REMAPPR_CTRL_OK;
}

/* SELECT_PROFILE / CLEAR_PROFILE: arg[0] = slot index. Runs the manager op and
 * forwards the emitted action bitmask to the glue. */
static uint8_t h_profile_op(struct remappr_control *c, uint8_t cmd,
			    const uint8_t *arg, uint16_t arg_len)
{
	if (c->profiles == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < 1) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	uint8_t idx = arg[0];

	/* Reject out-of-range targets up front so a bad index is ERR_ARG, not a
	 * silent no-op (remappr_profile_* would return ACT_NONE). */
	if (remappr_profile_slot(c->profiles, idx) == NULL) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	uint32_t action = cmd == REMAPPR_CMD_SELECT_PROFILE
		? remappr_profile_select(c->profiles, idx)
		: remappr_profile_clear(c->profiles, idx);

	if (c->profile_action != NULL) {
		c->profile_action(c->profile_action_user, action);
	}
	return REMAPPR_CTRL_OK;
}
#endif /* CONFIG_REMAPPR_PROFILE_SLOTS */

/* SET_RGB: arg = effect,hue,sat,val,speed. Forward to the wired handler; the
 * firmware stamps the epoch + floods (§7), so none of that is on the wire. */
static uint8_t h_set_rgb(struct remappr_control *c, const uint8_t *arg,
			 uint16_t arg_len)
{
	if (c->rgb == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < REMAPPR_CONTROL_SET_RGB_ARGLEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	if (c->rgb(c->rgb_user, arg[0], arg[1], arg[2], arg[3], arg[4]) != 0) {
		return REMAPPR_CTRL_ERR_INVALID; /* e.g. unknown effect */
	}
	return REMAPPR_CTRL_OK;
}

/* GET_CAPABILITIES: a u32 bitmask of the optional verbs this node serves, so
 * the app probes once instead of trial-and-erroring each command. CONFIG is
 * always set (the store is mandatory); the rest mirror the wired handlers. */
static uint8_t h_capabilities(struct remappr_control *c, uint8_t *data,
			      size_t dcap, uint16_t *dlen)
{
	uint32_t caps = REMAPPR_CTRL_CAP_CONFIG;

	if (c->profiles != NULL) {
		caps |= REMAPPR_CTRL_CAP_PROFILES;
	}
	if (c->rgb != NULL) {
		caps |= REMAPPR_CTRL_CAP_RGB;
	}
	if (c->layer_ops != NULL) {
		caps |= REMAPPR_CTRL_CAP_LAYERS;
	}
#ifdef CONFIG_REMAPPR_DIAGNOSTICS
	if (c->diag != NULL) {
		caps |= REMAPPR_CTRL_CAP_DIAGNOSTICS;
	}
#endif
#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	if (c->auth != NULL) {
		caps |= REMAPPR_CTRL_CAP_AUTH;
	}
#endif

	if (dcap < 4) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	wr_u32(data, caps);
	*dlen = 4;
	return REMAPPR_CTRL_OK;
}

/* SET_BASE_LAYER: arg[0] = layer index. Forward to the wired engine op; an
 * out-of-range layer comes back non-zero and maps to ERR_ARG. */
static uint8_t h_set_base_layer(struct remappr_control *c, const uint8_t *arg,
				uint16_t arg_len)
{
	if (c->layer_ops == NULL || c->layer_ops->set_base == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < 1) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	if (c->layer_ops->set_base(c->layer_user, arg[0]) != 0) {
		return REMAPPR_CTRL_ERR_ARG; /* out-of-range layer */
	}
	return REMAPPR_CTRL_OK;
}

/* GET_LAYER_STATE data: u8 base | u8 active | u8 count. */
static uint8_t h_layer_state(struct remappr_control *c, uint8_t *data,
			     size_t dcap, uint16_t *dlen)
{
	if (c->layer_ops == NULL || c->layer_ops->get_state == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (dcap < REMAPPR_CONTROL_LAYER_STATE_LEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	c->layer_ops->get_state(c->layer_user, &data[0], &data[1], &data[2]);
	*dlen = REMAPPR_CONTROL_LAYER_STATE_LEN;
	return REMAPPR_CTRL_OK;
}

#ifdef CONFIG_REMAPPR_DIAGNOSTICS
/* GET_DIAGNOSTICS: ask the wired source for a snapshot and serialize it. */
static uint8_t h_diagnostics(struct remappr_control *c, uint8_t *data,
			     size_t dcap, uint16_t *dlen)
{
	if (c->diag == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}

	struct remappr_diagnostics d;

	if (c->diag(c->diag_user, &d) != 0) {
		return REMAPPR_CTRL_ERR_STATE;
	}

	size_t n = 0;

	if (remappr_diagnostics_encode(&d, data, dcap, &n) != REMAPPR_DIAG_OK) {
		return REMAPPR_CTRL_ERR_ARG; /* response payload too small */
	}
	*dlen = (uint16_t)n;
	return REMAPPR_CTRL_OK;
}
#endif

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
/* CONTROL_AUTH_BEGIN: start a session — generate a fresh ephemeral keypair and
 * return this session's 32-byte device public key. Reachable in the clear. */
static uint8_t h_auth_begin(struct remappr_control *c, uint8_t *data,
			    size_t dcap, uint16_t *dlen)
{
	if (c->auth == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}

	int n = remappr_control_auth_begin(c->auth, data, dcap);

	if (n < 0) {
		return (n == REMAPPR_CTRL_AUTH_ENOSPC) ? REMAPPR_CTRL_ERR_ARG
						       : REMAPPR_CTRL_ERR_STATE;
	}
	*dlen = (uint16_t)n;
	return REMAPPR_CTRL_OK;
}

/* The hooks pass 32-byte key buffers as literal uint8_t[32] (control.h stays
 * free of <psa/crypto.h>); keep that in lockstep with the real key length. */
_Static_assert(REMAPPR_CTRL_AUTH_PUBKEY_LEN == 32U,
	       "control_auth_hooks key buffers are hard-coded to 32 bytes");

/* CONTROL_AUTH_FINISH: complete the handshake with the host's 32-byte static
 * public key, deriving the session key. The session is pinned to the bonded
 * identity via the injected hooks (auth_hooks->bond_policy): a bonded device
 * rejects a FINISH that carries the wrong host key (ENFORCE), and refuses
 * outright when the bond store cannot be read (DENY) rather than downgrading to
 * accept-any-host. With no hooks wired it is first-contact TOFU. On a TOFU
 * establish the new peer is persisted via on_bound (NVS + the presence window
 * live in glue, not here). Reachable in the clear. */
static uint8_t h_auth_finish(struct remappr_control *c, const uint8_t *arg,
			     uint16_t arg_len)
{
	if (c->auth == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len != REMAPPR_CTRL_AUTH_PUBKEY_LEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	const uint8_t *expected = NULL;
	uint8_t bond[REMAPPR_CTRL_AUTH_PUBKEY_LEN];
	bool tofu = true;

	if (c->auth_hooks != NULL && c->auth_hooks->bond_policy != NULL) {
		switch (c->auth_hooks->bond_policy(c->auth_hooks->ctx, bond)) {
		case REMAPPR_CONTROL_BOND_ENFORCE:
			expected = bond;
			tofu = false;
			break;
		case REMAPPR_CONTROL_BOND_DENY:
			return REMAPPR_CTRL_ERR_AUTH; /* fail closed */
		case REMAPPR_CONTROL_BOND_TOFU:
		default:
			break; /* expected = NULL, tofu = true */
		}
	}

	switch (remappr_control_auth_finish(c->auth, arg, expected)) {
	case REMAPPR_CTRL_AUTH_OK:
		if (tofu && c->auth_hooks != NULL &&
		    c->auth_hooks->on_bound != NULL) {
			c->auth_hooks->on_bound(
				c->auth_hooks->ctx,
				remappr_control_auth_peer_pub(c->auth));
		}
		return REMAPPR_CTRL_OK;
	case REMAPPR_CTRL_AUTH_EAUTH:  return REMAPPR_CTRL_ERR_AUTH;
	case REMAPPR_CTRL_AUTH_EINVAL: return REMAPPR_CTRL_ERR_ARG;
	default:                       return REMAPPR_CTRL_ERR_STATE;
	}
}

/* True for verbs reachable over a plaintext frame: the read/observability set
 * plus the handshake itself. Everything else — the mutating verbs, and any
 * unknown opcode (default-deny) — requires the sealed, possession-proven path. */
static bool cmd_open_plaintext(uint8_t cmd)
{
	switch (cmd) {
	case REMAPPR_CMD_GET_DEVICE_INFO:
	case REMAPPR_CMD_GET_SCHEMA_VERSION:
	case REMAPPR_CMD_GET_CAPABILITIES:
	case REMAPPR_CMD_READ_CONFIG_CHUNK:
	case REMAPPR_CMD_GET_PROFILE_STATUS:
	case REMAPPR_CMD_GET_LAYER_STATE:
#ifdef CONFIG_REMAPPR_DIAGNOSTICS
	case REMAPPR_CMD_GET_DIAGNOSTICS:
#endif
	case REMAPPR_CMD_CONTROL_AUTH_BEGIN:
	case REMAPPR_CMD_CONTROL_AUTH_FINISH:
		return true;
	default:
		return false;
	}
}
#endif /* CONFIG_REMAPPR_CONTROL_AUTH */

size_t remappr_control_dispatch(struct remappr_control *c, const uint8_t *req,
				size_t req_len, uint8_t *resp, size_t resp_cap)
{
	if (req_len < REMAPPR_CONTROL_REQ_HDR_LEN ||
	    resp_cap < REMAPPR_CONTROL_RESP_HDR_LEN) {
		return 0;
	}

	uint8_t cmd = req[0];
	uint8_t seq = req[1];
	uint16_t arg_len = rd_u16(&req[2]);
	const uint8_t *arg = &req[REMAPPR_CONTROL_REQ_HDR_LEN];

	/* Clamp the declared arg length to what actually arrived. */
	if (arg_len > req_len - REMAPPR_CONTROL_REQ_HDR_LEN) {
		arg_len = (uint16_t)(req_len - REMAPPR_CONTROL_REQ_HDR_LEN);
	}

	uint8_t *data = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];
	size_t dcap = resp_cap - REMAPPR_CONTROL_RESP_HDR_LEN;
	uint16_t dlen = 0;
	uint8_t status;

	switch (cmd) {
	case REMAPPR_CMD_GET_DEVICE_INFO:
		status = h_device_info(c, data, dcap, &dlen);
		break;
	case REMAPPR_CMD_GET_SCHEMA_VERSION:
		if (dcap < 2) {
			status = REMAPPR_CTRL_ERR_ARG;
		} else {
			wr_u16(data, c->info.schema_version);
			dlen = 2;
			status = REMAPPR_CTRL_OK;
		}
		break;
	case REMAPPR_CMD_WRITE_CONFIG_BEGIN:
		status = store_status(remappr_config_store_stage_begin(c->store));
		break;
	case REMAPPR_CMD_WRITE_CONFIG_CHUNK:
		status = store_status(
			remappr_config_store_stage_write(c->store, arg, arg_len));
		break;
	case REMAPPR_CMD_VALIDATE_CONFIG:
		status = store_status(
			remappr_config_store_validate_staged(c->store));
		break;
	case REMAPPR_CMD_COMMIT_CONFIG:
		status = h_commit(c);
		break;
	case REMAPPR_CMD_ROLLBACK_CONFIG:
		status = store_status(remappr_config_store_rollback(c->store));
		break;
	case REMAPPR_CMD_READ_CONFIG_CHUNK:
		status = h_read_chunk(c, arg, arg_len, data, dcap, &dlen);
		break;
#ifdef CONFIG_REMAPPR_PROFILE_SLOTS
	case REMAPPR_CMD_GET_PROFILE_STATUS:
		status = h_profile_status(c, data, dcap, &dlen);
		break;
	case REMAPPR_CMD_SELECT_PROFILE:
	case REMAPPR_CMD_CLEAR_PROFILE:
		status = h_profile_op(c, cmd, arg, arg_len);
		break;
#endif
	case REMAPPR_CMD_GET_CAPABILITIES:
		status = h_capabilities(c, data, dcap, &dlen);
		break;
	case REMAPPR_CMD_SET_RGB:
		status = h_set_rgb(c, arg, arg_len);
		break;
	case REMAPPR_CMD_SET_BASE_LAYER:
		status = h_set_base_layer(c, arg, arg_len);
		break;
	case REMAPPR_CMD_GET_LAYER_STATE:
		status = h_layer_state(c, data, dcap, &dlen);
		break;
#ifdef CONFIG_REMAPPR_DIAGNOSTICS
	case REMAPPR_CMD_GET_DIAGNOSTICS:
		status = h_diagnostics(c, data, dcap, &dlen);
		break;
#endif
#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	case REMAPPR_CMD_CONTROL_AUTH_BEGIN:
		status = h_auth_begin(c, data, dcap, &dlen);
		break;
	case REMAPPR_CMD_CONTROL_AUTH_FINISH:
		status = h_auth_finish(c, arg, arg_len);
		break;
#endif
	default:
		status = REMAPPR_CTRL_ERR_CMD;
		break;
	}

	resp[0] = cmd;
	resp[1] = seq;
	resp[2] = status;
	resp[3] = 0;
	wr_u16(&resp[4], dlen);
	return REMAPPR_CONTROL_RESP_HDR_LEN + dlen;
}

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
/* Plaintext entry for an auth-aware transport. Reads and the handshake pass
 * through; a mutating (or unknown) verb is refused with ERR_AUTH — it must
 * arrive sealed (remappr_control_dispatch_sealed), which proves possession of
 * the bonded identity. With no session wired this is a transparent pass-through,
 * so a transport may call it unconditionally. The auto-enforcing gate cannot
 * live in remappr_control_dispatch itself: that entry must stay byte-for-byte
 * the pre-auth router so no-auth builds are unaffected, hence a thin wrapper. */
size_t remappr_control_dispatch_gated(struct remappr_control *c,
				      const uint8_t *req, size_t req_len,
				      uint8_t *resp, size_t resp_cap)
{
	if (req_len >= REMAPPR_CONTROL_REQ_HDR_LEN &&
	    resp_cap >= REMAPPR_CONTROL_RESP_HDR_LEN &&
	    c->auth != NULL && !cmd_open_plaintext(req[0])) {
		resp[0] = req[0];
		resp[1] = req[1];
		resp[2] = REMAPPR_CTRL_ERR_AUTH;
		resp[3] = 0;
		wr_u16(&resp[4], 0);
		return REMAPPR_CONTROL_RESP_HDR_LEN;
	}
	return remappr_control_dispatch(c, req, req_len, resp, resp_cap);
}
#endif /* CONFIG_REMAPPR_CONTROL_AUTH */

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
/* Scratch for the opened inner request and the inner response before sealing.
 * Sized well above the 64-byte control transport frame; an inner verb whose
 * payload would exceed it gets ERR_ARG (dcap too small) rather than a silent
 * truncation. Both buffers live on the dispatch thread's stack. */
#define REMAPPR_CONTROL_SEALED_SCRATCH 192U

size_t remappr_control_dispatch_sealed(struct remappr_control *c,
				       const uint8_t *env, size_t env_len,
				       uint8_t *resp, size_t resp_cap)
{
	if (c->auth == NULL || resp_cap < REMAPPR_CONTROL_RESP_HDR_LEN) {
		return 0;
	}

	uint8_t plain[REMAPPR_CONTROL_SEALED_SCRATCH];
	size_t plain_len = 0;

	/* Open proves the frame came from the bonded identity and is not a replay.
	 * Any failure -> short plaintext ERR_AUTH: there is no trusted inner
	 * cmd/seq to echo, and a forged or stale frame earns no sealed reply. */
	if (remappr_control_auth_open(c->auth, env, env_len, plain, sizeof(plain),
				      &plain_len) != REMAPPR_CTRL_AUTH_OK) {
		resp[0] = 0;
		resp[1] = 0;
		resp[2] = REMAPPR_CTRL_ERR_AUTH;
		resp[3] = 0;
		wr_u16(&resp[4], 0);
		return REMAPPR_CONTROL_RESP_HDR_LEN;
	}

	/* Possession is proven: route the inner plaintext verb through the raw,
	 * UNGATED dispatch — mutating verbs are authorized on this path. */
	uint8_t iresp[REMAPPR_CONTROL_SEALED_SCRATCH];
	size_t ilen = remappr_control_dispatch(c, plain, plain_len, iresp,
					       sizeof(iresp));

	if (ilen == 0) {
		/* Inner frame too short for the raw dispatch to parse: it is
		 * authenticated but malformed -> a sealed ERR_ARG reply. */
		iresp[0] = (plain_len >= 1) ? plain[0] : 0U;
		iresp[1] = (plain_len >= 2) ? plain[1] : 0U;
		iresp[2] = REMAPPR_CTRL_ERR_ARG;
		iresp[3] = 0;
		wr_u16(&iresp[4], 0);
		ilen = REMAPPR_CONTROL_RESP_HDR_LEN;
	}

	size_t sealed_len = 0;

	if (remappr_control_auth_seal(c->auth, iresp, ilen, resp, resp_cap,
				      &sealed_len) != REMAPPR_CTRL_AUTH_OK) {
		/* The inner reply is too large to seal into the transport frame (e.g. a
		 * sealed READ_CONFIG_CHUNK asking for more than the sealed budget). Seal
		 * a short ERR_ARG instead so the host gets a definite error rather than
		 * silence, and can retry with a smaller request. The error frame is the
		 * minimum response header, so it always fits where a reply did not. */
		uint8_t err[REMAPPR_CONTROL_RESP_HDR_LEN];

		err[0] = iresp[0];
		err[1] = iresp[1];
		err[2] = REMAPPR_CTRL_ERR_ARG;
		err[3] = 0;
		wr_u16(&err[4], 0);

		if (remappr_control_auth_seal(c->auth, err, sizeof(err), resp, resp_cap,
					      &sealed_len) != REMAPPR_CTRL_AUTH_OK) {
			return 0; /* resp_cap too small even for a sealed error */
		}
	}
	return sealed_len;
}
#endif /* CONFIG_REMAPPR_CONTROL_AUTH */
