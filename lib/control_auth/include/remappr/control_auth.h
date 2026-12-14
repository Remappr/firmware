/*
 * Remappr control-plane authentication — device side (architecture plan §19).
 *
 * Closes the CONTROL plane: an untrusted USB/BLE host must not silently rewrite
 * config or trigger firmware ops. Radio is already encrypted (lib/radio_crypto)
 * and firmware is signed (MCUboot); this is the third leg.
 *
 * Model: the host holds a STATIC X25519 identity key; its public half is bonded
 * to the device once, gated by physical presence (the §G safe-boot button — that
 * glue lives outside this pure layer). Each session the device offers a FRESH
 * ephemeral key (BEGIN); the host completes an ephemeral-static ECDH (FINISH) and
 * both derive an AES-128-CCM session key over the transcript. The device then
 * accepts mutating commands only inside AEAD envelopes the host can only produce
 * with its identity private key — proving possession of the bonded identity.
 * Reads stay open; only writes are gated (the control core enforces that).
 *
 * This is the PURE device-side state machine + envelope codec, built on
 * lib/crypto_core (PSA): zero Zephyr dependency, no persistence, no transport —
 * so it is unit-tested and fuzzed on native_sim. The bond store (NVS), the
 * presence bootstrap, and the control-verb wiring are separate glue layers.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
 */

#ifndef REMAPPR_CONTROL_AUTH_H_
#define REMAPPR_CONTROL_AUTH_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include <psa/crypto.h>

#ifdef __cplusplus
extern "C" {
#endif

enum remappr_control_auth_result {
	REMAPPR_CTRL_AUTH_OK      = 0,
	REMAPPR_CTRL_AUTH_EINVAL  = -1, /* NULL arg / malformed length        */
	REMAPPR_CTRL_AUTH_ENOSPC  = -2, /* destination buffer too small       */
	REMAPPR_CTRL_AUTH_ESTATE  = -3, /* call out of handshake order         */
	REMAPPR_CTRL_AUTH_EAUTH   = -5, /* bond mismatch / MIC verify failed   */
	REMAPPR_CTRL_AUTH_EREPLAY = -6, /* counter not strictly increasing     */
	REMAPPR_CTRL_AUTH_ECRYPTO = -7, /* underlying PSA operation failed      */
};

#define REMAPPR_CTRL_AUTH_PUBKEY_LEN 32U /* X25519 public key            */
#define REMAPPR_CTRL_AUTH_TAG_LEN    16U /* AES-CCM tag (full strength)  */
#define REMAPPR_CTRL_AUTH_CTR_LEN     4U /* per-frame counter on the wire */

/** Bytes added to a plaintext command by remappr_control_auth_seal(): the
 *  4-byte counter prefix plus the 16-byte AEAD tag. */
#define REMAPPR_CTRL_AUTH_ENVELOPE_OVERHEAD \
	(REMAPPR_CTRL_AUTH_CTR_LEN + REMAPPR_CTRL_AUTH_TAG_LEN)

enum remappr_control_auth_state {
	REMAPPR_CTRL_AUTH_IDLE = 0,
	REMAPPR_CTRL_AUTH_AWAIT_FINISH,
	REMAPPR_CTRL_AUTH_ESTABLISHED,
	REMAPPR_CTRL_AUTH_FAILED,
};

/** Device-side auth session. Treat as opaque; allocate on the stack/bss. */
struct remappr_control_auth {
	enum remappr_control_auth_state state;
	psa_key_id_t ephemeral;   /* device ephemeral X25519 (AWAIT_FINISH)  */
	psa_key_id_t session_key; /* AES-128-CCM session key (ESTABLISHED)   */
	uint8_t device_pub[REMAPPR_CTRL_AUTH_PUBKEY_LEN]; /* this session's   */
	uint8_t host_pub[REMAPPR_CTRL_AUTH_PUBKEY_LEN];   /* peer identity    */
	uint32_t tx_counter; /* device -> host                                */
	uint32_t rx_last;    /* highest host -> device counter accepted        */
	bool rx_any;
	/* Staged rekey (§19): a BEGIN against a LIVE session generates here
	 * WITHOUT disturbing the established session above, so a foreign BEGIN that
	 * fails the FINISH bond gate cannot tear down the legitimate host's session
	 * (single-active-connection DoS). Non-NULL pending_ephemeral while
	 * ESTABLISHED == a rekey is staged; FINISH commits it only on success. */
	psa_key_id_t pending_ephemeral;
	uint8_t pending_device_pub[REMAPPR_CTRL_AUTH_PUBKEY_LEN];
};

/** Destroy any live keys and return the session to IDLE (idempotent). */
void remappr_control_auth_reset(struct remappr_control_auth *s);

/**
 * BEGIN: generate a fresh ephemeral keypair and write this session's 32-byte
 * device public key to @p out. From IDLE/AWAIT_FINISH/FAILED this resets and
 * moves to AWAIT_FINISH. From ESTABLISHED it STAGES the new ephemeral aside and
 * leaves the live session serving traffic (§19): the replacement is committed
 * only by a FINISH that passes the bond gate, so a foreign BEGIN that can never
 * complete cannot drop the established host's session.
 * @return REMAPPR_CTRL_AUTH_PUBKEY_LEN, or a negative error.
 */
int remappr_control_auth_begin(struct remappr_control_auth *s, uint8_t *out,
			       size_t out_cap);

/**
 * FINISH: complete the handshake with the host's 32-byte static public key.
 * Derives the AES-128-CCM session key from ECDH(ephemeral, host_pub) over the
 * transcript (device_pub || host_pub). If @p expected_bond is non-NULL the host
 * key must equal it (constant-time) or the call fails EAUTH; pass NULL for a
 * first-contact bind whose authorization the caller gates by physical presence.
 * A fresh handshake (AWAIT_FINISH) that fails moves to FAILED. A staged rekey
 * (BEGIN issued while ESTABLISHED) is ATOMIC: on success it replaces the live
 * session (counters reset); on ANY failure (bond, crypto) the staged material
 * is discarded and the established session is left untouched.
 * On success moves to / stays ESTABLISHED. @return OK or a negative error.
 */
int remappr_control_auth_finish(struct remappr_control_auth *s,
				const uint8_t host_pub[REMAPPR_CTRL_AUTH_PUBKEY_LEN],
				const uint8_t *expected_bond);

/** @return true once the handshake has established a session key. */
bool remappr_control_auth_established(const struct remappr_control_auth *s);

/** @return true while a session is in progress or live (AWAIT_FINISH or
 *  ESTABLISHED) — i.e. a handshake has claimed the session and a foreign
 *  transport must not tear it down. False when IDLE or FAILED. */
bool remappr_control_auth_active(const struct remappr_control_auth *s);

/*
 * Cross-transport control-session ownership guard (§19 dispatch glue).
 *
 * The auth session above is a SINGLE instance shared by every control transport
 * (USB, BLE, …) and a BEGIN resets it unconditionally. Without a guard, a
 * handshake arriving on transport B would tear down a session transport A has
 * established. These two PURE predicates let the dispatch glue track which
 * transport owns the live session by an opaque per-transport token (the glue
 * passes a distinct sentinel address per transport). Tokens are compared by
 * identity only; a NULL owner means "session idle / unclaimed". No Zephyr, no
 * crypto — split out here so the ownership state machine is unit-testable on
 * native_sim instead of only link-verified inside the firmware app.
 */

/**
 * @return true iff an incoming frame must be REFUSED to protect the current
 * owner: it is a handshake (@p is_handshake), a session is @p active, and that
 * session is owned by a DIFFERENT transport (@p owner is non-NULL and not equal
 * to @p token). A non-handshake frame never claims ownership, so it is never
 * blocked here — and a foreign sealed frame fails to open without the session
 * key regardless.
 */
bool remappr_ctrl_owner_guard_blocks(const void *owner, const void *token,
				     bool active, bool is_handshake);

/**
 * Recompute the session owner AFTER a frame from @p token has dispatched: a
 * handshake that left the session @p active claims it for its transport; a
 * session that is no longer active (IDLE/FAILED) releases the owner (NULL); any
 * other case leaves @p owner unchanged.
 * @return the new owner token (or NULL when released).
 */
const void *remappr_ctrl_owner_after_dispatch(const void *owner,
					      const void *token, bool active,
					      bool is_handshake);

/**
 * The peer's 32-byte static public key captured at FINISH, so presence-gated
 * glue can persist it as the new bond. Valid only when established; else NULL.
 */
const uint8_t *remappr_control_auth_peer_pub(const struct remappr_control_auth *s);

/*
 * Persistent host-bond store (NVS glue, §19) — implemented in
 * subsys/remappr/control_auth under CONFIG_REMAPPR_CONTROL_AUTH_SVC. The pure
 * handshake above takes the bonded key by pointer (FINISH's @p expected_bond);
 * this is the device-side persistence the pure layer deliberately omits, so a
 * bond survives a reboot. The store holds a TRUST SET of up to
 * CONFIG_REMAPPR_CONTROL_AUTH_MAX_BONDS host identities (the user's config
 * tools — desktop app, each browser origin, the CLI); an addition past capacity
 * evicts the oldest slot (insertion-order ring). Declared here (no Zephyr
 * pulled in) so a transport can consult the set at FINISH; each persisted key
 * is exactly the 32-byte value remappr_control_auth_peer_pub() yields after a
 * presence-gated FINISH.
 */

/**
 * Load one bonded host public key (the first stored slot) into @p out. With a
 * multi-slot set this answers "is at least one host bonded"; use
 * remappr_control_auth_bond_match() to test a specific key.
 * @return 1 if a bond was present (@p out filled), 0 if none is stored, or a
 * negative errno on a settings init failure. A stored entry of the wrong size
 * (corruption or a format change) reads as 0 — treated as no bond, so auth
 * fails closed — and @p out is left untouched on the 0 path.
 */
int remappr_control_auth_bond_load(uint8_t out[REMAPPR_CTRL_AUTH_PUBKEY_LEN]);

/**
 * Test @p host_pub for membership in the trust set.
 * @return 1 if it is a bonded identity, 0 if the store holds NO bonds at all
 * (factory fresh), -ENOENT if other bonds exist but @p host_pub is not one of
 * them, or another negative errno on a settings failure (caller fails closed).
 */
int remappr_control_auth_bond_match(
	const uint8_t host_pub[REMAPPR_CTRL_AUTH_PUBKEY_LEN]);

/**
 * Add @p host_pub to the trust set (idempotent if already present). When every
 * slot is taken the OLDEST bond is evicted — the set self-heals rather than
 * refusing a presence-authorized host. The authorization to add — physical
 * presence (§G) or first contact — is the caller's.
 * @return 0 on success or a negative errno.
 */
int remappr_control_auth_bond_add(
	const uint8_t host_pub[REMAPPR_CTRL_AUTH_PUBKEY_LEN]);

/**
 * Persist @p host_pub as the ONLY bonded host identity: clears the whole trust
 * set, then adds it. Kept for single-owner flows (tests, factory provisioning);
 * interactive binds should use remappr_control_auth_bond_add().
 * @return 0 on success or a negative errno.
 */
int remappr_control_auth_bond_store(
	const uint8_t host_pub[REMAPPR_CTRL_AUTH_PUBKEY_LEN]);

/**
 * Forget every stored host bond (user unbond / factory reset). A missing bond
 * is success. @return 0 on success or a negative errno.
 */
int remappr_control_auth_bond_clear(void);

/*
 * Physical-presence bind window (§19) — a pure timing FSM plus a singleton
 * device glue. A device that already holds bonds accepts a TOFU bind of an
 * UNKNOWN host (FINISH against expected_bond=NULL, then bond_add) ONLY while
 * this window is open; the window is opened by a deliberate physical-presence
 * gesture (the §G safe-boot button held at boot, which the app reads and passes
 * in). The new host is ADDED to the trust set — already-bonded hosts keep
 * working. A factory-fresh device needs no window — it has no bond to protect,
 * so the transport TOFU-binds the first host (bond_match() == 0). The FSM takes
 * an injected clock so it is unit-tested on native_sim; the glue below drives
 * it from k_uptime under CONFIG_REMAPPR_CONTROL_AUTH_SVC.
 *
 * THREAT MODEL: a bind requires physical presence ONLY — it deliberately does
 * NOT require proving possession of an OLD bonded key, because it must work
 * precisely when that host is lost or compromised (recovery). Presence + the
 * boot gesture + the open window = the authority to install a new trusted host
 * (and, at capacity, to displace the oldest one).
 */
struct remappr_control_bind_window {
	/* Treat as internal: query liveness ONLY via _is_open(). `open` is an arm
	 * latch that stays set after the clock-based expiry (the FSM has no poll
	 * loop to clear it), so it is NOT a liveness flag — a bare `w.open` read of
	 * an expired window would wrongly look authorized. */
	bool open;
	uint64_t deadline_ms; /* valid while open; window auto-expires here */
};

/** Open @p w until @p now_ms + @p duration_ms (a later open re-arms it). */
void remappr_control_bind_window_open(struct remappr_control_bind_window *w,
				      uint64_t now_ms, uint32_t duration_ms);

/** @return true if @p w is open and @p now_ms has not reached its deadline. */
bool remappr_control_bind_window_is_open(
	const struct remappr_control_bind_window *w, uint64_t now_ms);

/** Close @p w (a completed rebind, or a cancel). Idempotent. */
void remappr_control_bind_window_close(struct remappr_control_bind_window *w);

/**
 * Open the device's shared rebind window for CONFIG_REMAPPR_CONTROL_BIND_WINDOW_MS
 * iff @p presence is asserted — the app passes remappr_safe_boot_button_pressed()
 * (or its board equivalent), keeping this layer free of a safe-mode dependency.
 * A no-op when @p presence is false.
 */
void remappr_control_bind_bootstrap(bool presence);

/** @return true while the shared rebind window is open (presence-authorized). */
bool remappr_control_bind_active(void);

/**
 * Close the shared bind window after a bind (one added host per window). The
 * transport MUST call this immediately after a successful presence bind's
 * bond_add(), in the same control dispatch, or a second host arriving while
 * the window is still open could add itself too. The window is one shared
 * singleton across all transports, driven from the single control-dispatch
 * thread. Do NOT call it before a bind attempt — a failed FINISH must not burn
 * the window (the clock still bounds it).
 */
void remappr_control_bind_consumed(void);

/**
 * Open a host->device command envelope @p env (counter | ciphertext | tag),
 * writing the plaintext command to @p out. The first frame of a session must
 * carry counter 0 and each later frame must strictly exceed the last (replay
 * guard); the counter is authenticated as AAD.
 * @return OK; EREPLAY (stale/duplicate counter — drop, not necessarily an
 * attack); EAUTH (MIC failed); or a negative error. @p out_len receives the
 * plaintext length.
 */
int remappr_control_auth_open(struct remappr_control_auth *s,
			      const uint8_t *env, size_t env_len, uint8_t *out,
			      size_t out_cap, size_t *out_len);

/**
 * Seal a device->host response: writes (counter | ciphertext | tag) to @p out
 * and bumps the device counter. @p out_cap must be at least
 * @p plain_len + REMAPPR_CTRL_AUTH_ENVELOPE_OVERHEAD. @return OK or negative.
 */
int remappr_control_auth_seal(struct remappr_control_auth *s,
			      const uint8_t *plain, size_t plain_len,
			      uint8_t *out, size_t out_cap, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* REMAPPR_CONTROL_AUTH_H_ */
