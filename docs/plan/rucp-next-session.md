# RUCP — Next-Session Handoff

Session-starter for the **Remappr Universal Control Protocol (RUCP)** work. Read
this first, then the spec. Supersedes `rucp-phase2-handoff.md` (now historical).

## Status in one line
Phase 1 (direct-attach) + Phase 2 relay (node radio-CTRL RX, dongle host
transport + relay glue, bond short-id) are **done, green, committed, and
HW-proven** on 2× nRF52840 DK. **Stage B** (control-enable an nRF52840 node) is **DONE + HW-PROVEN 2026-06-22**
(`relay-info 1` → real device info via dongle relay). **Task 8** (§9.2 FRAG) is
**firmware-complete + build/test-green (733/733 native_sim; node/dongle/
nrf54-signed/STM32 all build)** — FRAG HW not exercisable on a 2-DK/1-node bench
(>3 nodes needed), covered by unit tests. Remaining: the **handshake-over-relay**
design gap, **relay-frag forwarding** (dongle must forward a multi-fragment node
reply — folded into Task 10 lossy-FRAG), the rest of **Task 10** (multi-node /
two-session / lossy HW), and a **node link-flap** (state 1→2→3 every ~0.5 s, prod
RF/timing tuning, pre-existing).

## Pointers
- **Spec (source of truth):** `docs/universal-request-response-protocol.md`
  — §5.9 DONGLE ns, §6 relay, §6.3 sealed outer/inner UCH, §9.2 FRAG, §10 errors, §11.3 rollout.
- **Memory:** `rucp-universal-protocol` (task-level status), `hil-nrf-tooling`
  (flash/RTT/CLI recipes + the HW results), `hil-radio-pairing-debug`,
  `universal-node-architecture` (master/short-id model).
- **Branch:** `feat/m12-layer-verbs-perkey-rgb`. Commits: `49cb119` feat(rucp:
  protocol+relay), `f090cbe` docs(arch plan), `23ed5a1` feat(control_cli: /sys
  hidraw fallback). Working tree clean.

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

### Handshake-over-relay (design gap — blocks SEALED relayed verbs)
`AUTH_BEGIN/FINISH` are legacy-path-only (owner guard keys on `req[0]`), but the
relay only carries `0xE2` frames → the app **cannot establish the app↔node
`control_auth` session through the dongle**. So relayed *plaintext* reads work,
but *sealed mutating* verbs (config push, SET_*) can't be authorized over the
relay yet. Decide an approach: a universal-framed handshake whose owner guard
peeks inside the UCH, or another channel. The §6.3 sealed-relay *dispatch* on the
node already works + is tested — only session *establishment* is missing.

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
- Handshake is legacy-path-only (Phase-1 decision).
- Whole codebase is 80-col Linux-kernel style; `.clang-format` says 100 but is
  advisory — match the surrounding 80-col, don't reflow.
- `short_id = pipe` is the dongle's *local* allocator for direct bonds; a wired
  node-bus allocates its own via ROUTE_UPDATE. `target_node=0` = the dongle
  itself (DONGLE ns). The dongle has no master/slave concept — its bonds are all
  `hop_count=0` leaves.
