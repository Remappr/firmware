# Dongle connect → show nodes — cross-repo design

Status: **IMPLEMENTED 2026-06-27 (Option A + Option B + Layer 2)**, firmware side
in `450beb0`.
Firmware self-ID + app detection + `DongleLanding` roster view all landed and
tested (dongle_hub 23/23, full native_sim green, app vitest 53/53 + tsc clean).
Layer 3 (dongle settings) deferred. Plan below kept as the design record.
Date: 2026-06-27. Repos: `remappr-firmware` (this) + `remapprClientFirmware`
(the host app's control client, symlinked at `remappr-app/src/firmware`).

## Symptom

The host app cannot connect to the dongle. (Direct keyboards/nodes over USB
connect fine.) The user's goal: connecting to a dongle should land on its
**node roster**, not on the dongle itself; dongle settings are secondary.

## Root cause (confirmed both sides)

The dongle exposes the vendor-HID control interface but runs **no control
dispatcher**:

- `app/dongle/boards/nrf52840dongle_nrf52840.conf:24-26` enables
  `CONFIG_REMAPPR_CONTROL_USB=y` only — comment: *"no on-dongle dispatcher/
  config store is needed."* So `CONFIG_REMAPPR_CONTROL` is off.
- `app/dongle/src/dongle_relay.c:215 host_control_in()` routes every inbound
  frame through `remappr_dongle_route_decide()`. It serves **only** DONGLE-ns
  verbs locally (`serve_dongle_ns` → `LIST_NODES` / `GET_NODE_INFO`), relays
  COMMON-ns+target_node to a node, and for anything else hits
  `REMAPPR_ROUTE_DROP` → *"not a RUCP frame — ignore"* (line 233-235).

The app's discovery opens with a **direct legacy `GET_DEVICE_INFO`** (a flat,
non-`0xE2` frame): `remapprClientFirmware/src/clients/remappr/discovery.ts` (line 52 at the time)
(`rpc.callPlain(GET_DEVICE_INFO)`). The dongle drops it (no dispatcher, and a
non-`0xE2` frame is `ROUTE_DROP`). The probe times out →
`adapter.ts:131` returns `"not a Remappr device"` → **connect fails**.

Even past the probe, the connect path is keyboard-shaped: `adapter.ts:164-166`
runs `establishSession` (CONTROL_AUTH_BEGIN/FINISH) then `loadDeviceConfig` —
neither of which a dongle answers (it has no auth session or keymap of its own).
And `toClientDeviceInfo` hardcodes `name: 'Remappr Keyboard'` (`adapter.ts:65`).

## What already exists (so scope is small)

The app's behind-dongle node machinery is **fully built and tested** — it is
just never reached because connect never completes for a dongle:

- `remappr/nodeView.ts:51 buildNodesApi(rpc)` → `{ list(), open(id) }`.
  `list()` = `DONGLE.LIST_NODES` → roster; `open(id)` = relayed discovery +
  config read → a read-only `RemapprKeyboardService`.
- `adapter.ts:180` already attaches `nodes: buildNodesApi(rpc)` to **every**
  service (a direct keyboard's `list()` just returns `[]`).
- UI: `device-menu/DeviceMenu.tsx:177` renders a **"Mesh nodes"** roster from
  `nodesApi.list()` with click → `openNode(id)`.
- Store: `connectionStore.ts` has `openNode` / `returnToParent` /
  `parentService` / `activeNodeId` (this session's WIP) + node-record parse now
  fixed to 14 B (battery). App `src/remappr` vitest: 49/49.

So the only missing thing is **making connect succeed for a dongle and take a
dongle-shaped path**. The roster then lights up on its own.

## Fix — two layers (+ one optional)

### Layer 1 — make the probe succeed for a dongle

Two ways; pick one. Both leave the per-node read path (`open(id)`) unchanged.

**Option A — firmware self-identify (correct, needs a dongle reflash).**
Teach the dongle to answer the COMMON discovery verbs addressed to itself
(`target_node == 0`), identifying as a dongle:
- Firmware: in `dongle_relay.c`, extend `remappr_dongle_route_decide` so a
  COMMON-ns `GET_DEVICE_INFO` / `GET_PERSONALITY_MAP` / `GET_LIMITS` with
  `target_node == 0` routes to a new local `serve_common_discovery()` (sibling
  of `serve_dongle_ns`). It returns:
  - `GET_DEVICE_INFO`: a 16-byte record (`proto_min`, `proto_max ≥ 2`, fw
    version from `app/dongle/VERSION`) — same layout as `control.c h_device_info`
    / app `protocol.ts parseDeviceInfo` (proto_min@0, proto_max@2, fw@6…).
  - `GET_PERSONALITY_MAP`: `role = REMAPPR_ROLE_DONGLE (1)` | personality | …
    (format per `control.c:640`). This is the byte the app branches on.
- App: in `discovery.ts discover()`, when the legacy `callPlain(GET_DEVICE_INFO)`
  times out, **fall back to** `callUniversalPlain(COMMON, GET_DEVICE_INFO,
  { targetNode: 0 })` (the universal framing the dongle understands). The same
  call already exists for relayed nodes — only `targetNode` differs.

**Option B — app-only detection (no firmware change, no reflash).**
The dongle already answers `DONGLE.LIST_NODES` today. So:
- App: in `adapter.ts probeRemappr()` / `discovery.ts`, when the legacy
  `GET_DEVICE_INFO` probe fails, try `callUniversalPlain(DONGLE, LIST_NODES)`.
  If it returns OK, this is a dongle → synthesize a `DeviceInfo` with
  `role = DONGLE`, `name = 'Remappr Dongle'`, and skip the keyboard probe.
- No firmware edit; uses only behavior that ships today.

**Recommendation:** **Option B first** (unblocks immediately, app-only,
testable with the dongle as-is — no reflash), then **Option A as hardening** so
the dongle self-identifies for other host tools / `control_cli.py`. They are not
mutually exclusive: the app keeps the `LIST_NODES` fallback even after the
firmware learns to self-ID.

### Layer 2 — dongle-shaped connect path (app)

In `adapter.ts connect()`, branch when the device is a dongle (role === DONGLE
from Layer-1 detection):
- **Skip** `establishSession(rpc)` and `loadDeviceConfig(rpc, discovery)`.
- Build a "dongle service": reuse `RemapprKeyboardService` but with no
  `session`, no keymap (empty/`null` config), `nodes: buildNodesApi(rpc)`, and
  `deviceInfo.name = 'Remappr Dongle'`. Mark it so the UI lands on the **roster**
  rather than an empty keymap editor. (Cleanest: a small `isHub`/`kind: 'dongle'`
  flag on the service or deviceInfo; the editor shell reads it to show the Mesh
  view by default.)
- Fix `toClientDeviceInfo` to not hardcode `'Remappr Keyboard'`.
- Optional nicety: if the roster has exactly one online node, auto-`openNode` it
  so the user lands directly on their keyboard.

### Layer 3 — dongle settings (secondary, defer)

The user wants dongle settings *available* but secondary. The firmware DONGLE
namespace + pairing button already exist; surfacing settings (open pair window,
list/clear bonds, channel) is a follow-up: add DONGLE-ns verbs app-side +
firmware handlers in `serve_dongle_ns`. Out of scope for "connect → show nodes."

## Concrete change list

**App (`remapprClientFirmware/src/clients/remappr/` + renderer):**
1. `protocol.ts` — add `export const ROLE_DONGLE = 1`.
2. `discovery.ts` — dongle detection fallback (Option B: `LIST_NODES` probe on
   legacy-probe failure; Option A adds: universal `GET_DEVICE_INFO` target 0).
   Surface `role` / `isDongle` on `DiscoveryResult`.
3. `adapter.ts` — `connect()` dongle branch (skip auth + config-load, build
   dongle service); `toClientDeviceInfo` name fix.
4. `service.ts` — optional `kind: 'dongle' | 'keyboard'` (or `isHub`) so the UI
   shell defaults to the roster for a dongle.
5. Renderer (`editor shell` / `connectionStore`) — land on Mesh roster when
   `service.kind === 'dongle'`; optional single-node auto-open.

**Firmware (Option A only):**
6. `app/dongle/src/dongle_relay.c` — `serve_common_discovery()` for
   `target_node == 0` COMMON `GET_DEVICE_INFO` / `GET_PERSONALITY_MAP` /
   `GET_LIMITS`; route via `remappr_dongle_route_decide`.
7. `tools/control_cli/control_cli.py` — optional: teach it the dongle answers
   `info` (today it targets a node).

## Test matrix

**App (vitest, no hardware):**
- `discovery.test.ts` — legacy probe fails → dongle detected (Option B:
  `LIST_NODES` OK; Option A: universal `GET_DEVICE_INFO` OK) → `role = DONGLE`.
- `adapter` connect test — dongle branch skips auth/config and returns a service
  with `nodes` + `name = 'Remappr Dongle'`; a keyboard still does the full path.
- `connectionStore.test.ts` — already covers openNode/returnToParent; add: on a
  dongle service the roster loads and a single online node can auto-open.

**Firmware (Option A; native_sim + bench):**
- `tests/dongle_hub` — a unit for `serve_common_discovery` output (device-info
  record + personality map with `role = DONGLE`). native_sim.
- Bench: reflash dongle, `control_cli.py info` answers; app connects → roster.

## Sequencing & effort

1. **Option B (app-only)** — unblocks connect today, no reflash. ~½ day app +
   tests. **Do first.**
2. **Layer 2** dongle connect path + roster landing — app, ~½ day.
3. **Option A** firmware self-ID + app universal fallback — needs a dongle
   reflash to bench-verify; ~½ day firmware + ½ day app.
4. **Layer 3** dongle settings — later.

Net: a working "connect → see nodes" lands in steps 1-2 (app-only, no firmware
reflash); step 3 hardens the dongle as a first-class RUCP device.
