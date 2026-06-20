/*
 * Remappr control protocol — request/response dispatch (architecture plan §18).
 *
 * The control path (app <-> firmware config/debug/update) is separate from the
 * fast HID path. This is the transport-agnostic command core: it parses one
 * request frame and builds one response frame, driving the dual-slot config
 * store (§19) and, on commit, an activation callback that decodes the new blob
 * into the engine. Transports (vendor HID, BLE GATT, dongle bridge) just move
 * frames in and out — see subsys/remappr/control.
 *
 * Pure C, no Zephyr dependency, so the protocol logic is unit-tested on
 * native_sim end-to-end (push -> commit -> activate) with a RAM-backed store.
 *
 * Frame layout (little-endian):
 *   request  : u8 cmd | u8 seq | u16 arg_len | arg[arg_len]
 *   response : u8 cmd | u8 seq | u8 status | u8 _pad | u16 data_len | data[]
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REMAPPR_CONTROL_H_
#define REMAPPR_CONTROL_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include <remappr/config_store.h>
#include <remappr/profile_slots.h>
#ifdef CONFIG_REMAPPR_DIAGNOSTICS
#include <remappr/diagnostics.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define REMAPPR_CONTROL_PROTO_MIN 1
#define REMAPPR_CONTROL_PROTO_MAX 1

#define REMAPPR_CONTROL_REQ_HDR_LEN  4
#define REMAPPR_CONTROL_RESP_HDR_LEN 6

/** Command set (§18, M3 minimal: device info + config read/write/commit). */
enum remappr_control_cmd {
	REMAPPR_CMD_GET_DEVICE_INFO    = 0x01,
	REMAPPR_CMD_GET_SCHEMA_VERSION = 0x02,
	/* Feature-capability bitmask (enum remappr_control_cap) so the app can
	 * discover which optional verbs this node actually serves before using
	 * them. Always available; reflects which handlers are wired. */
	REMAPPR_CMD_GET_CAPABILITIES   = 0x03, /* data: u32 cap bitmask (LE) */
	REMAPPR_CMD_WRITE_CONFIG_BEGIN = 0x10,
	REMAPPR_CMD_WRITE_CONFIG_CHUNK = 0x11,
	REMAPPR_CMD_VALIDATE_CONFIG    = 0x12,
	REMAPPR_CMD_COMMIT_CONFIG      = 0x13,
	REMAPPR_CMD_ROLLBACK_CONFIG    = 0x14,
	REMAPPR_CMD_READ_CONFIG_CHUNK  = 0x15,

	/* BLE multi-host profile slots (§13, M6). Available only when a profile
	 * manager is wired via remappr_control_set_profiles(); otherwise these
	 * report REMAPPR_CTRL_ERR_CMD like any unknown command. */
	REMAPPR_CMD_GET_PROFILE_STATUS = 0x20,
	REMAPPR_CMD_SELECT_PROFILE     = 0x21, /* arg: u8 slot index */
	REMAPPR_CMD_CLEAR_PROFILE      = 0x22, /* arg: u8 slot index */

	/* RGB lighting (§7/§18, M10). Available only when an RGB handler is wired
	 * via remappr_control_set_rgb_handler(); otherwise reports ERR_CMD. The
	 * firmware owns the epoch clock, so the app sends only the effect state. */
	REMAPPR_CMD_SET_RGB            = 0x30, /* arg: effect,hue,sat,val,speed */

	/* Runtime layer control (§28, M12.4). Available only when layer ops are
	 * wired via remappr_control_set_layer_ops(); otherwise report ERR_CMD.
	 * Layers/macros/encoders are otherwise carried in the config blob — these
	 * verbs are the live, app-driven layer switch the engine supports now. */
	REMAPPR_CMD_SET_BASE_LAYER     = 0x40, /* arg: u8 layer index */
	REMAPPR_CMD_GET_LAYER_STATE    = 0x41, /* data: u8 base,active,count */

#ifdef CONFIG_REMAPPR_DIAGNOSTICS
	/* Read-only diagnostics snapshot (§20, Phase H). Available only when a
	 * source is wired via remappr_control_set_diag_source(); otherwise reports
	 * ERR_CMD. Stays open (no auth) under the §19 control auth. Its own 0x50
	 * range keeps the observability verbs grouped and out of the config range. */
	REMAPPR_CMD_GET_DIAGNOSTICS    = 0x50, /* data: remappr_diagnostics frame */
#endif

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	/* Control-plane auth handshake (§19, Phase I). Always reachable in the
	 * clear so a host can open a session; the mutating verbs above are then
	 * accepted only inside a sealed envelope (remappr_control_dispatch_sealed)
	 * proving possession of the bonded identity. A 32-byte X25519 public key
	 * each way fits one 64-byte control frame. */
	REMAPPR_CMD_CONTROL_AUTH_BEGIN  = 0x60, /* data: 32-byte device pubkey   */
	REMAPPR_CMD_CONTROL_AUTH_FINISH = 0x61, /* arg:  32-byte host pubkey     */
#endif
};

/** Feature-capability bits reported by GET_CAPABILITIES (append only). These
 *  are control-verb capabilities, distinct from the node-bus HELLO caps
 *  (enum remappr_node_cap). */
enum remappr_control_cap {
	REMAPPR_CTRL_CAP_CONFIG   = 1u << 0, /* config read/write/commit (always) */
	REMAPPR_CTRL_CAP_PROFILES = 1u << 1, /* BLE profile slots wired           */
	REMAPPR_CTRL_CAP_RGB      = 1u << 2, /* SET_RGB handler wired             */
	REMAPPR_CTRL_CAP_LAYERS   = 1u << 3, /* runtime layer ops wired           */
#ifdef CONFIG_REMAPPR_DIAGNOSTICS
	REMAPPR_CTRL_CAP_DIAGNOSTICS = 1u << 4, /* GET_DIAGNOSTICS source wired   */
#endif
#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	REMAPPR_CTRL_CAP_AUTH     = 1u << 5, /* control-plane auth session wired   */
#endif
};

/** GET_LAYER_STATE data length: base + active + count. */
#define REMAPPR_CONTROL_LAYER_STATE_LEN 3

/** SET_RGB argument length: effect + hue + sat + val + speed. */
#define REMAPPR_CONTROL_SET_RGB_ARGLEN 5

enum remappr_control_status {
	REMAPPR_CTRL_OK           = 0,
	REMAPPR_CTRL_ERR_CMD      = 1, /* unknown command            */
	REMAPPR_CTRL_ERR_ARG      = 2, /* malformed args / length    */
	REMAPPR_CTRL_ERR_STATE    = 3, /* wrong staging state        */
	REMAPPR_CTRL_ERR_STORAGE  = 4, /* backend I/O failure        */
	REMAPPR_CTRL_ERR_INVALID  = 5, /* config failed validation   */
	REMAPPR_CTRL_ERR_VERSION  = 6, /* stale config_version       */
	REMAPPR_CTRL_ERR_ACTIVATE = 7, /* decode/activation failed   */
	REMAPPR_CTRL_ERR_AUTH     = 8, /* mutating verb needs a sealed,
					* possession-proven envelope (§19)   */
};

struct remappr_device_info {
	uint16_t schema_version;
	uint8_t  fw_major;
	uint8_t  fw_minor;
	uint8_t  fw_patch;
	uint16_t hw_rev;
};

/**
 * Called after a successful COMMIT to activate the new config: decode @p blob
 * and hand the keymap to the engine (remappr_engine_set_keymap). Returns 0 on
 * success; non-zero maps to REMAPPR_CTRL_ERR_ACTIVATE.
 */
typedef int (*remappr_control_activate_fn)(void *user, const uint8_t *blob,
					   size_t len);

/**
 * Called after a SELECT_PROFILE / CLEAR_PROFILE command with the action bitmask
 * (enum remappr_pslot_action) the profile manager emitted, so the BLE host glue
 * can apply it (stop/disconnect/advertise/unbond) against the active slot. May
 * be NULL — the command still updates manager state and replies OK.
 */
typedef void (*remappr_control_profile_action_fn)(void *user, uint32_t action);

/**
 * Called on a SET_RGB command with the decoded effect state (the firmware stamps
 * the epoch clock itself, so it is not on the wire). The glue applies it — e.g.
 * builds a remappr_rgb_sync and floods it via the §7 RGB service. @return 0 on
 * success; non-zero maps to REMAPPR_CTRL_ERR_INVALID (e.g. unknown effect).
 */
typedef int (*remappr_control_rgb_fn)(void *user, uint8_t effect, uint8_t hue,
				      uint8_t sat, uint8_t val, uint8_t speed);

/**
 * Runtime layer control ops (§28). @p set_base switches the base layer and
 * returns 0 on success, non-zero for an out-of-range layer (-> ERR_ARG).
 * @p get_state reports the base layer, the effective active layer, and the
 * total layer count. Both run on the dispatch thread (the engine's thread).
 */
struct remappr_control_layer_ops {
	int  (*set_base)(void *user, uint8_t layer);
	void (*get_state)(void *user, uint8_t *base, uint8_t *active,
			  uint8_t *count);
};

#ifdef CONFIG_REMAPPR_DIAGNOSTICS
/**
 * Fill @p out with a fresh diagnostics snapshot for GET_DIAGNOSTICS (§20). The
 * glue reads the live values (reset cause, role/personality, enabled modules,
 * resource headroom, stack high-water) — see subsys/remappr/diagnostics. Runs on
 * the dispatch thread. @return 0 on success; non-zero maps to ERR_STATE.
 */
typedef int (*remappr_control_diag_fn)(void *user,
				       struct remappr_diagnostics *out);
#endif

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
/* Forward declaration: the auth session FSM + keys live in lib/control_auth; the
 * control core only holds a pointer to one (wired via remappr_control_set_auth).
 * The full type is pulled in by control.c, not by every control.h includer. */
struct remappr_control_auth;
#endif

struct remappr_control {
	struct remappr_device_info  info;
	struct remappr_config_store *store;
	remappr_control_activate_fn  activate;
	void                        *activate_user;

	/* Optional BLE profile-slot manager (§13). NULL until wired via
	 * remappr_control_set_profiles(); profile commands then report ERR_CMD. */
	struct remappr_profile_mgr        *profiles;
	remappr_control_profile_action_fn  profile_action;
	void                              *profile_action_user;

	/* Optional RGB handler (§7/§18). NULL until wired via
	 * remappr_control_set_rgb_handler(); SET_RGB then reports ERR_CMD. */
	remappr_control_rgb_fn  rgb;
	void                   *rgb_user;

	/* Optional runtime layer ops (§28). NULL until wired via
	 * remappr_control_set_layer_ops(); the layer verbs then report ERR_CMD. */
	const struct remappr_control_layer_ops *layer_ops;
	void                                   *layer_user;

#ifdef CONFIG_REMAPPR_DIAGNOSTICS
	/* Optional diagnostics source (§20). NULL until wired via
	 * remappr_control_set_diag_source(); GET_DIAGNOSTICS then reports ERR_CMD. */
	remappr_control_diag_fn  diag;
	void                    *diag_user;
#endif

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
	/* Optional control-plane auth session (§19, Phase I). NULL until wired via
	 * remappr_control_set_auth(); when wired, mutating verbs are served only
	 * through remappr_control_dispatch_sealed() (a possession-proven envelope)
	 * and a plaintext mutating verb reports ERR_AUTH. Reads stay open. */
	struct remappr_control_auth *auth;

	/* Optional FINISH bond policy (§19). NULL => first-contact TOFU (the pre-
	 * glue behavior); when wired the core pins the session to the bonded host
	 * identity. See struct remappr_control_auth_hooks. */
	const struct remappr_control_auth_hooks *auth_hooks;
#endif
};

void remappr_control_init(struct remappr_control *c,
			  const struct remappr_device_info *info,
			  struct remappr_config_store *store,
			  remappr_control_activate_fn activate,
			  void *activate_user);

/**
 * Wire a BLE profile-slot manager (§13) into the control core, enabling the
 * GET_PROFILE_STATUS / SELECT_PROFILE / CLEAR_PROFILE commands. @p action (may
 * be NULL) receives the action bitmask each select/clear emits so the glue can
 * drive the radio. Pass @p profiles = NULL to disable the commands again.
 */
void remappr_control_set_profiles(struct remappr_control *c,
				  struct remappr_profile_mgr *profiles,
				  remappr_control_profile_action_fn action,
				  void *action_user);

/**
 * Wire an RGB handler (§7/§18) into the control core, enabling the SET_RGB
 * command. @p fn receives the decoded effect state to apply. Pass @p fn = NULL
 * to disable the command again (SET_RGB then reports ERR_CMD).
 */
void remappr_control_set_rgb_handler(struct remappr_control *c,
				     remappr_control_rgb_fn fn, void *user);

/**
 * Wire runtime layer ops (§28) into the control core, enabling the
 * SET_BASE_LAYER / GET_LAYER_STATE commands and the LAYERS capability bit.
 * @p ops must outlive the control core. Pass @p ops = NULL to disable the
 * commands again (they then report ERR_CMD).
 */
void remappr_control_set_layer_ops(struct remappr_control *c,
				   const struct remappr_control_layer_ops *ops,
				   void *user);

#ifdef CONFIG_REMAPPR_DIAGNOSTICS
/**
 * Wire a diagnostics source (§20) into the control core, enabling the
 * GET_DIAGNOSTICS command and the DIAGNOSTICS capability bit. @p fn fills a
 * fresh snapshot per request. Pass @p fn = NULL to disable the command again
 * (GET_DIAGNOSTICS then reports ERR_CMD).
 */
void remappr_control_set_diag_source(struct remappr_control *c,
				     remappr_control_diag_fn fn, void *user);
#endif

#ifdef CONFIG_REMAPPR_CONTROL_AUTH
/**
 * Wire a control-plane auth session (§19) into the control core: enables the
 * CONTROL_AUTH_BEGIN/FINISH handshake verbs and the AUTH capability bit, and
 * gates the mutating verbs — once wired they are accepted only through
 * remappr_control_dispatch_sealed(). @p auth must outlive the control core (it
 * holds the handshake FSM and session keys). Pass @p auth = NULL to disable.
 */
void remappr_control_set_auth(struct remappr_control *c,
			      struct remappr_control_auth *auth);

/*
 * Transport frame tag (host<->device) marking a SEALED control envelope, so one
 * report stream carries both plaintext frames (byte 0 = command id, 0x01..0x7F)
 * and sealed envelopes. 0xE1 collides with neither a command id nor the
 * transport event tag (0xE0): a transport strips it and routes the rest to
 * remappr_control_dispatch_sealed(), and prepends it to a sealed reply.
 * Plaintext frames carry no tag.
 */
#define REMAPPR_CONTROL_SEALED_TAG 0xE1U

/* FINISH bond-policy verdict the hook returns per handshake. */
enum remappr_control_bond_verdict {
	REMAPPR_CONTROL_BOND_TOFU = 0, /* allow a first-contact/rebind bind (out unused) */
	REMAPPR_CONTROL_BOND_ENFORCE,  /* require the presented key to equal @p out      */
	REMAPPR_CONTROL_BOND_DENY,     /* refuse the handshake (e.g. bond unreadable)     */
};

/**
 * FINISH bond policy (§19). The pure core derives the session against whatever
 * host key FINISH carries, so a bonded device MUST pin that key to the trusted
 * identity — otherwise any host could establish a working session and seal
 * mutating verbs. The pin (the stored bond) and its presence-gated override live
 * in NVS/uptime glue, not the core, so the core defers to these hooks. With no
 * hooks wired the handshake is first-contact TOFU.
 */
struct remappr_control_auth_hooks {
	/* Per-FINISH verdict: ENFORCE (fill @p out, 32 B, with the bonded host key
	 * the presented key must match), TOFU (allow a bind — no bond stored, or a
	 * presence-authorized rebind), or DENY (refuse: e.g. the bond store cannot be
	 * read, so the gate fails closed instead of downgrading to TOFU). */
	enum remappr_control_bond_verdict (*bond_policy)(void *ctx, uint8_t out[32]);
	/* Called only after a TOFU FINISH establishes a session: persist @p peer
	 * (32 B) as the new bond. The glue must also spend the presence window here
	 * regardless of whether persistence succeeds (one rebind per window). */
	void (*on_bound)(void *ctx, const uint8_t peer[32]);
	void *ctx;
};

/**
 * Wire the FINISH bond policy above into the control core. @p hooks must outlive
 * the core. Pass NULL to revert to first-contact TOFU. Needs an auth session
 * (remappr_control_set_auth) to have any effect.
 */
void remappr_control_set_auth_hooks(struct remappr_control *c,
				    const struct remappr_control_auth_hooks *hooks);

/**
 * Plaintext dispatch entry for an auth-aware transport: identical to
 * remappr_control_dispatch() for reads and the handshake verbs, but a mutating
 * (or unknown) verb is refused with REMAPPR_CTRL_ERR_AUTH — it must instead
 * arrive sealed via remappr_control_dispatch_sealed(). With no session wired
 * (@p c->auth == NULL) it is a transparent pass-through, so a transport may call
 * it unconditionally. (The gate lives here, not in remappr_control_dispatch(),
 * so the base router stays byte-for-byte identical on no-auth builds.)
 *
 * @return response length, same contract as remappr_control_dispatch().
 */
size_t remappr_control_dispatch_gated(struct remappr_control *c,
				      const uint8_t *req, size_t req_len,
				      uint8_t *resp, size_t resp_cap);

/**
 * Dispatch one sealed request envelope (counter | ciphertext | tag) from a host
 * that holds a session: open it (proving possession of the bonded identity and
 * rejecting replays), route the inner verb WITHOUT the plaintext mutating-verb
 * gate, and seal the response back into @p resp. On any open failure (tamper,
 * replay, no session) it replies with a short plaintext ERR_AUTH status frame.
 *
 * @return sealed response length, or 0 if auth is not wired or @p resp_cap is
 *         too small for the reply.
 */
size_t remappr_control_dispatch_sealed(struct remappr_control *c,
				       const uint8_t *env, size_t env_len,
				       uint8_t *resp, size_t resp_cap);
#endif

/**
 * Dispatch one request frame and build one response frame into @p resp.
 *
 * @return response length (>= REMAPPR_CONTROL_RESP_HDR_LEN), or 0 if the
 *         request is too short to parse or @p resp_cap is too small for a
 *         header (nothing can be replied).
 */
size_t remappr_control_dispatch(struct remappr_control *c, const uint8_t *req,
				size_t req_len, uint8_t *resp, size_t resp_cap);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CONTROL_H_ */
