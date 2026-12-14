# RUCP Phase 2 — Session Handoff

> **Historical session handoff.** The protocol it built is specified in
> [universal-request-response-protocol.md](../protocols/universal-request-response-protocol.md);
> treat the "next steps" below as done or superseded.

Session-starter for continuing the **Remappr Universal Control Protocol (RUCP)**
app↔firmware relay. Read this first, then the spec.

## Pointers
- **Spec (source of truth):** `docs/protocols/universal-request-response-protocol.md`
  - §6 relay design, §6.3 sealed outer/inner UCH, §9.2 fragmentation, §10 error/correlation,
    §5.9 DONGLE namespace, §11.3 phased rollout (has a Phase-2 STATUS block), §13 Appendix A (Phase-1 map).
- **Memory:** `~/.claude/.../memory/rucp-universal-protocol.md` (full task-level status + gotchas).
- **Phase-2 grounded plan (original, API-exact, 10 tasks):** was workflow `wfw7mcx88`;
  its key edits/anchors are reproduced in "Pending tasks" below (the `/tmp` copy is ephemeral).

## Where we are
- **Phase 1 (direct-attach universal protocol): DONE + verified.** `0xE2` tag + 8-byte UCH wrapping
  the existing frame; COMMON discovery verbs; sealed/plaintext dispatch; `PROTO_MAX=2`.
- **Phase 2 (dongle relay): Tasks 7 + 9 DONE + green (2026-06-21).** Node radio-CTRL RX path +
  dongle host vendor-HID transport & full relay glue landed. 356/356 native_sim; builds clean on
  nrf52840dongle + nrf52840dk (dongle), node nrf54-signed (+radio +auth). **Remaining: Task 2
  (bond short_id NVS), Task 8 (FRAG), Task 10 (HW bench), + the handshake-over-relay GAP below.**

### Done this session (Tasks 7 + 9)
- **Task 7** — `lib/radio_link/link.c` `rx_ctrl` (session_open CTRL → `ACT_CTRL_RX`, abuse→resume) +
  `remappr_link_send_ctrl` (seal uplink reply); `radio_link.h` action+out fields; subsys
  `radio_link.c` `ctrl_rx_q` + `EVT_CTRL_TX` + `remappr_radio_poll_ctrl`/`_send_ctrl_reply`
  (`radio.h`); `radio_link_spi.c` same API (send via SEND_CTRL; poll stubbed = M7.5c); `main.c`
  `control_poll` radio branch + `radio_normalize_relayed_target` (plaintext target→0) +
  `CTRL_OWNER_RADIO`. Tests: `tests/radio_link` +2 (round-trip + before-link guard).
- **Task 9** — `hid_ctrl` DT node + `CONFIG_REMAPPR_CONTROL_USB=y` on both dongle boards;
  `control_usb` Kconfig dep relaxed to `REMAPPR_USBD`; `app/dongle/src/usb.c` registers it;
  `app/dongle/src/dongle.c` `host_control_in` (route_decide → serve DONGLE-ns / relay / NO_NODE),
  `ACT_CTRL_RX`→`match_reply`→host send, beacon-tick `expire_pending`→ERR_STATE; `tx_frame`
  enlarged to `PKT_MAX`. **`ns` added to `remappr_hub_pending` + `pending_add`** (sealed inner
  cmd/seq are opaque §6.3; ns rides the cleartext outer UCH → synthetic timeout reply is correctly
  namespaced). `tests/dongle_hub` updated (ns round-trips through expire).
- **§6.4 owner token:** intentionally NOT a separate token — the dongle is a dumb relay (no session,
  no wire room §6.2). Isolation = per-(origin,target) X25519 session at the node + the pending key;
  node uses one constant `CTRL_OWNER_RADIO`. Documented in `relay_to_node`.

### ⚠ KNOWN GAP — handshake over the relay (next design item, NOT in tasks 7/9/2/8/10)
`AUTH_BEGIN/FINISH` are legacy-path-only (they do not travel as `0xE2` frames — the owner guard keys
on `req[0]`), but the relay only forwards `0xE2` frames. So the app **cannot establish the app↔node
`control_auth` session THROUGH the dongle yet**. Consequence: relayed **plaintext** reads
(discovery / `GET_*`, protected by the radio session) work end-to-end; **sealed mutating** verbs work
on the node only if a session already exists (§6.3 dispatch is built + tested). Establishing that
session over the relay needs a decision (e.g. a universal-framed handshake whose guard peeks inside
the UCH, per the Phase-1 gotcha).

### Phase 2 — landed + green (native_sim)
- **Node §6.3 relay-sealed dispatch** — `subsys/remappr/control/control.c`:
  `uni_dispatch_sealed(..., const uint8_t *outer_uch)` validates the cleartext outer UCH equals the
  sealed inner UCH over all 8 bytes (`memcmp`) → `ERR_AUTH` on any mismatch. Relay detection is BEFORE
  the outer-version gate (a corrupted version byte must `ERR_AUTH`, not drop). Relay = the only path
  where `target_node != 0` is legal. Tests: `tests/control_auth_dispatch` (per-byte mismatch ×8,
  relay config-push, match-dispatches).
- **Dongle relay logic** — `lib/dongle_hub/hub.c` + `lib/dongle_hub/include/remappr/dongle_hub.h`:
  `remappr_hub_tx_control` (seal CTRL, dir=DONGLE auto by role, `0xE2` verbatim payload; `out->tx`
  resized to `REMAPPR_RADIO_PKT_MAX`), `remappr_hub_set_short_id`/`_short_id_to_pipe` (+`short_id` on
  `hub_pipe`/`hub_bond`), pending map `remappr_hub_pending_add`/`_match_reply`/`_pending_expire`
  (key `(origin,target_node,request_id)`, `0xFF` never tabled, `PENDING_MAX=16`, `RELAY_TIMEOUT_MS=1000`),
  DONGLE-ns `remappr_dongle_ns_list_nodes`/`_get_node_info` (13-byte record `REMAPPR_DONGLE_NS_NODE_REC`),
  pure `remappr_dongle_route_decide` (DROP/LOCAL_NS/RELAY/NO_NODE). Tests: `tests/dongle_hub` (14/14, incl.
  real seal→open round-trip). RUCP wire consts mirrored locally in `dongle_hub.h` (`REMAPPR_HUB_*`) to
  keep the radio lib independent of `control.h`.
- **Verified:** 257/257 across dongle_hub/control/control_auth_dispatch/radio_proto/radio_crypto/
  radio_link/node_proto/config_store. Builds clean: keyboard_node native_sim + nrf54 signed,
  dongle native_sim + nrf52840dongle real board.

## Pending tasks (do in this order)

### Task 7 — node radio-CTRL RX path — ✅ DONE (2026-06-21). Details below kept for reference.
- `lib/radio_link/link.c:374-376` (the `report != PAIR` reject): add a CTRL branch —
  `remappr_session_open(&link->session, REMAPPR_SESSION_CTRL, &data[v.payload_off], v.payload_len, &v, now_ms, &drop)`,
  then copy plaintext to `out->ctrl`, set `out->ctrl_len = v.payload_len`, return `REMAPPR_LINK_ACT_CTRL_RX`.
  ⚠️ `remappr_link_rx` takes `now_us`; session open wants `now_ms` — pass `now_us/1000`.
- `lib/radio_link/include/remappr/radio_link.h`: add `REMAPPR_LINK_ACT_CTRL_RX` to the action enum + `ctrl[REMAPPR_RADIO_CTRL_MAX]`/`ctrl_len` to `struct remappr_link_out`.
- `subsys/remappr/radio_link/radio_link.c:141-180` (execute_actions): on `ACT_CTRL_RX` push to a new
  `k_msgq` (`radio_ctrl_q`); add `remappr_radio_link_poll_ctrl()` + `remappr_radio_link_send_ctrl_reply()`
  (seals an uplink CTRL via the link session).
- `app/keyboard_node/src/main.c` `control_poll` (~m:816): add a radio branch calling
  `control_dispatch_one(req, n, radio_send_control_reply, CTRL_OWNER_RADIO)`; add a `CTRL_OWNER_RADIO`
  token (same pattern as `CTRL_OWNER_USB/BLE`); add `radio_send_control_reply`.
- **Relayed plaintext reads:** a node rejects plaintext `0xE2` with `target!=0` (Phase-1 invariant). The
  radio-RX glue must normalize the relayed-frame outer UCH `target_node→0` before `dispatch_universal`
  (the node IS the endpoint; sealed frames keep `target` and use the §6.3 path). Decide + implement here.
- A single `CTRL_OWNER_RADIO` token is correct on the node (one host-via-dongle session, §6.4) — the
  per-`(origin,target_node)` token minting belongs on the DONGLE (Task 9).

### Task 9 — dongle app glue (closes `app/dongle/src/dongle.c:230-234`) — ✅ DONE (2026-06-21). Details below kept for reference.
- **Prereq:** the dongle has NO host control transport today. Add a vendor-HID control interface on the
  dongle (reuse `subsys/remappr/control_usb` + a `hid_ctrl` DT node on the dongle board), or another host link.
- `dongle.c` main loop: poll the host control transport; on a frame call `host_control_in`.
- `host_control_in(req,n)`: `remappr_dongle_route_decide(&hub, req, n, &d)` →
  - `LOCAL_NS` + `d.ns==DONGLE(0x07)`: serve via `remappr_dongle_ns_*`, wrap in `0xE2`+UCH(RESP), `control_usb_send`.
  - `RELAY`: `remappr_hub_tx_control(&hub, d.pipe, req, n, &out)` → `execute_actions(ACT_TX)`; `remappr_hub_pending_add(&hub, origin, d.target_node, d.request_id, now_ms)`.
  - `NO_NODE`: synthesize a host `ERR_STATE` reply.
- Replace the `ACT_CTRL_RX` drop (`dongle.c:230-234`): `remappr_hub_match_reply(&hub, out->ctrl, out->ctrl_len, out->ctrl_pipe, &origin)` → if matched, `control_usb_send(out->ctrl, out->ctrl_len)`.
- At the beacon/tick site (`dongle.c:307`): `remappr_hub_pending_expire` → synthesize host `ERR_STATE` per expired key.
- Mint a distinct owner token per `(origin_transport, target_node)` for forwarded frames (§6.4).

### Task 2 — bond short_id NVS persistence
- `app/dongle/src/bonds.c:24` `BOND_BLOB_LEN` 17→19; store `sys_put_le16(short_id, &blob[17])`; load
  validate 19 with a 17-byte back-compat branch (`short_id=0`). `hub.c` init bond-restore copy `short_id`;
  set `pp->short_id` + `bond_out.short_id` at pairing install.

### Task 8 — FRAG reassembler (§9.2)
- Pure state machine: 1 in-flight chain per `(transport,target_node)`, cap `max_config_bytes`, 2000 ms
  inter-fragment timeout, `ERR_STATE` on violation. Mandatory for `GET_MANIFEST`/`GET_PERSONALITY_MAP`
  over the 64-byte relay frame; flip `GET_LIMITS.supports_fragmentation` to 1 once shipped.

### Task 10 — HW bench (HIL, gated)
- Real 2.4 GHz round-trip (host→USB→dongle→radio→node→…→host), multi-hop relay, two concurrent
  through-dongle sessions, lossy-FRAG. See memory `hil-radio-pairing-debug` / `bench-test-checklist`.

## Build / test recipe
```
cd /home/wolffyx/Projects/remappr-ws
# venv doesn't `source` cleanly under fish — use the explicit interpreter:
PATH="$PWD/.venv/bin:$PATH" ZEPHYR_BASE="$PWD/zephyr" .venv/bin/python \
  zephyr/scripts/twister -p native_sim -T remappr-firmware/tests/<dir> --no-clean -O /tmp/out
# apps:
PATH="$PWD/.venv/bin:$PATH" ZEPHYR_BASE="$PWD/zephyr" .venv/bin/west build -p always \
  -b native_sim remappr-firmware/app/<keyboard_node|dongle> -d /tmp/build
# signed nrf54 node (needs SDK + shield):
ZEPHYR_SDK_INSTALL_DIR="$HOME/zephyr-sdk-0.17.4" ... -b nrf54lm20dk/nrf54lm20a/cpuapp \
  remappr-firmware/app/keyboard_node -- -Dkeyboard_node_SHIELD=remappr_proto_matrix
# real dongle: -b nrf52840dongle/nrf52840 remappr-firmware/app/dongle
```
Regression suites to keep green: `dongle_hub control control_auth_dispatch radio_proto radio_crypto
radio_link node_proto config_store` (+ `control_auth control_auth_bond control_bind_window config_blob`).

## Gotchas
- **dongle_hub tests:** every `sim_dev` you pair/resume MUST be torn down
  (`remappr_session_reset(&dev.session)` + `remappr_pair_dev_reset(&dev.pair)`) before
  `remappr_hub_reset`, or PSA key slots exhaust and *other* tests' crypto fails.
- **Relay-sealed detection before the version gate** (control.c): keep it that way — moving it after the
  `u[0]!=VERSION` check makes a corrupted outer-version byte drop instead of `ERR_AUTH`.
- **Handshake is legacy-path-only** (Phase 1 decision): `AUTH_BEGIN/FINISH` are not universal verbs (owner
  guard keys on `req[0]`). A universal-framed handshake would need the guard to peek inside the UCH.
- **Spec sketch vs reality:** sealed path uses `remappr_control_auth_open`/`_seal` primitives (NOT
  `dispatch_sealed`) because the AEAD plaintext is `UCH‖inner`. Crypto byte-identical.
- Nothing is committed — all changes are in the working tree on branch `feat/m12-layer-verbs-perkey-rgb`.
