# RUCP — Next-Session Handoff

> **Historical session handoff.** The protocol it built is specified in
> [universal-request-response-protocol.md](../protocols/universal-request-response-protocol.md);
> treat the "next steps" below as done or superseded.

Session-starter for the **Remappr Universal Control Protocol (RUCP)** work. Read
this first, then the spec. Supersedes `rucp-phase2-handoff.md` (now historical).

## Status in one line
Phase 1 (direct-attach) + Phase 2 relay (node radio-CTRL RX, dongle host
transport + relay glue, bond short-id) are **done, green, committed, and
HW-proven** on 2× nRF52840 DK. **Stage B** (control-enable an nRF52840 node) is **DONE + HW-PROVEN 2026-06-22**
(`relay-info 1` → real device info via dongle relay). **Task 8** (§9.2 FRAG) is
**firmware-complete + build/test-green (733/733 native_sim; node/dongle/
nrf54-signed/STM32 all build)** — FRAG HW not exercisable on a 2-DK/1-node bench
(>3 nodes needed), covered by unit tests. **Handshake-over-relay** is now
**firmware-complete + green (735/735 native_sim; node-radio/dongle/nrf54-signed/
STM32 all build)** — universal-framed plaintext handshake + owner-guard inner-verb
peek (§6.5); HW proof of the relayed BEGIN→FINISH→sealed-push still pending.
Remaining: **relay-frag forwarding** (dongle must forward a multi-fragment node
reply — folded into Task 10 lossy-FRAG), the rest of **Task 10** (multi-node /
two-session / lossy HW; incl. the per-`(origin,target)` owner-token mint so two
through-dongle sessions don't share `CTRL_OWNER_RADIO`), and a **node link-flap**
(state 1→2→3 every ~0.5 s, prod RF/timing tuning, pre-existing).
**Stage 2** (layout-over-control, "app draws the board") is **firmware-done + green
2026-06-23**: new `GET_KEY_LAYOUT` verb (KEYBOARD ns 0x43) ships per-key
`{code,x,y,rot}` chunked; pending = app render + HW bench (see its section below).

## Pointers
- **Spec (source of truth):** `docs/protocols/universal-request-response-protocol.md`
  — §5.9 DONGLE ns, §6 relay, §6.3 sealed outer/inner UCH, §9.2 FRAG, §10 errors, §11.3 rollout.
- **Memory:** `rucp-universal-protocol` (task-level status), `hil-nrf-tooling`
  (flash/RTT/CLI recipes + the HW results), `hil-radio-pairing-debug`,
  `universal-node-architecture` (master/short-id model).
- **Branch:** `feat/m12-layer-verbs-perkey-rgb` (not pushed). HEAD =
  feat(control: GET_KEY_LAYOUT — Stage 2 layout-over-control, below). RUCP base:
  `49cb119` (protocol+relay), `f090cbe` (arch docs), `23ed5a1` (control_cli /sys
  hidraw); plus `c40ce37` (radio Kconfig), `5da63b7` (DT keymap/layout/button).
  Working tree clean.

## DONE (committed + verified)
- **Phase 1** — `0xE2` tag + 8-byte UCH wrapping the existing frame; COMMON
  discovery verbs; plaintext + direct-sealed dispatch (`control.c`
  `remappr_control_dispatch_universal`); `PROTO_MAX=2`.
- **Node §6.3 relay-sealed dispatch** — `uni_dispatch_sealed(...,outer_uch)`:
  outer cleartext UCH must equal the AEAD-sealed inner UCH over all 8 bytes
  (ERR_AUTH on mismatch); the one path where `target_node != 0` is legal.
- **Task 7 — node radio-CTRL RX** — `lib/radio_link/link.c` `rx_ctrl`
  (session-open CTRL → `ACT_CTRL_RX`) + `remappr_link_send_ctrl` (seal uplink
  reply); subsys `radio_link.c` ctrl msgq + `remappr_radio_poll_ctrl`/
  `_send_ctrl_reply` (also stubbed on the SPI tier `radio_link_spi.c`); `main.c`
  `control_poll` radio branch + `radio_normalize_relayed_target` (plaintext
  target→0) + `CTRL_OWNER_RADIO`.
- **Task 9 — dongle app glue** — `hid_ctrl` vendor-HID on both dongle boards +
  `CONFIG_REMAPPR_CONTROL_USB=y`; `control_usb` Kconfig dep relaxed to
  `REMAPPR_USBD`; `app/dongle/src/usb.c` registers it; `dongle.c`
  `host_control_in` (route_decide → serve DONGLE-ns / relay+pending_add /
  NO_NODE ERR_STATE), `ACT_CTRL_RX`→`match_reply`→host send, beacon-tick
  `expire_pending`→synthetic ERR_STATE (§10); `tx_frame` enlarged to `PKT_MAX`.
- **Task 2 — bond short-id NVS** — `bonds.c` blob 17→19B (+back-compat);
  `short_id = pipe` assigned at bond install, restored at init.
- **Host CLI** — `tools/control_cli/control_cli.py` gained `0xE2` universal
  support (`list-nodes`/`node-info`/`relay-info`) + a `/sys` hidraw fallback
  (this hidapi reports `usage_page 0`) + `--hidraw` override.
- **HW PROVEN** (2× nRF52840 DK, dongle-on-DK + DK-node, logs over RTT):
  fresh pair → LINKED; `list-nodes` → `short_id 0x0001 pipe 1 personality 0x01
  online bonded`; `node-info 1` ok; `node-info 9` → ERR_ARG; `relay-info 1` →
  ERR_STATE after 1113 ms (= §10 1 s relay timeout; dongle sealed the downlink +
  tabled pending, the node RXes but can't serve). So the entire dongle relay
  machinery + short-id is HW-proven; only the node-serve leg is untested.

## Stage 2 — layout-over-control (app draws the board) ✅ FIRMWARE DONE (app + HW pending)
2026-06-23. New RUCP verb **GET_KEY_LAYOUT** (KEYBOARD ns 0x01, opcode 0x43) ships
the board's physical key layout so the app can render it. Read-only, plaintext-open,
`0xE2`-only (absent from the legacy flat switch). Data is the devicetree `keymap[]`
(position == engine index), not the config blob — zero new hardcode.
- **Wire — chunked (NOT FRAG):** `arg u16 start` → `data: u16 total | u16 start | u8
  count | count×{u16 input_code,x,y,rotation}` (x/y = 1/100 key-unit, rot = 1/100°, LE).
  Each chunk is sized to ONE 64 B frame (count ≤ 5); host re-issues `start += count`
  until `start ≥ total`. Chosen over whole-layout+FRAG because FRAG bounds the layout by
  the 192 B dispatch buffer (~21 keys → silent ERR_ARG on a real keyboard); chunked =
  fixed buffer, any size, matches `READ_CONFIG_CHUNK`, and dodges the still-open
  relay-frag-forward gap (Task 10).
- **Firmware:** `control.h` (verb + `struct remappr_keymap_pos` + ops struct
  `remappr_control_keymap_ops`{count,get} + `remappr_control_set_keymap_ops` +
  `CAP_KEYMAP` bit); `control.c` (`h_key_layout`, `uni_is_kbd_new_verb` /
  `uni_dispatch_kbd_new` wired into BOTH `uni_route_plain` and `uni_route_sealed`,
  `is_namespace_served(KEYBOARD)` = `layer_ops || keymap_ops`, per-handler manifest
  gating); `app/keyboard_node/src/main.c` ops over `keymap[]` wired in `control_setup`.
- **Host:** `control_cli.py get-layout [--short-id N]` (direct, or relayed via dongle).
- **Spec:** `universal-request-response-protocol.md` §5.3 updated (0x43 row + format).
- **Verify:** twister **control 45/45** (+5 new), **control_auth + control_auth_dispatch
  36/36** (sealed routing unchanged); builds keyboard_node/dongle/mouse native_sim +
  keyboard_node nrf52840dk-radio_local + **nucleo_u5a5zj_q** (real STM32, CONTROL_AUTH=y
  → sealed + kbd-new compiled, signed.hex). Host parser offline-checked vs the wire format.
- **NOT DONE:** (1) **app-side render** — firmware serves it; the remappr app must fetch +
  draw (host `get-layout` is the reference reader). (2) **HW bench test** — no host-HID
  from the dev box, so user-side. (3) layout is still the **14-key test overlay** until a
  real board's rows×cols+pinout is defined. (4) real **app-pushed** keymaps still gated on
  the missing JSON→RMBC `remappr` TS target (§44.1, `config-json-pipeline`). 0x42
  `GET_KEYMAP_BOUNDS` left reserved/unimplemented.

## NOT DONE (pick up here)

### Stage B — control-enable an nRF52840 node ✅ FIRMWARE DONE (HW proof pending)
The DK node had no config partitions, so the whole control path compiled out → it
paired but could not *serve* a relayed read. Done:
- `nrf52840dk_nrf52840.overlay`: deleted the unused (no-MCUboot) `slot1`, carved
  `config_a@0xe8000` + `config_b@0xf0000` (32 KiB each), ending exactly at the
  stock `storage@0xf8000`. Inert on the M1/M6 builds (flash store compiled only
  under the radio fragment), so those proven images are byte-unchanged.
- `radio_local.conf`: `CONFIG_STREAM_FLASH/REMAPPR_CONFIG_STORE/_FLASH/REMAPPR_CONTROL=y`
  (FLASH/MAP/NVS/SETTINGS already there). Scoped to the radio build so M1/M6 stay
  untouched. CONTROL_AUTH stays off (plaintext reads need none).
- `main.c`: the control block was gated `REMAPPR_HAVE_CONTROL = CONTROL_USB ||
  BLE_CONTROL`; a **relay-only** node has neither. Widened: also defined when
  `CONTROL && RADIO_LINK_SVC` (control_setup guards USB init separately; the relay
  branch keys off RADIO_LINK_SVC). Narrower `REMAPPR_HAVE_LOCAL_CONTROL_TX` gates
  the live-input fan-out (node_proto dep) so a relay-only node skips it.
- `control.h`: moved `REMAPPR_CONTROL_SEALED_TAG` out of the AUTH `#ifdef` (it is a
  wire-format constant the relay target-rewrite path needs on a no-auth node).
- **HW PROVEN 2026-06-22:** no-erase reflash of node DK 1050257535 (bond kept, no
  re-pair) → `control_cli relay-info 1` returns the node's real 16-byte
  GET_DEVICE_INFO (proto 1..2, schema 1, fw 0.1.0, active=no) via the dongle, not
  ERR_STATE. The node now SERVES a relayed read end-to-end. 6/8 tries served; the
  2 misses = a pre-existing node link flap (state 1→2→3 every ~0.5 s — present
  before the flash too; prod RF/timing tuning, not a Stage B defect). The dongle's
  nRF-USB (not the J-Link port) must be cabled to the host for the CLI.

### Task 8 — §9.2 FRAG ✅ DONE (emit + host reassembly)
Realized as **emit-side fragmentation + host reassembly** — the device is never a
fragment *receiver* (no verb fragments a request, even relayed), so no firmware
inbound state machine is needed; the §9.2 reassembly bound + 2000 ms timeout live
on the host. Done:
- `lib/control_frag` (new pure lib + `tests/control_frag`, 7 cases):
  `remappr_control_frag_send(full, len, frame_cap, send)` splits an oversized
  `[0xE2][UCH][inner]` reply into a FRAG chain (RESP always, FRAG_FIRST on first,
  FRAG_MORE on all but last, shared UCH); sends once when it fits, so a transport
  can route every reply through it. Selected by `REMAPPR_CONTROL` + `DONGLE_HUB`.
- Dongle `host_send_reply` builds the full reply and frag-sends it → `LIST_NODES`
  for >3 nodes no longer truncates to ERR_ARG (buffer sized to all 7 pipes).
- Node `main.c` routes the universal reply through frag-send (legacy/sealed stay
  capped at one frame); `GET_LIMITS.supports_fragmentation` flipped 0→1.
- Host `control_cli.universal_request` reassembles a FRAG chain per `request_id`
  (cap 4096 B, 2000 ms inter-fragment) — transparent to every verb.
- **Relay-frag forwarding NOT yet done:** if a node frags a reply *over the relay*,
  the dongle must forward each fragment uplink (today its node→host reply path
  assumes one frame). The node's manifest fits one frame today so this is dormant;
  fold into Task 10 lossy-FRAG.

### Handshake-over-relay ✅ FIRMWARE DONE + green (HW proof pending)
Chosen: a universal-framed handshake whose owner guard peeks inside the UCH (spec
§6.5, §8.2). `AUTH_BEGIN/FINISH` now ride as a **plaintext** inner COMMON verb
`[0xE2][UCH(target=node)][0x60/0x61 …]`; the dongle relays verbatim; the node zeroes
the outer target before the router peels the UCH, so the legacy byte-0 path is
untouched. Three changes, all small + testable:
- **Routing** (`control.c uni_route_plain`): a dedicated AUTH branch → `dispatch_gated`
  (whose `cmd_open_plaintext` already admits 0x60/0x61). Deliberately NOT in
  `uni_legacy_pair` (that also feeds the sealed router — a sealed handshake would
  self-reset the session).
- **Guard peek** (`remappr_ctrl_frame_is_handshake()` in `control.c`, called from
  `main.c control_dispatch_one`): recognises the handshake in both framings, excludes
  both sealed forms. Pure → unit-tested on native_sim.
- **Misdirection posture = (ii) now, (i) later**: rely on the first post-FINISH sealed
  §6.3 frame (AEAD-binds `target_node`) → wrong node ⇒ `ERR_AUTH`. Zero new wire bytes,
  legacy transcript byte-identical. (i) = bind node-id into FINISH transcript, reserved
  hardening.

Verify: native_sim **735/735** (49 cfg; +2 new cases —
`test_universal_handshake_then_sealed_push`, `test_frame_is_handshake_predicate`);
node-radio + dongle + nrf54-signed + STM32(nucleo_u5a5) all build clean.
**HW PENDING**: bench the full BEGIN→FINISH→sealed-push over 2× DK + dongle via
`control_cli`. **OPEN (Task 10)**: two concurrent through-dongle sessions still share
`CTRL_OWNER_RADIO` per the current relay — the per-`(origin,target)` token mint
(§6.4) is the deferred piece. Relay-frag forwarding of a multi-fragment node reply is
also still Task 10 (handshake replies are single-frame, so unaffected).

### Task 10 — rest of the HW bench
Multi-hop relay, two concurrent through-dongle sessions, lossy-FRAG, and the
per-pipe-vs-beacon-broadcast downlink-addressing decision (CTRL currently
broadcasts on the beacon address behind the beacon → non-target nodes MIC-fail;
a bench concern under heavy CTRL traffic, see `dongle.c` `relay_to_node` note).

## Recipes

### Build / test (native_sim)
```
cd /home/wolffyx/Projects/remappr-ws
PATH="$PWD/.venv/bin:$PATH" ZEPHYR_BASE="$PWD/zephyr" .venv/bin/python \
  zephyr/scripts/twister -p native_sim -T remappr-firmware/tests/<dir> --no-clean -O /tmp/out
# green set: dongle_hub control control_auth_dispatch radio_proto radio_crypto
#            radio_link node_proto config_store control_auth control_auth_bond
#            control_bind_window config_blob  → 357/357
```

### HW flash + observe (2× nRF52840 DK; serials 1050257535 + 1050222954, interchangeable)
Bench confs at ws-root (untracked): `rtt.conf` (RTT logging — DK VCOM is dead),
`dongle_autopair.conf` (`CONFIG_REMAPPR_DONGLE_AUTO_PAIR=y`).
```
# node (DK):    -b nrf52840dk/nrf52840 app/keyboard_node -d build_kn_node \
#                  -- -DEXTRA_CONF_FILE="radio_local.conf;$PWD/rtt.conf"
# dongle (DK):  -b nrf52840dk/nrf52840 app/dongle -d build_dgl_dk \
#                  -- -DEXTRA_CONF_FILE="$PWD/rtt.conf;$PWD/dongle_autopair.conf"
# flash (fresh): JLinkExe cmd FILE (NOT -CommandFile -, stdin unsupported):
#   si SWD / speed 4000 / unlock nRF52 / connect / erase /
#   loadfile <hex|merged.hex> / w4 0x10001208 0xFFFFFF5A / r / g / q
#   JLinkExe -SelectEmuBySN <sn> -Device nRF52840_xxAA -if SWD -speed 4000 -CommandFile <file>
# logs over J-Link (RTT, addr from `nm <elf>|grep _SEGGER_RTT` = 0x20000410):
#   timeout 7 JLinkRTTLogger -Device nRF52840_xxAA -If SWD -Speed 4000 \
#     -SelectEmuBySN <sn> -RTTAddress 0x20000410 -RTTChannel 0 /tmp/x.log
#   (reset via JLinkExe THEN attach to catch the banner; RTTLogger doesn't halt)
```

### Host control test (dongle nRF-USB plugged, VID 1209 PID 0002)
```
.venv/bin/python remappr-firmware/tools/control_cli/control_cli.py list-nodes
.venv/bin/python remappr-firmware/tools/control_cli/control_cli.py node-info 1
.venv/bin/python remappr-firmware/tools/control_cli/control_cli.py relay-info 1   # Stage B
# hidapi is in the .venv (system python3 lacks it). --hidraw /dev/hidrawN to force.
```

## Gotchas
- dongle_hub tests must reset every `sim_dev` (PSA slot exhaustion).
- Relay-sealed detection stays BEFORE the outer-version gate (`control.c`).
- Handshake now travels on BOTH the legacy byte-0 path AND the universal/relay
  path (plaintext inner COMMON verb; §6.5). Owner guard peeks the inner verb via
  `remappr_ctrl_frame_is_handshake` — do NOT revert it to a bare `req[0]` check.
- Whole codebase is 80-col Linux-kernel style; `.clang-format` says 100 but is
  advisory — match the surrounding 80-col, don't reflow.
- `short_id = pipe` is the dongle's *local* allocator for direct bonds; a wired
  node-bus allocates its own via ROUTE_UPDATE. `target_node=0` = the dongle
  itself (DONGLE ns). The dongle has no master/slave concept — its bonds are all
  `hop_count=0` leaves.
