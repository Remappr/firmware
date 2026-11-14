# Rewrite remappr_firmware_architecture_plan.md as v2

> **Historical (2026-06).** The working plan used to write the v2 architecture
> plan. The result is [the architecture plan](../remappr_firmware_architecture_plan.md);
> decisions recorded here (for example "license undecided") have since been
> settled there. Kept for the rationale only.

## Context

The user's architecture plan ([remappr_firmware_architecture_plan.md](../remappr_firmware_architecture_plan.md), 33 sections at the time) was reviewed by a 7-agent workflow (6 dimension reviewers + 1 explorer of the user's existing Remappr app). Result: **87 critiques, 45 additions, ~55 confirmations**. Core architecture confirmed sound (follower→main event model, fast/slow path split, JSON→binary config, fire-and-forget input packets), but the plan reinvents large parts of Zephyr, contains internal contradictions (packet size vs latency budget, diagnostics-early vs tooling-last, config ownership vs any-node-can-be-main), and is missing whole subsystems (host→device path, RF coexistence, power architecture, behavior-engine spec, testing strategy).


**Deliverable: rewrite `remappr_firmware_architecture_plan.md` in place as v2** — fixes integrated into existing sections, new sections added, folder structure replaced. Single file, single source of truth.

## User-confirmed decisions to bake in

1. **Dual hardware architecture, both first-class**: (a) single-chip node/mouse/dongle (MCU with ≥3 USARTs + SPI + radio + ideally HS USB — reference part **nRF54LM20A**: HS USB 480 Mbps, BLE + 2.4 GHz 4 Mbps PHY, CRACEN crypto, mass production since Q1 2026, upstream Zephyr board `nrf54lm20dk`); (b) split **STM32U5A5 main + nRF54L15 radio over SPI**. Firmware supports both via Kconfig radio backend (see below). STM32H5 ruled out (FS-only USB); nRF54H20 avoided (SUIT boot, multicore complexity); RP2350/ESP32 rejected with recorded rationale.
2. **Maximal Zephyr reuse** — delete `src/hal/` and `src/kernel/` concepts entirely; map every planned module to a Zephyr subsystem. Pin Zephyr v4.4 (NCS 3.x base for radio targets since ESB/MPSL live in NCS, not vanilla Zephyr).
3. **8 kHz = tiered option**: Tier A wired/1 kHz (any FS USB part), Tier B HS/8 kHz (nRF54LM20A or STM32U5A5 nodes + HS-USB dongle). Same firmware tree, Kconfig/snippet-selected.
4. **Battery per node + cluster charges from one cable over bus VCC**; wireless nodes report own battery.
5. **Solo passion project** — resequenced milestones with explicit "first daily driver" marker; devkits first.
6. **Existing Remappr app** (`/run/media/wolffyx/Work/Projects/Typescript/React/studio-app-original/`): Apache-2.0 external-firmware Studio fork, Electron, Zod JSON schema, FirmwareAdapter plugin pattern, raw-HID + serial transports. Firmware control protocol designed to slot in as a new adapter; config compiler lives once in TypeScript as a standalone npm package; golden JSON→binary fixtures in firmware CI.
7. **License undecided** → v2 gets a License & Provenance section with a decision gate before first public commit (recommend Apache-2.0), external-firmware clean-room process rule (GPL — spec from docs only, never read source), external-firmware = MIT read-only reference, app retains external-firmware Studio attribution.

## Architecture abstraction for dual hardware (new content, weave through §2, §13–14)

- **BLE**: Zephyr BT host always on main MCU. Single-chip → local controller; split → standard HCI-over-SPI (`zephyr,bt-hci-spi`, controller from `samples/bluetooth/hci_spi`). Zero custom BLE protocol; deletes SEND_HID_*/PAIR_* SPI commands for BLE.
- **2.4 GHz proprietary**: small `radio_link` API with two backends — `CONFIG_REMAPPR_RADIO_LOCAL` (in-process NCS ESB on the same SoC) and `CONFIG_REMAPPR_RADIO_SPI` (framed SPI transport to radio coprocessor). SPI protocol v2 spec: framing {len u16, type u8, seq u8, flags u8} + CRC-16, DATA_READY IRQ line, credit-based flow control (input drop-oldest, control never dropped), RESET_NOTIFY + session-resume-from-LTK (never re-pair), version handshake, FW_BEGIN/FW_CHUNK/FW_GET_OFFSET/FW_VERIFY/FW_ABORT for radio MCU update bridging.
- `radio_coprocessor` app stays in the tree (HCI controller + ESB + link service personality, mode-switched BLE vs 2.4 GHz — never simultaneous, no MPSL timeslotting promised).

## Section-by-section change map

Keep numbering loose — v2 may renumber; preserve all confirmed content. Per section:

- **§0–1 Identity/Philosophy**: keep. Add feature-parity tier table (P0/P1/skip) replacing flat feature list: P0 adds caps word, key repeat, key toggle, sticky layer (distinct from sticky key), mod-morph, tri-layer, per-combo options {timeout_ms, layers[], slow_release, require_prior_idle_ms} + longest-match overlap; P1: tap dance, leader, autoshift (tap-hold preset), dynamic macro record; skip: swap hands, key lock, space cadet. Cut sliders/touch/joystick/gestures from active scope (keep packet-type IDs reserved).
- **§2 System model**: 4 targets stay; note single-chip collapse option per tier. Add native_sim as informal "5th target".
- **§3 Hardware**: rewrite with concrete parts (nRF54LM20A baseline single-chip; STM32U5A5ZJT6Q + nRF54L15 split; dongle = nRF54LM20A for 8 kHz tier, nRF52840 PCA10059 budget/1 kHz tier). Add per-node power block (nPM1300 PMIC or BQ25180+MAX17048), rejection rationale list, devkit BOM (nRF54LM20-DK, nRF54L15-DK, NUCLEO-U5A5ZJ-Q, PCA10059).
- **§4–5 Topology/Roles**: commit to *physical graph, logical spanning tree* rooted at elected main; BEACON(epoch, root, depth) tree formation; BLOCKED standby ports = self-healing from redundant cables; 4-bit hop-limit.
- **§6 Election → full protocol**: epochs (u16 term), lexicographic score (transport_class, config_priority, config-CRC-valid, inverted UID), ELECTION_OFFER + T_elect 100 ms, hysteresis (candidacy after USB enumeration + 500 ms stable; demotion delayed ~1 s; migration rate-limit), heartbeat 100 ms ×3 missed = failover, graceful MAIN_HANDOVER carrying behavior state + **mandatory all-keys-released HID report on demotion**, hard-failover STATE_SNAPSHOT reseeding, dual-USB rule (loser enumerated but HID-silent, stays config access point + charge input).
- **§7 Data flow**: add **downstream direction** (missing entirely): HID_LED_STATE, LAYER_STATE/PROFILE_STATE, RGB_SYNC (effect state + epoch clock, NOT per-LED frames), BATTERY_STATE upstream gossip, CHARGER_STATE/POWER_BUDGET, HAPTIC_TRIGGER, DISPLAY_DATA; flood-on-spanning-tree delivery.
- **§8 Mouse flow**: add Motion Sync (sensor burst read scheduled off USB SOF, configurable lead), hi-res scrolling (HID Resolution Multiplier, 120/detent, host-compat toggle), AC Pan, scroll modes, separate mouse-button debounce spec (eager make + lockout, slam-click suppression).
- **§9–10 Transport/Latency profiles**: keep priority order. Fix numbers: bus 1 Mbps default / 4 Mbps fast uplink (drop 6–10 Mbps); BLE documented ≤133 Hz (7.5 ms CI floor); 8 kHz rows marked "HS-USB tier only". Crystal required on every node (forbid HSI/RC timebase). Add: **end-to-end latency budget table** (switch contact → host HID, per stage: debounce, scan, engine, per-hop bus, radio slot wait, USB poll — summed per profile, falsifiable on paper); **first-event-after-idle target per profile** (radio session resume 2–5 ms + sensor wake + clock spin-up — steady-state numbers alone hide the worst keypress); **IRQ priority map** (radio/UART DMA > scan timer with CONFIG_ZERO_LATENCY_IRQS at 8 kHz > USB > rest — unspecified priorities = silent 100+ µs jitter); external latency validation rig note (Pico GPIO key-force + host evdev timestamps — measure, don't trust).
- **§11 USART bus**: connector v2 — delete RESET/BOOT pins (ESD liability; bootloader entry in-band via MCUboot serial recovery + retention boot mode); 8-pin = 2×VCC/2×GND/TX/RX/DETECT/SYNC; TX/RX auto-crossover in firmware (STM32 SWAP bit / nRF PSEL re-route, HELLO-probe auto-MDIX); first-mate GND, TVS + 22–33 Ω series, DETECT debounce 20–50 ms; latency table recomputed for real packet sizes; cut-through forwarding option; per-link TX queue policy (bounded, drop-oldest-input + counter, never block).
- **§12 Packet protocol**: two classes — compact INPUT_EVENT 6 B pre-framing (type/press/seq, src short-ID, input_id, ts_le16 16 µs ticks) + COBS framing (Zephyr `zephyr/data/cobs.h`), CRC-8 ccitt; verbose CONTROL frame (explicit len, u16 IDs, u32 ts, ≤128 B payload, CRC-16-CCITT, ACK+retry). Wire format = byte-layout spec with explicit serialize/parse via `sys_put_le16` etc. — structs never cast to wire. Add packet types: STATE_SNAPSHOT, ELECTION_OFFER, MAIN_HANDOVER, HID_LED_STATE, LAYER_STATE, BATTERY_STATE, POWER_BUDGET_REQUEST/GRANT, CHARGER_STATE. HELLO gains protocol min/max version + capability bits + max baud. Join pipeline state machine: DETECT debounce → fixed control baud → HELLO/short-ID assign → time-sync init → config hash check → optional CONFIG_SYNC → READY → baud upshift; drop pre-READY events, STATE_SNAPSHOT at READY; on unplug main synthesizes releases for departed subtree. Target <150 ms join.
- **§13–14 Radio MCU/SPI**: rewrite per dual-architecture abstraction above.
- **§15 Dongle**: add **TDMA airtime schedule** (dongle sync beacon ~4 ms carrying channel map + ACK bitmap; mouse owns 125 µs slots, keyboard 1 ms sub-slot, contention slot for pairing/control; worst-case latency table: ~0.3 ms mouse / ~1.2 ms kb at HS tier); ESB pipe map (pipe 0 pairing, 1–7 bonds = 7 devices max documented); trim radio packet (variable len, drop CRC field — radio HW CRC + MIC suffice, drop per-packet version); dongle HID failsafe (all-keys-up after ~100 ms silence); keyboard frames carry full key-state bitmap (any packet resyncs), k=3 repeat + 125 Hz keepalive; mouse ACK every Nth frame.
- **§16 Security → expand to threat model & key lifecycle**: X25519 + HKDF-SHA256 pairing via PSA Crypto (CRACEN-accelerated on nRF54L); per-session keys from fresh salts (**never traffic under LTK; reboot = new session = nonce-reuse impossible**); CCM nonce = 39–40-bit session counter + direction bit, rekey at 2^24; AES-128-CCM 4-byte MIC for input (memory-to-memory EasyDMA, not in-line — works at 4 Mbps), 16-byte tags for pairing/control; MIC-failure rate limit (≥10/10 s → drop link); domain separation control vs input (HKDF info or AAD); replay = strictly-increasing counter (single-hop, no window needed); pairing UX = button-TOFU 30 s + RSSI gate, USB out-of-band via app as MITM-proof path, **plus display-assisted numeric comparison where an OLED node exists** (4–6 digit code on keyboard, confirmed in app — true MITM resistance for ~free); bonds in settings/ZMS, KMU slots on nRF54L / **SAES key-wrap with DHUK on STM32U5** for LTK at rest; trust model stated explicitly (dongle trusted; local-host processes can reach vendor HID — optional config-lock chord; **wired node bus plaintext by design** — physical pogo access ≈ hardware keylogger anyway); session resume 2-packet (~2–5 ms) on wake/reset. **Production hardening: debug port lockdown** — nRF54L APPROTECT / STM32 RDP ≥ level 1 set by release builds (Kconfig-gated), dev builds open; note RDP2/eternal-lock trade-offs. **Macro secrets**: per-macro `private` flag = write-only via control protocol (app may overwrite, never read back) + documented "don't store passwords in plain macros" warning.
- **§17 Control protocol**: keep structure + priorities. Add: protocol/schema version negotiation in GET_DEVICE_INFO; BT_SELECT_PROFILE/BT_CLEAR_PROFILE/BT_GET_PROFILE_STATUS; READ_COREDUMP; power/battery per-node queries; SMP tunnel note (firmware update = mcumgr SMP frames over vendor HID transport, not a bespoke update protocol); WebHID-compatible vendor usage page; app-integration note (new FirmwareAdapter in existing app, Transport wrapper, request/response + async event frames — mirrors its rawHidClient pattern).
- **§18–19 Config**: split *hardware shape = devicetree* vs *user config = binary tables* (drop device/input/node hardware tables from blob; capabilities descriptor generated from DT, reported via GET_NODE_CAPABILITIES). **Full config blob replicated to every node** (fixes failover contradiction): header {config_version u32 monotonic, schema_version, hash}; heartbeat gossips (version, hash); pull CONFIG_SYNC on mismatch; config-CRC-valid feeds election score. TLV table container {u16 id, u16 version, u32 len} + skip-unknown + min_reader_version + append-only fields; migration in app compiler only. Storage: settings-on-ZMS/NVS for small churn (bonds, active profile, identity); config blobs in dedicated flash_map partitions config_a/config_b (32 KB each, CRC32 headers) via flash API + stream_flash; size budget table (~15–25 KB/config realistic 5-node cluster). Stable input identity: hardware UID → pairing-assigned logical u8 ID → input_id = (logical_id<<8)|local_index; alias table maps friendly names; "re-bind node" app flow. Atomic activation: double-buffered parsed tables, generation counter, swap at quiescent point + config-flush (force-resolve pending decisions + all-keys-up). JSON example updated to align with app's Zod schema (schemaVersion, defaults.tappingTermMs etc.).
- **§20 Updates**: MCUboot + sysbuild from Phase 0 (final flash partition map day one); imgtool ECDSA-P256/Ed25519, separate key pair per target type; anti-rollback security counter; mcumgr SMP server with custom smp_transport over vendor HID / SPI / node bus; dongle MCUboot serial recovery over USB CDC; radio image bridging via SPI FW_* commands; Phase 12 shrinks to key management + OTA UX.
- **§21 Time sync**: concrete algorithm — per-hop two-way PTP-style exchange (t1–t4, offset=((t2−t1)+(t3−t4))/2), ISR timestamping ±2–5 µs, offsets chain ≤~15 µs depth-3; crystal mandated, resync 1–2 s on heartbeat (<160 µs error); SYNC pin = hardware timer-capture pulse option (sub-µs); 1 MHz free-running timer source (never ms uptime); reorder holdback folded into combo/tap-hold wait states only (zero added latency common case); unsynced-joiner events flagged arrival-stamped.
- **§22 Failure handling**: absorb election/failover/join specs; queue-overflow policy (drop-newest + sticky counter + force-release pending decisions); stuck-key prevention rules collected in one place.
- **§23 Power → Power Architecture (major rewrite)**: 5 V bus, exactly-one-source rule tied to election (USB main sources bus; ideal-diode/priority mux TPS2121-class); charge budget arbitration (default 100 mA until POWER_BUDGET_GRANT; main reads USB-C CC/BC1.2 budget and distributes); inrush/soft-start, first-mate GND; per-node charger+fuel gauge (nPM1300 — Zephyr drivers exist — or BQ25180+MAX17048); Zephyr PM mapping (CONFIG_PM, PM_DEVICE_RUNTIME, sys_poweroff, wake sources via input idle modes + GPIO sense); battery reporting: per-node via bus gossip → app topology view; BLE BAS shows cluster minimum; firmware monitors/reports — charging safety is hardware (state explicitly).
- **§24 Safety**: task watchdog per critical thread (CONFIG_TASK_WDT + HW fallback), BOR option bytes + hwinfo reset-cause ring persisted, coredump-to-flash partition (CONFIG_DEBUG_COREDUMP) + READ_COREDUMP.
- **§25 Diagnostics**: keep list; add postmortem story above, dev-build Zephyr shell over 2nd CDC-ACM (topology/latstats/pktstats/battery commands), latency histograms in `subsys/remappr/diag/`, logging = deferred mode, LOG_LEVEL_OFF on fast-path modules in extreme profile.
- **§26–27 Structure**: replace wholesale (tree below).
- **§28 Feature module pattern**: replace `*_config.h` convention with Kconfig (existence/sizing) + devicetree (hardware) + binary tables (runtime values); modules = engine interceptors with defined order.
- **§29 Fast/slow path**: keep verbatim + add overflow policy and config-swap mechanics references.
- **§30 Design patterns**: keep, map to Zephyr primitives (zbus = observer for slow path; k_msgq fast handoff; no custom rings).
- **§31 Phases → resequenced milestones** (below).
- **§32 Critical rules**: keep all 20; add: all-keys-released on demotion/link-loss; config replicated to all nodes; never read external-firmware source; wire formats little-endian explicit serialize; MCUboot from day one.
- **§33 Summary**: regenerate to match v2.

## New sections to add

1. **Zephyr subsystem map** — table: every module → Zephyr API/Kconfig (input/gpio-kbd-matrix + input-keymap, uart async DMA, usbd device_next (`CONFIG_USB_DEVICE_STACK_NEXT` — legacy stack removed in 4.5), BT host/HCI, settings, NVS/ZMS, flash_map+stream_flash, PM, mcumgr/MCUboot, zbus, log deferred, counter (8 kHz tick — k_timer can't do 125 µs), hwinfo, task_wdt, CRC, COBS). Custom-code list is exactly: behavior engine, node bus + election, control protocol, 2.4 GHz link layer, config codec/compiler, PAW3395/PMW3360 drivers, 8 kHz scanner driver (reuses `input_kbd_matrix` common lib, same input API).
2. **Behavior Engine Specification** — single SPSC event queue, one engine thread; timeouts = synthetic events (no re-entrancy); interceptor pipeline order **combos → tap-hold → sticky/one-shot → layers → keymap → HID builder** (load-bearing); capture/release contract with fixed pools (events 64, decisions 8, Kconfig-sized); bound max delay = max(combo timeout, tapping term); pool exhaustion = force-resolve oldest fail-open-as-tap; pure C, zero Zephyr deps, injected time → native_sim ztest + trace replay + fuzzing. Tap-hold flavors: {hold_preferred, balanced, tap_preferred, tap_unless_interrupted}, tapping_term per-behavior+per-key, quick_tap_ms, require_prior_idle_ms, retro_tap, positional hold (trigger positions + on-release), hold_while_undecided — fields reserved in behavior_table v1. Debounce spec: per-key asym eager-press/defer-release default, algo + windows per device in config.
3. **HID Output Specification** — per-target interface map (boot 6KRO IF + NKRO/consumer/system report IDs + vendor IF; dongle composite + mouse 16-bit X/Y), GET/SET_PROTOCOL, LED OUTPUT report path (host→main→HID_LED_STATE→follower; dongle backchannel in ACK/beacon slot), remote wakeup + suspend, idle rate, on usbd stack only.
4. **RF Coexistence & Channel Management** — per-channel PER/RSSI stats on dongle, 8–16 channel hop table, beacon-distributed channel map, blacklist scan at link-up, hop-on-failure (Gazell channel model as reference, algorithm ported).
5. **Airtime & TDMA schedule** — per-PHY budget table (2 Mbps vs 4 Mbps frame times), slot layout, worst-case latency math, 4 kHz cap on 2 Mbps-class radios stated honestly.
6. **Threat Model & Key Lifecycle** — from §16 rewrite.
7. **Testing Strategy** — engine as pure lib + ztest/twister on native_sim; **cluster simulator**: N native_sim keyboard_node processes, node-bus ports on `zephyr,native-pty-uart`, Python wiring harness (topology file, latency/drop injection) doubling as twister integration tests for election/routing/sync/failures; emulated drivers (uart_emul/gpio_emul/spi_emul); fuzz node-bus parser + config loader; HIL deferred until PCBs; wire-ABI freeze in CI (sizeof/offsetof static asserts + golden packet fixtures).
8. **Config Toolchain** — JSON Schema source of truth in firmware repo (`schema/`); ONE TypeScript compiler npm package (no React deps) shared by app + CLI (`npx remappr-config compile`); codegen C structs + TS types; golden JSON→binary fixtures tested both sides; firmware validator = final gate. State explicitly the three-layer config model and that **firmware never parses JSON**: devicetree = hardware shape (compile time), Kconfig = feature selection/pool sizes (compile time), binary TLV blob = all user-facing config (runtime, app-pushed). JSON is surface format only — app/CLI compiles it; runtime remap needs no reflash; hardware changes need devicetree edit + rebuild by design.
9. **Versioning & Compatibility** — semver per app from VERSION file; per-wire-protocol min/max negotiation; mixed-version cluster rule (incompatible node → IDLE + report, never silent); compatibility matrix file read by app; radio+main updated as atomic pair.
10. **License & Provenance** — decision gate, Apache-2.0 recommended, external-firmware clean-room rule in CONTRIBUTING.md, external-firmware Studio MIT attribution for app.
11. **CI** — GitHub Actions, `ghcr.io/zephyrproject-rtos/ci` container: twister native_sim tests; 4-app × board sysbuild matrix; config-compiler golden tests; west cache keyed on west.yml; <10 min target.
12. **Remappr App Integration** — adapter architecture findings (FirmwareAdapter/Transport/RpcConnection), reuse of app's Zod schema as surface format, live-view stream mapping.

## Replacement repository tree (condensed for §26–27)

```
remappr-firmware/            # west T2 workspace app + Zephyr module
├── west.yml                 # NCS 3.x (Zephyr 4.4 base) pinned; name-allowlist imports
├── zephyr/module.yml        # board_root, dts_root, snippet_root, west-commands
├── CMakeLists.txt  Kconfig   # CONFIG_REMAPPR_* feature tree
├── app/{keyboard_node, mouse, dongle, radio_coprocessor}/
│     # CMakeLists, prj.conf, Kconfig, sysbuild.conf, boards/<devkit>.overlay, src/main.c
├── boards/remappr/...       # HWMv2 (board.yml) — only at custom-PCB phase
├── boards/shields/remappr_proto_matrix/   # devkit-phase hand-wired matrix as a shield
│                            #   (west build -b <devkit> -- -DSHIELD=remappr_proto_matrix)
├── drivers/input/{paw3395, pmw3360, fast_kbd_scan}/
├── dts/bindings/{input/..., remappr,node-bus-port.yaml, remappr,radio-spi.yaml}
├── include/remappr/         # public: node_proto.h, control_proto.h, radio_proto.h,
│                            #   hid_defs.h, config_tables.h, version.h
├── lib/                     # pure C, no kernel deps, native_sim-testable
│   ├── behavior/            # engine core + interceptors (layers, combos, tap_hold, …)
│   ├── config_blob/         # TLV codec + validator
│   └── node_proto/          # framing(COBS), CRC, serialize, election, routing logic
├── subsys/remappr/          # Zephyr-dependent services
│   ├── node_bus/  (uart async DMA transport, discovery, time_sync, heartbeat, join)
│   ├── control/   (service, router, permissions, stream; transports: vendor_hid,
│   │               ble_gatt, dongle-bridge)
│   ├── radio_link/ (API + backends: local_esb | spi_remote)
│   ├── hid/       (report builders → usbd_hid + HOGP)
│   ├── update/    (smp_transport over vendor HID / SPI / node bus)
│   ├── power/     (bus source arbitration, budget, battery gossip)
│   └── diag/      (latency histograms, counters, shell cmds)
├── snippets/{hs-usb-8k, debug-rtt, release}/
├── schema/                  # remappr.keymap.schema.json — single source of truth,
│                            #   consumed by app + config compiler + codegen
├── docs/{adr/, protocols/}  # decision records; node-bus/radio/control wire specs
│                            #   (architecture plan v2 migrates here eventually)
├── keys/                    # dev MCUboot signing keys (prod keys gitignored, documented)
├── tests/                   # ztest + testcase.yaml per area; twister -p native_sim
│   └── fixtures/            # golden JSON→binary config pairs (firmware + app CI both test)
├── tools/{config_compiler/(TS npm pkg), cluster_sim/(py harness), packet_sniffer/}
├── scripts/                 # west extension commands (remappr-flash-cluster, …)
├── .clang-format  .editorconfig   # Zephyr style, CI lint job
└── .github/workflows/ci.yml
```

> **2026-11:** `schema/`, `tests/fixtures/` and `tools/config_compiler/` were
> removed. The config schema and compiler live in `remapprClientFirmware`; the
> golden blobs are in `tests/config_blob/golden/`.

Per-app `VERSION` file (Zephyr-native versioning: sysbuild/imgtool reads it, generates
`app_version.h`, feeds semver into GET_DEVICE_INFO).

Deleted from v1: `src/hal/`, `src/kernel/`, `src/devices/`, `shared/` (→ include/remappr), `dts/overlays/` (→ app boards/), `boards/arm/` (→ HWMv2), `tools/{layout_editor, flashing_tool, simulators}` (app repo / west runners / cluster_sim).

## Resequenced milestones (replaces §31)

- **M0** (~1–2 wk): west workspace pinned, sysbuild+MCUboot + final flash map, native_sim build, CI green. *Tooling is a continuous track from here — Phase 14 dissolved.*
- **M1**: devkit + hand-wired matrix → USB HID typing (Zephyr input subsystem, fixed keymap). First win.
- **M2**: behavior engine as host-tested pure lib (P0 features incl. tap-hold flavors), integrated.
- **M3**: binary config + storage + minimal vendor-HID control + TS config compiler in app → **runtime remap without reflash. FIRST DAILY DRIVER** (~4–6 mo part-time).
- **M4**: node bus on cluster simulator first, then 2 devkits (framing, CRC, join, forwarding).
- **M5**: physical multi-node cluster — election, time sync, failover (sim-tested before hardware).
- **M6**: BLE (HOGP + multi-host profiles) — local controller and/or HCI-over-SPI.
- **M7**: 2.4 GHz dongle — ESB link layer, pairing/crypto, TDMA, channel hopping, composite USB.
- **M8a**: perf hardening on FS hardware (DMA, profiler, solid 1 kHz). **M8b**: 4/8 kHz, gated on HS-USB silicon.
- **M9**: mouse firmware (sensor driver, motion sync, hi-res scroll) — after ecosystem exists.
- **M10 (parallel filler anytime post-M3)**: RGB effects, OLED (CFB widgets only, no LVGL), haptics.
- **M11**: production updates (key mgmt, OTA UX, anti-rollback enforcement).

## Execution notes

- Single file edit: rewrite `remappr_firmware_architecture_plan.md` (~2,000 → ~3,000+ lines). Write in the same style (headers, text blocks, code fences). Keep the "Remappr Firmware is independent of external-firmware/external-firmware" framing intact.
- Mark major changed/new sections with a short *"v2 change:"* note where the rationale isn't obvious (e.g. why RESET/BOOT pins were removed) so the user can trace decisions.
- All confirmed-correct content (follower event model, fast/slow split, no-ACK input, JSON/binary split, transport priority, etc.) is preserved verbatim or lightly edited.
- Pull exact numbers/Kconfig names from the review JSON while writing each section (paths above).

## Verification

1. **Internal consistency pass**: packet sizes vs latency tables recomputed and matching (6 B event + COBS @ 1/4 Mbps); no section references deleted concepts (hal/, kernel/, boards/arm, 6–10 Mbps, RESET pin, Phase 14).
2. **Coverage check**: walk all 87 critiques + 45 additions in the review JSON; each is either integrated or consciously rejected with a note (e.g. RS-485 — rejected, overkill). Spot-check with `jq` per dimension.
3. **Decision alignment**: dual-MCU support present in §2/§13/§14 + Kconfig backends; both tiers (1 kHz/8 kHz) present; battery-per-node + bus charging in power section; app-integration section references actual adapter/Zod structure.
4. Markdown lint-level sanity (headers sequential, code fences closed) — read-through of final doc.
