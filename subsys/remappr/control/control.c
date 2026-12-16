/*
 * Remappr control protocol — request/response dispatch core (see
 * subsys/remappr/control/include/remappr/control.h). Pure C, fully bounds-checked, so it is
 * unit-tested on native_sim end-to-end with a RAM-backed config store.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#if defined(CONFIG_REMAPPR_BOOTLOADER)
#include <errno.h>
#include <remappr/bootloader.h> /* FW_GET_INFO, ENTER_BOOTLOADER */
#endif
#include <remappr/function.h>
#include <remappr/control.h>
#include <remappr/config_blob.h> /* §17 private-macro redaction on read-back */
#include "control_preserve.h"
#if defined(CONFIG_REMAPPR_CONTROL_PRESERVE)
#include <remappr/config_preserve.h> /* header CRC of a redacted read-back */
#endif
#include <remappr/link_profile.h> /* §8 N6: firmware-owned knob-range limits export */
#include <remappr/byte_order.h>
#include <remappr/node_uid.h> /* GET_PERSONALITY_MAP uid tail (§3.4) */
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
#include <remappr/cluster.h>
#endif
#include <remappr/hid_report.h> /* REMAPPR_KBD_USAGE_MAX behind REMAPPR_FEAT_KBD_EXT */
#if IS_ENABLED(CONFIG_REMAPPR_IDENTITY)
#include <remappr/identity.h>
#include <remappr/role.h> /* identity RELAYS flag on a dongle */
#endif
#if IS_ENABLED(CONFIG_REMAPPR_IDENTITY) && IS_ENABLED(CONFIG_REMAPPR_NODE_BUS)
#include <remappr/node_bus.h> /* identity COORDINATOR flag */
#endif

#include <string.h>

#ifdef CONFIG_REMAPPR_CONTROL_NS_JOYSTICK
#include "control_joystick.h"
#endif
#ifdef CONFIG_REMAPPR_PART_SETTINGS
#include "control_sensor.h"
#endif
#ifdef CONFIG_REMAPPR_HOST_VALUES
#include <remappr/host_values.h>
#include "control_host.h"
#endif
#ifdef CONFIG_REMAPPR_CONTROL_NS_CLUSTER
#include <remappr/cluster_ns.h>
#include "control_cluster.h"
#endif

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
#include <remappr/control_auth.h>
#include <remappr/crypto_core.h> /* remappr_crypto_ct_equal: timing-safe §6.3 UCH compare */
#endif

#ifdef CONFIG_REMAPPR_REPORT_RATE
#include <remappr/report_rate.h> /* §7.4 clamp policy for GET_RATE_LIMITS/SET_REPORT_RATE */
#endif

#if defined(CONFIG_REMAPPR_RELAY_TIMING)
#include <remappr/relay_timing.h> /* GET_RELAY_TIMING (link speed plan S3) */
#endif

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

void remappr_control_add_features(struct remappr_control *c, uint32_t bits)
{
	c->features_extra |= bits;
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
	if (store != NULL) {
		ctrl_preserve_attach(store);
	}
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

void remappr_control_set_profile_cmd(struct remappr_control *c,
				     remappr_control_profile_cmd_fn cmd)
{
	c->profile_cmd = cmd;
}

#if defined(CONFIG_REMAPPR_CONTROL_NS_RGB)
void remappr_control_set_rgb_handler(struct remappr_control *c,
				     remappr_control_rgb_fn fn, void *user)
{
	c->rgb = fn;
	c->rgb_user = user;
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_HAPTIC)
void remappr_control_set_haptic_handler(struct remappr_control *c,
					remappr_control_haptic_fn fn, void *user)
{
	c->haptic = fn;
	c->haptic_user = user;
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_DISPLAY)
void remappr_control_set_display_handler(struct remappr_control *c,
					 remappr_control_display_fn fn,
					 void *user)
{
	c->display = fn;
	c->display_user = user;
}
#endif

void remappr_control_set_err_counters_source(struct remappr_control *c,
					     remappr_control_err_counters_fn fn,
					     void *user)
{
	c->err_counters = fn;
	c->err_counters_user = user;
}

#if defined(CONFIG_REMAPPR_CONTROL_NS_CLUSTER_DIAG)
void remappr_control_set_cluster_diag_source(struct remappr_control *c,
					     remappr_control_cluster_diag_fn fn,
					     void *user)
{
	c->cluster_diag = fn;
	c->cluster_diag_user = user;
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_LAYER)
void remappr_control_set_layer_ops(struct remappr_control *c,
				   const struct remappr_control_layer_ops *ops,
				   void *user)
{
	c->layer_ops = ops;
	c->layer_user = user;
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_UNICODE)
// pattern-check: skip — setter mirroring set_keymap_ops, no abstraction
void remappr_control_set_unicode_ops(struct remappr_control *c,
				     const struct remappr_control_unicode_ops *ops,
				     void *user)
{
	c->unicode_ops = ops;
	c->unicode_user = user;
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_KEYMAP)
void remappr_control_set_keymap_ops(struct remappr_control *c,
				    const struct remappr_control_keymap_ops *ops,
				    void *user)
{
	c->keymap_ops = ops;
	c->keymap_user = user;
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_MOUSE)
void remappr_control_set_mouse_ops(struct remappr_control *c,
				   const struct remappr_control_mouse_ops *ops,
				   void *user)
{
	c->mouse_ops = ops;
	c->mouse_user = user;
}
#endif

#ifdef CONFIG_REMAPPR_REPORT_RATE
// pattern-check: skip trivial wired-ops setter mirroring set_mouse_ops, no abstraction
void remappr_control_set_rate_ops(struct remappr_control *c,
				  const struct remappr_control_rate_ops *ops,
				  void *user)
{
	c->rate_ops = ops;
	c->rate_user = user;
}
#endif

#ifdef CONFIG_REMAPPR_INPUT_LAYOUT
// pattern-check: skip trivial wired-ops setter mirroring set_mouse_ops, no abstraction
void remappr_control_set_input_ops(struct remappr_control *c,
				   const struct remappr_input_layout_ops *ops,
				   void *user)
{
	c->input_ops = ops;
	c->input_user = user;
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_UNPAIR)
void remappr_control_set_unpair(struct remappr_control *c,
				remappr_control_unpair_fn fn, void *user)
{
	c->unpair = fn;
	c->unpair_user = user;
}
#endif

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

	if (dcap < 16) {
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

/* A committed config the device could not activate must not stay active: put
 * the previous config back in the store and run it again, so the device keeps
 * what worked and the next boot does too (instead of booting a config that
 * fails, or reseeding over the user's last good one). */
static void revert_failed_commit(struct remappr_control *c)
{
	const uint8_t *buf;
	size_t len;

	/* A failed revert (flash error) still leaves the store's RAM view on the
	 * previous slot or on none; the reply to the host is ERR_ACTIVATE anyway. */
	(void)remappr_config_store_revert_commit(c->store);
	if (remappr_config_store_active(c->store, &buf, &len) != REMAPPR_STORE_OK) {
		return; /* first-ever config: the device stays on its defaults */
	}
	/* The previous config activated before; if it no longer does, the
	 * activate hook has already fallen back to the defaults. */
	(void)c->activate(c->activate_user, buf, len);
}

static uint8_t h_commit(struct remappr_control *c)
{
	int rc = remappr_config_store_commit(c->store);

	if (rc != REMAPPR_STORE_OK) {
		uint8_t st = ctrl_preserve_status(store_status(rc));

		ctrl_preserve_commit_failed(c->store);
		return st;
	}
	ctrl_preserve_end();
	if (c->activate != NULL) {
		const uint8_t *buf;
		size_t len;

		if (remappr_config_store_active(c->store, &buf, &len) !=
		    REMAPPR_STORE_OK) {
			return REMAPPR_CTRL_ERR_STATE;
		}
		if (c->activate(c->activate_user, buf, len) != 0) {
			revert_failed_commit(c);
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
	/* §6 N5b: same reasoning for the cluster PSK. This verb is unsealed, and the
	 * key authenticates election/roster messages — a host that could read it
	 * could forge them. The table header stays, only the key bytes go. */
	remappr_config_redact_cluster_psk(buf, len, off, data, n);
#if defined(CONFIG_REMAPPR_CONTROL_PRESERVE)
	/* The real CRC is linear in the secret bits; show the redacted view's. */
	remappr_config_redact_header_crc(buf, len, off, data, n);
#endif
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

	if (c->profile_cmd != NULL) {
		return c->profile_cmd(cmd == REMAPPR_CMD_SELECT_PROFILE, idx) == 0
			       ? REMAPPR_CTRL_OK
			       : REMAPPR_CTRL_ERR_STATE;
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

#if defined(CONFIG_REMAPPR_CONTROL_NS_RGB)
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
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_HAPTIC)
/* HAPTIC_PULSE: arg = effect,intensity,u16 duration_ms. Forward the decoded
 * trigger to the wired handler (which floods it cluster-wide, §7/§18). */
static uint8_t h_haptic(struct remappr_control *c, const uint8_t *arg,
			uint16_t arg_len)
{
	if (c->haptic == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < REMAPPR_CONTROL_HAPTIC_ARGLEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	if (c->haptic(c->haptic_user, arg[0], arg[1],
		      (uint16_t)arg[2] | ((uint16_t)arg[3] << 8)) != 0) {
		return REMAPPR_CTRL_ERR_INVALID; /* e.g. unknown effect */
	}
	return REMAPPR_CTRL_OK;
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_DISPLAY)
/* SET_DISPLAY: arg = raw DISPLAY_DATA body (slot,flags,len,text). The wired
 * handler decodes + floods it (§7/§18); the core only checks the fixed header
 * is present so a truncated frame is ERR_ARG, not a handler decode error. */
static uint8_t h_set_display(struct remappr_control *c, const uint8_t *arg,
			     uint16_t arg_len)
{
	if (c->display == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < REMAPPR_CONTROL_DISPLAY_MIN_ARGLEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	if (c->display(c->display_user, arg, arg_len) != 0) {
		return REMAPPR_CTRL_ERR_INVALID; /* bad slot / oversized text */
	}
	return REMAPPR_CTRL_OK;
}
#endif

#if defined(CONFIG_REMAPPR_RELAY_TIMING)
/* GET_RELAY_TIMING (link speed plan S3): one leg's counters, cleared after
 * reading when flags bit0 is set. A leg this device never sees reads n = 0. */
static uint8_t h_relay_timing(const uint8_t *arg, uint16_t arg_len, uint8_t *data,
			      size_t dcap, uint16_t *dlen)
{
	if (arg_len < REMAPPR_RELAY_TIMING_ARG_LEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	size_t n = remappr_relay_timing_encode(
		arg[0], (arg[1] & REMAPPR_RELAY_TIMING_FLAG_CLEAR) != 0U, data, dcap);

	if (n == 0U) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	*dlen = (uint16_t)n;
	return REMAPPR_CTRL_OK;
}
#endif

/* GET_ERROR_COUNTERS (§20): encode the wired source's snapshot — version,
 * validity flags, then the free-running counters (LE), then the relay tail
 * when the source has one and the reply has room for it (a sealed single-frame
 * reply does not: the tail is then left out, its flag clear). */
static uint8_t h_err_counters(struct remappr_control *c, uint8_t *data,
			      size_t dcap, uint16_t *dlen)
{
	if (c->err_counters == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (dcap < REMAPPR_CONTROL_ERR_COUNTERS_LEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	struct remappr_control_err_counters ec = {0};

	if (c->err_counters(c->err_counters_user, &ec) != 0) {
		return REMAPPR_CTRL_ERR_STATE;
	}
	bool relay = ec.relay_valid &&
		     dcap >= REMAPPR_CONTROL_ERR_COUNTERS_LEN +
				     REMAPPR_CONTROL_ERR_RELAY_TAIL_LEN;

	data[0] = 1U; /* reply format version */
	data[1] = (ec.radio_valid ? REMAPPR_CONTROL_ERR_F_RADIO_VALID : 0U) |
		  (relay ? REMAPPR_CONTROL_ERR_F_RELAY_VALID : 0U);
	wr_u32(&data[2], ec.mic_fail);
	wr_u16(&data[6], ec.tx_chan_fail);
	wr_u16(&data[8], ec.link_resync);
	*dlen = REMAPPR_CONTROL_ERR_COUNTERS_LEN;
	if (!relay) {
		return REMAPPR_CTRL_OK;
	}
	for (size_t i = 0; i < REMAPPR_RELAY_STAT_COUNT; i++) {
		wr_u16(&data[*dlen], ec.relay[i]);
		*dlen += 2U;
	}
	return REMAPPR_CTRL_OK;
}

#if defined(CONFIG_REMAPPR_CONTROL_NS_CLUSTER_DIAG)
/* GET_CLUSTER_DIAG (§N4b-3): encode the wired cluster snapshot — this node's role
 * then each node-bus peer's role status. Read-only, plaintext-open. */
static uint8_t h_cluster_diag(struct remappr_control *c, uint8_t *data,
			      size_t dcap, uint16_t *dlen)
{
	if (c->cluster_diag == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}

	struct remappr_control_cluster_diag d = {0};

	if (c->cluster_diag(c->cluster_diag_user, &d) != 0) {
		return REMAPPR_CTRL_ERR_STATE;
	}

	uint8_t n = d.peer_count;

	if (n > REMAPPR_CONTROL_CLUSTER_DIAG_MAX_PEERS) {
		n = REMAPPR_CONTROL_CLUSTER_DIAG_MAX_PEERS;
	}

	size_t need = REMAPPR_CONTROL_CLUSTER_DIAG_HDR_LEN +
		      (size_t)n * REMAPPR_CONTROL_CLUSTER_DIAG_PEER_LEN;

#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c: reserve the mode-A drop-counter tail (appended after the peers). */
	need += REMAPPR_CONTROL_CLUSTER_DIAG_TAIL_LEN;
#endif

	if (dcap < need) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	data[0] = 1U; /* reply format version */
	data[1] = d.local_role ? 1U : 0U;
	data[2] = d.local_flags;
	wr_u16(&data[3], d.local_term);
	data[5] = n;

	uint8_t *p = &data[REMAPPR_CONTROL_CLUSTER_DIAG_HDR_LEN];

	for (uint8_t i = 0; i < n; i++) {
		const struct remappr_control_cluster_peer *pe = &d.peers[i];
		uint8_t pf = 0;

		if (pe->ready) {
			pf |= REMAPPR_CONTROL_CLUSTER_PEER_F_READY;
		}
		if (pe->seen) {
			pf |= REMAPPR_CONTROL_CLUSTER_PEER_F_SEEN;
		}
		p[0] = pf;
		p[1] = pe->role ? 1U : 0U;
		wr_u16(&p[2], pe->term);
		p[4] = pe->hb_flags;
		p += REMAPPR_CONTROL_CLUSTER_DIAG_PEER_LEN;
	}

#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD)
	/* §N4c mode-A drop-counter tail (append-only; a reader stops at peer_count). */
	wr_u32(&p[0], d.modea_drops_no_node);
	wr_u32(&p[4], d.modea_drops_oob);
#endif

	*dlen = (uint16_t)need;
	return REMAPPR_CTRL_OK;
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_UNPAIR)
/* UNPAIR_RADIO: forget the bonded dongle and re-arm for a fresh pair (P1 node
 * re-pair). Owner-sealed + mutating, so this handler only ever runs on the
 * sealed path; the plaintext gate already turned a cleartext request into
 * ERR_AUTH. A non-zero hook result (e.g. the link queue is full) is ERR_STATE. */
static uint8_t h_unpair(struct remappr_control *c)
{
	if (c->unpair == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (c->unpair(c->unpair_user) != 0) {
		return REMAPPR_CTRL_ERR_STATE;
	}
	return REMAPPR_CTRL_OK;
}
#endif

#if defined(CONFIG_REMAPPR_BOOTLOADER)
/* FW_GET_INFO (firmware update plan, phase 1a): identity, versions and update
 * routes as a paged record list (remappr/bootloader.h). */
static uint8_t h_fw_info(const uint8_t *arg, uint16_t arg_len, uint8_t *data,
			 size_t dcap, uint16_t *dlen)
{
	int n = remappr_fw_info_page(arg, arg_len, data, dcap);

	if (n < 0) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	*dlen = (uint16_t)n;
	return REMAPPR_CTRL_OK;
}

/* ENTER_BOOTLOADER: owner-sealed + mutating, so this runs on the sealed path
 * only. The reply goes out before the reboot. */
static uint8_t h_enter_bootloader(const uint8_t *arg, uint16_t arg_len)
{
	int err = remappr_fw_enter_cmd(arg, arg_len);

	return err == 0 ? REMAPPR_CTRL_OK
	       : err == -EINVAL ? REMAPPR_CTRL_ERR_ARG
				: REMAPPR_CTRL_ERR_STATE;
}
#endif

#if defined(CONFIG_REMAPPR_FW_SLOT)
/* The FW verbs (phase 2): the reply rides with a refusal too (FW_WRITE's
 * resume point, FW_APPLY's reason). */
static uint8_t h_fw(uint8_t cmd, const uint8_t *arg, uint16_t arg_len, uint8_t *data,
		    size_t dcap, uint16_t *dlen)
{
	size_t n = 0;
	int err = remappr_fw_cmd((enum remappr_fw_op)(cmd - REMAPPR_CMD_FW_BEGIN), arg, arg_len,
				 data, dcap, &n);

	*dlen = (uint16_t)n;
	return err == 0 ? REMAPPR_CTRL_OK
	       : err == -EINVAL ? REMAPPR_CTRL_ERR_ARG
				: REMAPPR_CTRL_ERR_STATE;
}
BUILD_ASSERT(REMAPPR_CMD_FW_ABORT - REMAPPR_CMD_FW_BEGIN == REMAPPR_FW_OP_ABORT,
	     "FW verb numbers follow enum remappr_fw_op");
#endif

/* GET_CAPABILITIES: a u32 bitmask of the optional verbs this node serves, so
 * the app probes once instead of trial-and-erroring each command. CONFIG is
 * always set (the store is mandatory); the rest mirror the wired handlers. */
static uint8_t h_capabilities(struct remappr_control *c, uint8_t *data,
			      size_t dcap, uint16_t *dlen)
{
	uint32_t caps = REMAPPR_CTRL_VERB_CAP_CONFIG;

	if (c->profiles != NULL) {
		caps |= REMAPPR_CTRL_VERB_CAP_PROFILES;
	}
#if defined(CONFIG_REMAPPR_CONTROL_NS_RGB)
	if (c->rgb != NULL) {
		caps |= REMAPPR_CTRL_VERB_CAP_RGB;
	}
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_HAPTIC)
	if (c->haptic != NULL) {
		caps |= REMAPPR_CTRL_VERB_CAP_HAPTIC;
	}
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_DISPLAY)
	if (c->display != NULL) {
		caps |= REMAPPR_CTRL_VERB_CAP_DISPLAY;
	}
#endif
	if (c->err_counters != NULL) {
		caps |= REMAPPR_CTRL_VERB_CAP_ERR_COUNTERS;
	}
#if defined(CONFIG_REMAPPR_CONTROL_NS_CLUSTER_DIAG)
	if (c->cluster_diag != NULL) {
		caps |= REMAPPR_CTRL_VERB_CAP_CLUSTER_DIAG;
	}
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_LAYER)
	if (c->layer_ops != NULL) {
		caps |= REMAPPR_CTRL_VERB_CAP_LAYERS;
	}
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_KEYMAP)
	if (c->keymap_ops != NULL) {
		caps |= REMAPPR_CTRL_VERB_CAP_KEYMAP;
	}
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_UNICODE)
	if (c->unicode_ops != NULL) {
		caps |= REMAPPR_CTRL_VERB_CAP_UNICODE;
	}
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_MOUSE)
	if (c->mouse_ops != NULL) {
		caps |= REMAPPR_CTRL_VERB_CAP_MOUSE;
	}
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_JOYSTICK)
	if (c->joystick_ops != NULL) {
		caps |= REMAPPR_CTRL_VERB_CAP_JOYSTICK;
	}
#endif
#ifdef CONFIG_REMAPPR_PART_SETTINGS
	if (c->sensor_ops != NULL) {
		caps |= REMAPPR_CTRL_VERB_CAP_SENSOR;
	}
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_UNPAIR)
	if (c->unpair != NULL) {
		caps |= REMAPPR_CTRL_VERB_CAP_PAIRING;
	}
#endif
#ifdef CONFIG_REMAPPR_DIAGNOSTICS
	if (c->diag != NULL) {
		caps |= REMAPPR_CTRL_VERB_CAP_DIAGNOSTICS;
	}
#endif
#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	if (c->auth != NULL) {
		caps |= REMAPPR_CTRL_VERB_CAP_AUTH;
	}
#endif

	if (dcap < 4) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	wr_u32(data, caps);
	*dlen = 4;
	return REMAPPR_CTRL_OK;
}

#if defined(CONFIG_REMAPPR_CONTROL_NS_LAYER)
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
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_UNICODE)
/* GET_UNICODE_MODE data: u8 mode | u8 supported bitmask (§5.2-E). */
static uint8_t h_unicode_get(struct remappr_control *c, uint8_t *data,
			     size_t dcap, uint16_t *dlen)
{
	if (c->unicode_ops == NULL || c->unicode_ops->get == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (dcap < REMAPPR_CONTROL_UNICODE_MODE_LEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	/* Pre-zeroed so an op that skips a field leaks no stale reply bytes. */
	memset(data, 0, REMAPPR_CONTROL_UNICODE_MODE_LEN);
	c->unicode_ops->get(c->unicode_user, &data[0], &data[1]);
	*dlen = REMAPPR_CONTROL_UNICODE_MODE_LEN;
	return REMAPPR_CTRL_OK;
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_UNICODE)
/* SET_UNICODE_MODE: arg[0] = mode. A method this node cannot type comes back
 * non-zero and maps to ERR_ARG — typing an unknown sequence at a host would
 * inject garbage, so the node refuses rather than guesses. */
static uint8_t h_unicode_set(struct remappr_control *c, const uint8_t *arg,
			     uint16_t arg_len)
{
	if (c->unicode_ops == NULL || c->unicode_ops->set == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < REMAPPR_CONTROL_SET_UNICODE_MODE_ARGLEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	if (c->unicode_ops->set(c->unicode_user, arg[0]) != 0) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	return REMAPPR_CTRL_OK;
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_LAYER)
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
	memset(data, 0, REMAPPR_CONTROL_LAYER_STATE_LEN); /* as in h_unicode_get */
	c->layer_ops->get_state(c->layer_user, &data[0], &data[1], &data[2]);
	*dlen = REMAPPR_CONTROL_LAYER_STATE_LEN;
	return REMAPPR_CTRL_OK;
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_KEYMAP) || defined(CONFIG_REMAPPR_INPUT_LAYOUT)
/* How many reply-data bytes a paged layout read may fill. @p frag_ok picks the
 * packing budget: on a FRAGMENTABLE transport (the plaintext universal path,
 * incl. the dongle relay §9.2) the whole caller buffer, which the transport
 * §9.2-splits; on the SEALED path the AEAD reply cannot span frames, so one
 * on-air frame: the frame minus the [0xE2][0xE1] tags, the AEAD envelope
 * (counter + tag), the sealed response UCH and the inner response header — 28 B,
 * i.e. one 16-B key entry per round-trip. (Budgeting only the plaintext overhead
 * let two entries through: a 73 B sealed frame that the transport then
 * fragmented, stamping FRAG flags into the counter and ciphertext.) */
static size_t layout_read_budget(size_t dcap, bool frag_ok)
{
#if defined(CONFIG_REMAPPR_CONTROL_AUTH)
	size_t frame_budget = REMAPPR_CONTROL_FRAME_CAP - 2U -
			      REMAPPR_CTRL_AUTH_ENVELOPE_OVERHEAD - REMAPPR_UCH_LEN -
			      REMAPPR_CONTROL_RESP_HDR_LEN;
#else
	size_t frame_budget = REMAPPR_CONTROL_FRAME_CAP - 1U - REMAPPR_UCH_LEN -
			      REMAPPR_CONTROL_RESP_HDR_LEN; /* no sealed path built */
#endif
	if (frag_ok) {
		return dcap;
	}
	return dcap < frame_budget ? dcap : frame_budget;
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_KEYMAP)
/* GET_KEY_LAYOUT (§5.3): the physical layout from position `start` (arg u16 LE,
 * default 0). Data: u16 total | u16 start | u8 count | count x keymap_pos.
 *
 * @p frag_ok picks the packing budget. On a FRAGMENTABLE transport (the plaintext
 * universal path, incl. the dongle relay §9.2) fill the whole caller buffer (dcap)
 * so a board's whole matrix ships as ONE FRAG chain in a single host round-trip —
 * the fix that makes a behind-dongle layout read as fast as direct USB, instead of
 * N single-frame chunk round-trips. On the SEALED path the AEAD reply cannot span
 * frames, so cap to a single on-air frame (the host still re-issues with
 * start += count). Either way the host loops until start >= total, so a board with
 * more keys than one dispatch buffer holds simply takes another round-trip. */
static uint8_t h_key_layout(struct remappr_control *c, const uint8_t *arg,
			    uint16_t arg_len, uint8_t *data, size_t dcap,
			    uint16_t *dlen, bool frag_ok)
{
	if (c->keymap_ops == NULL || c->keymap_ops->count == NULL ||
	    c->keymap_ops->get == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}

	uint16_t total = c->keymap_ops->count(c->keymap_user);
	uint16_t start = (arg_len >= 2U) ? rd_u16(arg) : 0U;
	size_t budget = layout_read_budget(dcap, frag_ok);

	if (budget < REMAPPR_CONTROL_KEY_LAYOUT_HDR_LEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	size_t fit = (budget - REMAPPR_CONTROL_KEY_LAYOUT_HDR_LEN) /
		     REMAPPR_CONTROL_KEY_LAYOUT_ENTRY_LEN;
	size_t remaining = (start < total) ? (size_t)(total - start) : 0U;

	if (fit == 0U && remaining > 0U) {
		return REMAPPR_CTRL_ERR_ARG; /* buffer too small for even one entry */
	}
	if (fit > UINT8_MAX) {
		fit = UINT8_MAX; /* the count rides one byte on the wire */
	}

	size_t count = remaining < fit ? remaining : fit;

	wr_u16(&data[0], total);
	wr_u16(&data[2], start);
	data[4] = (uint8_t)count;

	uint8_t *p = &data[REMAPPR_CONTROL_KEY_LAYOUT_HDR_LEN];

	for (size_t i = 0; i < count; i++) {
		struct remappr_keymap_pos pos = {0};

		if (c->keymap_ops->get(c->keymap_user, (uint16_t)(start + i),
				       &pos) != 0) {
			return REMAPPR_CTRL_ERR_ARG; /* count() over-reported total */
		}
		wr_u16(&p[0], pos.keycode);
		wr_u16(&p[2], pos.x);
		wr_u16(&p[4], pos.y);
		wr_u16(&p[6], pos.w);
		wr_u16(&p[8], pos.h);
		wr_u16(&p[10], pos.rotation);
		wr_u16(&p[12], pos.rotx);
		wr_u16(&p[14], pos.roty);
		p += REMAPPR_CONTROL_KEY_LAYOUT_ENTRY_LEN;
	}

	*dlen = (uint16_t)(REMAPPR_CONTROL_KEY_LAYOUT_HDR_LEN +
			   count * REMAPPR_CONTROL_KEY_LAYOUT_ENTRY_LEN);
	return REMAPPR_CTRL_OK;
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_KEYMAP)
/* GET_BEHAVIORS: one page of the image's behaviors from entry arg[0] (default
 * 0), packed into the same budget as GET_KEY_LAYOUT. */
static uint8_t h_behaviors(struct remappr_control *c, const uint8_t *arg,
			   uint16_t arg_len, uint8_t *data, size_t dcap,
			   uint16_t *dlen, bool frag_ok)
{
	if (c->keymap_ops == NULL || c->keymap_ops->behaviors == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}

	const uint8_t start = (arg_len >= 1U) ? arg[0] : 0U;
	const int n = c->keymap_ops->behaviors(c->keymap_user, start, data,
					       layout_read_budget(dcap, frag_ok));

	if (n < 0) {
		return REMAPPR_CTRL_ERR_ARG; /* buffer too small for one entry */
	}
	*dlen = (uint16_t)n;
	return REMAPPR_CTRL_OK;
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_KEYMAP)
/* GET_TABLE_LIMITS / GET_OP_SUPPORT: one page from record arg u16 (default 0). */
static uint8_t h_kbd_paged(int (*fn)(void *, uint16_t, uint8_t *, size_t), void *user,
			   const uint8_t *arg, uint16_t arg_len, uint8_t *data,
			   size_t dcap, uint16_t *dlen, bool frag_ok)
{
	if (fn == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}

	const uint16_t start = (arg_len >= 2U) ? rd_u16(arg) : 0U;
	const int n = fn(user, start, data, layout_read_budget(dcap, frag_ok));

	if (n < 0) {
		return REMAPPR_CTRL_ERR_ARG; /* buffer too small for one record */
	}
	*dlen = (uint16_t)n;
	return REMAPPR_CTRL_OK;
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_KEYMAP)
/* GET_KEYMAP_BOUNDS (§5.4): the layer capacity, defined-layer count and position
 * count, so the app knows how many layers it may fill within the compiled
 * budget. Served only when keymap ops with a bounds fn are wired. */
static uint8_t h_keymap_bounds(struct remappr_control *c, uint8_t *data,
			       size_t dcap, uint16_t *dlen)
{
	if (c->keymap_ops == NULL || c->keymap_ops->bounds == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (dcap < REMAPPR_CONTROL_KEYMAP_BOUNDS_LEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	uint8_t max_layers = 0;
	uint8_t active_layers = 0;
	uint16_t num_positions = 0;

	c->keymap_ops->bounds(c->keymap_user, &max_layers, &active_layers,
			      &num_positions);
	data[0] = max_layers;
	data[1] = active_layers;
	wr_u16(&data[2], num_positions);
	*dlen = REMAPPR_CONTROL_KEYMAP_BOUNDS_LEN;
	return REMAPPR_CTRL_OK;
}
#endif

#ifdef CONFIG_REMAPPR_INPUT_LAYOUT
/* GET_INPUT_LAYOUT (input-layout plan §2): every input of the device from
 * `start` (arg u16 LE, default 0), packed by the lib pager under the same
 * budget rule as GET_KEY_LAYOUT. ERR_ARG when not even one entry fits or the
 * source over-reports its count. */
static uint8_t h_input_layout(struct remappr_control *c, const uint8_t *arg,
			      uint16_t arg_len, uint8_t *data, size_t dcap,
			      uint16_t *dlen, bool frag_ok)
{
	if (c->input_ops == NULL || c->input_ops->count == NULL ||
	    c->input_ops->get == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}

	uint16_t start = (arg_len >= 2U) ? rd_u16(arg) : 0U;
	size_t len = 0;

	if (remappr_input_layout_page(c->input_ops, c->input_user, start, data,
				      layout_read_budget(dcap, frag_ok),
				      &len) != 0) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	*dlen = (uint16_t)len;
	return REMAPPR_CTRL_OK;
}
#endif

#ifdef CONFIG_REMAPPR_DIAGNOSTICS
/* GET_DIAGNOSTICS: ask the wired source for a snapshot and serialize it. */
static uint8_t h_diagnostics(struct remappr_control *c, uint8_t *data,
			     size_t dcap, uint16_t *dlen)
{
	if (c->diag == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}

	struct remappr_diagnostics d = {0};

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
		switch (c->auth_hooks->bond_policy(c->auth_hooks->ctx, arg, bond)) {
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
#if defined(CONFIG_REMAPPR_CONTROL_PRESERVE)
	case REMAPPR_CMD_GET_CONFIG_REVISION: /* open read; the rest stay sealed */
#endif
	case REMAPPR_CMD_GET_PROFILE_STATUS:
	case REMAPPR_CMD_GET_LAYER_STATE:
	case REMAPPR_CMD_GET_UNICODE_MODE: /* open read; SET stays sealed */
#ifdef CONFIG_REMAPPR_DIAGNOSTICS
	case REMAPPR_CMD_GET_DIAGNOSTICS:
#endif
	case REMAPPR_CMD_GET_ERROR_COUNTERS:
	case REMAPPR_CMD_GET_CLUSTER_DIAG:
#if defined(CONFIG_REMAPPR_RELAY_TIMING)
	case REMAPPR_CMD_GET_RELAY_TIMING:
#endif
#ifdef CONFIG_REMAPPR_REPORT_RATE
	case REMAPPR_CMD_GET_RATE_LIMITS: /* open read; SET_REPORT_RATE stays sealed */
#endif
#if defined(CONFIG_REMAPPR_FW_SLOT)
	case REMAPPR_CMD_FW_WRITE: /* chunks: the MCUboot signature checks them */
	case REMAPPR_CMD_FW_STATUS:
	case REMAPPR_CMD_FW_ABORT:
#endif
	case REMAPPR_CMD_CONTROL_AUTH_BEGIN:
	case REMAPPR_CMD_CONTROL_AUTH_FINISH:
		return true;
	default:
		return false;
	}
}
#endif /* CONFIG_REMAPPR_CONTROL_AUTH */

/* ---- Universal (RUCP §7) read handlers — served only via the 0xE2/UCH router.
 * These are always compiled (discovery is plaintext-open and needs no crypto). ---- */

#define REMAPPR_RMBC_HEADER_LEN 20U /* RMBC container header (config_blob.h §5.1) */
#define REMAPPR_TLV_NS_DESC      1U
#define REMAPPR_TLV_LIMITS       2U
#define REMAPPR_VFLAG_SEAL    0x01U /* verb requires a sealed envelope          */
#define REMAPPR_VFLAG_MUT     0x02U /* verb mutates device state                */

static bool is_namespace_served(const struct remappr_control *c, uint8_t ns);

/* The behavior families this image built (REMAPPR_BEHAVIOR_HAS_*), behind the
 * bit that says the group is valid. */
#define CONTROL_FAMILY_FEATURES                                                         \
	(REMAPPR_FEAT_BEHAVIOR_FAMILIES |                                               \
	 (REMAPPR_BEHAVIOR_HAS_TAP_HOLD ? REMAPPR_FEAT_TAP_HOLD : 0U) |                 \
	 (REMAPPR_BEHAVIOR_HAS_COMBOS ? REMAPPR_FEAT_COMBOS : 0U) |                     \
	 (REMAPPR_BEHAVIOR_HAS_MACROS ? REMAPPR_FEAT_MACROS : 0U) |                     \
	 (REMAPPR_BEHAVIOR_HAS_SEQUENCES ? REMAPPR_FEAT_SEQUENCES : 0U) |               \
	 (REMAPPR_BEHAVIOR_HAS_UNICODE ? REMAPPR_FEAT_UNICODE : 0U) |                   \
	 (REMAPPR_BEHAVIOR_HAS_CONDITIONALS ? REMAPPR_FEAT_CONDITIONALS : 0U) |         \
	 (REMAPPR_BEHAVIOR_HAS_KEY_OVERRIDES ? REMAPPR_FEAT_KEY_OVERRIDES : 0U) |       \
	 (REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH > 0 ? REMAPPR_FEAT_MACRO_CALL : 0U))

/* The §7.4 feature bitmask of THIS device (audit 2026-11 E #31/#32): the
 * behavior-engine and behavior-family bits only where the engine runs (the
 * KEYBOARD namespace is served), each table bit only where the service that applies the table is
 * built (not the local driver: a mode-A coordinator applies TBL_SLIDER to its
 * followers' sliders), and the bits the image added itself. */
static uint32_t control_features(const struct remappr_control *c)
{
	uint32_t f = c->features_extra;

	f |= is_namespace_served(c, REMAPPR_NS_KEYBOARD)
		     ? (REMAPPR_CONTROL_FEATURES | CONTROL_FAMILY_FEATURES)
		     : 0U;
#ifdef CONFIG_REMAPPR_SLIDER_SVC /* what applies TBL_SLIDER: own or followers' sliders */
	f |= REMAPPR_FEAT_TBL_SLIDER;
#endif
#ifdef CONFIG_REMAPPR_SCREEN
	f |= REMAPPR_FEAT_TBL_DISPLAY;
#endif
#ifdef CONFIG_REMAPPR_POWER
	f |= REMAPPR_FEAT_TBL_POWER;
#endif
#ifdef CONFIG_REMAPPR_PART
	f |= REMAPPR_FEAT_TBL_SENSOR_V2;
#endif
#ifdef CONFIG_REMAPPR_CLUSTER_UPLINK
	f |= REMAPPR_FEAT_CLUSTER_MODE; /* applies the cluster_mode byte */
#endif
#if defined(CONFIG_REMAPPR_CLUSTER_UPLINK) && defined(CONFIG_REMAPPR_CLUSTER_POWER)
	f |= REMAPPR_FEAT_CLUSTER_POWER; /* applies the cluster_power byte (§5.8) */
#endif
#if defined(CONFIG_REMAPPR_NODE_BUS_POSITION_FWD) && defined(CONFIG_REMAPPR_CLUSTER)
	f |= REMAPPR_FEAT_TBL_CLUSTER_V2; /* places by the side map (§5.3) */
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_UNPAIR)
	/* The unpair key / button rides the same hook as UNPAIR_RADIO. */
	f |= (c->unpair != NULL) ? REMAPPR_FEAT_UNPAIR_ACTION : 0U;
#endif
	return f;
}

/* GET_LIMITS payload (§7.4): 16 bytes. The blob-bytes-per-chunk maxima are
 * already floored to the 16-byte flash quadword, so a host sizes
 * WRITE_CONFIG_CHUNK to them directly (never to the inner-plaintext budget). The
 * trailing u32 is the §7.4 feature bitmask; a pre-Phase-2 host that only reads
 * the first 12 bytes ignores it, and an old firmware that omits it reads as 0. */
/* REMAPPR_FEAT_KBD_EXT tells a host keys up to 0xA7 reach it. */
_Static_assert(REMAPPR_KBD_USAGE_MAX >= 0xA7U, "REMAPPR_FEAT_KBD_EXT needs usages up to 0xA7");

static uint16_t put_limits(struct remappr_control *c, uint8_t *d)
{
	size_t maxcfg = remappr_config_store_capacity(c->store);

	wr_u16(&d[0], REMAPPR_CONTROL_MAX_UNSEALED_CHUNK);
	wr_u16(&d[2], REMAPPR_CONTROL_MAX_SEALED_CHUNK);
	wr_u16(&d[4], REMAPPR_CONTROL_FRAME_CAP);
	wr_u16(&d[6], REMAPPR_CONTROL_BLOB_ALIGN);
	wr_u16(&d[8], maxcfg > 0xFFFFU ? 0xFFFFU : (uint16_t)maxcfg);
	d[10] = REMAPPR_CONTROL_MAX_OUTSTANDING;
	d[11] = 1U; /* supports_fragmentation: device emits FRAG chains (§9.2) for an
		     * oversized universal reply; the host reassembles per request_id. */
	wr_u32(&d[12], control_features(c)); /* §7.4 feature bitmask */
	return 16U;
}

static uint8_t h_limits(struct remappr_control *c, uint8_t *data, size_t dcap,
			uint16_t *dlen)
{
	if (dcap < 16U) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	*dlen = put_limits(c, data);
	return REMAPPR_CTRL_OK;
}

/* GET_LINK_LIMITS (§8, N6): export the firmware-owned link-profile knob ranges
 * so the app's profile UI cannot offer an out-of-range value. Static/const — it
 * needs no config store or capability wiring; the constraint table is compiled
 * in (lib/config_blob/link_profile.c). Layout: [u8 knob_count] then, per knob in
 * enum remappr_link_profile_knob order, { u32 min LE, u32 max LE }. */
static uint8_t h_link_limits(struct remappr_control *c, uint8_t *data, size_t dcap,
			     uint16_t *dlen)
{
	(void)c; /* limits are compiled-in; no store/session needed */

	const size_t need = 1U + (size_t)REMAPPR_LPK_COUNT * 8U;

	if (dcap < need) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	data[0] = (uint8_t)REMAPPR_LPK_COUNT;
	for (uint8_t k = 0; k < REMAPPR_LPK_COUNT; k++) {
		struct remappr_link_profile_limit lim;

		if (remappr_link_profile_limit(k, &lim) != REMAPPR_LINK_PROFILE_OK) {
			return REMAPPR_CTRL_ERR_STATE; /* compiled-in table/knob mismatch */
		}
		wr_u32(&data[1U + (size_t)k * 8U + 0U], lim.min);
		wr_u32(&data[1U + (size_t)k * 8U + 4U], lim.max);
	}
	*dlen = (uint16_t)need;
	return REMAPPR_CTRL_OK;
}

/* SUBSCRIBE_EVENTS (§7.5): OR the host's requested class mask (u32 LE arg, absent
 * = 0) into the context subscription, AND-ed to the classes this build supports;
 * reply the resulting active mask. Plaintext-open — subscriptions are ephemeral,
 * host-scoped, and touch no config or crypto state. */
static uint8_t h_subscribe_events(struct remappr_control *c, const uint8_t *arg,
				  size_t arg_len, uint8_t *data, size_t dcap,
				  uint16_t *dlen)
{
	uint32_t want = (arg_len >= 4U) ? rd_u32(arg) : 0U;

	c->event_subs |= (want & REMAPPR_CONTROL_EVENT_CLASSES_SUPPORTED);

	if (dcap < 4U) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	wr_u32(data, c->event_subs);
	*dlen = 4U;
	return REMAPPR_CTRL_OK;
}

/* UNSUBSCRIBE (§7.5): clear the given class bits (u32 LE arg; absent = clear all);
 * reply the remaining active mask. */
static uint8_t h_unsubscribe(struct remappr_control *c, const uint8_t *arg,
			     size_t arg_len, uint8_t *data, size_t dcap,
			     uint16_t *dlen)
{
	uint32_t drop = (arg_len >= 4U) ? rd_u32(arg) : 0xFFFFFFFFU;

	c->event_subs &= ~drop;

	if (dcap < 4U) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	wr_u32(data, c->event_subs);
	*dlen = 4U;
	return REMAPPR_CTRL_OK;
}

size_t remappr_control_encode_event(struct remappr_control *c, uint8_t ns,
				    uint32_t event_class, uint8_t event_id,
				    const uint8_t *payload, size_t plen,
				    uint8_t *out, size_t cap)
{
	if ((c->event_subs & event_class) == 0U) {
		return 0; /* no host subscribed to this class */
	}

	size_t need = 1U + REMAPPR_UCH_LEN + REMAPPR_CONTROL_EVENT_HDR_LEN + plen;

	if (out == NULL || plen > 0xFFFFU || cap < need) {
		return 0;
	}

	/* Outer UCH carrying the EVENT flag (unsolicited; request_id NONE; direct
	 * attach target/reserved 0). The host demuxes byte0 0xE2 then the EVENT flag. */
	out[0] = REMAPPR_CONTROL_UNIVERSAL_TAG;
	out[1] = REMAPPR_UCH_VERSION;
	out[2] = ns;
	out[3] = REMAPPR_UCH_FLAG_EVENT;
	out[4] = REMAPPR_UCH_REQUEST_ID_NONE;
	wr_u16(&out[5], 0);
	wr_u16(&out[7], 0);

	/* Inner event header: event_id | seq | u16 len | payload. */
	uint8_t *ev = &out[1 + REMAPPR_UCH_LEN];

	ev[0] = event_id;
	ev[1] = c->event_seq++;
	wr_u16(&ev[2], (uint16_t)plen);
	if (plen != 0U) {
		memcpy(&ev[REMAPPR_CONTROL_EVENT_HDR_LEN], payload, plen);
	}
	return need;
}

/* KEYBOARD is served while any of its built verb families is wired. */
static bool keyboard_served(const struct remappr_control *c)
{
	bool served = false;

	(void)c; /* every family may be built out */
#ifdef CONFIG_REMAPPR_CONTROL_NS_LAYER
	served = served || c->layer_ops != NULL;
#endif
#ifdef CONFIG_REMAPPR_CONTROL_NS_KEYMAP
	served = served || c->keymap_ops != NULL;
#endif
#ifdef CONFIG_REMAPPR_CONTROL_NS_UNICODE
	served = served || c->unicode_ops != NULL;
#endif
	return served;
}

/* LIGHTING (the §5.7 output-feedback family) likewise. */
static bool lighting_served(const struct remappr_control *c)
{
	bool served = false;

	(void)c;
#ifdef CONFIG_REMAPPR_CONTROL_NS_RGB
	served = served || c->rgb != NULL;
#endif
#ifdef CONFIG_REMAPPR_CONTROL_NS_HAPTIC
	served = served || c->haptic != NULL;
#endif
#ifdef CONFIG_REMAPPR_CONTROL_NS_DISPLAY
	served = served || c->display != NULL;
#endif
	return served;
}

/* True iff this node serves the given personality namespace right now — the
 * predicate the manifest and personality map are built from at request time
 * (§7.3/§13.4). COMMON is always served; personality namespaces follow their
 * wired handler pointer, so the manifest can never advertise a NULL handler. */
static bool is_namespace_served(const struct remappr_control *c, uint8_t ns)
{
	switch (ns) {
	case REMAPPR_NS_COMMON:   return true;
	case REMAPPR_NS_KEYBOARD: return keyboard_served(c);
#ifdef CONFIG_REMAPPR_CONTROL_NS_MOUSE
	case REMAPPR_NS_MOUSE:    return c->mouse_ops != NULL;
#endif
#ifdef CONFIG_REMAPPR_CONTROL_NS_JOYSTICK
	case REMAPPR_NS_JOYSTICK: return c->joystick_ops != NULL;
#endif
	case REMAPPR_NS_LIGHTING: return lighting_served(c);
	case REMAPPR_NS_PROFILES: return c->profiles != NULL;
#ifdef CONFIG_REMAPPR_INPUT_LAYOUT
	case REMAPPR_NS_INPUT:    return c->input_ops != NULL;
#endif
#ifdef CONFIG_REMAPPR_PART_SETTINGS
	case REMAPPR_NS_SENSOR:   return c->sensor_ops != NULL;
#endif
#ifdef CONFIG_REMAPPR_HOST_VALUES
	case REMAPPR_NS_HOST:     return c->host_ops != NULL;
#endif
#ifdef CONFIG_REMAPPR_CONTROL_NS_CLUSTER
	case REMAPPR_NS_CLUSTER:  return c->cluster_ops != NULL;
#endif
	default:                  return false;
	}
}

/* The opcodes < 16 a namespace serves, as the GET_PERSONALITY_MAP verb_mask
 * quick-look (§7.2). Only COMMON has any in Phase 1; for the rest the manifest is
 * authoritative. */
static uint16_t ns_verb_mask(uint8_t ns)
{
	if (ns == REMAPPR_NS_COMMON) {
		return (uint16_t)((1u << REMAPPR_CMD_GET_DEVICE_INFO) |
				  (1u << REMAPPR_CMD_GET_SCHEMA_VERSION) |
				  (1u << REMAPPR_CMD_GET_CAPABILITIES) |
				  (1u << REMAPPR_CMD_GET_PERSONALITY_MAP) |
				  (1u << REMAPPR_CMD_GET_MANIFEST) |
				  (1u << REMAPPR_CMD_GET_LIMITS) |
				  (1u << REMAPPR_CMD_SUBSCRIBE_EVENTS) |
				  (1u << REMAPPR_CMD_UNSUBSCRIBE) |
				  (1u << REMAPPR_CMD_GET_LINK_LIMITS) |
				  (IS_ENABLED(CONFIG_REMAPPR_IDENTITY)
					   ? (1u << REMAPPR_CMD_GET_IDENTITY)
					   : 0u) |
				  (IS_ENABLED(CONFIG_REMAPPR_BOOTLOADER)
					   ? ((1u << REMAPPR_CMD_FW_GET_INFO) |
					      (1u << REMAPPR_CMD_ENTER_BOOTLOADER))
					   : 0u));
	}
	return 0U;
}

/* The namespaces this firmware can serve, in manifest/personality-map order. */
static const uint8_t uni_namespaces[] = {
	REMAPPR_NS_COMMON, REMAPPR_NS_KEYBOARD, REMAPPR_NS_MOUSE,
	REMAPPR_NS_JOYSTICK, REMAPPR_NS_LIGHTING, REMAPPR_NS_PROFILES,
#ifdef CONFIG_REMAPPR_INPUT_LAYOUT
	REMAPPR_NS_INPUT,
#endif
#ifdef CONFIG_REMAPPR_PART_SETTINGS
	REMAPPR_NS_SENSOR,
#endif
#ifdef CONFIG_REMAPPR_HOST_VALUES
	REMAPPR_NS_HOST,
#endif
#ifdef CONFIG_REMAPPR_CONTROL_NS_CLUSTER
	REMAPPR_NS_CLUSTER,
#endif
};

/* GET_PERSONALITY_MAP (§7.2): role | personality | proto_major | ns_count |
 * ns_count x {ns, u16 verb_mask} | u32 hw_caps | u32 function_bits |
 * u64 cluster_id | u8 uid_len | uid[uid_len]. The tail after hw_caps is
 * append-only (docs/plans/universal-device-model.md §3.4): a client that reads up to
 * hw_caps ignores it. cluster_id 0 = not in a cluster; uid_len 0 = no chip id. */
static uint8_t h_personality_map(struct remappr_control *c, uint8_t *data,
				 size_t dcap, uint16_t *dlen)
{
	uint8_t nscount = 0;

	for (size_t i = 0; i < sizeof(uni_namespaces); i++) {
		if (is_namespace_served(c, uni_namespaces[i])) {
			nscount++;
		}
	}

	uint8_t uid[REMAPPR_NODE_UID_LEN];
	const uint8_t uid_len = (remappr_node_uid(uid) == 0) ? REMAPPR_NODE_UID_LEN : 0U;
	uint64_t cluster_id = 0U;

#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	cluster_id = remappr_cluster_id_get();
#endif
	size_t need = 4U + (size_t)nscount * 3U + 4U + 4U + 8U + 1U + uid_len;

	if (dcap < need) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	size_t o = 0;

	data[o++] = c->info.role;
	data[o++] = c->info.personality;
	data[o++] = REMAPPR_UCH_VERSION; /* proto_major */
	data[o++] = nscount;
	for (size_t i = 0; i < sizeof(uni_namespaces); i++) {
		uint8_t ns = uni_namespaces[i];

		if (!is_namespace_served(c, ns)) {
			continue;
		}
		data[o++] = ns;
		wr_u16(&data[o], ns_verb_mask(ns));
		o += 2;
	}
	wr_u32(&data[o], c->info.hw_caps);
	o += 4;
	wr_u32(&data[o], REMAPPR_FUNCTION_BITS);
	o += 4;
	wr_u32(&data[o], (uint32_t)cluster_id);
	wr_u32(&data[o + 4U], (uint32_t)(cluster_id >> 32));
	o += 8;
	data[o++] = uid_len;
	memcpy(&data[o], uid, uid_len);
	o += uid_len;
	*dlen = (uint16_t)o;
	return REMAPPR_CTRL_OK;
}

#if IS_ENABLED(CONFIG_REMAPPR_IDENTITY)
/* The identity block (docs/plans/usb-ids-plan.md §8.2) from the same sources as
 * GET_PERSONALITY_MAP and GET_SCHEMA_VERSION, so the two never disagree. Only
 * what this build has is sent. */
int remappr_control_identity(struct remappr_control *c, uint8_t *out, size_t cap,
			     bool link_busy)
{
	struct remappr_identity id = {
		.personality = c->info.personality,
		.flags = c->identity_flags,
		.hw_caps = c->info.hw_caps,
		.has_fw_version = true,
		.fw_version = {c->info.fw_major, c->info.fw_minor, c->info.fw_patch, 0U},
	};

	if (remappr_node_uid(id.uid) == 0) {
		id.uid_len = REMAPPR_NODE_UID_LEN;
	}
#if IS_ENABLED(CONFIG_REMAPPR_CLUSTER)
	id.cluster_id = remappr_cluster_id_get();
	id.has_cluster = (id.cluster_id != 0U);
	/* Same test the cluster uses for its own coordinator claim. */
	if (remappr_node_bus_is_main()) {
		id.flags |= 1U << REMAPPR_WIRE_IDF_COORDINATOR;
	}
	if (remappr_cluster_member_count() > 0U) {
		id.flags |= 1U << REMAPPR_WIRE_IDF_RELAYS;
	}
#endif
	if (c->info.role == REMAPPR_ROLE_DONGLE) {
		id.flags |= 1U << REMAPPR_WIRE_IDF_RELAYS;
	}
	if (link_busy) {
		id.flags |= 1U << REMAPPR_WIRE_IDF_LINK_BUSY;
	}
#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	/* Mutating verbs need a sealed session the host has not opened yet. */
	if (c->auth != NULL && !remappr_control_auth_established(c->auth)) {
		id.flags |= 1U << REMAPPR_WIRE_IDF_AUTH_REQUIRED;
	}
#endif
	if (c->store != NULL && remappr_config_store_has_active(c->store)) {
		const uint8_t *buf;
		size_t len;

		if (remappr_config_store_active(c->store, &buf, &len) == REMAPPR_STORE_OK &&
		    len >= 12U) {
			id.has_config_version = true;
			id.config_version = rd_u32(&buf[8]); /* header config_version */
		}
	} else {
		id.flags |= 1U << REMAPPR_WIRE_IDF_FACTORY_CONFIG;
	}
#if defined(CONFIG_REMAPPR_USBD_VID) && (CONFIG_REMAPPR_USBD_VID == 0x1209)
	/* Still on the pid.codes development VID (usb-ids-plan §3 step 3). */
	id.flags |= 1U << REMAPPR_WIRE_IDF_DEV_USB_IDS;
#endif
#if REMAPPR_IDENTITY_NODES_MAX > 0
	/* A relaying image lists its nodes, so a host can show them without
	 * opening it (usb-ids plan 12.6). */
	id.node_count = (uint8_t)remappr_identity_nodes(id.nodes, REMAPPR_IDENTITY_NODES_MAX);
#endif
	return remappr_identity_encode(&id, out, cap);
}

void remappr_control_set_identity_flags(struct remappr_control *c, uint32_t flags)
{
	c->identity_flags = flags;
}

/* GET_IDENTITY: the identity block, as the USB Feature report carries it. */
static uint8_t h_identity(struct remappr_control *c, uint8_t *data, size_t dcap, uint16_t *dlen)
{
	const int n = remappr_control_identity(c, data, dcap, c->link_busy);

	if (n < 0) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	*dlen = (uint16_t)n;
	return REMAPPR_CTRL_OK;
}
#endif /* CONFIG_REMAPPR_IDENTITY */

/* Append one verb record [u8 verb][u8 flags][u16 min_arg]; false on overflow. */
static bool man_verb(uint8_t *buf, size_t cap, size_t *off, uint8_t verb,
		     uint8_t flags, uint16_t min_arg)
{
	if (*off + 4U > cap) {
		return false;
	}
	buf[(*off)++] = verb;
	buf[(*off)++] = flags;
	wr_u16(&buf[*off], min_arg);
	*off += 2;
	return true;
}

#if defined(CONFIG_REMAPPR_CONTROL_NS_JOYSTICK)
/* The JOYSTICK verb records (input-layout plan §4): one per wired op, counted
 * into *count; *count = UINT16_MAX on overflow. */
static void man_joystick_verbs(const struct remappr_control_joystick_ops *ops,
			       uint8_t *buf, size_t cap, size_t *off,
			       uint16_t *count)
{
	const struct {
		bool wired;
		uint8_t verb;
		uint8_t flags;
		uint16_t min_arg;
	} recs[] = {
		{ops->get_axis_state != NULL, REMAPPR_JOYSTICK_GET_AXIS_STATE, 0, 0},
		{ops->set_axis_map != NULL, REMAPPR_JOYSTICK_SET_AXIS_MAP,
		 REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT,
		 REMAPPR_CONTROL_SET_AXIS_MAP_ARGLEN},
		{ops->set_deadzone != NULL, REMAPPR_JOYSTICK_SET_DEADZONE,
		 REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT,
		 REMAPPR_CONTROL_SET_DEADZONE_ARGLEN},
		{ops->calibrate != NULL, REMAPPR_JOYSTICK_CALIBRATE,
		 REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT,
		 REMAPPR_CONTROL_CALIBRATE_ARGLEN},
		{ops->get_axis_config != NULL, REMAPPR_JOYSTICK_GET_AXIS_CONFIG, 0, 0},
	};

	for (size_t i = 0; i < sizeof(recs) / sizeof(recs[0]); i++) {
		if (!recs[i].wired) {
			continue;
		}
		if (!man_verb(buf, cap, off, recs[i].verb, recs[i].flags,
			      recs[i].min_arg)) {
			*count = UINT16_MAX;
			return;
		}
		(*count)++;
	}
}
#endif

#ifdef CONFIG_REMAPPR_PART_SETTINGS
/* The PART verb records (docs/protocols/part-wire-v1.md): the reads that need only
 * the descriptors always, the rest per wired op; counted into *count,
 * *count = UINT16_MAX on overflow. */
static void man_sensor_verbs(const struct remappr_control_sensor_ops *ops,
			     uint8_t *buf, size_t cap, size_t *off, uint16_t *count)
{
	const struct {
		bool wired;
		uint8_t verb;
		uint8_t flags;
		uint16_t min_arg;
	} recs[] = {
		{true, REMAPPR_SENSOR_GET_SENSORS, 0, 0},
		{ops->get != NULL, REMAPPR_SENSOR_GET_SETTING, 0,
		 REMAPPR_CONTROL_SENSOR_GET_ARGLEN},
		{ops->set != NULL, REMAPPR_SENSOR_SET_SETTING,
		 REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, REMAPPR_CONTROL_SENSOR_SET_ARGLEN},
		{true, REMAPPR_SENSOR_GET_PROCEDURE, 0, REMAPPR_CONTROL_SENSOR_GET_ARGLEN},
		{ops->run != NULL, REMAPPR_SENSOR_RUN_PROCEDURE,
		 REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, REMAPPR_CONTROL_SENSOR_RUN_ARGLEN},
		{ops->status != NULL, REMAPPR_SENSOR_GET_PROCEDURE_STATUS, 0,
		 REMAPPR_CONTROL_SENSOR_GET_ARGLEN},
		{ops->metrics != NULL, REMAPPR_SENSOR_GET_METRICS, 0,
		 REMAPPR_CONTROL_SENSOR_METRIC_ARGLEN},
		{true, REMAPPR_SENSOR_GET_IO, 0, REMAPPR_CONTROL_SENSOR_IO_ARGLEN},
		{ops->suggest != NULL, REMAPPR_SENSOR_GET_PROCEDURE_RESULT, 0,
		 REMAPPR_CONTROL_SENSOR_RESULT_ARGLEN},
	};

	for (size_t i = 0; i < sizeof(recs) / sizeof(recs[0]); i++) {
		if (!recs[i].wired) {
			continue;
		}
		if (!man_verb(buf, cap, off, recs[i].verb, recs[i].flags,
			      recs[i].min_arg)) {
			*count = UINT16_MAX;
			return;
		}
		(*count)++;
	}
}
#endif

/* Emit the verb records for a served namespace (§7.3) into buf, counting them in
 * *count. False on overflow. */
static bool man_ns_verbs(struct remappr_control *c, uint8_t ns, uint8_t *buf,
			 size_t cap, size_t *off, uint16_t *count)
{
	uint16_t vc = 0;

	(void)c; /* gates per-handler verb visibility (KEYBOARD ops below, and the
		  * DIAGNOSTICS/AUTH-gated COMMON cases); no-op when none compiled */

#define MV(verb, flags, minarg)                                              \
	do {                                                                 \
		if (!man_verb(buf, cap, off, (verb), (flags), (minarg))) {   \
			return false;                                        \
		}                                                            \
		vc++;                                                        \
	} while (0)

	switch (ns) {
	case REMAPPR_NS_COMMON:
		MV(REMAPPR_CMD_GET_DEVICE_INFO, 0, 0);
		MV(REMAPPR_CMD_GET_SCHEMA_VERSION, 0, 0);
		MV(REMAPPR_CMD_GET_CAPABILITIES, 0, 0);
		MV(REMAPPR_CMD_GET_PERSONALITY_MAP, 0, 0);
		MV(REMAPPR_CMD_GET_MANIFEST, 0, 0);
		MV(REMAPPR_CMD_GET_LIMITS, 0, 0);
		MV(REMAPPR_CMD_GET_LINK_LIMITS, 0, 0);
#if defined(CONFIG_REMAPPR_IDENTITY)
		MV(REMAPPR_CMD_GET_IDENTITY, 0, 0);
#endif
#if defined(CONFIG_REMAPPR_BOOTLOADER)
		MV(REMAPPR_CMD_FW_GET_INFO, 0, 2);
		MV(REMAPPR_CMD_ENTER_BOOTLOADER, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT,
		   REMAPPR_FW_ENTER_ARG_LEN);
#endif
#if defined(CONFIG_REMAPPR_FW_SLOT)
		MV(REMAPPR_CMD_FW_BEGIN, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT,
		   REMAPPR_FW_BEGIN_ARG_LEN);
		MV(REMAPPR_CMD_FW_WRITE, REMAPPR_VFLAG_MUT, 5);
		MV(REMAPPR_CMD_FW_STATUS, 0, 0);
		MV(REMAPPR_CMD_FW_APPLY, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 0);
		MV(REMAPPR_CMD_FW_CONFIRM, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 0);
		MV(REMAPPR_CMD_FW_ABORT, REMAPPR_VFLAG_MUT, 0);
#endif
		MV(REMAPPR_CMD_WRITE_CONFIG_BEGIN, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 0);
		MV(REMAPPR_CMD_WRITE_CONFIG_CHUNK, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 0);
		MV(REMAPPR_CMD_VALIDATE_CONFIG, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 0);
		MV(REMAPPR_CMD_COMMIT_CONFIG, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 0);
		MV(REMAPPR_CMD_ROLLBACK_CONFIG, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 0);
		MV(REMAPPR_CMD_READ_CONFIG_CHUNK, 0, 6);
		MV(REMAPPR_CMD_QUERY_STAGE_OFFSET, 0, 0);
		MV(REMAPPR_CMD_GET_CONFIG_METADATA, 0, 1);
#if defined(CONFIG_REMAPPR_CONTROL_PRESERVE)
		MV(REMAPPR_CMD_GET_CONFIG_REVISION, 0, 0);
		MV(REMAPPR_CMD_WRITE_CONFIG_BEGIN_GUARDED,
		   REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 8);
		MV(REMAPPR_CMD_PRESERVE_ADD, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 10);
		MV(REMAPPR_CMD_PRESERVE_MAP, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 4);
		MV(REMAPPR_CMD_GET_PRIVATE_CALLS, REMAPPR_VFLAG_SEAL, 2);
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_UNPAIR)
		if (c->unpair != NULL) {
			MV(REMAPPR_CMD_UNPAIR_RADIO,
			   REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 0);
		}
#endif
#ifdef CONFIG_REMAPPR_DIAGNOSTICS
		if (c->diag != NULL) {
			MV(REMAPPR_CMD_GET_DIAGNOSTICS, 0, 0);
		}
#endif
		if (c->err_counters != NULL) {
			MV(REMAPPR_CMD_GET_ERROR_COUNTERS, 0, 0);
		}
#if defined(CONFIG_REMAPPR_RELAY_TIMING)
		MV(REMAPPR_CMD_GET_RELAY_TIMING, 0, REMAPPR_RELAY_TIMING_ARG_LEN);
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_CLUSTER_DIAG)
		if (c->cluster_diag != NULL) {
			MV(REMAPPR_CMD_GET_CLUSTER_DIAG, 0, 0);
		}
#endif
		MV(REMAPPR_CMD_SUBSCRIBE_EVENTS, 0, 4);
		MV(REMAPPR_CMD_UNSUBSCRIBE, 0, 4);
#ifdef CONFIG_REMAPPR_REPORT_RATE
		if (c->rate_ops != NULL) {
			MV(REMAPPR_CMD_GET_RATE_LIMITS, 0, 0);
			MV(REMAPPR_CMD_SET_REPORT_RATE,
			   REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT,
			   REMAPPR_CONTROL_SET_RATE_ARGLEN);
		}
#endif
		/* The §19 auth handshake (AUTH_BEGIN/FINISH) is intentionally NOT listed
		 * as a manifest verb: it is plaintext-only on every path (it establishes
		 * the seal, so it can never carry the SEAL flag) and the host learns auth
		 * is available via GET_CAPABILITIES (CAP_AUTH). It now travels on BOTH the
		 * legacy plaintext path AND, for the dongle relay (§6), as a plaintext
		 * inner COMMON verb in a 0xE2 frame (uni_route_plain). The cross-transport
		 * owner guard recognises either framing via remappr_ctrl_frame_is_handshake. */
		break;
	case REMAPPR_NS_KEYBOARD:
#if defined(CONFIG_REMAPPR_CONTROL_NS_LAYER)
		if (c->layer_ops != NULL) {
			MV(REMAPPR_CMD_SET_BASE_LAYER,
			   REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 1);
			MV(REMAPPR_CMD_GET_LAYER_STATE, 0, 0);
		}
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_KEYMAP)
		if (c->keymap_ops != NULL) {
			MV(REMAPPR_CMD_GET_KEY_LAYOUT, 0, 0);
		}
		if (c->keymap_ops != NULL && c->keymap_ops->bounds != NULL) {
			MV(REMAPPR_CMD_GET_KEYMAP_BOUNDS, 0, 0);
		}
		if (c->keymap_ops != NULL && c->keymap_ops->behaviors != NULL) {
			MV(REMAPPR_CMD_GET_BEHAVIORS, 0, 0);
		}
		if (c->keymap_ops != NULL && c->keymap_ops->table_limits != NULL) {
			MV(REMAPPR_CMD_GET_TABLE_LIMITS, 0, 0);
		}
		if (c->keymap_ops != NULL && c->keymap_ops->op_support != NULL) {
			MV(REMAPPR_CMD_GET_OP_SUPPORT, 0, 0);
		}
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_UNICODE)
		if (c->unicode_ops != NULL) {
			MV(REMAPPR_CMD_GET_UNICODE_MODE, 0, 0);
			MV(REMAPPR_CMD_SET_UNICODE_MODE,
			   REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT,
			   REMAPPR_CONTROL_SET_UNICODE_MODE_ARGLEN);
		}
#endif
		break;
#ifdef CONFIG_REMAPPR_CONTROL_NS_MOUSE
	case REMAPPR_NS_MOUSE:
		/* §5.4: each verb follows its own wired op. */
		if (c->mouse_ops != NULL && c->mouse_ops->get_motion_config != NULL) {
			MV(REMAPPR_MOUSE_GET_MOTION_CONFIG, 0, 0);
		}
		if (c->mouse_ops != NULL && c->mouse_ops->set_dpi != NULL) {
			MV(REMAPPR_MOUSE_SET_DPI,
			   REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT,
			   REMAPPR_CONTROL_SET_DPI_ARGLEN);
		}
		if (c->mouse_ops != NULL && c->mouse_ops->set_accel_profile != NULL) {
			MV(REMAPPR_MOUSE_SET_ACCEL_PROFILE,
			   REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT,
			   REMAPPR_CONTROL_SET_ACCEL_ARGLEN);
		}
		if (c->mouse_ops != NULL && c->mouse_ops->set_scroll_mode != NULL) {
			MV(REMAPPR_MOUSE_SET_SCROLL_MODE,
			   REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT,
			   REMAPPR_CONTROL_SET_SCROLL_ARGLEN);
		}
		break;
#endif
#ifdef CONFIG_REMAPPR_CONTROL_NS_JOYSTICK
	case REMAPPR_NS_JOYSTICK:
		/* Input-layout plan §4: each verb follows its own wired op. */
		man_joystick_verbs(c->joystick_ops, buf, cap, off, &vc);
		if (vc == UINT16_MAX) {
			return false;
		}
		break;
#endif
	case REMAPPR_NS_LIGHTING:
		/* The output-feedback family (§5.7): each verb follows its own
		 * wired handler now that serving LIGHTING no longer implies RGB. */
#if defined(CONFIG_REMAPPR_CONTROL_NS_RGB)
		if (c->rgb != NULL) {
			MV(REMAPPR_CMD_SET_RGB,
			   REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT,
			   REMAPPR_CONTROL_SET_RGB_ARGLEN);
		}
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_HAPTIC)
		if (c->haptic != NULL) {
			MV(REMAPPR_CMD_HAPTIC_PULSE,
			   REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT,
			   REMAPPR_CONTROL_HAPTIC_ARGLEN);
		}
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_DISPLAY)
		if (c->display != NULL) {
			MV(REMAPPR_CMD_SET_DISPLAY,
			   REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT,
			   REMAPPR_CONTROL_DISPLAY_MIN_ARGLEN);
		}
#endif
		break;
	case REMAPPR_NS_PROFILES:
		MV(REMAPPR_CMD_GET_PROFILE_STATUS, 0, 0);
		MV(REMAPPR_CMD_SELECT_PROFILE, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 1);
		MV(REMAPPR_CMD_CLEAR_PROFILE, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 1);
		break;
#ifdef CONFIG_REMAPPR_INPUT_LAYOUT
	case REMAPPR_NS_INPUT:
		/* Served only while a layout source is wired. */
		MV(REMAPPR_INPUT_GET_INPUT_LAYOUT, 0, 0);
		break;
#endif
#ifdef CONFIG_REMAPPR_PART_SETTINGS
	case REMAPPR_NS_SENSOR:
		/* Sensor-settings plan §3: each verb follows its own wired op. */
		man_sensor_verbs(c->sensor_ops, buf, cap, off, &vc);
		if (vc == UINT16_MAX) {
			return false;
		}
		break;
#endif
#ifdef CONFIG_REMAPPR_HOST_VALUES
	case REMAPPR_NS_HOST:
		MV(REMAPPR_HOST_GET_KEYS, 0, 0);
		MV(REMAPPR_HOST_SET_VALUE, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT,
		   REMAPPR_HOST_SET_HDR_LEN);
		MV(REMAPPR_HOST_CLEAR, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 0);
		break;
#endif
#ifdef CONFIG_REMAPPR_CONTROL_NS_CLUSTER
	case REMAPPR_NS_CLUSTER:
		MV(REMAPPR_CLUSTER_GET_INFO, 0, 0);
		MV(REMAPPR_CLUSTER_GET_MEMBERS, 0, 1);
		MV(REMAPPR_CLUSTER_SET_ID, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 8);
		MV(REMAPPR_CLUSTER_SET_SIDE, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 3);
		MV(REMAPPR_CLUSTER_SPLIT, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 2);
		if (c->cluster_ops != NULL && c->cluster_ops->relay != NULL) {
			/* At least a tag, a UCH and a request header to relay. */
			MV(REMAPPR_CLUSTER_RELAY, 0, 13);
		}
		if (c->cluster_ops != NULL && c->cluster_ops->latency != NULL) {
			MV(REMAPPR_CLUSTER_GET_LATENCY, 0, REMAPPR_CLUSTER_LATENCY_ARG_LEN);
		}
#if defined(CONFIG_REMAPPR_CONTROL_CLUSTER_PEER_PAIR)
		if (c->cluster_ops != NULL && c->cluster_ops->peer_pair != NULL) {
			MV(REMAPPR_CLUSTER_PEER_PAIR, REMAPPR_VFLAG_SEAL | REMAPPR_VFLAG_MUT, 1);
		}
#endif
		break;
#endif
	default:
		break;
	}
#undef MV
	*count = vc;
	return true;
}

/* Each namespace's own manifest ns_version (audit 2026-11 E #32), from the
 * constant beside its verbs. */
static uint8_t ns_version(uint8_t ns)
{
	static const uint8_t versions[] = {
		[REMAPPR_NS_COMMON] = REMAPPR_COMMON_NS_VERSION,
		[REMAPPR_NS_KEYBOARD] = REMAPPR_KEYBOARD_NS_VERSION,
		[REMAPPR_NS_MOUSE] = REMAPPR_MOUSE_NS_VERSION,
		[REMAPPR_NS_JOYSTICK] = REMAPPR_JOYSTICK_NS_VERSION,
		[REMAPPR_NS_LIGHTING] = REMAPPR_LIGHTING_NS_VERSION,
		[REMAPPR_NS_PROFILES] = REMAPPR_PROFILES_NS_VERSION,
		[REMAPPR_NS_INPUT] = REMAPPR_INPUT_NS_VERSION,
		[REMAPPR_NS_SENSOR] = REMAPPR_SENSOR_NS_VERSION,
#ifdef CONFIG_REMAPPR_HOST_VALUES
		[REMAPPR_NS_HOST] = REMAPPR_HOST_NS_VERSION,
#endif
#ifdef CONFIG_REMAPPR_CONTROL_NS_CLUSTER
		[REMAPPR_NS_CLUSTER] = REMAPPR_CLUSTER_NS_VERSION,
#endif
	};

	return (ns < sizeof(versions)) ? versions[ns] : 0U;
}

/* Emit one NS_DESC TLV for a served namespace (§7.3); a no-op if not served. */
static bool man_ns_tlv(struct remappr_control *c, uint8_t ns, uint8_t *buf,
		       size_t cap, size_t *off)
{
	if (!is_namespace_served(c, ns)) {
		return true;
	}
	if (*off + 8U > cap) { /* TLV header (4) + ns/ns_version/verb_count (4) */
		return false;
	}

	wr_u16(&buf[*off], REMAPPR_TLV_NS_DESC);
	*off += 2;
	size_t len_off = *off;

	*off += 2; /* value length, backpatched */
	size_t val_off = *off;

	buf[(*off)++] = ns;
	buf[(*off)++] = ns_version(ns);
	size_t vc_off = *off;

	*off += 2; /* verb_count, backpatched */

	uint16_t vc = 0;

	if (!man_ns_verbs(c, ns, buf, cap, off, &vc)) {
		return false;
	}
	wr_u16(&buf[vc_off], vc);
	wr_u16(&buf[len_off], (uint16_t)(*off - val_off));
	return true;
}

/* GET_MANIFEST (§7.3): an NS_DESC TLV per served namespace, then a LIMITS TLV so
 * the manifest is self-contained. Built at request time from the live handler
 * table — never a build-time constant. A reply longer than one frame ships as a
 * §9.2 FRAG chain; ERR_ARG only if it exceeds the caller's whole buffer. */
static uint8_t h_manifest(struct remappr_control *c, uint8_t *data, size_t dcap,
			  uint16_t *dlen)
{
	size_t off = 0;

	for (size_t i = 0; i < sizeof(uni_namespaces); i++) {
		if (!man_ns_tlv(c, uni_namespaces[i], data, dcap, &off)) {
			return REMAPPR_CTRL_ERR_ARG;
		}
	}

	if (off + 4U + 16U > dcap) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	wr_u16(&data[off], REMAPPR_TLV_LIMITS);
	off += 2;
	wr_u16(&data[off], 16U);
	off += 2;
	off += put_limits(c, &data[off]);

	*dlen = (uint16_t)off;
	return REMAPPR_CTRL_OK;
}

/* QUERY_STAGE_OFFSET (§7.6): the bytes staged so far, for resume. */
static uint8_t h_query_stage_offset(struct remappr_control *c, uint8_t *data,
				    size_t dcap, uint16_t *dlen)
{
	if (!remappr_config_store_staging(c->store)) {
		return REMAPPR_CTRL_ERR_STATE;
	}
	if (dcap < 4U) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	wr_u32(data, (uint32_t)remappr_config_store_stage_offset(c->store));
	*dlen = 4U;
	return REMAPPR_CTRL_OK;
}

/* GET_CONFIG_METADATA (§7.6): the 20-byte RMBC header of the active or staged
 * slot. arg[0]: 0 = active, 1 = staged. No active / no open stage -> ERR_STATE. */
static uint8_t h_config_metadata(struct remappr_control *c, const uint8_t *arg,
				 uint16_t arg_len, uint8_t *data, size_t dcap,
				 uint16_t *dlen)
{
	if (arg_len < 1U) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	if (dcap < REMAPPR_RMBC_HEADER_LEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}

	uint8_t which = arg[0];

	if (which == 0U) { /* ACTIVE slot */
		const uint8_t *buf;
		size_t len;

		if (remappr_config_store_active(c->store, &buf, &len) !=
			    REMAPPR_STORE_OK ||
		    len < REMAPPR_RMBC_HEADER_LEN) {
			return REMAPPR_CTRL_ERR_STATE;
		}
		memcpy(data, buf, REMAPPR_RMBC_HEADER_LEN);
		*dlen = REMAPPR_RMBC_HEADER_LEN;
		return REMAPPR_CTRL_OK;
	}
	if (which == 1U) { /* STAGED slot */
		if (remappr_config_store_staged_header(
			    c->store, data, REMAPPR_RMBC_HEADER_LEN) !=
		    REMAPPR_STORE_OK) {
			return REMAPPR_CTRL_ERR_STATE;
		}
		*dlen = REMAPPR_RMBC_HEADER_LEN;
		return REMAPPR_CTRL_OK;
	}
	return REMAPPR_CTRL_ERR_ARG;
}

#ifdef CONFIG_REMAPPR_REPORT_RATE
// pattern-check: skip protocol read/write handlers mirroring h_diagnostics, no abstraction
/* GET_RATE_LIMITS: read the transport ceilings + current rate from the wired
 * ops, then derive the supported-rate mask here (the core owns the one clamp
 * policy) via the pure report-rate lib, and serialize the 8-byte frame. */
static uint8_t h_rate_limits(struct remappr_control *c, uint8_t *data,
			     size_t dcap, uint16_t *dlen)
{
	uint16_t usb = 0U, radio = 0U, current = 0U;

	if (c->rate_ops == NULL || c->rate_ops->get_caps == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (dcap < REMAPPR_CONTROL_RATE_LIMITS_LEN) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	c->rate_ops->get_caps(c->rate_user, &usb, &radio, &current);
	data[0] = 1U; /* reply format version */
	data[1] = remappr_report_rate_supported_mask(usb, radio);
	wr_u16(&data[2], usb);
	wr_u16(&data[4], radio);
	wr_u16(&data[6], current);
	*dlen = REMAPPR_CONTROL_RATE_LIMITS_LEN;
	return REMAPPR_CTRL_OK;
}

/* SET_REPORT_RATE: clamp the desired rate to the highest supported step within
 * min(USB, radio) (the core owns the policy), hand the validated rate to the
 * glue to apply, and echo the applied rate so the app updates its selector. */
static uint8_t h_set_report_rate(struct remappr_control *c, const uint8_t *arg,
				 uint16_t arg_len, uint8_t *data, size_t dcap,
				 uint16_t *dlen)
{
	uint16_t usb = 0U, radio = 0U, current = 0U;
	uint16_t desired, applied;

	if (c->rate_ops == NULL || c->rate_ops->get_caps == NULL ||
	    c->rate_ops->apply_rate == NULL) {
		return REMAPPR_CTRL_ERR_CMD;
	}
	if (arg_len < REMAPPR_CONTROL_SET_RATE_ARGLEN || dcap < 2U) {
		return REMAPPR_CTRL_ERR_ARG;
	}
	desired = rd_u16(arg);
	c->rate_ops->get_caps(c->rate_user, &usb, &radio, &current);
	applied = remappr_report_rate_clamp(desired, usb, radio);
	if (applied == 0U) {
		return REMAPPR_CTRL_ERR_ARG; /* below the lowest deliverable step */
	}
	if (c->rate_ops->apply_rate(c->rate_user, applied) != 0) {
		return REMAPPR_CTRL_ERR_STATE;
	}
	wr_u16(data, applied);
	*dlen = 2U;
	return REMAPPR_CTRL_OK;
}
#endif /* CONFIG_REMAPPR_REPORT_RATE */

/* ---- inner frame parse / reply framing (shared by every dispatcher) ---- */

/* One parsed inner request: cmd | seq | u16 arg_len | arg[arg_len]. */
struct inner_req {
	const uint8_t *arg;
	uint16_t arg_len;
	uint8_t cmd;
	uint8_t seq;
};

/* Parse @p req into @p r, clamping the declared arg length to what actually
 * arrived. False (nothing can be replied) when @p req is shorter than a request
 * header or @p resp_cap cannot hold a response header. */
static bool inner_parse(const uint8_t *req, size_t req_len, size_t resp_cap,
			struct inner_req *r)
{
	if (req_len < REMAPPR_CONTROL_REQ_HDR_LEN ||
	    resp_cap < REMAPPR_CONTROL_RESP_HDR_LEN) {
		return false;
	}
	r->cmd = req[0];
	r->seq = req[1];
	r->arg_len = rd_u16(&req[2]);
	r->arg = &req[REMAPPR_CONTROL_REQ_HDR_LEN];
	if (r->arg_len > req_len - REMAPPR_CONTROL_REQ_HDR_LEN) {
		r->arg_len = (uint16_t)(req_len - REMAPPR_CONTROL_REQ_HDR_LEN);
	}
	return true;
}

/* Write the 6-byte response header (cmd | seq | status | pad | u16 dlen) in
 * front of the @p dlen data bytes already placed after it; @return the frame
 * length. */
static size_t put_resp_hdr(uint8_t *resp, uint8_t cmd, uint8_t seq,
			   uint8_t status, uint16_t dlen)
{
	resp[0] = cmd;
	resp[1] = seq;
	resp[2] = status;
	resp[3] = 0;
	wr_u16(&resp[4], dlen);
	return REMAPPR_CONTROL_RESP_HDR_LEN + (size_t)dlen;
}

size_t remappr_control_dispatch(struct remappr_control *c, const uint8_t *req,
				size_t req_len, uint8_t *resp, size_t resp_cap)
{
	struct inner_req r;

	if (!inner_parse(req, req_len, resp_cap, &r)) {
		return 0;
	}

	const uint8_t cmd = r.cmd;
	const uint8_t *arg = r.arg;
	const uint16_t arg_len = r.arg_len;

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
		ctrl_preserve_end();
		status = store_status(remappr_config_store_stage_begin(c->store));
		break;
	case REMAPPR_CMD_WRITE_CONFIG_CHUNK:
		status = ctrl_preserve_status(store_status(
			ctrl_preserve_write(c->store, arg, arg_len)));
		break;
	case REMAPPR_CMD_VALIDATE_CONFIG:
		status = ctrl_preserve_status(store_status(
			remappr_config_store_validate_staged(c->store)));
		break;
	case REMAPPR_CMD_COMMIT_CONFIG:
		status = h_commit(c);
		break;
	case REMAPPR_CMD_ROLLBACK_CONFIG:
		ctrl_preserve_end();
		status = store_status(remappr_config_store_rollback(c->store));
		break;
#if defined(CONFIG_REMAPPR_CONTROL_PRESERVE)
	case REMAPPR_CMD_GET_CONFIG_REVISION:
		status = ctrl_preserve_revision(c->store, data, dcap, &dlen);
		break;
	case REMAPPR_CMD_WRITE_CONFIG_BEGIN_GUARDED:
		status = ctrl_preserve_begin(c->store, arg, arg_len);
		break;
	case REMAPPR_CMD_PRESERVE_ADD:
		status = ctrl_preserve_add(c->store, arg, arg_len);
		break;
	case REMAPPR_CMD_PRESERVE_MAP:
		status = ctrl_preserve_map(c->store, arg, arg_len);
		break;
	case REMAPPR_CMD_GET_PRIVATE_CALLS:
		status = ctrl_preserve_calls(c->store, arg, arg_len, data, dcap, &dlen);
		break;
#endif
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
#if defined(CONFIG_REMAPPR_CONTROL_NS_RGB)
	case REMAPPR_CMD_SET_RGB:
		status = h_set_rgb(c, arg, arg_len);
		break;
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_HAPTIC)
	case REMAPPR_CMD_HAPTIC_PULSE:
		status = h_haptic(c, arg, arg_len);
		break;
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_DISPLAY)
	case REMAPPR_CMD_SET_DISPLAY:
		status = h_set_display(c, arg, arg_len);
		break;
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_LAYER)
	case REMAPPR_CMD_SET_BASE_LAYER:
		status = h_set_base_layer(c, arg, arg_len);
		break;
	case REMAPPR_CMD_GET_LAYER_STATE:
		status = h_layer_state(c, data, dcap, &dlen);
		break;
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_UNICODE)
	case REMAPPR_CMD_GET_UNICODE_MODE:
		status = h_unicode_get(c, data, dcap, &dlen);
		break;
	case REMAPPR_CMD_SET_UNICODE_MODE:
		status = h_unicode_set(c, arg, arg_len);
		break;
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_UNPAIR)
	case REMAPPR_CMD_UNPAIR_RADIO:
		status = h_unpair(c);
		break;
#endif
#if defined(CONFIG_REMAPPR_BOOTLOADER)
	case REMAPPR_CMD_ENTER_BOOTLOADER:
		status = h_enter_bootloader(arg, arg_len);
		break;
#endif
#if defined(CONFIG_REMAPPR_FW_SLOT)
	case REMAPPR_CMD_FW_BEGIN:
	case REMAPPR_CMD_FW_WRITE:
	case REMAPPR_CMD_FW_STATUS:
	case REMAPPR_CMD_FW_APPLY:
	case REMAPPR_CMD_FW_CONFIRM:
	case REMAPPR_CMD_FW_ABORT:
		status = h_fw(cmd, arg, arg_len, data, dcap, &dlen);
		break;
#endif
#ifdef CONFIG_REMAPPR_DIAGNOSTICS
	case REMAPPR_CMD_GET_DIAGNOSTICS:
		status = h_diagnostics(c, data, dcap, &dlen);
		break;
#endif
	case REMAPPR_CMD_GET_ERROR_COUNTERS:
		status = h_err_counters(c, data, dcap, &dlen);
		break;
#if defined(CONFIG_REMAPPR_RELAY_TIMING)
	case REMAPPR_CMD_GET_RELAY_TIMING:
		status = h_relay_timing(arg, arg_len, data, dcap, &dlen);
		break;
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_CLUSTER_DIAG)
	case REMAPPR_CMD_GET_CLUSTER_DIAG:
		status = h_cluster_diag(c, data, dcap, &dlen);
		break;
#endif
#ifdef CONFIG_REMAPPR_REPORT_RATE
	case REMAPPR_CMD_GET_RATE_LIMITS:
		status = h_rate_limits(c, data, dcap, &dlen);
		break;
	case REMAPPR_CMD_SET_REPORT_RATE:
		status = h_set_report_rate(c, arg, arg_len, data, dcap, &dlen);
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

	return put_resp_hdr(resp, cmd, r.seq, status, dlen);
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
		return put_resp_hdr(resp, req[0], req[1], REMAPPR_CTRL_ERR_AUTH, 0);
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

/* Body of remappr_control_dispatch_sealed(); @p plain / @p iresp are the
 * caller's REMAPPR_CONTROL_SEALED_SCRATCH-sized plaintext scratch buffers. */
static size_t dispatch_sealed_scratch(struct remappr_control *c,
				      const uint8_t *env, size_t env_len,
				      uint8_t *resp, size_t resp_cap,
				      uint8_t *plain, uint8_t *iresp)
{
	size_t plain_len = 0;

	/* Open proves the frame came from the bonded identity and is not a replay.
	 * Any failure -> short plaintext ERR_AUTH: there is no trusted inner
	 * cmd/seq to echo, and a forged or stale frame earns no sealed reply. */
	if (remappr_control_auth_open(c->auth, env, env_len, plain,
				      REMAPPR_CONTROL_SEALED_SCRATCH,
				      &plain_len) != REMAPPR_CTRL_AUTH_OK) {
		return put_resp_hdr(resp, 0, 0, REMAPPR_CTRL_ERR_AUTH, 0);
	}

	/* Possession is proven: route the inner plaintext verb through the raw,
	 * UNGATED dispatch — mutating verbs are authorized on this path. */
	size_t ilen = remappr_control_dispatch(c, plain, plain_len, iresp,
					       REMAPPR_CONTROL_SEALED_SCRATCH);

	if (ilen == 0) {
		/* Inner frame too short for the raw dispatch to parse: it is
		 * authenticated but malformed -> a sealed ERR_ARG reply. */
		ilen = put_resp_hdr(iresp, (plain_len >= 1) ? plain[0] : 0U,
				    (plain_len >= 2) ? plain[1] : 0U,
				    REMAPPR_CTRL_ERR_ARG, 0);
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

		(void)put_resp_hdr(err, iresp[0], iresp[1], REMAPPR_CTRL_ERR_ARG, 0);

		if (remappr_control_auth_seal(c->auth, err, sizeof(err), resp, resp_cap,
					      &sealed_len) != REMAPPR_CTRL_AUTH_OK) {
			return 0; /* resp_cap too small even for a sealed error */
		}
	}
	return sealed_len;
}

size_t remappr_control_dispatch_sealed(struct remappr_control *c,
				       const uint8_t *env, size_t env_len,
				       uint8_t *resp, size_t resp_cap)
{
	if (c->auth == NULL || resp_cap < REMAPPR_CONTROL_RESP_HDR_LEN) {
		return 0;
	}

	uint8_t plain[REMAPPR_CONTROL_SEALED_SCRATCH];
	uint8_t iresp[REMAPPR_CONTROL_SEALED_SCRATCH];
	size_t n = dispatch_sealed_scratch(c, env, env_len, resp, resp_cap, plain,
					   iresp);

	/* Decrypted request/reply bytes (a pushed blob's cluster PSK, private macro
	 * steps, ...) must not linger on the dispatch thread's stack. */
	remappr_crypto_zeroize(plain, sizeof(plain));
	remappr_crypto_zeroize(iresp, sizeof(iresp));
	return n;
}
#endif /* CONFIG_REMAPPR_CONTROL_AUTH */

/* ---- Universal (RUCP §4-§9) request-response router ----
 *
 * A universal frame is [0xE2][UCH:8][inner] (plaintext), the sealed direct form
 * [0xE2][0xE1][ctr]AEAD(UCH:8 || inner)[tag], or the sealed relay form
 * [0xE2][UCH_outer][0xE1][ctr]AEAD(...)[tag] (§6.3). This router peels the UCH,
 * enforces the addressing invariant (target_node == 0 on a direct attach; the
 * node's own short-id is admitted only on the relayed entry), routes the inner
 * verb under its namespace through the EXISTING dispatch core, and wraps the
 * response back as a universal frame. The new COMMON verbs (0x04-0x09, 0x16,
 * 0x17) are served only here — never on the legacy flat path. Broadcast targets
 * and request flags (EVENT/FRAG) are refused with ERR_CMD. */

/* Build a bare inner response frame (6-byte header, no data). */
static size_t uni_inner_status(uint8_t *resp, size_t cap, uint8_t cmd,
			       uint8_t seq, uint8_t status)
{
	if (cap < REMAPPR_CONTROL_RESP_HDR_LEN) {
		return 0;
	}
	return put_resp_hdr(resp, cmd, seq, status, 0);
}

static bool uni_is_common_new_verb(uint8_t cmd)
{
	switch (cmd) {
	case REMAPPR_CMD_GET_PERSONALITY_MAP:
	case REMAPPR_CMD_GET_MANIFEST:
	case REMAPPR_CMD_GET_LIMITS:
	case REMAPPR_CMD_GET_LINK_LIMITS:
	case REMAPPR_CMD_SUBSCRIBE_EVENTS:
	case REMAPPR_CMD_UNSUBSCRIBE:
	case REMAPPR_CMD_QUERY_STAGE_OFFSET:
	case REMAPPR_CMD_GET_CONFIG_METADATA:
#if defined(CONFIG_REMAPPR_IDENTITY)
	case REMAPPR_CMD_GET_IDENTITY:
#endif
#if defined(CONFIG_REMAPPR_BOOTLOADER)
	case REMAPPR_CMD_FW_GET_INFO:
#endif
		return true;
	default:
		return false;
	}
}

/* True iff (ns, cmd) is a legacy verb that legitimately lives in that namespace
 * and is therefore routed to the existing flat dispatcher. A verb presented under
 * the wrong namespace falls through to ERR_CMD (forward-compat law, §5.1). */
static bool uni_legacy_pair(uint8_t ns, uint8_t cmd)
{
	switch (ns) {
	case REMAPPR_NS_COMMON:
		switch (cmd) {
		case REMAPPR_CMD_GET_DEVICE_INFO:
		case REMAPPR_CMD_GET_SCHEMA_VERSION:
		case REMAPPR_CMD_GET_CAPABILITIES:
		case REMAPPR_CMD_WRITE_CONFIG_BEGIN:
		case REMAPPR_CMD_WRITE_CONFIG_CHUNK:
		case REMAPPR_CMD_VALIDATE_CONFIG:
		case REMAPPR_CMD_COMMIT_CONFIG:
		case REMAPPR_CMD_ROLLBACK_CONFIG:
		case REMAPPR_CMD_READ_CONFIG_CHUNK:
#if defined(CONFIG_REMAPPR_CONTROL_PRESERVE)
		case REMAPPR_CMD_GET_CONFIG_REVISION:
		case REMAPPR_CMD_WRITE_CONFIG_BEGIN_GUARDED:
		case REMAPPR_CMD_PRESERVE_ADD:
		case REMAPPR_CMD_PRESERVE_MAP:
		case REMAPPR_CMD_GET_PRIVATE_CALLS:
#endif
		case REMAPPR_CMD_UNPAIR_RADIO:
#if defined(CONFIG_REMAPPR_BOOTLOADER)
		case REMAPPR_CMD_ENTER_BOOTLOADER:
#endif
#if defined(CONFIG_REMAPPR_FW_SLOT)
		case REMAPPR_CMD_FW_BEGIN:
		case REMAPPR_CMD_FW_WRITE:
		case REMAPPR_CMD_FW_STATUS:
		case REMAPPR_CMD_FW_APPLY:
		case REMAPPR_CMD_FW_CONFIRM:
		case REMAPPR_CMD_FW_ABORT:
#endif
#ifdef CONFIG_REMAPPR_DIAGNOSTICS
		case REMAPPR_CMD_GET_DIAGNOSTICS:
#endif
		case REMAPPR_CMD_GET_ERROR_COUNTERS:
		case REMAPPR_CMD_GET_CLUSTER_DIAG:
#if defined(CONFIG_REMAPPR_RELAY_TIMING)
		case REMAPPR_CMD_GET_RELAY_TIMING:
#endif
#ifdef CONFIG_REMAPPR_REPORT_RATE
		case REMAPPR_CMD_GET_RATE_LIMITS:
		case REMAPPR_CMD_SET_REPORT_RATE:
#endif
			/* AUTH_BEGIN/FINISH are deliberately excluded: this predicate
			 * also feeds uni_route_sealed, and a sealed-wrapped handshake
			 * would reset the session that opened it. The plaintext 0xE2
			 * handshake is routed explicitly in uni_route_plain. */
			return true;
		default:
			return false;
		}
	case REMAPPR_NS_KEYBOARD:
		return cmd == REMAPPR_CMD_SET_BASE_LAYER ||
		       cmd == REMAPPR_CMD_GET_LAYER_STATE ||
		       cmd == REMAPPR_CMD_GET_UNICODE_MODE ||
		       cmd == REMAPPR_CMD_SET_UNICODE_MODE;
	case REMAPPR_NS_LIGHTING:
		/* The whole §5.7 output-feedback family — each verb still ERR_CMDs
		 * in the flat dispatcher when its handler isn't wired. */
		return cmd == REMAPPR_CMD_SET_RGB ||
		       cmd == REMAPPR_CMD_HAPTIC_PULSE ||
		       cmd == REMAPPR_CMD_SET_DISPLAY;
	case REMAPPR_NS_PROFILES:
		return cmd == REMAPPR_CMD_GET_PROFILE_STATUS ||
		       cmd == REMAPPR_CMD_SELECT_PROFILE ||
		       cmd == REMAPPR_CMD_CLEAR_PROFILE;
	default:
		return false;
	}
}

/* Dispatch a new COMMON verb (0x04-0x09/0x16/0x17): parse the inner frame like
 * the base dispatcher and call the matching handler. */
static size_t uni_dispatch_common_new(struct remappr_control *c,
				      const uint8_t *req, size_t req_len,
				      uint8_t *resp, size_t resp_cap)
{
	struct inner_req r;

	if (!inner_parse(req, req_len, resp_cap, &r)) {
		return 0;
	}

	const uint8_t cmd = r.cmd;
	const uint8_t *arg = r.arg;
	const uint16_t arg_len = r.arg_len;

	uint8_t *data = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];
	size_t dcap = resp_cap - REMAPPR_CONTROL_RESP_HDR_LEN;
	uint16_t dlen = 0;
	uint8_t status;

	switch (cmd) {
	case REMAPPR_CMD_GET_PERSONALITY_MAP:
		status = h_personality_map(c, data, dcap, &dlen);
		break;
	case REMAPPR_CMD_GET_MANIFEST:
		status = h_manifest(c, data, dcap, &dlen);
		break;
	case REMAPPR_CMD_GET_LIMITS:
		status = h_limits(c, data, dcap, &dlen);
		break;
	case REMAPPR_CMD_GET_LINK_LIMITS:
		status = h_link_limits(c, data, dcap, &dlen);
		break;
#if defined(CONFIG_REMAPPR_IDENTITY)
	case REMAPPR_CMD_GET_IDENTITY:
		status = h_identity(c, data, dcap, &dlen);
		break;
#endif
	case REMAPPR_CMD_SUBSCRIBE_EVENTS:
		status = h_subscribe_events(c, arg, arg_len, data, dcap, &dlen);
		break;
	case REMAPPR_CMD_UNSUBSCRIBE:
		status = h_unsubscribe(c, arg, arg_len, data, dcap, &dlen);
		break;
	case REMAPPR_CMD_QUERY_STAGE_OFFSET:
		status = h_query_stage_offset(c, data, dcap, &dlen);
		break;
	case REMAPPR_CMD_GET_CONFIG_METADATA:
		status = h_config_metadata(c, arg, arg_len, data, dcap, &dlen);
		break;
#if defined(CONFIG_REMAPPR_BOOTLOADER)
	case REMAPPR_CMD_FW_GET_INFO:
		status = h_fw_info(arg, arg_len, data, dcap, &dlen);
		break;
#endif
	default:
		status = REMAPPR_CTRL_ERR_CMD;
		break;
	}

	return put_resp_hdr(resp, cmd, r.seq, status, dlen);
}

#if defined(CONFIG_REMAPPR_CONTROL_NS_KEYMAP)
/* True iff cmd is a NEW KEYBOARD-namespace verb (0xE2-only, absent from the
 * legacy flat switch): the physical layout, the layer/position bounds and the
 * behavior list. */
static bool uni_is_kbd_new_verb(uint8_t cmd)
{
	return cmd == REMAPPR_CMD_GET_KEY_LAYOUT ||
	       cmd == REMAPPR_CMD_GET_KEYMAP_BOUNDS ||
	       cmd == REMAPPR_CMD_GET_BEHAVIORS ||
	       cmd == REMAPPR_CMD_GET_TABLE_LIMITS ||
	       cmd == REMAPPR_CMD_GET_OP_SUPPORT;
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_KEYMAP)
/* Dispatch a NEW KEYBOARD verb: parse the inner frame like the base dispatcher
 * and call the matching handler. GET_KEY_LAYOUT is a read, so this is reached on
 * both the plaintext and the sealed universal paths. */
static size_t uni_dispatch_kbd_new(struct remappr_control *c,
				   const uint8_t *req, size_t req_len,
				   uint8_t *resp, size_t resp_cap, bool frag_ok)
{
	struct inner_req r;

	if (!inner_parse(req, req_len, resp_cap, &r)) {
		return 0;
	}

	const uint8_t cmd = r.cmd;
	const uint8_t *arg = r.arg;
	const uint16_t arg_len = r.arg_len;

	uint8_t *data = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];
	size_t dcap = resp_cap - REMAPPR_CONTROL_RESP_HDR_LEN;
	uint16_t dlen = 0;
	uint8_t status;

	switch (cmd) {
	case REMAPPR_CMD_GET_KEY_LAYOUT:
		status = h_key_layout(c, arg, arg_len, data, dcap, &dlen, frag_ok);
		break;
	case REMAPPR_CMD_GET_KEYMAP_BOUNDS:
		status = h_keymap_bounds(c, data, dcap, &dlen);
		break;
	case REMAPPR_CMD_GET_BEHAVIORS:
		status = h_behaviors(c, arg, arg_len, data, dcap, &dlen, frag_ok);
		break;
	case REMAPPR_CMD_GET_TABLE_LIMITS:
	case REMAPPR_CMD_GET_OP_SUPPORT: {
		const struct remappr_control_keymap_ops *k = c->keymap_ops;
		const bool lim = (cmd == REMAPPR_CMD_GET_TABLE_LIMITS);

		status = h_kbd_paged((k == NULL) ? NULL : (lim ? k->table_limits : k->op_support),
				     c->keymap_user, arg, arg_len, data, dcap, &dlen, frag_ok);
		break;
	}
	default:
		status = REMAPPR_CTRL_ERR_CMD;
		break;
	}

	return put_resp_hdr(resp, cmd, r.seq, status, dlen);
}
#endif

#ifdef CONFIG_REMAPPR_INPUT_LAYOUT
/* Dispatch an INPUT-namespace verb (input-layout plan §2). Reads only, so it is
 * reached on both universal paths; @p frag_ok as for uni_dispatch_kbd_new. */
static size_t uni_dispatch_input(struct remappr_control *c,
				 const uint8_t *req, size_t req_len,
				 uint8_t *resp, size_t resp_cap, bool frag_ok)
{
	struct inner_req r;

	if (!inner_parse(req, req_len, resp_cap, &r)) {
		return 0;
	}

	uint8_t *data = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];
	size_t dcap = resp_cap - REMAPPR_CONTROL_RESP_HDR_LEN;
	uint16_t dlen = 0;
	uint8_t status = REMAPPR_CTRL_ERR_CMD;

	if (r.cmd == REMAPPR_INPUT_GET_INPUT_LAYOUT) {
		status = h_input_layout(c, r.arg, r.arg_len, data, dcap, &dlen,
					frag_ok);
	}
	return put_resp_hdr(resp, r.cmd, r.seq, status, dlen);
}
#endif

#if defined(CONFIG_REMAPPR_CONTROL_NS_MOUSE)
/* Dispatch a MOUSE-namespace verb (§5.4). MOUSE opcodes are namespace-scoped
 * (they share numbers with COMMON), so this is reached ONLY under
 * REMAPPR_NS_MOUSE from the universal router — never the legacy flat switch.
 * @p sealed marks an authorized envelope: the SET_* verbs are mutating, so on
 * the plaintext path they report ERR_AUTH while auth is wired (mirroring the
 * gated dispatcher's plaintext policy); with auth off (dev builds) plaintext
 * mutation is allowed, matching every other mutating verb. */
static size_t uni_dispatch_mouse(struct remappr_control *c,
				 const uint8_t *req, size_t req_len,
				 uint8_t *resp, size_t resp_cap, bool sealed)
{
	struct inner_req r;

	/* The reply buffer must also hold the largest MOUSE reply (motion config). */
	if (resp_cap < REMAPPR_CONTROL_RESP_HDR_LEN + REMAPPR_CONTROL_MOTION_CONFIG_LEN ||
	    !inner_parse(req, req_len, resp_cap, &r)) {
		return 0;
	}

	const uint8_t cmd = r.cmd;
	const uint8_t *arg = r.arg;
	const uint16_t arg_len = r.arg_len;

	uint8_t *data = &resp[REMAPPR_CONTROL_RESP_HDR_LEN];
	uint16_t dlen = 0;
	uint8_t status = REMAPPR_CTRL_OK;
	const struct remappr_control_mouse_ops *ops = c->mouse_ops;

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	if (!sealed && c->auth != NULL &&
	    cmd != REMAPPR_MOUSE_GET_MOTION_CONFIG) {
		status = REMAPPR_CTRL_ERR_AUTH;
	} else
#else
	(void)sealed;
#endif
	switch (cmd) {
	case REMAPPR_MOUSE_GET_MOTION_CONFIG: {
		struct remappr_control_motion_config mc = {0};

		if (ops == NULL || ops->get_motion_config == NULL) {
			status = REMAPPR_CTRL_ERR_CMD;
			break;
		}
		if (ops->get_motion_config(c->mouse_user, &mc) != 0) {
			status = REMAPPR_CTRL_ERR_STATE;
			break;
		}
		data[0] = 1U; /* reply format version */
		data[1] = 0U;
		wr_u16(&data[2], mc.dpi_min);
		wr_u16(&data[4], mc.dpi_max);
		wr_u16(&data[6], mc.dpi_step);
		wr_u16(&data[8], mc.dpi);
		data[10] = mc.accel_profile;
		data[11] = mc.scroll_mode;
		dlen = REMAPPR_CONTROL_MOTION_CONFIG_LEN;
		break;
	}
	case REMAPPR_MOUSE_SET_DPI:
		if (ops == NULL || ops->set_dpi == NULL) {
			status = REMAPPR_CTRL_ERR_CMD;
		} else if (arg_len < REMAPPR_CONTROL_SET_DPI_ARGLEN) {
			status = REMAPPR_CTRL_ERR_ARG;
		} else if (ops->set_dpi(c->mouse_user, rd_u16(arg)) != 0) {
			status = REMAPPR_CTRL_ERR_ARG;
		}
		break;
	case REMAPPR_MOUSE_SET_ACCEL_PROFILE:
		if (ops == NULL || ops->set_accel_profile == NULL) {
			status = REMAPPR_CTRL_ERR_CMD;
		} else if (arg_len < REMAPPR_CONTROL_SET_ACCEL_ARGLEN) {
			status = REMAPPR_CTRL_ERR_ARG;
		} else if (ops->set_accel_profile(c->mouse_user, arg[0]) != 0) {
			status = REMAPPR_CTRL_ERR_ARG;
		}
		break;
	case REMAPPR_MOUSE_SET_SCROLL_MODE:
		if (ops == NULL || ops->set_scroll_mode == NULL) {
			status = REMAPPR_CTRL_ERR_CMD;
		} else if (arg_len < REMAPPR_CONTROL_SET_SCROLL_ARGLEN) {
			status = REMAPPR_CTRL_ERR_ARG;
		} else if (ops->set_scroll_mode(c->mouse_user, arg[0]) != 0) {
			status = REMAPPR_CTRL_ERR_ARG;
		}
		break;
	default:
		status = REMAPPR_CTRL_ERR_CMD;
		break;
	}

	return put_resp_hdr(resp, cmd, r.seq, status, dlen);
}
#endif

/* Route a plaintext inner frame: new-COMMON verbs here, legacy verbs through the
 * GATED dispatcher (a mutating verb in plaintext -> ERR_AUTH when auth wired). */
static size_t uni_route_plain(struct remappr_control *c, uint8_t ns,
			      const uint8_t *body, size_t body_len,
			      uint8_t *iresp, size_t icap)
{
	if (body_len < REMAPPR_CONTROL_REQ_HDR_LEN) {
		return 0;
	}

	uint8_t cmd = body[0];
	uint8_t seq = body[1];

	if (ns == REMAPPR_NS_COMMON && uni_is_common_new_verb(cmd)) {
		return uni_dispatch_common_new(c, body, body_len, iresp, icap);
	}
#if defined(CONFIG_REMAPPR_CONTROL_NS_KEYMAP)
	if (ns == REMAPPR_NS_KEYBOARD && uni_is_kbd_new_verb(cmd)) {
		/* Plaintext universal reply: fragmentable (§9.2), incl. the dongle
		 * relay — a large GET_KEY_LAYOUT ships as one FRAG chain. */
		return uni_dispatch_kbd_new(c, body, body_len, iresp, icap, true);
	}
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_MOUSE)
	if (ns == REMAPPR_NS_MOUSE) {
		return uni_dispatch_mouse(c, body, body_len, iresp, icap, false);
	}
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_JOYSTICK)
	if (ns == REMAPPR_NS_JOYSTICK) {
		return remappr_control_joystick_dispatch(c, body, body_len, iresp,
							 icap, false);
	}
#endif
#ifdef CONFIG_REMAPPR_PART_SETTINGS
	if (ns == REMAPPR_NS_SENSOR) {
		return remappr_control_sensor_dispatch(c, body, body_len, iresp, icap,
						       false);
	}
#endif
#ifdef CONFIG_REMAPPR_HOST_VALUES
	if (ns == REMAPPR_NS_HOST) {
		return remappr_control_host_dispatch(c, body, body_len, iresp, icap, false);
	}
#endif
#ifdef CONFIG_REMAPPR_CONTROL_NS_CLUSTER
	if (ns == REMAPPR_NS_CLUSTER) {
		return remappr_control_cluster_dispatch(c, body, body_len, iresp, icap, false);
	}
#endif
#ifdef CONFIG_REMAPPR_INPUT_LAYOUT
	if (ns == REMAPPR_NS_INPUT) {
		/* Plaintext: fragmentable, like GET_KEY_LAYOUT. */
		return uni_dispatch_input(c, body, body_len, iresp, icap, true);
	}
#endif
#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	/* §19 handshake over the universal/relay path (§6 handshake-over-relay):
	 * AUTH_BEGIN/FINISH ride as a PLAINTEXT inner COMMON verb — a handshake
	 * cannot be sealed, it is what establishes the seal. Route to the gated
	 * dispatcher, whose plaintext whitelist (cmd_open_plaintext) already admits
	 * exactly these two and rejects everything mutating. Deliberately NOT added to
	 * uni_legacy_pair: that predicate also feeds uni_route_sealed, and a
	 * sealed-wrapped handshake would reset the very session that opened it. The
	 * cross-transport owner guard recognises this relayed handshake by peeking the
	 * inner verb (remappr_ctrl_frame_is_handshake, called from the transport glue). */
	if (ns == REMAPPR_NS_COMMON &&
	    (cmd == REMAPPR_WIRE_CMD_AUTH_BEGIN ||
	     cmd == REMAPPR_WIRE_CMD_AUTH_FINISH)) {
		return remappr_control_dispatch_gated(c, body, body_len, iresp, icap);
	}
#endif
	if (uni_legacy_pair(ns, cmd)) {
#ifdef CONFIG_REMAPPR_CONTROL_AUTH
		return remappr_control_dispatch_gated(c, body, body_len, iresp, icap);
#else
		return remappr_control_dispatch(c, body, body_len, iresp, icap);
#endif
	}
	return uni_inner_status(iresp, icap, cmd, seq, REMAPPR_CTRL_ERR_CMD);
}

/* Write the response UCH (with the 0xE2 tag) into resp[0..8]. */
static void uni_put_resp_uch(uint8_t *resp, uint8_t ns, uint8_t request_id)
{
	resp[0] = REMAPPR_CONTROL_UNIVERSAL_TAG;
	resp[1] = REMAPPR_UCH_VERSION;
	resp[2] = ns;
	resp[3] = REMAPPR_UCH_FLAG_RESP;
	resp[4] = request_id;
	wr_u16(&resp[5], 0); /* target_node (direct attach) */
	wr_u16(&resp[7], 0); /* reserved */
}

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
/* Route a sealed (already AEAD-opened, authorized) inner frame: legacy verbs go
 * UNGATED to the raw dispatcher (mutating verbs allowed), new COMMON verbs as
 * usual. */
static size_t uni_route_sealed(struct remappr_control *c, uint8_t ns,
			       const uint8_t *body, size_t body_len,
			       uint8_t *iresp, size_t icap)
{
	if (body_len < REMAPPR_CONTROL_REQ_HDR_LEN) {
		return 0;
	}

	uint8_t cmd = body[0];
	uint8_t seq = body[1];

	if (ns == REMAPPR_NS_COMMON && uni_is_common_new_verb(cmd)) {
		return uni_dispatch_common_new(c, body, body_len, iresp, icap);
	}
#if defined(CONFIG_REMAPPR_CONTROL_NS_KEYMAP)
	if (ns == REMAPPR_NS_KEYBOARD && uni_is_kbd_new_verb(cmd)) {
		/* Sealed reply: the AEAD envelope cannot span frames, so the layout
		 * is capped to one on-air frame (the host re-issues start += count). */
		return uni_dispatch_kbd_new(c, body, body_len, iresp, icap, false);
	}
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_MOUSE)
	if (ns == REMAPPR_NS_MOUSE) {
		return uni_dispatch_mouse(c, body, body_len, iresp, icap, true);
	}
#endif
#if defined(CONFIG_REMAPPR_CONTROL_NS_JOYSTICK)
	if (ns == REMAPPR_NS_JOYSTICK) {
		return remappr_control_joystick_dispatch(c, body, body_len, iresp,
							 icap, true);
	}
#endif
#ifdef CONFIG_REMAPPR_PART_SETTINGS
	if (ns == REMAPPR_NS_SENSOR) {
		return remappr_control_sensor_dispatch(c, body, body_len, iresp, icap,
						       true);
	}
#endif
#ifdef CONFIG_REMAPPR_HOST_VALUES
	if (ns == REMAPPR_NS_HOST) {
		return remappr_control_host_dispatch(c, body, body_len, iresp, icap, true);
	}
#endif
#ifdef CONFIG_REMAPPR_CONTROL_NS_CLUSTER
	if (ns == REMAPPR_NS_CLUSTER) {
		return remappr_control_cluster_dispatch(c, body, body_len, iresp, icap, true);
	}
#endif
#ifdef CONFIG_REMAPPR_INPUT_LAYOUT
	if (ns == REMAPPR_NS_INPUT) {
		/* Sealed: one on-air frame per page. */
		return uni_dispatch_input(c, body, body_len, iresp, icap, false);
	}
#endif
	if (uni_legacy_pair(ns, cmd)) {
		return remappr_control_dispatch(c, body, body_len, iresp, icap);
	}
	return uni_inner_status(iresp, icap, cmd, seq, REMAPPR_CTRL_ERR_CMD);
}

/* Dispatch a sealed universal frame. @p env = [ctr]AEAD(UCH||inner)[tag] (the
 * bytes after the 0xE1 tag). @p outer_uch is NULL for the DIRECT-attach form
 * ([0xE2][0xE1]...) or points at the 8-byte cleartext outer UCH for the RELAY
 * form ([0xE2][UCH_outer][0xE1]..., §6.3). On the relay path the authenticated
 * inner UCH MUST equal the cleartext outer UCH byte-for-byte, and target_node may
 * be nonzero (the node's own short-id) — the one place a nonzero target is legal.
 * The reply is framed symmetrically (relay reply carries the cleartext outer UCH
 * so the dongle can correlate it). */
static size_t uni_dispatch_sealed_scratch(struct remappr_control *c,
					  const uint8_t *env, size_t env_len,
					  uint8_t *resp, size_t resp_cap,
					  const uint8_t *outer_uch, uint8_t *plain,
					  uint8_t *out)
{
	bool relay = (outer_uch != NULL);
	size_t plain_len = 0;

	if (remappr_control_auth_open(c->auth, env, env_len, plain,
				      REMAPPR_CONTROL_SEALED_SCRATCH,
				      &plain_len) != REMAPPR_CTRL_AUTH_OK) {
		/* Tamper / replay / no session: the inner UCH never decrypted, so there is
		 * no AUTHENTICATED address to echo. DIRECT attach returns a bare plaintext
		 * ERR_AUTH (the attached host reads it as-is). On the RELAY path, though, a
		 * bare reply has no outer UCH for the dongle to correlate (it keys reply
		 * routing on the cleartext outer UCH's request_id/ns), so it is dropped and
		 * the host sees a relay TIMEOUT instead of ERR_AUTH. Echo the cleartext outer
		 * UCH the dongle routed on (with the RESP flag) so the error gets home. This
		 * binds no trust and leaks nothing — the verb never ran — and the address is
		 * the one the host itself sent. */
		if (!relay) {
			return uni_inner_status(resp, resp_cap, 0, 0,
						REMAPPR_CTRL_ERR_AUTH);
		}
		if (resp_cap < 1U + REMAPPR_UCH_LEN + REMAPPR_CONTROL_RESP_HDR_LEN) {
			return 0;
		}
		resp[0] = REMAPPR_CONTROL_UNIVERSAL_TAG;
		memcpy(&resp[1], outer_uch, REMAPPR_UCH_LEN);
		resp[1 + 2] = REMAPPR_UCH_FLAG_RESP; /* UCH flags byte (offset 2) = RESP */
		size_t il = uni_inner_status(&resp[1 + REMAPPR_UCH_LEN],
					     resp_cap - 1 - REMAPPR_UCH_LEN, 0, 0,
					     REMAPPR_CTRL_ERR_AUTH);

		return 1U + REMAPPR_UCH_LEN + il;
	}
	if (plain_len < REMAPPR_UCH_LEN) {
		return 0; /* authenticated but too short to even carry a UCH: drop */
	}

	uint8_t uch_version = plain[0];
	uint8_t ns = plain[1];
	uint8_t flags = plain[2];
	uint8_t request_id = plain[3];
	uint16_t target = rd_u16(&plain[4]);
	uint16_t reserved = rd_u16(&plain[6]);
	const uint8_t *inner = &plain[REMAPPR_UCH_LEN];
	size_t inner_len = plain_len - REMAPPR_UCH_LEN;
	uint8_t icmd = inner_len >= 1 ? inner[0] : 0U;
	uint8_t iseq = inner_len >= 2 ? inner[1] : 0U;

	/* §6.3 authenticated-addressing check. On the relay path the cleartext outer
	 * UCH the dongle routed on MUST equal the sealed inner UCH over ALL 8 bytes
	 * (version|ns|flags|request_id|target(2)|reserved(2)) — a relay can route but
	 * cannot redirect target/namespace, flip flags, or splice request_id without
	 * breaking the 16-byte AEAD tag. Direct-attach keeps the Phase-1 invariant
	 * (target == 0). Either way: version 2, no request flags, reserved 0. */
	bool uch_bad = (uch_version != REMAPPR_UCH_VERSION) || (reserved != 0x0000) ||
		       (flags != 0);

	if (relay) {
		/* Constant-time over all 8 UCH bytes: the inner UCH is already AEAD-
		 * authenticated, but a timing-safe compare keeps the §6.3 address match
		 * free of any data-dependent early-out (free hardening, Phase I). */
		uch_bad = uch_bad || !remappr_crypto_ct_equal(outer_uch, plain,
							      REMAPPR_UCH_LEN);
	} else {
		uch_bad = uch_bad || (target != 0x0000);
	}

	/* Sealed plaintext response = UCH(RESP) || inner response. On the relay path
	 * target_node is echoed so the dongle can correlate the async reply. */
	const size_t out_cap = REMAPPR_CONTROL_SEALED_SCRATCH;

	out[0] = REMAPPR_UCH_VERSION;
	out[1] = ns;
	out[2] = REMAPPR_UCH_FLAG_RESP;
	out[3] = request_id;
	wr_u16(&out[4], relay ? target : 0x0000U);
	wr_u16(&out[6], 0);

	size_t ilen;

	if (uch_bad) {
		ilen = uni_inner_status(&out[REMAPPR_UCH_LEN],
					out_cap - REMAPPR_UCH_LEN, icmd, iseq,
					REMAPPR_CTRL_ERR_AUTH);
	} else {
		ilen = uni_route_sealed(c, ns, inner, inner_len,
					&out[REMAPPR_UCH_LEN],
					out_cap - REMAPPR_UCH_LEN);
		if (ilen == 0) {
			ilen = uni_inner_status(&out[REMAPPR_UCH_LEN],
						out_cap - REMAPPR_UCH_LEN,
						icmd, iseq, REMAPPR_CTRL_ERR_ARG);
		}
	}

	if (request_id == REMAPPR_UCH_REQUEST_ID_NONE) {
		return 0; /* fire-and-forget: executed, no reply */
	}

	/* Frame the reply. Direct: [0xE2][0xE1][ctr]AEAD(out)[tag]. Relay:
	 * [0xE2][UCH_outer'(cleartext RESP)][0xE1][ctr]AEAD(out)[tag] (§6.3). */
	size_t pos = 0;

	if (resp_cap < (relay ? (size_t)(1 + REMAPPR_UCH_LEN + 1) : (size_t)2)) {
		return 0;
	}
	resp[pos++] = REMAPPR_CONTROL_UNIVERSAL_TAG;
	if (relay) {
		memcpy(&resp[pos], out, REMAPPR_UCH_LEN); /* outer = the cleartext RESP UCH */
		pos += REMAPPR_UCH_LEN;
	}
	resp[pos++] = REMAPPR_CONTROL_SEALED_TAG;

	size_t sealed_len = 0;

	if (remappr_control_auth_seal(c->auth, out, REMAPPR_UCH_LEN + ilen,
				      &resp[pos], resp_cap - pos, &sealed_len) !=
	    REMAPPR_CTRL_AUTH_OK) {
		/* Reply too large to seal: seal a short ERR_ARG (UCH + header only). */
		uint8_t small[REMAPPR_UCH_LEN + REMAPPR_CONTROL_RESP_HDR_LEN];

		memcpy(small, out, REMAPPR_UCH_LEN);
		(void)uni_inner_status(&small[REMAPPR_UCH_LEN],
				       REMAPPR_CONTROL_RESP_HDR_LEN, icmd, iseq,
				       REMAPPR_CTRL_ERR_ARG);
		if (remappr_control_auth_seal(c->auth, small, sizeof(small),
					      &resp[pos], resp_cap - pos,
					      &sealed_len) != REMAPPR_CTRL_AUTH_OK) {
			return 0;
		}
	}
	return pos + sealed_len;
}

static size_t uni_dispatch_sealed(struct remappr_control *c, const uint8_t *env,
				  size_t env_len, uint8_t *resp, size_t resp_cap,
				  const uint8_t *outer_uch)
{
	if (c->auth == NULL || resp_cap < REMAPPR_CONTROL_RESP_HDR_LEN) {
		return 0;
	}

	/* A direct-attach sealed reply must fit one transport frame: past that the
	 * transport would §9.2-fragment it as if bytes 1..8 were a UCH, overwriting
	 * the AEAD counter and ciphertext with FRAG flags/seq. Capping here makes an
	 * oversized reply take the sealed ERR_ARG fallback instead. (The relay form
	 * carries a real cleartext outer UCH, so it fragments intact.) */
	if (outer_uch == NULL && resp_cap > REMAPPR_CONTROL_FRAME_CAP) {
		resp_cap = REMAPPR_CONTROL_FRAME_CAP;
	}

	uint8_t plain[REMAPPR_CONTROL_SEALED_SCRATCH];
	uint8_t out[REMAPPR_CONTROL_SEALED_SCRATCH];
	size_t n = uni_dispatch_sealed_scratch(c, env, env_len, resp, resp_cap,
					       outer_uch, plain, out);

	/* As in remappr_control_dispatch_sealed(): no decrypted bytes left behind. */
	remappr_crypto_zeroize(plain, sizeof(plain));
	remappr_crypto_zeroize(out, sizeof(out));
	return n;
}
#endif /* CONFIG_REMAPPR_CONTROL_AUTH */

bool remappr_ctrl_frame_is_handshake(const uint8_t *req, size_t n)
{
#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	if (req == NULL || n < 1U) {
		return false;
	}

	/* Legacy / direct plaintext framing: the verb is the first byte. */
	if (req[0] == REMAPPR_CMD_CONTROL_AUTH_BEGIN ||
	    req[0] == REMAPPR_CMD_CONTROL_AUTH_FINISH) {
		return true;
	}

	/* Universal plaintext framing (§6 relay): [0xE2][UCH ver=2 ...8...][inner].
	 * The two SEALED universal forms are deliberately NOT handshakes and fall
	 * outside this test: the direct sealed form is [0xE2][0xE1]... (req[1] is the
	 * 0xE1 tag, not the UCH version 2), and the relay sealed form is
	 * [0xE2][UCH][0xE1]... (the inner byte is 0xE1, not 0x60/0x61). A handshake
	 * can never be sealed — it is what establishes the seal. */
	if (req[0] == REMAPPR_CONTROL_UNIVERSAL_TAG &&
	    n >= 1U + REMAPPR_UCH_LEN + 1U && req[1] == REMAPPR_UCH_VERSION) {
		uint8_t inner = req[1U + REMAPPR_UCH_LEN];

		return inner == REMAPPR_CMD_CONTROL_AUTH_BEGIN ||
		       inner == REMAPPR_CMD_CONTROL_AUTH_FINISH;
	}

	return false;
#else
	/* No auth compiled in: there is no handshake verb, so nothing ever qualifies. */
	(void)req;
	(void)n;
	return false;
#endif /* CONFIG_REMAPPR_CONTROL_AUTH */
}

#ifdef CONFIG_REMAPPR_CONTROL_NS_CLUSTER
/* Whether (ns, cmd) changes device state, from the manifest's own verb records
 * (one source with GET_MANIFEST). The §19 handshake is not listed and changes
 * no state; any other unlisted verb counts as mutating (fail closed). */
static bool verb_mutates(struct remappr_control *c, uint8_t ns, uint8_t cmd)
{
	uint8_t buf[4U * 64U];
	size_t off = 0;
	uint16_t n = 0;

	if (ns == REMAPPR_NS_COMMON && (cmd == REMAPPR_WIRE_CMD_AUTH_BEGIN ||
					cmd == REMAPPR_WIRE_CMD_AUTH_FINISH)) {
		return false;
	}
	if (!man_ns_verbs(c, ns, buf, sizeof(buf), &off, &n)) {
		return true;
	}
	for (uint16_t i = 0; i < n; i++) {
		if (buf[(size_t)i * 4U] == cmd) {
			return (buf[(size_t)i * 4U + 1U] & REMAPPR_VFLAG_MUT) != 0U;
		}
	}
	return true;
}
#endif

/* @p relayed: the frame came over a relay leg (target_node may be non-zero).
 * @p writes_sealed: plaintext mutating verbs are refused whatever the auth
 * setting (the cluster relay, ruling Q13). */
static size_t uni_dispatch_ex(struct remappr_control *c,
			      const uint8_t *req, size_t req_len,
			      uint8_t *resp, size_t resp_cap, bool relayed,
			      bool writes_sealed)
{
	if (req_len < 2U || req[0] != REMAPPR_CONTROL_UNIVERSAL_TAG) {
		return 0;
	}

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	if (req[1] == REMAPPR_CONTROL_SEALED_TAG) {
		/* Direct-attach sealed: [0xE2][0xE1][ctr]AEAD(UCH || inner)[tag]. */
		return uni_dispatch_sealed(c, &req[2], req_len - 2, resp, resp_cap, NULL);
	}
#endif

	/* Outer UCH present (plaintext direct attach; or the relay sealed form). */
	if (req_len < 1U + REMAPPR_UCH_LEN + REMAPPR_CONTROL_REQ_HDR_LEN ||
	    resp_cap < 1U + REMAPPR_UCH_LEN + REMAPPR_CONTROL_RESP_HDR_LEN) {
		return 0;
	}

	const uint8_t *u = &req[1];
	const uint8_t *body = &req[1 + REMAPPR_UCH_LEN];
	size_t body_len = req_len - 1 - REMAPPR_UCH_LEN;

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	/* Relay sealed form (§6.3): [0xE2][UCH_outer][0xE1][ctr]AEAD(UCH_inner||inner)
	 * [tag]. Detected purely by the 0xE1 after the outer UCH — no plaintext verb
	 * can carry 0xE1 as its cmd byte (opcodes 0x80-0xFF are reserved, §5.1). This
	 * is checked BEFORE the outer-version gate on purpose: a corrupted outer UCH
	 * byte — INCLUDING the version byte — must be caught by the authenticated
	 * full-8-byte UCH equality inside uni_dispatch_sealed (-> ERR_AUTH), never
	 * silently dropped. The cleartext outer UCH (@p u) is what the dongle routed
	 * on; it is the ONE path where target_node != 0 is legal (the node's own
	 * short-id, proven by the AEAD). */
	if (body_len >= 1 && body[0] == REMAPPR_CONTROL_SEALED_TAG) {
		return uni_dispatch_sealed(c, &body[1], body_len - 1, resp, resp_cap, u);
	}
#endif

	if (u[0] != REMAPPR_UCH_VERSION) {
		return 0; /* unknown framing — cannot trust the UCH */
	}

	uint8_t ns = u[1];
	uint8_t flags = u[2];
	uint8_t request_id = u[3];
	uint16_t target = rd_u16(&u[4]);
	uint16_t reserved = rd_u16(&u[6]);
	bool suppress = (request_id == REMAPPR_UCH_REQUEST_ID_NONE);

	/* Direct-attach invariant for the PLAINTEXT path: reserved 0, no request
	 * flags, and target 0 UNLESS the frame was relayed. A relayed frame arrived
	 * over the authenticated radio session and the dongle routed it here on this
	 * node's short-id, so a plaintext outer-UCH target_node != 0 is authenticated
	 * by the relay leg (N2b, replacing the old kb_control outer-target rewrite).
	 * reserved/flags stay strict on every path. */
	bool unsupported = (!relayed && target != 0x0000) || (reserved != 0x0000) ||
			   (flags != 0);

	if (unsupported) {
		if (suppress) {
			return 0;
		}
		uni_put_resp_uch(resp, ns, request_id);
		(void)uni_inner_status(&resp[1 + REMAPPR_UCH_LEN],
				       resp_cap - 1 - REMAPPR_UCH_LEN, body[0],
				       body[1], REMAPPR_CTRL_ERR_CMD);
		return 1U + REMAPPR_UCH_LEN + REMAPPR_CONTROL_RESP_HDR_LEN;
	}

#ifdef CONFIG_REMAPPR_CONTROL_NS_CLUSTER
	/* Q13: over the cluster relay a member only reads in plaintext. */
	if (writes_sealed && verb_mutates(c, ns, body[0])) {
		if (suppress) {
			return 0;
		}
		uni_put_resp_uch(resp, ns, request_id);
		(void)uni_inner_status(&resp[1 + REMAPPR_UCH_LEN],
				       resp_cap - 1 - REMAPPR_UCH_LEN, body[0],
				       body[1], REMAPPR_CTRL_ERR_AUTH);
		return 1U + REMAPPR_UCH_LEN + REMAPPR_CONTROL_RESP_HDR_LEN;
	}
#else
	ARG_UNUSED(writes_sealed);
#endif
	/* Plaintext universal: route the inner frame under its namespace into the
	 * response's inner area (resp[9..]); then prepend the response UCH. */
	size_t ilen = uni_route_plain(c, ns, body, body_len,
				      &resp[1 + REMAPPR_UCH_LEN],
				      resp_cap - 1 - REMAPPR_UCH_LEN);
	if (ilen == 0 || suppress) {
		return 0;
	}
	uni_put_resp_uch(resp, ns, request_id);
	return 1U + REMAPPR_UCH_LEN + ilen;
}

size_t remappr_control_dispatch_universal(struct remappr_control *c,
					  const uint8_t *req, size_t req_len,
					  uint8_t *resp, size_t resp_cap)
{
	/* Direct attach (USB / BLE): the strict Phase-1 invariant (target 0). */
	return uni_dispatch_ex(c, req, req_len, resp, resp_cap, false, false);
}

size_t remappr_control_dispatch_universal_relayed(struct remappr_control *c,
						  const uint8_t *req,
						  size_t req_len, uint8_t *resp,
						  size_t resp_cap)
{
	/* App -> dongle -> node relayed control (RUCP §6): the frame was decrypted
	 * off the authenticated radio session and routed here by the dongle on this
	 * node's short-id, so a plaintext outer-UCH target_node != 0 is authenticated
	 * by the relay leg. Every other invariant (reserved, flags, the sealed AEAD
	 * path) is identical to the direct entry above. Callers MUST restrict this to
	 * frames that genuinely arrived over the relay leg (CTRL_OWNER_RADIO).
	 *
	 * ENDPOINT-ONLY: this node is the terminal recipient. `target` is admitted
	 * (non-zero allowed) but is NEVER used to route or forward — uni_route_plain
	 * ignores it. If node-bus 2-hop control forwarding (ROUTE_UPDATE) is ever
	 * added, the forwarding site MUST re-check `target` against this node's own
	 * short-id before relaying onward; do NOT turn the accepted plaintext target
	 * into a routing primitive (that would move the trust boundary — a frame
	 * sealed for node A could be forwarded to an arbitrary node B). */
	return uni_dispatch_ex(c, req, req_len, resp, resp_cap, true, false);
}

#ifdef CONFIG_REMAPPR_CONTROL_NS_CLUSTER
size_t remappr_control_dispatch_universal_cluster(struct remappr_control *c,
						  const uint8_t *req, size_t req_len,
						  uint8_t *resp, size_t resp_cap)
{
	/* Endpoint of the cluster relay (§7.3): as the dongle relay leg, plus Q13,
	 * plaintext reads only; writes need the app's sealed session. */
	return uni_dispatch_ex(c, req, req_len, resp, resp_cap, true, true);
}
#endif
