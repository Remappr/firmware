## 18. Remappr Control Protocol

Remappr Firmware includes a dedicated protocol for communication with the Remappr app, separate
from the low-latency HID/input path.

### Fast Path

```text
keys/mouse events → behavior engine → HID reports → USB/2.4 GHz/BLE
```

### Control Path

```text
Remappr app ↔ firmware settings/config/debug/update
```

The control path must never block the fast path.

### Module Location

```text
subsys/remappr/control/
  service / router / permissions / stream
  transports: vendor_hid, ble_gatt, dongle_bridge
```

### Connection Methods

```text
USB:      Remappr app ↔ Vendor HID ↔ device
2.4 GHz:  Remappr app ↔ dongle Vendor HID ↔ wireless device (dongle_bridge transport)
BLE:      Remappr app ↔ BLE GATT config service ↔ device
```

The vendor HID interface uses a **WebHID-compatible vendor usage page** so the app (and a
browser-based fallback) can claim it without custom drivers.

### Version Negotiation

*v2 change: GET_DEVICE_INFO now carries protocol min/max version and config schema version;
the app adapts or refuses gracefully (§36). No version field = no forward compatibility.*

### Remappr App Should Access

```text
- device identity / node identity
- firmware version / hardware revision
- protocol version / config version
- connected modules/topology
- current keymap, layers, layouts, combos, macros
- tap-hold / mod-tap / layer-tap / one-shot settings
- RGB settings
- mouse DPI / polling rate / buttons / motion settings
- encoder mappings
- latency profile
- battery status (per node), power status, charger state
- BLE profile slots (select/clear/status)
- diagnostics: latency statistics, packet trace, channel stats, reset causes, coredumps
- firmware update mode
```

### Command Set

```text
GET_DEVICE_INFO              (incl. protocol min/max, schema version)
GET_NODE_LIST
GET_NODE_CAPABILITIES        (generated from devicetree, §19)
GET_CONFIG_SCHEMA_VERSION
READ_CONFIG_CHUNK / WRITE_CONFIG_CHUNK
VALIDATE_CONFIG / COMMIT_CONFIG / ROLLBACK_CONFIG
GET_KEY_EVENT_STREAM / GET_MOUSE_EVENT_STREAM
SET_RGB / SET_DPI / SET_PROFILE / SET_LATENCY_PROFILE
BT_SELECT_PROFILE / BT_CLEAR_PROFILE / BT_GET_PROFILE_STATUS
GET_BATTERY_STATE            (per-node)
GET_POWER_STATUS / GET_CHARGER_STATE
GET_LATENCY_STATS / GET_PACKET_STATS / GET_HEALTH_STATUS
READ_COREDUMP                (§26)
ENTER_BOOTLOADER / START_FIRMWARE_UPDATE
```

### Firmware Update Tunnel

*v2 change: firmware update is NOT a bespoke protocol — it is **mcumgr SMP frames tunneled
over the vendor HID transport** (and SPI / node bus for inner devices, §22). The control
protocol just opens the tunnel.*

### Keypress Visualization

Remappr can show live keypresses. Optional/debug-mode behavior:

```text
Normal mode:        keypress → HID only
Remappr live view:  keypress → HID + low-priority event copy to control stream
```

### Control Priorities

```text
Priority 1: input/HID reports
Priority 2: USART forwarding
Priority 3: Remappr control/config
Priority 4: diagnostics/logging
Priority 5: firmware update
```

---

## 19. Configuration System

*v2 change: the v1 model had a fatal contradiction — config lived "on the main", but any node
can become main. v2 replicates the full config blob to every node. v2 also splits hardware
description out of the runtime blob entirely: hardware shape is devicetree, user config is
binary tables.*

### The Three-Layer Config Model

```text
1. devicetree   = hardware shape (matrix wiring, ports, sensors)     — compile time
2. Kconfig      = feature selection + pool sizes                      — compile time
3. binary blob  = ALL user-facing configuration (keymaps, behaviors)  — runtime, app-pushed
```

**Firmware never parses JSON.** JSON is a surface format only; the app/CLI compiles it (§21).
Runtime remap needs no reflash; changing hardware wiring needs a devicetree edit + rebuild —
by design.

Consequence: the v1 binary tables `device_table`, `node_table`, `input_table` (hardware
descriptions) are **deleted from the blob**. A node's capabilities descriptor is generated from
devicetree at build time and reported via `GET_NODE_CAPABILITIES`.

### User-Facing Format

JSON for Remappr app import/export and user-editable config — aligned with the app's existing
Zod schema (§38).

### Firmware Runtime Format

Compact binary config tables:

```text
JSON config
  ↓ Remappr app / config compiler (TypeScript, §21)
binary config blob
  ↓ device flash (replicated to every node)
runtime table lookup
```

### Do Not Use JSON In

```text
- input fast path
- node bus packets
- HID report generation
- USART forwarding
- motion pipeline
```

### Config Replication (fixes the failover contradiction)

```text
- the FULL config blob is replicated to every node in the cluster
- blob header: { config_version u32 (monotonic), schema_version u16, hash }
- HEARTBEAT carries (config_version, hash); a node seeing a newer version pulls
  CONFIG_SYNC chunks from its upstream
- election (§6) scores config_crc_valid — a node with a valid current config wins over
  one without, so failover never loses the keymap
```

### Binary Blob: TLV Container

```text
blob = header + sequence of tables, each: { u16 table_id | u16 table_version | u32 len | bytes }
```

Rules:

```text
- readers SKIP unknown table_ids (forward compatible)
- header carries min_reader_version — older firmware refuses blobs it cannot honor
- within a table version, fields are append-only
- all migration logic lives in the app-side compiler — firmware never migrates configs
```

Tables (user config only):

```text
layer_table        layout_table        binding_table
behavior_table     combo_table         macro_table
rgb_table          mouse_table         profile_table
alias_table        security_table
```

### Storage Layout

```text
- settings subsystem on ZMS (nRF54L) / NVS: small-churn state — bonds, active profile,
  node identity, boot-mode flag
- config blobs: dedicated flash_map partitions config_a / config_b (32 KB each), CRC32
  headers, written via flash API + stream_flash
- double-slot = atomic config swap + rollback (write inactive slot, verify, flip)
```

### Size Budget

Realistic 5-node cluster config: **~15–25 KB** (bindings dominate). The 32 KB slots leave
headroom; the budget is tracked in CI (a fixture config must always fit).

### Stable Input Identity

```text
hardware UID (96-bit)  →  pairing-assigned logical u8 node ID  →  input_id = (logical_id << 8) | local_index
```

- The alias table maps friendly names ("left:K03") to input_ids for the app.
- Bindings reference input_ids, so configs survive re-cabling and node reordering.
- "Re-bind node" app flow handles replacing a physical node: new UID inherits the old
  logical ID.

### Config Staging (kept from v1)

```text
active_config / staged_config (inactive slot) / rollback
Remappr app → write staged → validate (firmware-side validator) → commit → activate
```

### Atomic Activation

```text
- parsed tables are double-buffered in RAM with a generation counter
- swap happens at a quiescent point in the engine loop (between events)
- config-flush precedes the swap: force-resolve all pending tap-hold/combo decisions and
  emit an all-keys-up — no behavior state straddles two configs
```

---

## 20. Example JSON Configuration

*v2 change: example aligned with the Remappr app's Zod schema conventions (camelCase,
`schemaVersion`, `defaults` block). Hardware description (matrix wiring, ports) is gone — that
is devicetree now.*

```json
{
  "schemaVersion": 2,
  "meta": {
    "name": "My Split Cluster",
    "configVersion": 41
  },
  "defaults": {
    "tappingTermMs": 180,
    "quickTapMs": 120,
    "debounce": { "algorithm": "eager_press_defer_release", "releaseMs": 5 }
  },
  "profiles": [
    { "id": "gaming", "latencyProfile": "extreme", "fallbackLayer": "base" }
  ],
  "layers": [
    {
      "name": "base",
      "bindings": {
        "left:K01": "Q",
        "left:K02": "W",
        "thumb:K03": "@ltNavSpace"
      }
    },
    { "name": "nav", "bindings": { "right:K10": "ARROW_LEFT" } }
  ],
  "behaviors": {
    "ltNavSpace": {
      "type": "layerTap",
      "tap": "SPACE",
      "hold": "nav",
      "flavor": "balanced",
      "tappingTermMs": 200,
      "requirePriorIdleMs": 100
    }
  },
  "combos": [
    {
      "keys": ["left:K01", "left:K02"],
      "binding": "ESC",
      "timeoutMs": 40,
      "layers": ["base"],
      "slowRelease": false,
      "requirePriorIdleMs": 75
    }
  ],
  "mouse": {
    "dpiProfiles": [400, 800, 1600, 3200],
    "defaultDpi": 1600,
    "pollingRateHz": 8000,
    "scroll": { "mode": "hiRes", "hostCompatToggle": true }
  }
}
```

---

## 21. Config Toolchain

*v2 change: new section. One compiler, one schema, two consumers — never two implementations.*

### Single Source of Truth

`schema/remappr.keymap.schema.json` lives **in the firmware repo** and is consumed by:

```text
- the Remappr app (validates + edits configs; its Zod schema is generated/derived from it)
- the config compiler (JSON → binary blob)
- code generation (C structs for firmware, TS types for the app)
```

### One TypeScript Compiler

The JSON→binary compiler is **one TypeScript npm package** (`tools/config_compiler/`, no React
or Electron dependencies):

```text
- consumed by the Remappr app as a library
- runnable standalone: npx remappr-config compile keymap.json -o keymap.bin
- contains ALL migration logic between schema versions
```

### Codegen

Table layouts are defined once; codegen emits:

```text
- C structs + accessors + static asserts (firmware)
- TypeScript types (compiler + app)
```

### Golden Fixtures

`tests/fixtures/` holds golden JSON→binary pairs. **Both** CI pipelines test them:

```text
- firmware CI: parse each golden .bin, assert decoded semantics
- app/compiler CI: compile each golden .json, assert byte-identical .bin
```

Wire/blob ABI cannot drift silently.

### Firmware Validator = Final Gate

The firmware-side validator (`lib/config_blob/`) is the last word: whatever the compiler
produces, the device re-validates bounds, references, and version rules before COMMIT_CONFIG
succeeds.

---

## 22. Firmware Update System

*v2 change: v1 deferred updates to Phase 12 and implied a custom update protocol. v2 puts
MCUboot in from day one (the flash partition map must be final before the first real flash) and
uses mcumgr SMP end-to-end instead of inventing anything.*

Everything is updateable:

```text
- keyboard node main MCU
- keyboard node radio MCU (split tier)
- mouse main MCU (+ radio MCU)
- dongle
```

### Boot & Signing

```text
- MCUboot + sysbuild from milestone M0 — the final flash partition map is decided on day one
- imgtool signing: ECDSA-P256 or Ed25519
- SEPARATE key pair per target type (node / mouse / dongle / radio) — a leaked mouse key
  must not sign keyboard images
- anti-rollback: MCUboot security counter enforced in release builds
- dev keys live in keys/ (documented as dev-only); production keys are gitignored,
  generation/storage procedure documented
```

### Transport: SMP Everywhere

```text
- mcumgr SMP server in every app
- custom smp_transport implementations carry SMP frames over:
    vendor HID        (host → any USB-connected device)
    SPI link          (main MCU → radio MCU, via FW_BEGIN/FW_CHUNK/FW_GET_OFFSET/
                       FW_VERIFY/FW_ABORT bridging, §14)
    node bus          (main → satellite nodes, CONTROL class, priority 5)
    dongle bridge     (host → wireless devices via dongle vendor HID)
```

### Recovery

```text
- MCUboot serial recovery over USB CDC on the dongle (and any USB-capable node) — no
  BOOT pin needed (connector v2, §11): boot mode is requested in-band and latched in a
  retention register
- failed-update rollback: MCUboot test-confirm; image must confirm itself after boot
- factory/default config recovery: hold-chord at boot wipes config slots (not bonds)
```

### Update Flow

```text
Remappr app
  → identify device (GET_DEVICE_INFO: versions, hardware rev)
  → select correct signed image (compatibility matrix, §36)
  → open SMP tunnel
  → upload image (chunked, resumable via FW_GET_OFFSET semantics)
  → verify → mark test → reboot → confirm → report version
```

Radio + main MCU images are updated as an **atomic pair** when the SPI protocol version moves
(§36).

---

## 23. Time Synchronization

*v2 change: v1 said "main sends sync time, compensate transport delay" — not an algorithm. v2
specifies one.*

Time sync matters for: combos across nodes, tap-hold across nodes, event ordering, latency
measurement, RGB effect sync, debugging.

### Algorithm

Per-hop two-way exchange, PTP-style, between every node and its upstream parent:

```text
t1 = child sends SYNC_REQ        (timestamped at ISR/DMA level)
t2 = parent receives it          (ISR timestamp)
t3 = parent sends SYNC_RESP
t4 = child receives it           (ISR timestamp)

offset = ((t2 − t1) + (t3 − t4)) / 2
```

```text
- timestamps taken in the UART ISR/DMA-complete path: ±2–5 µs accuracy
- offsets chain hop-by-hop toward the root: ≤~15 µs cumulative error at depth 3
- resync every 1–2 s piggybacked on heartbeat traffic
- between resyncs, crystal drift (±40 ppm × 2 ends × 2 s) keeps error <160 µs — far inside
  behavior-decision tolerances. This is why crystals are MANDATORY (§10); RC oscillators
  would blow the budget by an order of magnitude.
```

### Clock Source

```text
- a free-running 1 MHz hardware timer is the timestamp domain on every node — NEVER the
  millisecond uptime counter
- INPUT_EVENT carries 16 µs ticks in u16 (wraps ~1 s; main unwraps against the sync clock)
```

### SYNC Pin Option

Connector pin 8 (§11) can carry a hardware sync pulse captured by timer-capture units on both
ends → sub-µs sync for the latency rig and esoteric profiles. Optional; the two-way exchange is
the baseline.

### Ordering Rule (latency-preserving)

```text
- normal events are NEVER delayed for reordering
- the reorder holdback is folded into decision windows that already wait (combo timeout,
  tapping term): those windows simply consider cross-node timestamps when resolving —
  zero added latency in the common case
- events from a not-yet-synced joiner are flagged and arrival-stamped by the main
  (worst case: slightly conservative combo decisions during the first second after join)
```

---

## 24. Failure Handling

*v2 change: election/failover/join specifics moved to §6/§12; this section now owns the
queue-overflow policy and collects every stuck-key rule in one place.*

Handle these cases:

```text
- node disconnects / reconnects        - corrupted packets / packet loss
- main node disappears                 - USART port failure
- duplicate node IDs                   - wireless link drop
- radio MCU reset                      - dongle disconnect
- BLE disconnect                       - config corruption
- firmware update failure
```

### Main Loss

```text
3 missed heartbeats (300 ms) → election (epoch+1) → best node becomes main →
reseed from STATE_SNAPSHOT → synthesize releases for unaccounted keys → resume
```

(Full protocol in §6.)

### Packet Loss

```text
input packets:    no ACK; sequence numbers detect loss; keyboard state resyncs via
                  full-bitmap frames (radio) / STATE_SNAPSHOT (bus)
control packets:  ACK + retry + CRC-16
```

### Queue Overflow Policy

```text
- engine event queue: drop-NEWEST on overflow + sticky drop counter + force-resolve all
  pending decisions (a dropped event must not strand a tap-hold wait)
- per-link TX queues: drop-OLDEST for input class (§11), never drop control class
- every drop increments a named counter visible in diagnostics — drops are NEVER silent
```

### Stuck-Key Prevention (all rules, one place)

A stuck key on the host is the worst failure mode this system can produce. Every path that can
lose release events has a synthetic-release rule:

```text
1. main demotion/handover     → all-keys-released HID report before going silent (§6)
2. node unplug                → main synthesizes releases for the departed subtree (§12)
3. radio silence              → dongle all-keys-up after ~100 ms (§15)
4. BLE/USB transport loss     → transport layer emits all-keys-up on its host before/at drop
5. config activation          → config-flush force-resolves + all-keys-up (§19)
6. engine pool exhaustion     → force-resolve oldest pending decision, fail-open-as-tap (§28)
7. firmware update entry      → all-keys-up before reboot
```

### Config Corruption

CRC32 fails on the active slot → boot from the other slot; both bad → built-in fallback keymap
(plain QWERTY, compiled in) + loud diagnostic. The keyboard always types.

---
