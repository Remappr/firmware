## 35. Testing Strategy

*v2 change: entirely new — v1 had a `tests/` folder and no strategy. The architecture was
shaped to make this possible: pure-C libs + injected time + emulated drivers.*

### Unit Layer

```text
- behavior engine, config codec, node protocol logic = pure libs (lib/) with zero kernel
  dependencies → ztest suites run by twister on native_sim
- every interceptor has its own suite; trace-replay tests feed recorded event streams
  and assert byte-exact HID output sequences
```

### Cluster Simulator

The flagship integration tool (`tools/cluster_sim/`):

```text
- N native_sim keyboard_node processes
- node-bus ports backed by `zephyr,native-pty-uart` — each port is a host PTY
- a Python wiring harness connects PTYs per a topology file, and can inject latency,
  jitter, drops, and link cuts
- doubles as twister integration tests: election, routing, time sync, join/leave,
  failover, config replication — all tested BEFORE hardware exists (milestone M4 runs
  on the simulator first)
```

### Emulated Drivers

`uart_emul`, `gpio_emul`, `spi_emul` cover driver-adjacent logic (join pipeline, SPI link
framing) in CI without hardware.

### Fuzzing

```text
- node-bus parser (COBS + CRC + header validation) — fuzzed
- config blob loader/validator — fuzzed
- both are the only attacker-reachable parsers; both are pure C libs, so libFuzzer
  harnesses are trivial
```

### Wire-ABI Freeze

```text
- static asserts on sizeof/offsetof for every wire struct mirror
- golden packet fixtures: known-good byte sequences parsed + re-serialized byte-exact
- golden config fixtures shared with the app CI (§21)
```

### Hardware-in-the-Loop

Deferred until custom PCBs exist. The latency rig (§10) is the first HIL asset; devkit clusters
run the simulator scenarios manually before that.

---

## 36. Versioning & Compatibility

*v2 change: new section — mixed-version clusters WILL happen the first time one node updates
and another doesn't.*

```text
- each app derives semver from its VERSION file → app_version.h → GET_DEVICE_INFO
- every wire protocol (node bus, SPI link, radio, control) carries min/max version in its
  handshake (HELLO / SPI version exchange / pairing / GET_DEVICE_INFO) and negotiates the
  highest common version
- mixed-version cluster rule: a node that cannot negotiate a common protocol version goes
  IDLE and reports the fact via every channel it has — it NEVER participates silently or
  half-works
- a compatibility matrix file (docs/, machine-readable) maps firmware versions ↔ protocol
  versions ↔ schema versions; the Remappr app reads it to drive update prompts
- radio coprocessor + main MCU images are updated as an ATOMIC PAIR when the SPI protocol
  version moves (§22)
```

---

## 37. Continuous Integration

*v2 change: new section. CI exists from M0 — the first commit is already tested.*

GitHub Actions, container `ghcr.io/zephyrproject-rtos/ci`:

```text
jobs:
  1. twister: all native_sim test suites (unit + cluster-sim integration)
  2. build matrix: 4 apps × target boards, sysbuild (MCUboot included) — every merge
     proves every image still links and fits flash
  3. config-compiler golden tests (Node.js job, tools/config_compiler)
  4. lint: clang-format (Zephyr style), markdown/docs checks
caching: west modules keyed on west.yml hash
target: full pipeline <10 min
```

---

## 38. Remappr App Integration

*v2 change: new section, from review of the existing app (external-firmware Studio fork, Apache-2.0,
Electron).*

The existing Remappr app (`studio-app-original` fork) already has the right seams:

```text
- FirmwareAdapter plugin pattern: Remappr Firmware slots in as a NEW adapter — the
  existing external-firmware adapter stays untouched
- Transport abstraction: raw-HID + serial exist; the Remappr adapter wraps the vendor-HID
  transport (WebHID-compatible usage page, §18)
- RpcConnection pattern: request/response with async event frames — the control protocol
  (§18) is shaped to mirror it (responses + unsolicited event stream for live view)
- Zod JSON schema: the app's schema becomes the surface format; it is derived from / kept
  in lockstep with schema/remappr.keymap.schema.json (§21), and the config compiler npm
  package is consumed by the app directly
- live-view stream: GET_KEY_EVENT_STREAM frames map onto the app's existing live-view
  event plumbing
```

Division of labor: the firmware repo owns the schema + compiler + golden fixtures; the app
owns UI, transports, and adapter glue. The compiler package is the only shared artifact.

---

## 39. License & Provenance

*v2 change: new section. The license is undecided — this is a DECISION GATE that must close
before the first public commit.*

```text
- recommendation: Apache-2.0 for the firmware (patent grant, permissive, matches the
  app's upstream)
- external-firmware clean-room rule (binding, goes in CONTRIBUTING.md): external-firmware is GPL. Features are
  specified from public documentation only. external-firmware SOURCE IS NEVER READ by anyone writing
  Remappr code.
- external-firmware: MIT — may be READ as a reference; code is never copied. Reading notes go in
  docs/adr/ when a design was informed by external-firmware's approach.
- the Remappr app retains its external-firmware Studio attribution (Apache-2.0 fork obligations
  already satisfied; keep NOTICE intact)
- dependency licenses: Zephyr (Apache-2.0), NCS components (Nordic 5-clause — check
  redistribution terms for ESB/MPSL blobs before publishing binaries)
```

---

## 40. Development Milestones

*v2 change: phases resequenced for a solo passion project — devkits first, an explicit "first
daily driver" marker, tooling as a continuous track (v1's Phase 14 dissolved into M0+), mouse
moved after the ecosystem exists, updates moved to day one.*

### M0 — Workspace & Skeleton (~1–2 weeks)

```text
- west T2 workspace, NCS 3.x pinned
- sysbuild + MCUboot building for all targets; FINAL flash partition map decided
- native_sim build of keyboard_node
- CI green (twister + build matrix + lint)
Tooling is a continuous track from here on — there is no "tooling phase".
```

### M1 — Typing on a Devkit

```text
- nRF54LM20-DK + hand-wired matrix (remappr_proto_matrix shield)
- Zephyr input subsystem (gpio-kbd-matrix), fixed keymap, USB HID boot+NKRO
- First win: it types.
```

### M2 — Behavior Engine

```text
- engine as host-tested pure lib: P0 features incl. all tap-hold flavors (§28)
- ztest suites + trace replay green on native_sim
- integrated on the devkit
```

### M3 — Runtime Config  ★ FIRST DAILY DRIVER (~4–6 months part-time)

```text
- binary config blob + dual-slot storage + atomic activation
- minimal vendor-HID control protocol (device info, read/write/commit config)
- TypeScript config compiler + Remappr app adapter (minimal)
- runtime remap WITHOUT reflash — the keyboard is now usable as the primary board
```

### M4 — Node Bus (simulator first)

```text
- framing, CRC, HELLO/join, forwarding — built and tested on the cluster simulator
- then brought up on 2 physical devkits
```

### M5 — Multi-Node Cluster

```text
- election, time sync, failover, config replication — sim-tested before hardware
- physical 3+ node cluster on devkits
```

### M6 — Bluetooth

```text
- HOGP + multi-host profile slots (BT_SELECT_PROFILE …)
- local controller (single-chip) and/or HCI-over-SPI (split) — whichever hardware is on
  the bench first
```

### M7 — 2.4 GHz Dongle

```text
- ESB link layer, pairing + session crypto (§17), TDMA schedule, channel hopping (§16)
- dongle composite USB
```

### M8a — Performance Hardening (FS hardware)

```text
- DMA everywhere, latency profiler + rig, solid 1 kHz end-to-end
```

### M8b — 4/8 kHz Tier

```text
- gated on HS-USB silicon on the bench (nRF54LM20A)
- fast_kbd_scan driver, counter-based tick, ZERO_LATENCY_IRQS, budget table verified
```

### M9 — Mouse Firmware

```text
- PAW3395/PMW3360 driver, motion sync, hi-res scroll, button debounce spec
- after the ecosystem exists (dongle, config, app) — the mouse lands in a finished world
```

### M10 — Polish Track (parallel filler, anytime post-M3)

```text
- RGB effects (RGB_SYNC), OLED (CFB widgets only — no LVGL), haptics
```

### M11 — Production Updates

```text
- production key management, OTA UX in the app, anti-rollback enforcement
- (the update SYSTEM exists since M0 — this milestone is hardening + UX)
```

---

## 41. Critical Rules

```text
1.  Remappr Firmware is independent firmware inspired by external-firmware/external-firmware feature sets only.

2.  Every keyboard node can become main.

3.  Only one active main exists per connected keyboard cluster.

4.  USB-connected node is always preferred for lowest latency.

5.  2.4 GHz is the low-latency wireless mode.

6.  BLE is compatibility/convenience mode.

7.  Mouse supports USB/BLE/2.4 GHz but does not use the keyboard node system.

8.  Keyboard and mouse can share the same dongle.

9.  Radio MCU is communication-only.

10. Satellite nodes send physical input events, not final actions.

11. Intermediate nodes forward packets, not behavior.

12. Main node owns behavior resolution and HID report generation.

13. JSON is for Remappr app/config tooling. Firmware never parses JSON.

14. Binary config is for firmware runtime.

15. Remappr Control Protocol is separate from the input fast path.

16. Encryption is required, but must be session-based and low-latency.

17. Firmware updates must support keyboard nodes, mice, radio MCUs, and dongles.

18. Fast path must never block on config, logging, encryption handshake, or firmware
    update operations.

19. Build diagnostics early.

20. Latency must be kept in mind across all design decisions.

21. An all-keys-released HID report is MANDATORY on main demotion, link loss, node
    departure, config activation, and update entry — no path may leave stuck keys.

22. The full config blob is replicated to every node; any node can take over with the
    current keymap.

23. external-firmware source is never read. external-firmware is read-only reference. (§39)

24. Wire formats are little-endian byte-layout specs with explicit serialization —
    structs are never cast to the wire.

25. MCUboot + the final flash partition map exist from day one (M0).
```

---

## 42. Final System Summary

```text
Remappr Firmware (Zephyr / NCS 3.x, west workspace, 4 apps + native_sim)
  │
  ├─ Hardware tiers (one firmware tree, Kconfig-selected)
  │   ├─ single-chip: nRF54LM20A (HS USB, 4 Mbps radio, CRACEN)
  │   ├─ split: STM32U5A5 main + nRF54L15 radio (HCI-over-SPI + SPI link v2)
  │   └─ tiers: A = wired/1 kHz (any FS part) · B = HS/8 kHz
  │
  ├─ Modular keyboard cluster
  │   ├─ USART node bus: COBS + CRC, 6 B input events, 1/4 Mbps, auto-crossover,
  │   │    join pipeline <150 ms, per-link bounded queues
  │   ├─ physical graph → logical spanning tree (BEACON, BLOCKED standby ports)
  │   ├─ scored election (epoch, transport class, hysteresis, heartbeat failover,
  │   │    graceful handover + all-keys-released)
  │   ├─ config blob replicated to every node (TLV, dual-slot, atomic swap)
  │   ├─ PTP-style time sync (±15 µs at depth 3, crystal mandatory)
  │   ├─ downstream path: LED/layer/RGB-sync/power/battery/display
  │   └─ USB / BLE / 2.4 GHz output
  │
  ├─ Behavior engine (pure C, SPSC queue, synthetic timeouts, interceptor pipeline:
  │    combos → tap-hold → sticky → layers → keymap → HID; fixed pools, fail-open)
  │
  ├─ Mouse firmware
  │   ├─ PAW3395/PMW3360, motion sync off SOF/TDMA slot
  │   ├─ hi-res scroll, AC Pan, gaming button debounce
  │   └─ USB / BLE / shared dongle
  │
  ├─ 2.4 GHz transport
  │   ├─ ESB link layer, dongle-clocked TDMA (~0.3 ms mouse / ~1.2 ms kb worst)
  │   ├─ adaptive channel hopping (PER/RSSI stats, beacon-distributed map)
  │   ├─ X25519 pairing → per-session AES-CCM keys, 2-packet resume, KMU/SAES at rest
  │   └─ honest tiers: 8 kHz needs 4 Mbps PHY end-to-end; 2 Mbps parts cap at 4 kHz
  │
  ├─ Dongle: composite USB HID + control bridge + 100 ms HID failsafe + 7 bonds
  │
  ├─ Updates: MCUboot from M0, mcumgr SMP over vendor HID / SPI / node bus,
  │    per-target signing keys, anti-rollback, serial recovery (no BOOT pins)
  │
  ├─ Testing: ztest/twister on native_sim, cluster simulator (PTY-wired N processes),
  │    fuzzed parsers, golden wire/config fixtures, external latency rig
  │
  └─ Remappr app (existing, external-firmware Studio fork)
      ├─ new FirmwareAdapter + vendor-HID transport (WebHID usage page)
      ├─ shared TS config compiler (npm package, golden-fixture-locked)
      ├─ keymap/profile editors, topology + per-node battery view
      ├─ live input viewer, latency/diagnostics viewers, coredump retrieval
      └─ firmware updater (SMP tunnel)
```
