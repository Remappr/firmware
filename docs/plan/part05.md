## 25. Power Architecture

*v2 change: major rewrite. v1 listed power features; v2 specifies the architecture: who sources
the bus, how charging is budgeted, and how Zephyr PM maps onto it. Confirmed decision: battery
per node, cluster charges from one cable over bus VCC.*

### Bus Power Model

```text
- the node-bus VCC rails carry 5 V
- EXACTLY-ONE-SOURCE rule, tied to election: the USB-connected main sources the bus;
  everyone else's source path is off
- each node's input stage: ideal-diode / priority mux (TPS2121-class) selecting
  bus-VCC vs own battery — hardware handles the instant switchover
- inrush limiting / soft-start on every node's bus connection
- first-mate GND pin on the connector (§11) so hot-plug is electrically sane
```

### Charging

```text
- every node has its own Li-Po + charger + fuel gauge:
    preferred: nPM1300 PMIC (charger + gauge + power path; Zephyr drivers exist)
    alternative: BQ25180 charger + MAX17048 gauge
- one cable charges the whole cluster: nodes charge from bus VCC
- charge budget arbitration:
    every node defaults to ≤100 mA draw until granted more
    the main reads the real budget from USB-C CC / BC1.2 detection
    nodes send POWER_BUDGET_REQUEST; main answers POWER_BUDGET_GRANT within the
    measured budget (§7 downstream packets)
- charging SAFETY is hardware (charger IC) — firmware monitors and reports, it does not
  regulate. Stated explicitly so nobody builds a firmware charge loop.
```

### Battery Reporting

```text
- each node reports its own battery via BATTERY_STATE gossip upstream (wired) or its link
  (wireless)
- the Remappr app shows per-node battery on the topology view
- BLE BAS (Battery Service) reports the CLUSTER MINIMUM — the honest number for "when do
  I charge"
```

### Zephyr PM Mapping

```text
- CONFIG_PM + CONFIG_PM_DEVICE_RUNTIME for peripheral idling
- sys_poweroff for deep sleep / storage mode
- wake sources: input subsystem idle modes (matrix wake-on-any-key via GPIO sense),
  DETECT pin, radio event, USB VBUS
- latency profiles map to PM policies: Extreme locks out deep idle states;
  Battery/BLE profile allows the deepest states between scans
```

### Mouse Power

```text
- motion sensor sleep/wake (sensor's own rest modes driven by the driver)
- idle polling reduction, DPI/profile retention across sleep
- low-power BLE profile (longer CI when idle, renegotiated on activity)
```

---

## 26. Safety & Watchdogs

*v2 change: v1's list becomes concrete Zephyr mechanisms plus a postmortem story.*

```text
- task watchdog (CONFIG_TASK_WDT) feeding a hardware WDT fallback: every critical thread
  (scan, engine, bus RX, radio, USB) checks in; a wedged thread = identified culprit
- brown-out: BOR option bytes / POFWARN configured at provisioning
- reset-cause ring buffer: hwinfo reset cause + task-WDT culprit + uptime persisted to
  retention/flash on every reset; readable via GET_HEALTH_STATUS
- coredump-to-flash: CONFIG_DEBUG_COREDUMP into a dedicated flash partition; retrieved
  via READ_COREDUMP control command (§18); slot cleared after successful read
- RGB current limiting + USB power budget enforcement (ties into §25 budget arbitration)
- battery limits monitored in firmware, enforced by charger hardware
- config corruption recovery (§24): dual slot + compiled-in fallback keymap
```

---

## 27. Diagnostics

Build these early — but with Zephyr's machinery, not bespoke code.

### Firmware Diagnostics

```text
- latency histograms (scan→event, event→HID, per-hop forward) in subsys/remappr/diag/
- event timing trace (compile-gated)
- USART/radio packet statistics: sent/received/dropped/CRC-fail/retry counters
- queue drop counters (sticky, never reset silently)
- reconnect/election counters, heartbeat monitor
- RF channel stats (PER/RSSI per channel, §16)
- config validation status
- stack high-water marks / heap (none expected) / CPU load
- reset-cause ring + coredump presence (§26)
```

### Logging Discipline

```text
- Zephyr log subsystem, DEFERRED mode only (sync logging on the fast path is a latency bug)
- extreme profile: LOG_LEVEL_OFF compiled into fast-path modules
- log backend: RTT in dev (snippets/debug-rtt), nothing in release
```

### Dev Shell

Dev builds expose the Zephyr shell on a **second CDC-ACM interface**:

```text
remappr topology      remappr latstats      remappr pktstats
remappr battery       remappr election      remappr channels
```

Release builds compile the shell out.

### Remappr App Tools

```text
- live key viewer / live mouse viewer
- topology viewer (with per-node battery)
- latency viewer (histograms streamed via control protocol)
- packet statistics viewer
- firmware updater
- config editor / profile manager
```

### Development Tools

```text
- cluster simulator (tools/cluster_sim, §35)
- HID report inspector (host-side script)
- config compiler + validator (tools/config_compiler, §21)
- packet sniffer (tools/packet_sniffer: UART tap → Wireshark dissector)
- latency rig (Pico key-forcer + evdev host capture, §10)
```

---

## 28. Behavior Engine Specification

*v2 change: entirely new section. v1 named the engine but never specified its concurrency
model, decision semantics, or memory contract — the hardest 20% of keyboard firmware.*

### Execution Model

```text
- ONE engine thread; input arrives through a single SPSC event queue (k_msgq handoff
  from scan ISR / bus RX)
- timeouts are SYNTHETIC EVENTS: a k_timer posts a TIMER_FIRED event into the same queue —
  the engine is never re-entered and never locks; every state transition happens on the
  engine thread in event order
- the engine core is PURE C with zero Zephyr dependencies; time is injected
  (`engine_tick(now_us)`), which makes it fully testable on native_sim and fuzzable
```

### Interceptor Pipeline (order is load-bearing)

```text
raw event → combos → tap-hold → sticky/one-shot → layers → keymap → HID builder
```

Why this order: combos must see raw positions before tap-hold consumes them; tap-hold must
resolve before sticky mods latch; layer resolution happens only for fully-decided events;
the keymap is a pure lookup by then.

### Capture/Release Contract

```text
- an interceptor may CAPTURE an event (hold it pending a decision) or PASS it
- on decision, captured events are RELEASED back into the pipeline in original order,
  with their original timestamps
- fixed pools, Kconfig-sized: captured events ≤64, in-flight decisions ≤8
- pool exhaustion: force-resolve the OLDEST pending decision fail-open-as-tap, then admit
  the new event — bounded memory, no deadlock, worst case = one early tap decision
- bounded delay invariant: max event delay = max(longest combo timeout, longest tapping
  term); nothing waits on anything unbounded
```

### Tap-Hold Flavors (behavior_table v1 fields)

```text
flavor: hold_preferred | balanced | tap_preferred | tap_unless_interrupted
tapping_term_ms        per-behavior, per-key overridable
quick_tap_ms           re-press within window = repeat tap (no hold)
require_prior_idle_ms  suppress hold when typing fast
retro_tap              release with no interrupting key after term = tap
positional hold        trigger-positions list + on-release option
hold_while_undecided   send hold immediately, convert if resolved as tap
```

All fields exist in `behavior_table` v1 even where the feature ships later — wire/blob
compatibility is cheaper than a table migration.

### Debounce Specification

```text
- default: per-key ASYMMETRIC eager-press / defer-release
    press: report on first edge (0 ms added latency)
    release: report after contact stable for release window (default 5 ms)
- algorithm + windows are per-device config values (mouse buttons use their own spec, §8)
```

### Testing Hooks

Pure core + injected time →

```text
- ztest unit suites on native_sim for every interceptor
- trace replay: recorded event streams replayed deterministically
- fuzzing the event stream (§35)
```

---

## 29. HID Output Specification

*v2 change: new section — v1 said "HID output" without descriptors, boot protocol, or the LED
path.*

### Interface Map

```text
keyboard_node / dongle (keyboard side):
  IF0: boot-protocol keyboard, 6KRO         (BIOS/bootloader compatibility)
  IF1: report-protocol — NKRO bitmap report ID, consumer-control report ID,
       system-control report ID
  IF2: vendor interface (Remappr control, WebHID-compatible usage page)
  [dev builds: +CDC-ACM ×2 (console + shell)]

mouse / dongle (mouse side):
  16-bit X/Y deltas, hi-res wheel + AC Pan, 8 buttons
  vendor interface as above

dongle: composite of all of the above behind one device
```

### Protocol Details

```text
- GET_PROTOCOL/SET_PROTOCOL honored (boot vs report protocol switching)
- idle rate honored (mostly NAK'd at high polling rates, but compliant)
- remote wakeup supported + USB suspend handling (suspend → drop to low-power scan,
  any key wakes host)
- LED OUTPUT report path: host → main → HID_LED_STATE broadcast (§7) → nodes with
  indicators; over radio, the dongle forwards LED state in the beacon/ACK backchannel
- built on usbd (device_next) ONLY — CONFIG_USB_DEVICE_STACK_NEXT; the legacy stack is
  removed in Zephyr 4.5 and is not used anywhere
```

---

## 30. Repository Structure

*v2 change: wholesale replacement. v1's `src/hal/`, `src/kernel/` (reinventing Zephyr),
`src/devices/`, `shared/`, `boards/arm/` are deleted. The repo is a standard west T2 workspace
application that is also a Zephyr module.*

```text
remappr-firmware/            # west T2 workspace app + Zephyr module
├── west.yml                 # NCS 3.x (Zephyr 4.4 base) pinned; name-allowlist imports
├── zephyr/module.yml        # board_root, dts_root, snippet_root, west-commands
├── CMakeLists.txt
├── Kconfig                  # CONFIG_REMAPPR_* feature tree
├── app/
│   ├── keyboard_node/       # CMakeLists, prj.conf, Kconfig, sysbuild.conf,
│   ├── mouse/               #   boards/<devkit>.overlay, src/main.c
│   ├── dongle/
│   └── radio_coprocessor/
├── boards/
│   ├── remappr/...          # HWMv2 (board.yml) — only at custom-PCB phase
│   └── shields/remappr_proto_matrix/   # devkit-phase hand-wired matrix as a shield
│                            #   (west build -b <devkit> -- -DSHIELD=remappr_proto_matrix)
├── drivers/input/
│   ├── paw3395/
│   ├── pmw3360/
│   └── fast_kbd_scan/       # 8 kHz scanner; reuses input_kbd_matrix common lib
├── dts/bindings/
│   ├── input/...
│   ├── remappr,node-bus-port.yaml
│   └── remappr,radio-spi.yaml
├── include/remappr/         # public headers: node_proto.h, control_proto.h,
│                            #   radio_proto.h, hid_defs.h, config_tables.h, version.h
├── lib/                     # pure C, no kernel deps, native_sim-testable
│   ├── behavior/            # engine core + interceptors (layers, combos, tap_hold, …)
│   ├── config_blob/         # TLV codec + validator
│   └── node_proto/          # framing (COBS), CRC, serialize, election, routing logic
├── subsys/remappr/          # Zephyr-dependent services
│   ├── node_bus/            # uart async DMA transport, discovery, time_sync,
│   │                        #   heartbeat, join pipeline
│   ├── control/             # service, router, permissions, stream;
│   │                        #   transports: vendor_hid, ble_gatt, dongle_bridge
│   ├── radio_link/          # API + backends: local_esb | spi_remote
│   ├── hid/                 # report builders → usbd_hid + HOGP
│   ├── update/              # smp_transport over vendor HID / SPI / node bus
│   ├── power/               # bus source arbitration, budget, battery gossip
│   └── diag/                # latency histograms, counters, shell cmds
├── snippets/
│   ├── hs-usb-8k/
│   ├── debug-rtt/
│   └── release/
├── schema/                  # remappr.keymap.schema.json — single source of truth,
│                            #   consumed by app + config compiler + codegen
├── docs/
│   ├── adr/                 # architecture decision records
│   └── protocols/           # node-bus / radio / control wire specs
│                            #   (this plan migrates here over time)
├── keys/                    # dev MCUboot signing keys (prod keys gitignored, documented)
├── tests/                   # ztest + testcase.yaml per area; twister -p native_sim
│   └── fixtures/            # golden JSON→binary config pairs (firmware + app CI both test)
├── tools/
│   ├── config_compiler/     # TypeScript npm package (§21)
│   ├── cluster_sim/         # Python wiring harness (§35)
│   └── packet_sniffer/
├── scripts/                 # west extension commands (remappr-flash-cluster, …)
├── .clang-format
├── .editorconfig            # Zephyr style; CI lint job
└── .github/workflows/ci.yml
```

Each app has a `VERSION` file (Zephyr-native versioning: sysbuild/imgtool reads it, generates
`app_version.h`, feeds semver into GET_DEVICE_INFO).

Deleted from v1, with destinations:

```text
src/hal/, src/kernel/        → Zephyr provides these (§31)
src/devices/                 → app/<target>/
shared/                      → include/remappr/
dts/overlays/                → app/<target>/boards/
boards/arm/                  → boards/remappr (HWMv2), custom-PCB phase only
tools/layout_editor          → the Remappr app repo
tools/flashing_tool          → west runners + scripts/
tools/simulators             → tools/cluster_sim + native_sim builds
```

---

## 31. Zephyr Subsystem Map

*v2 change: new section, and the heart of the v2 revision: every planned module maps to a
Zephyr subsystem, and the custom-code list is closed.*

| Need | Zephyr mechanism |
|---|---|
| matrix scan (≤1 kHz) | `input` subsystem: `gpio-kbd-matrix` + `input-keymap` |
| 8 kHz scan | custom `fast_kbd_scan` driver reusing `input_kbd_matrix` common lib, same input API |
| 8 kHz tick | `counter` API (k_timer cannot do 125 µs reliably) |
| node bus UART | UART async API + DMA; the interrupt-driven API (`REMAPPR_NODE_BUS_UART_IRQ`) on a UART with no DMA |
| COBS framing | `zephyr/data/cobs.h` |
| CRC-8/16/32 | `sys/crc.h` |
| USB | usbd device_next (`CONFIG_USB_DEVICE_STACK_NEXT`; legacy stack removed in 4.5) |
| BLE | BT host (+ local controller or HCI-over-SPI `zephyr,bt-hci-spi`) |
| HID over BLE | HOGP |
| small persistent state | `settings` on ZMS (nRF54L) / NVS |
| config blob storage | `flash_map` partitions + `stream_flash` |
| firmware update | MCUboot + sysbuild + mcumgr SMP (custom smp_transport only) |
| power | `pm`, `pm_device_runtime`, `sys_poweroff`, GPIO sense wake |
| slow-path eventing | `zbus` (observer for battery/topology/diag) |
| fast handoff | `k_msgq` (scan/bus → engine) |
| logging | log subsystem, deferred mode |
| crypto | PSA Crypto API (CRACEN on nRF54L, SAES on STM32U5, mbedTLS fallback) |
| watchdog | `task_wdt` + hardware WDT |
| reset cause | `hwinfo` |
| coredump | `CONFIG_DEBUG_COREDUMP` to flash partition |
| shell (dev) | shell over CDC-ACM |
| time-of-flight tests | ztest + twister + native_sim, uart_emul/gpio_emul/spi_emul |

**The closed custom-code list** — if it is not on this list, Zephyr (or the app repo) does it:

```text
1. behavior engine                        (lib/behavior)
2. node bus protocol + election           (lib/node_proto + subsys/remappr/node_bus)
3. Remappr control protocol               (subsys/remappr/control)
4. 2.4 GHz link layer (ESB-based)         (subsys/remappr/radio_link + radio_coprocessor)
5. config blob codec + compiler           (lib/config_blob + tools/config_compiler)
6. PAW3395 / PMW3360 sensor drivers       (drivers/input)
7. 8 kHz scanner driver                   (drivers/input/fast_kbd_scan)
```

---

## 32. Feature Module Pattern

*v2 change: the v1 `*_config.h` convention is replaced — configuration has exactly three homes
(§19), and behavior features are engine interceptors with a defined order (§28).*

Every feature answers three questions in three places:

```text
Does it exist / how big are its pools?   → Kconfig   (CONFIG_REMAPPR_COMBOS,
                                                      CONFIG_REMAPPR_COMBO_MAX=32, …)
What hardware does it touch?             → devicetree (bindings in dts/bindings)
What are its runtime values?             → binary config tables (app-pushed, §19)
```

A behavior feature is an **interceptor module** in `lib/behavior/`:

```text
lib/behavior/combos/
  combos.c            # interceptor implementation (pure C, injected time)
  combos.h            # registration into the pipeline (fixed order, §28)
tests/behavior/combos/
  main.c testcase.yaml
```

No feature reads Kconfig values at runtime, no feature parses its own config — it receives a
pointer to its decoded table.

---

## 33. Fast Path vs Slow Path

### Fast Path

```text
matrix scan
mouse sensor read
input event creation
USART RX/TX
packet forwarding
event queue
behavior engine
motion engine
HID report builder
USB/2.4 GHz output
```

Rules:

```text
- no malloc/free
- no JSON
- no printf / no sync logging
- no blocking waits
- no filesystem
- no complex string operations
- no config validation
- no firmware update work
```

Overflow behavior on every fast-path queue is specified in §24 (drop policy + sticky counters —
never silent, never blocking).

### Slow Path

```text
config import/commit (incl. atomic swap mechanics, §19)
profile editing
RGB effects
battery reporting / power budgeting
topology changes
OTA/update
debug logs
statistics
Remappr control operations
```

The config-activation swap is the one sanctioned slow→fast interaction: double-buffered tables
+ generation counter + quiescent-point swap (§19) — the fast path never takes a lock.

---

## 34. Design Patterns → Zephyr Primitives

*v2 change: kept from v1, but each pattern now names the Zephyr primitive that implements it —
no custom infrastructure.*

```text
Driver pattern:      Zephyr device driver model (sensors, scan, UART, SPI)
Strategy pattern:    output transports behind one interface (usb/ble/radio_link);
                     radio_link backends (local_esb | spi_remote)
State machine:       tap-hold, combos, pairing, election, join pipeline — explicit
                     table-driven SMs in pure C (smf optional, not required)
Pipeline:            engine interceptor chain (§28)
Observer/pub-sub:    zbus channels for slow-path events (battery, topology, diag)
Fast handoff:        k_msgq — NOT a custom ring buffer; Zephyr's primitives are sufficient
Command pattern:     control protocol commands dispatched through the router
```

---
