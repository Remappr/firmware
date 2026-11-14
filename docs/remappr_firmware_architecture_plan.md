# Remappr Firmware — Architecture Plan v2

> **v2 note:** This revision integrates the findings of a full design review (87 critiques, 45
> additions) and a set of confirmed hardware/scope decisions. The core architecture of v1 —
> follower→main physical-event model, fast/slow path split, JSON→binary configuration,
> fire-and-forget input packets — was confirmed sound and is preserved. What changed: the plan
> now reuses Zephyr subsystems instead of reinventing them, commits to concrete dual hardware
> targets, fixes internal contradictions (packet sizes vs latency budgets, config ownership vs
> any-node-can-be-main), and adds previously missing subsystems (host→device data path, RF
> coexistence, power architecture, behavior engine specification, testing strategy).
> Major changed or new sections carry a short *"v2 change:"* note explaining the rationale.

## 0. Project Identity

### Firmware Name

**Remappr Firmware**

### Configuration Application Name

**Remappr**

### Product Type

Remappr Firmware is a **Zephyr-based input distribution platform** for:

- modular keyboard nodes
- standalone mice
- shared 2.4 GHz dongles
- USB HID devices
- Bluetooth HID devices
- runtime remapping and configuration through the Remappr app

This is not only keyboard firmware. It is a general input platform designed around low latency, modularity, runtime configuration, and multiple device classes.

---

## 1. Core Philosophy

### Main Goal

Build a clean, independent firmware platform that supports the major user-facing features people expect from external-firmware and external-firmware, but without copying or depending on their implementation.

### external-firmware/external-firmware Position

Remappr Firmware may be inspired by the **feature sets** of external-firmware and external-firmware.

It should not copy:

- external-firmware source code
- external-firmware source code
- external-firmware architecture
- external-firmware architecture
- external-firmware internal APIs
- external-firmware internal APIs
- external-firmware data structures
- external-firmware data structures
- external-firmware/external-firmware protocol implementations

The goal is:

> Feature parity with external-firmware and external-firmware, implemented independently for Remappr Firmware.

**Clean-room rule (binding):** external-firmware is GPL-licensed. Feature behavior is specified from public
documentation only — external-firmware source is never read. external-firmware is MIT and may be read as a reference, but
code is never copied. See §39 License & Provenance.

### Feature Parity Tiers

*v2 change: the flat feature wishlist is replaced by explicit P0/P1/skip tiers so scope is
falsifiable. Sliders, touch, joystick, and gestures are cut from active scope (their packet-type
IDs stay reserved so adding them later is wire-compatible).*

**P0 — must exist before the firmware is a daily driver:**

| Feature | Notes |
|---|---|
| layers | momentary, toggle, to-layer |
| layouts | physical→logical position mapping |
| combos | per-combo options: `timeout_ms`, `layers[]`, `slow_release`, `require_prior_idle_ms`; longest-match wins on overlapping combos |
| macros | press/release/tap/wait steps |
| tap-hold | all flavors, see §28 Behavior Engine Specification |
| mod-tap / layer-tap | tap-hold presets |
| one-shot keys | a.k.a. sticky keys |
| sticky layer | distinct from sticky key: layer stays active for next key |
| caps word | auto-disable on non-word keys |
| key repeat | repeats last pressed key |
| key toggle | press once = held until pressed again |
| mod-morph | key resolves differently under a modifier |
| tri-layer | layer 1 + layer 2 active → layer 3 |
| mouse keys | pointer movement from keyboard |
| encoders | rotary input mapped per layer |
| profiles | switchable config profiles |
| runtime remapping | via Remappr app, no reflash |
| split/modular cluster | the node system itself |
| USB / BLE / 2.4 GHz output | per transport priority §9 |

**P1 — after first daily driver:**

| Feature | Notes |
|---|---|
| tap dance | multi-tap resolution |
| leader key | sequence-triggered actions |
| autoshift | implemented as a tap-hold preset |
| dynamic macro record | record at the keyboard, store in config |
| RGB | effects engine, synced cluster-wide (§7) |
| OLED/display | CFB widgets only — no LVGL |
| haptics | event-triggered |

**Explicitly skipped (rationale recorded, not planned):**

| Feature | Why skipped |
|---|---|
| swap hands | niche; complicates input-identity model |
| key lock | superseded by key toggle |
| space cadet | superseded by tap-hold flavors |
| sliders / touch / joystick / gestures | cut from active scope; packet-type IDs reserved |

Remappr-specific features (unchanged):

- modular USART node system
- every node can become main
- dynamic coordinator election
- shared keyboard/mouse dongle
- radio communication coprocessor (split-architecture tier)
- Remappr app control protocol
- JSON-to-binary configuration system
- low-latency encrypted 2.4 GHz transport
- mouse firmware sharing the same ecosystem

---

## 2. High-Level System Model

Remappr Firmware supports four major firmware targets, plus a host-simulation target used for
testing:

```text
Remappr Firmware
  ├─ keyboard_node
  ├─ mouse
  ├─ dongle
  ├─ radio_coprocessor      (split-architecture tier only)
  └─ native_sim             (informal 5th target — every app builds and runs on the host)
```

*v2 change: `native_sim` is promoted to a first-class concern. The behavior engine, node-bus
logic, election, and config codec are pure libraries that build for the host; whole-cluster
simulation runs as N `native_sim` processes (§35 Testing Strategy).*

### Hardware Tiers and the Single-Chip Collapse

Two hardware architectures are first-class, selected per product, supported by one firmware tree:

```text
A. Single-chip:  one SoC is main MCU and radio (reference: nRF54LM20A)
B. Split:        main MCU (STM32U5A5) + radio coprocessor (nRF54L15) over SPI
```

In the single-chip case the `radio_coprocessor` target is not flashed at all — the radio link
layer runs in-process on the same SoC. The selection is a Kconfig radio backend
(`CONFIG_REMAPPR_RADIO_LOCAL` vs `CONFIG_REMAPPR_RADIO_SPI`, §13), not a fork of the tree.

### Keyboard Node

A modular keyboard node can:

- scan its own keys
- scan encoders
- connect to other keyboard nodes over USART
- forward packets
- become the cluster main/coordinator
- output over USB
- output over 2.4 GHz (in-process radio or via radio MCU)
- output over Bluetooth (local controller or HCI-over-SPI)
- be configured through Remappr

### Mouse

A mouse is a standalone input device.

It supports:

- USB
- Bluetooth
- 2.4 GHz dongle
- Remappr configuration
- firmware updates
- low-latency motion pipeline

It does **not** use the keyboard node system.

A mouse can connect to the same Remappr dongle as a keyboard cluster.

### Dongle

The dongle is a USB receiver/output hub.

It can receive from:

- keyboard cluster
- standalone mouse
- future input devices

The dongle exposes a composite USB HID device to the host.

### Radio Coprocessor

The radio MCU is communication-only. It exists **only in the split architecture**.

It handles:

- BLE controller (standard HCI transport — see §13)
- 2.4 GHz transport (ESB link layer)
- pairing/session crypto for 2.4 GHz
- link state
- radio scheduling

It does not understand:

- layers
- combos
- macros
- layouts
- keymaps
- mouse settings
- RGB logic

---

## 3. Hardware Architecture

*v2 change: v1 named no concrete parts. v2 commits to reference silicon, records the rejection
rationale for the parts that were ruled out, adds a per-node power block, and lists the devkit
BOM so milestone M1 can start immediately.*

### Reference Parts

**Single-chip node / mouse / dongle — nRF54LM20A**

```text
- HS USB 480 Mbps           → 8 kHz HID tier possible
- BLE + 2.4 GHz proprietary, 4 Mbps PHY
- CRACEN crypto accelerator (PSA Crypto backend)
- ≥3 USARTs + SPI           → 3 node-bus ports + sensor/peripherals
- KMU for key storage
- mass production since Q1 2026
- upstream Zephyr board: nrf54lm20dk
```

**Split architecture — STM32U5A5ZJT6Q main + nRF54L15 radio over SPI**

```text
STM32U5A5ZJT6Q:
- Cortex-M33 @160 MHz, HS USB (480 Mbps) with embedded PHY
- plenty of USARTs/DMA for the node bus
- SAES + DHUK for key wrap at rest
- NUCLEO-U5A5ZJ-Q devkit

nRF54L15:
- BLE controller (HCI-over-SPI) or ESB 2.4 GHz personality
- CRACEN, KMU
- nRF54L15-DK devkit
```

**Dongle**

```text
8 kHz tier:  nRF54LM20A   (HS USB + 4 Mbps radio on one chip)
budget tier: nRF52840 (PCA10059 dongle) — FS USB, 1 kHz HID, 2 Mbps radio
```

### Rejected Parts (rationale recorded)

| Part | Why rejected |
|---|---|
| STM32H5 | FS-only USB — cannot reach the 8 kHz tier |
| nRF54H20 | SUIT boot + multicore complexity; poor fit for a solo project |
| RP2350 | FS-only USB, no integrated low-power radio, weak sleep story |
| ESP32 family | Wi-Fi-centric radio, latency jitter, power draw; wrong tool |

### Keyboard Node Hardware

```text
Keyboard Node
  ├─ Main MCU (nRF54LM20A single-chip, or STM32U5A5 split)
  │   ├─ Zephyr firmware
  │   ├─ matrix scanning
  │   ├─ encoders
  │   ├─ behavior engine
  │   ├─ node routing
  │   ├─ HID report generation
  │   ├─ config storage
  │   └─ Remappr control protocol
  │
  ├─ Radio (in-process on single-chip, or nRF54L15 over SPI)
  │   ├─ BLE (local controller / HCI-over-SPI)
  │   ├─ 2.4 GHz ESB link layer
  │   ├─ pairing
  │   └─ encrypted transport
  │
  ├─ USB
  │   ├─ HID output
  │   └─ Remappr vendor/config interface
  │
  ├─ Power block (per node)
  │   ├─ Li-Po cell per node
  │   ├─ charger + fuel gauge: nPM1300 PMIC (preferred — Zephyr drivers exist)
  │   │     or BQ25180 charger + MAX17048 gauge
  │   ├─ charges from bus VCC (one cable charges the cluster, §25)
  │   └─ ideal-diode / priority mux (TPS2121-class) for source selection
  │
  └─ 3× USART node ports
      ├─ connect to other keyboard nodes
      ├─ packet forwarding
      └─ topology discovery
```

### Mouse Hardware

```text
Mouse
  ├─ Main MCU (nRF54LM20A single-chip preferred)
  │   ├─ Zephyr firmware
  │   ├─ motion sensor processing (PAW3395 / PMW3360)
  │   ├─ buttons (dedicated debounce spec, §8)
  │   ├─ wheel (hi-res scrolling, §8)
  │   ├─ DPI/profile logic
  │   ├─ HID report generation
  │   ├─ config storage
  │   └─ Remappr control protocol
  │
  ├─ Radio (in-process, or coprocessor over SPI)
  │
  ├─ Power block (charger + fuel gauge as above)
  │
  └─ USB
      ├─ HID output
      └─ Remappr vendor/config interface
```

### Dongle Hardware

```text
Dongle
  ├─ nRF54LM20A (8 kHz tier) or nRF52840 (budget tier)
  │   ├─ 2.4 GHz receiver (ESB, TDMA schedule §15)
  │   ├─ pairing manager
  │   ├─ encryption
  │   ├─ device multiplexing (7 bonds max, §15)
  │   ├─ composite USB HID output
  │   └─ Remappr vendor/config interface
  │
  └─ USB
      ├─ keyboard HID interface (boot + NKRO)
      ├─ mouse HID interface (16-bit X/Y)
      ├─ consumer/system controls (report IDs)
      └─ vendor HID interface
```

### Devkit BOM (milestones M1–M7 run on these — custom PCBs come later)

```text
- nRF54LM20-DK        (single-chip node / dongle reference)
- nRF54L15-DK         (radio coprocessor)
- NUCLEO-U5A5ZJ-Q     (split-architecture main MCU)
- nRF52840 PCA10059   (budget dongle)
- hand-wired matrix on a breadboard/proto shield (boards/shields/remappr_proto_matrix)
```

### Performance Tiers

*v2 change: 8 kHz is no longer a blanket claim — it is a hardware tier.*

```text
Tier A — wired/1 kHz:  any FS-USB part; full feature set at 1 kHz HID
Tier B — HS/8 kHz:     nRF54LM20A or STM32U5A5 nodes + HS-USB dongle
```

Same firmware tree; the tier is selected by Kconfig/snippet (`snippets/hs-usb-8k`), not by a
branch.

---

## 4. Keyboard Node Topology

Each keyboard node has 3 USART ports.

*v2 change: v1 said "graph/tree" loosely. v2 commits: the **physical wiring is a graph, the
logical topology is a spanning tree** rooted at the elected main. Redundant cables are legal and
become self-healing standby links.*

```text
        [Thumb]
           |
[Left] -- [Center/Main] -- [Right]
           |
        [Macro]
```

Another example:

```text
[Node C] → [Node B] → [Main Node]
```

### Spanning Tree Formation

- The elected main is the root.
- The main emits `BEACON {epoch, root_id, depth}` on all ports; nodes re-emit with `depth+1`.
- Each node selects its lowest-depth port as the **upstream** port; other ports carrying a
  beacon for the same epoch become **BLOCKED** standby ports.
- A BLOCKED port stays electrically alive and monitored. If the upstream link dies, the node
  unblocks its best standby port — self-healing from redundant cables with no rewiring.
- A 4-bit hop-limit field caps forwarding depth (max 15 hops) and kills loops in transient
  states.

### Important Rule

Intermediate nodes do not process other nodes' keyboard behavior.

They only:

- receive packets
- inspect packet headers
- forward packets
- maintain routing/topology metadata
- forward config/control packets when needed

Only the active main/coordinator node processes global behavior.

---

## 5. Node Roles

Every keyboard node can become a main node.

A node can have one or more roles:

```text
STANDALONE_MAIN
CLUSTER_MAIN
FOLLOWER
ROUTER
USB_OUTPUT
RADIO_OUTPUT
IDLE
```

### STANDALONE_MAIN

The node is not connected to a cluster and sends its own HID reports.

### CLUSTER_MAIN

The node coordinates the connected keyboard cluster.

### FOLLOWER

The node scans its own inputs and sends raw physical input events to the main node.

### ROUTER

The node forwards packets from child/neighbor nodes toward the main node.

### USB_OUTPUT

The node is connected to USB and outputs HID to the host.

### RADIO_OUTPUT

The node outputs via the radio link (in-process or via radio MCU) to BLE or 2.4 GHz.

### IDLE

The node has no host and no useful active role. A node also enters IDLE when it is
version-incompatible with the cluster (§36) — it reports the fact, and never participates
silently.

---

## 6. Main/Coordinator Election

*v2 change: v1 gave a priority list but no protocol — no terms, no timing, no failover
mechanics, no answer to "two nodes both have USB". v2 specifies the full protocol.*

Only one active main exists per connected keyboard cluster.

### Election Score

Candidates are compared **lexicographically** on:

```text
1. transport_class      (USB=3, 2.4 GHz dongle=2, BLE=1, none=0)
2. config_priority      (user-set main_priority from config)
3. config_crc_valid     (node holding a valid replicated config beats one that doesn't)
4. inverted hardware UID (lowest UID wins as final tiebreaker)
```

The USB-connected node is always the lowest-latency preferred main:

```text
USB node = super-low-latency coordinator
2.4 GHz node = low-latency wireless coordinator
BLE node = compatibility/convenience coordinator
```

### Protocol

```text
- Elections are numbered by a u16 epoch (term). Higher epoch always wins; stale-epoch
  messages are discarded.
- A candidate broadcasts ELECTION_OFFER {epoch, score} on the spanning tree and starts
  T_elect = 100 ms.
- Any node with a better score answers with its own ELECTION_OFFER (same epoch).
- When T_elect expires with no better offer, the candidate becomes main, increments epoch,
  and floods BEACON {epoch, root, depth} (§4).
```

### Hysteresis (prevents election flapping)

```text
- A node may declare candidacy on a transport event only after USB enumeration completes
  AND the link has been stable for 500 ms.
- Demotion of a working main is delayed ~1 s after a better candidate appears.
- Main migration is rate-limited (at most one voluntary handover per a few seconds).
```

### Heartbeat and Failover

```text
- The main emits HEARTBEAT every 100 ms on the tree (carrying config version+hash, §19).
- 3 consecutive missed heartbeats → followers declare main lost → new election (epoch+1).
- Hard failover: the new main reseeds behavior state from the last STATE_SNAPSHOT it
  received (§12) and synthesizes releases for anything unaccounted for.
```

### Graceful Handover

```text
- A voluntarily demoting main sends MAIN_HANDOVER carrying serialized behavior state
  (active layers, pending tap-hold/combo decisions, pressed-key set).
- MANDATORY: the demoting main sends an all-keys-released HID report to its host before
  going silent. A handover must never leave a host with stuck keys.
```

### Dual-USB Rule

If two nodes are USB-connected, election picks one (score tiebreakers). The loser:

```text
- stays enumerated (does NOT detach from USB)
- is HID-silent (sends no input reports)
- remains a Remappr control/config access point on its vendor interface
- remains a charge input for the power bus (§25)
```

### Example Logic

```c
if (usb_connected()) {
    become(CLUSTER_MAIN | USB_OUTPUT);
} else if (dongle_2g4_connected()) {
    become(CLUSTER_MAIN | RADIO_OUTPUT);
} else if (ble_connected()) {
    become(CLUSTER_MAIN | RADIO_OUTPUT);
} else if (better_main_exists()) {
    become(FOLLOWER | ROUTER);
} else {
    become(STANDALONE_MAIN);
}
```

(Illustrative only — the real implementation is the scored election above.)

---
## 7. Data Flow

### Keyboard Cluster Mode (upstream — unchanged from v1)

```text
Follower node
  → scans local inputs
  → debounces local inputs
  → timestamps physical input event
  → sends event over USART

Intermediate node
  → receives packet
  → forwards packet

Main node
  → receives all physical events
  → applies layers/combos/macros/tap-hold
  → builds HID report
  → outputs over USB/2.4 GHz/BLE
```

### Important Design Rule

> **SUPERSEDED for forwarding mode by `docs/universal-node-system-plan.md`
> §5.2 (2026-07-14).** This "physical events only" rule is now the *default
> target* (mode A), but forwarding is **config-selectable**: the shipping,
> HW-proven path forwards resolved HID (mode B) and remains the default
> until mode A is failover-proven. See the redesign plan §5.2 for the
> mode A/B model, loss repair, and the `TBL_CLUSTER` geometry table mode A
> requires. The rule below still describes the *intended* end state.

Follower nodes send **physical input events**, not final actions.

Good:

```text
node:left_thumb
input:K03
state:pressed
timestamp:123456
```

Bad:

```text
send Ctrl+C
send Layer 2 Space
send final HID report
```

The main node owns behavior resolution.

### Downstream Direction

*v2 change: v1 had no host→follower path at all — yet LED lock state, layer indicators, RGB
sync, and power coordination all need one. Downstream frames are CONTROL-class packets (§12)
flooded on the spanning tree; every node applies what is addressed to it and forwards the rest.*

```text
HID_LED_STATE     host LED output report (caps/num/scroll lock) → all nodes with indicators
LAYER_STATE       active layer bitmap → nodes with per-layer RGB/display
PROFILE_STATE     active profile id
RGB_SYNC          effect id + parameters + epoch clock — NOT per-LED frames; every node
                  renders the effect locally in sync (per-LED streaming would saturate
                  the bus)
BATTERY_STATE     per-node battery → gossiped upstream to main → app topology view (§25)
CHARGER_STATE     charge source/status announcements (§25)
POWER_BUDGET      budget request/grant arbitration (§25)
HAPTIC_TRIGGER    fire a haptic pattern on a target node
DISPLAY_DATA      widget state for OLED nodes (CFB widgets, not framebuffers)
```

---

## 8. Mouse Data Flow

The mouse does not use the node bus.

```text
motion sensor
  → sensor driver (PAW3395 / PMW3360)
  → motion pipeline
  → DPI/profile processing
  → button/wheel processing
  → HID mouse report
  → USB / BLE / 2.4 GHz
```

Over 2.4 GHz:

```text
mouse
  → encrypted 2.4 GHz packet
  → Remappr dongle
  → USB mouse HID report
```

The same dongle can receive from:

```text
keyboard cluster
mouse
```

### Motion Sync

*v2 change: new — without it, sensor reads and USB polls beat against each other and produce
1-poll jitter.*

The sensor burst-read is **scheduled off the USB SOF** (or the radio TDMA slot when wireless)
with a configurable lead time, so motion data is at most one frame old and consistently aged:

```text
SOF (or TX slot) − lead_us → start sensor burst read → data ready just before report build
```

`lead_us` is a config value (per latency profile); default tuned per sensor's burst-read time.

### Hi-Res Scrolling

- HID **Resolution Multiplier** feature (120 units per detent), with a host-compatibility
  toggle (some hosts mishandle it — fall back to 1/detent).
- **AC Pan** (horizontal wheel) supported in the report descriptor.
- Scroll modes: standard detent, hi-res smooth, free-spin (config-selected).

### Mouse Button Debounce

*v2 change: mouse buttons get their own debounce spec — keyboard debounce defaults are wrong
for gaming mice.*

```text
- eager make: report press on first edge (0 added latency)
- lockout: ignore further edges for lockout_ms (default 4–8 ms, per-button configurable)
- slam-click suppression: optional window that suppresses a phantom press on an adjacent
  button caused by mechanical shock
- release uses defer/verify (release reported only after the contact is stable)
```

---

## 9. Transport Priority

Recommended output priority:

```text
1. USB
2. 2.4 GHz dongle
3. Bluetooth
```

### USB

Use for:

- lowest latency
- development
- firmware updates
- Remappr configuration
- gaming/performance mode

### 2.4 GHz Dongle

Use for:

- low-latency wireless
- keyboard + mouse shared receiver
- gaming wireless mode

### Bluetooth

Use for:

- compatibility
- convenience
- mobile/tablet support
- lower power mode

BLE is not the extreme latency path. With the standard minimum connection interval of 7.5 ms,
BLE HID is documented honestly as **≤133 Hz** report rate (§10).

---

## 10. Latency Profiles & Budgets

*v2 change: v1's numbers were internally inconsistent (6–10 Mbps UART claims, 8 kHz everywhere,
no per-stage budget). v2 fixes the bus rates (1 Mbps default, 4 Mbps fast uplink), marks 8 kHz
rows as HS-USB tier only, and adds a falsifiable end-to-end budget table, a first-event-after-idle
budget, and an IRQ priority map.*

### Profiles

#### Extreme Gaming (Tier B hardware only)

```text
scan_rate_hz: 8000
hid_rate_hz: 8000          ← requires HS USB (nRF54LM20A / STM32U5A5 + HS dongle)
USART: 4 Mbps uplink
debounce: eager-press (0 ms added)
output: USB or 2.4 GHz only
logging: LOG_LEVEL_OFF on fast-path modules
```

#### Gaming

```text
scan_rate_hz: 4000
hid_rate_hz: 1000
USART: 1–4 Mbps
debounce: eager-press
output: USB or 2.4 GHz
```

#### Balanced

```text
scan_rate_hz: 1000
hid_rate_hz: 500–1000
USART: 1 Mbps
debounce_ms: 2–5
output: USB / 2.4 GHz / BLE
```

#### Battery/BLE

```text
scan_rate_hz: 125–1000
hid_rate_hz: ≤133 (7.5 ms connection-interval floor)
USART: 1 Mbps
debounce_ms: 3–5
output: BLE
```

### Timebase Rule

**A crystal is required on every node.** HSI/RC oscillators drift far too much for the time-sync
budget (§23) and for reliable high-baud UART. This is a hardware design rule, not a firmware
option.

### End-to-End Latency Budget (switch contact → host HID read)

Per-stage worst-case estimates; sums are falsifiable on paper and verified on hardware (see
External Validation Rig below). Wire times assume the v2 packet format (§12): 6 B event + COBS + CRC ≈ 9 B on wire ≈ 90
bit-times × 10 bits/byte.

```text
Stage                      Extreme(8k wired)  Gaming(1k wired)  2.4GHz(8k tier)   BLE
─────────────────────────  ─────────────────  ────────────────  ───────────────  ─────────
debounce (eager press)              0 µs              0 µs              0 µs       0–3 ms
scan interval (worst)             125 µs            250 µs            125 µs        1 ms
engine processing                 ≤50 µs            ≤50 µs            ≤50 µs      ≤50 µs
bus, per hop @4 Mbps             ≈23 µs                 —             ≈23 µs           —
bus, per hop @1 Mbps                  —             ≈90 µs                 —       ≈90 µs
radio slot wait (worst)                —                 —     ≈1.2 ms kb /          —
                                                                ≈0.3 ms mouse
USB poll wait (worst)            125 µs              1 ms             125 µs           —
BLE conn interval                     —                 —                  —      7.5 ms
─────────────────────────  ─────────────────  ────────────────  ───────────────  ─────────
worst case, 2 hops               ≈350 µs           ≈1.5 ms           ≈1.7 ms     ≈8–12 ms
typical                          ≈150 µs           ≈0.7 ms           ≈0.8 ms      ≈5 ms
```

If a measured number exceeds its row, the implementation is wrong — that is the point of the
table.

### First Event After Idle

*v2 change: steady-state numbers hide the worst keypress — the first one after the device slept.*

Budget per profile for the first event after an idle period:

```text
radio session resume:      2–5 ms   (2-packet resume from LTK, §17 — never a full re-pair)
sensor wake (mouse):       sensor-specific (PAW3395 burst-wake documented per driver)
clock spin-up (HS USB):    PHY/PLL restart if suspended
target: first event ≤ 10 ms after idle in wireless profiles, ≤ 2 ms wired
```

The wake path is part of the latency spec, not an afterthought.

### IRQ Priority Map

*v2 change: unspecified IRQ priorities = silent 100+ µs jitter. The map is normative.*

```text
prio 0 (ZERO_LATENCY_IRQS, 8 kHz tier): radio events, UART DMA complete
prio 1: scan timer (the 125 µs tick at 8 kHz — uses counter API, not k_timer)
prio 2: USB
prio 3+: everything else (I2C, sensors' housekeeping, GPIO misc)
```

`CONFIG_ZERO_LATENCY_IRQS` is enabled in the extreme profile; the radio/UART ISRs touched by it
must not call kernel APIs.

### External Validation Rig

Latency is **measured, not trusted**: a Raspberry Pi Pico actuates a key via GPIO (or solenoid
key-forcer), the host records `evdev` timestamps, and the rig computes contact→host
distributions. The rig lives in `tools/` and runs against every latency-affecting change.

---

## 11. USART Node Bus

### Connector v2

*v2 change: RESET and BOOT pins are **deleted**. Exposed reset/boot lines on a pogo connector
are an ESD liability and allow accidental resets from contact bounce. Bootloader entry is
in-band: MCUboot serial recovery + retention-register boot mode (§22). The freed pins double
VCC/GND for charge current.*

8-pin pogo connector:

```text
1. VCC          (5 V bus — doubled for charge current)
2. VCC
3. GND          (first-mate pin — longer pin mates before signals)
4. GND
5. USART_TX
6. USART_RX
7. DETECT       (presence + wake; debounced 20–50 ms in firmware)
8. SYNC         (optional hardware time-sync pulse, timer-capture, §23)
```

Electrical rules:

```text
- first-mate GND pin (mechanical: longer pogo)
- TVS diode on every signal pin
- 22–33 Ω series resistors on TX/RX/SYNC
- DETECT debounce 20–50 ms before the join pipeline starts (§12)
```

### TX/RX Auto-Crossover

Any port can connect to any port, so TX/RX may arrive swapped. Firmware auto-crossover
(auto-MDIX style):

```text
- STM32: USART SWAP bit
- nRF: PSEL pin re-route
- procedure: listen for HELLO on default polarity; if silence, swap and probe again
```

No crossover cables, no "in" vs "out" ports.

### Packet Forwarding

Use packet forwarding, not electrical bypass.

```text
Child node → parent node → main node
```

Intermediate node work:

```text
receive packet
validate framing
check CRC
inspect dst/route header
forward to next port
```

No behavior logic is performed on forwarded input events.

Optional **cut-through forwarding**: a router may begin re-transmitting a frame after the header
is validated, before the full frame has arrived — saves most of the store-and-forward latency on
multi-hop paths. Implementation-optional; store-and-forward is the correct first version.

### Per-Link TX Queue Policy

```text
- bounded queue per port (Kconfig-sized)
- input-event class: drop-OLDEST on overflow + increment a sticky drop counter
  (newer key state supersedes older)
- control class: never dropped — back-pressure instead
- a full queue must never block the scan/engine thread
```

### Latency (recomputed for real packet sizes)

INPUT_EVENT on wire ≈ 9 B ≈ 90 bit-times (§12):

```text
1 Mbps  ≈ 90 µs per hop
4 Mbps  ≈ 23 µs per hop
```

Target:

```text
per hop: <100 µs @ 1 Mbps, <30 µs @ 4 Mbps
full cluster forwarding (3 hops): <300 µs
main behavior processing: <100 µs
```

Bus rates: **1 Mbps default everywhere; 4 Mbps on the uplink path in performance profiles.**
The v1 6–10 Mbps figures are gone — they exceed comfortable UART/cable margins and nothing in
the budget table needs them.

---

## 12. Node Bus Packet Protocol

*v2 change: v1 had a single 32-byte packet struct cast onto the wire. v2 splits traffic into a
compact INPUT_EVENT class and a verbose CONTROL class, specifies byte-exact wire layouts with
explicit serialization (structs are never cast to the wire), and adds the join pipeline.*

Two packet classes:

### INPUT_EVENT (fast path)

6 bytes pre-framing:

```text
offset  size  field
0       1     type(4b) | press/release(1b) | seq(3b)     seq = per-source 3-bit counter
1       1     src short-ID                                assigned at join (§ below)
2       2     input_id, little-endian                     (logical_id << 8) | local_index
4       2     timestamp, little-endian, 16 µs ticks       wraps; main unwraps vs sync clock
```

Framing: **COBS** (`zephyr/data/cobs.h`) + **CRC-8/CCITT** appended pre-COBS. On-wire size ≈ 9 B
including delimiter.

Rules (unchanged from v1):

```text
- no ACK for input events — fire-and-forward
- sequence numbers detect loss
- CRC required
- no JSON, no string names, no dynamic allocation
```

### CONTROL (slow path)

```text
offset  size  field
0       2     len (payload length, ≤128)
2       1     type
3       1     flags
4       2     src node id (u16)
6       2     dst node id (u16, broadcast = 0xFFFF)
8       1     seq
9       1     hop_limit (4 bits used)
10      4     timestamp (u32, µs domain)
14      n     payload (≤128 B)
14+n    2     CRC-16/CCITT
```

CONTROL frames are ACKed and retried. COBS-framed like input events.

### Serialization Rule

Wire formats are **byte-layout specs**, little-endian, written/read with explicit
`sys_put_le16`/`sys_get_le16` etc. Structs are never memcpy'd or cast to the wire — that is how
ABI drift and padding bugs happen. CI enforces the layouts with golden packet fixtures and
`sizeof`/`offsetof` static asserts (§35).

### Packet Types

```text
HELLO                  NODE_INFO              PORT_INFO
HEARTBEAT              INPUT_KEY              INPUT_ENCODER
INPUT_POINTER          ROUTE_UPDATE           TIME_SYNC
CONFIG_SYNC            RGB_SYNC               BOOTLOADER_COMMAND
ROLE_ANNOUNCE          ERROR                  ACK
STATE_SNAPSHOT         ELECTION_OFFER         MAIN_HANDOVER
HID_LED_STATE          LAYER_STATE            PROFILE_STATE
BATTERY_STATE          POWER_BUDGET_REQUEST   POWER_BUDGET_GRANT
CHARGER_STATE          HAPTIC_TRIGGER         DISPLAY_DATA
ROSTER_SYNC
(reserved: INPUT_SLIDER, INPUT_TOUCH, INPUT_JOYSTICK — IDs reserved, not implemented)
```

### ROSTER_SYNC (§5 cluster roster)

The elected main maintains the member table (short-id + §5 election-role byte
+ personality) and floods a full snapshot — `u8 ver | u8 epoch | u16 main_id |
u8 count | u8 rsvd | count×{u16 node_id, u8 role, u8 personality}` — whenever
it changes (member minted, election won). Every node caches the latest snapshot
(newest epoch wins), so the full topology, including which peer is MASTER, is
node-local knowledge on every member — one topology model, two transports: the
same election-role byte rides the 2.4 GHz link to the dongle as a
`REMAPPR_RADIO_REPORT_ROLE` uplink (`remappr_hub_node_set_role`), keeping the
§5.9 host roster live across handovers without a re-pair.

### HELLO

HELLO carries:

```text
- protocol version min/max (negotiation, §36)
- capability bits (has display, has RGB, has battery, port count, …)
- max supported baud rate
- hardware UID
```

### Join Pipeline (state machine)

```text
DETECT asserted
  → debounce 20–50 ms
  → open port at fixed control baud (1 Mbps)
  → HELLO exchange (version negotiation, auto-crossover probe)
  → short-ID assignment by main
  → time-sync init (§23)
  → config hash check (heartbeat carries version+hash)
  → CONFIG_SYNC pull if mismatch (§19)
  → READY
  → optional baud upshift to 4 Mbps (both ends agreed via HELLO max-baud)
```

Rules:

```text
- input events from a pre-READY port are dropped
- on READY the joining node sends STATE_SNAPSHOT (its full current key-state bitmap) so
  the main never misses keys held during join
- on unplug (DETECT deasserted / heartbeat lost) the main synthesizes release events for
  every pressed key belonging to the departed subtree — no stuck keys
- target: cable-in → events flowing in <150 ms
```

---
## 13. Radio Architecture (Dual-Hardware Abstraction)

*v2 change: §13–14 are rewritten around the two confirmed hardware architectures. The v1 design
forced every radio byte through a custom SPI command set — including BLE HID, which Zephyr
already solves. v2 deletes the custom BLE plumbing entirely and shrinks the custom surface to
one small 2.4 GHz link API.*

### BLE: Zero Custom Protocol

The Zephyr **Bluetooth host always runs on the main MCU** in both architectures:

```text
Single-chip (nRF54LM20A):  BT host + local controller on the same SoC. Nothing custom.
Split (STM32U5A5+nRF54L15): the STM32 is the system's main/controlling MCU — it runs the
                            application, the behavior engine, and the Zephyr BT host
                            (upper Bluetooth stack). The nRF54L15 is purely the radio and
                            runs the BT controller (link layer), reached via standard
                            HCI-over-SPI (`zephyr,bt-hci-spi`). The controller image is the
                            stock `samples/bluetooth/hci_spi` personality.
```

Terminology note: "host" and "controller" above are Bluetooth-spec **layer** names, not board
roles. The BT *controller* layer must live on the radio-capable chip, so it is always on the
nRF; the system's controlling MCU is always the STM32 (e.g. a custom STM32U5 board). Either
physical board may host the design — the role split is fixed by which chip has the radio.

Consequences:

- HOGP (HID-over-GATT), pairing, bonding, multi-host profiles — all standard Zephyr BT host
  code, identical on both architectures.
- The v1 SPI commands `SEND_HID_KEYBOARD/MOUSE/CONSUMER/SYSTEM`, `PAIR_START`, `PAIR_STOP`,
  `SET_MODE_BLE` **are deleted** for BLE. They reinvented HCI.

### 2.4 GHz Proprietary: the `radio_link` API

One small API with two Kconfig-selected backends:

```text
CONFIG_REMAPPR_RADIO_LOCAL   in-process NCS ESB on the same SoC (single-chip tier)
CONFIG_REMAPPR_RADIO_SPI     framed SPI transport to the radio coprocessor (split tier)
```

```c
/* subsys/remappr/radio_link/ — sketch of the API surface */
int  radio_link_init(const struct radio_link_cb *cb);
int  radio_link_send_input(const uint8_t *frame, size_t len);   /* fire-and-forget class */
int  radio_link_send_ctrl(const uint8_t *frame, size_t len);    /* acked class */
int  radio_link_pair_start(void);
/* plus: pair_stop, session_resume, get_status, … */
```

Everything above this API (behavior engine, HID builders, control protocol) is identical on
both hardware tiers.

### Zephyr Version Pin

West manifest pins **NCS 3.x (Zephyr v4.4 base)** — ESB and MPSL live in NCS, not vanilla
Zephyr, so radio targets need the NCS tree. Non-radio code stays vanilla-Zephyr-clean.

### The `radio_coprocessor` App

Stays in the tree; flashed only on split-tier hardware (nRF54L15). It is mode-switched between
two personalities — **never simultaneous** (no MPSL timeslotting between BLE and ESB is
promised):

```text
BLE mode:    stock HCI controller over SPI (zephyr,bt-hci-spi)
2.4G mode:   ESB link layer + the SPI link service (§14)
```

### Main MCU Responsibilities (unchanged)

```text
- scan keys/sensors
- run behavior engine
- build HID reports
- manage node roles
- store config
- run Remappr control protocol
```

### Radio MCU Must Not Handle (unchanged)

```text
- layers, macros, combos, tap-hold, layouts
- RGB behavior, keymap logic, mouse settings
```

---

## 14. SPI Link Protocol v2 (Main MCU ↔ Radio MCU, split tier only)

*v2 change: v1's SPI command list had no framing, no flow control, no recovery story, and no
versioning. v2 specifies all of it. This protocol now carries only 2.4 GHz link traffic and
control — BLE goes over standard HCI-over-SPI instead (§13).*

### Framing

```text
{ len u16 | type u8 | seq u8 | flags u8 | payload … | CRC-16 }
```

- A dedicated **DATA_READY IRQ line** from radio→main signals pending frames (no SPI polling).
- Explicit little-endian serialization, same rule as the node bus (§12).

### Flow Control

Credit-based:

```text
- radio MCU advertises RX credits per class
- input class: when out of credits, drop-OLDEST + counter (input is superseded by newer state)
- control class: NEVER dropped — sender waits for credit
```

### Reset & Session Recovery

```text
- RESET_NOTIFY: radio MCU announces any reboot (watchdog, brownout, update)
- main MCU re-establishes the radio session by session-resume from the stored LTK —
  NEVER a re-pair. A radio-MCU reset must be invisible to the user beyond a few ms gap.
```

### Version Handshake

First exchange after reset: protocol min/max version + capability bits. Mismatch → main raises
a diagnostic and holds the link down (no silent misbehavior; §36).

### Command Set

Main → radio:

```text
SET_MODE_2G4 / SET_MODE_HCI       (personality switch; never both)
LINK_SEND_INPUT / LINK_SEND_CTRL  (radio_link API passthrough)
PAIR_START / PAIR_STOP / SESSION_RESUME
SLEEP / WAKE
GET_LINK_STATUS
FW_BEGIN / FW_CHUNK / FW_GET_OFFSET / FW_VERIFY / FW_ABORT   (radio MCU update bridging, §22)
```

Radio → main:

```text
LINK_CONNECTED / LINK_LOST
DONGLE_CONNECTED
RX_FRAME                          (received 2.4 GHz frame)
RSSI_UPDATE / CHANNEL_STATS       (feeds RF coexistence, §16)
PAIRING_COMPLETE
RESET_NOTIFY
ERROR
FW_STATUS
```

---

## 15. 2.4 GHz Dongle Protocol, Airtime & TDMA

*v2 change: v1 had a packet struct and nothing about who talks when — which is the entire
problem in a shared keyboard+mouse receiver. v2 adds the TDMA schedule, the airtime math, the
pipe map, failsafes, and trims the radio packet.*

The dongle supports multiple paired device types:

```text
DEVICE_TYPE_KEYBOARD
DEVICE_TYPE_MOUSE
DEVICE_TYPE_CONFIG_TOOL
DEVICE_TYPE_JOYSTICK     (gamepad / flight stick, input-layout plan §7)
```

### ESB Pipe Map

```text
pipe 0:    pairing/discovery (contention)
pipes 1–7: bonded devices — 7 simultaneous bonds max, documented limit
```

### TDMA Airtime Schedule

The dongle owns the clock:

```text
- dongle transmits a sync beacon every ~4 ms carrying:
    channel map (hop table, §16) + per-device ACK bitmap + epoch clock
- mouse owns fixed 125 µs slots (8 kHz tier)
- keyboard owns a 1 ms sub-slot
- one contention slot per beacon period for pairing + control traffic
```

Worst-case slot-wait latency (HS tier):

```text
mouse:    ≈0.3 ms
keyboard: ≈1.2 ms
```

These numbers feed the §10 budget table.

### Airtime Budget (per-PHY honesty)

Frame on air ≈ preamble + 5 B address + payload + MIC(4 B) + HW CRC. For a ~16 B input payload
≈ 28 B ≈ 224 bits:

```text
4 Mbps PHY (nRF54L family): ≈56 µs/frame  → 8 kHz mouse slots fit with ACK + margin
2 Mbps PHY (nRF52840):      ≈112 µs/frame → 125 µs slot has no margin
```

**Rule: 2 Mbps-class radios are capped at 4 kHz.** The 8 kHz wireless tier requires the 4 Mbps
PHY end-to-end (device and dongle). Stated honestly in user-facing docs.

### Radio Packet (trimmed)

```text
{ device_id/pipe (implicit) | report_type u8 | seq u8 | payload (variable) | MIC 4 B }
```

- **variable length** — no fixed 32 B payload padding
- **no software CRC field** — radio hardware CRC + the 4-byte MIC already cover integrity
- **no per-packet version byte** — version is negotiated at pairing, not re-sent 8000×/s

### Reliability Model

```text
keyboard frames: carry the FULL key-state bitmap — any received packet fully resyncs state;
                 k=3 transmit repeats for each change + 25 Hz keepalive when idle.
                 States are sent in order: one that changes again before it is
                 delivered waits in a small queue (8) instead of being overwritten,
                 and the next follows as soon as a HW ACK confirms delivery (or
                 after k sends). An instant tap's press is never replaced by its
                 release. Off the link only the newest state is kept.
mouse frames:    deltas; kept until HW-ACKed, and an unACKed frame is re-sent unchanged
                 (same counter) as the next input frame, so motion arrives exactly once
                 (the dongle drops a repeat as a duplicate)
control frames:  ACKed in the contention slot
```

The beacon's ACK bitmap is session-level: a pipe's bit is set for 8 beacons
after the dongle's session accepts a frame from it. A node whose HW-ACKed frames
leave the bit clear, beacon after beacon, knows the dongle has no session for it
and resumes (see Session Resume).

### Dongle HID Failsafe

If a device goes silent for **~100 ms**, the dongle sends an all-keys-up report for it to the
host, releases its mouse buttons and puts a gamepad it held back to neutral. A dead radio link
must never leave a stuck key, button or deflected stick on screen.

### Dongle Output

```text
USB Composite HID (one interface per report, no report IDs)
  ├─ keyboard HID (boot 6KRO interface + NKRO interface)
  ├─ mouse HID (16-bit X/Y)
  ├─ consumer control, system control
  ├─ vendor/config HID (Remappr control bridge)
  └─ gamepad HID (17-byte joystick report, input-layout plan §7)
```

---

## 16. RF Coexistence & Channel Management

*v2 change: entirely new — v1 ignored the 2.4 GHz band being a war zone (Wi-Fi, BLE, neighbors'
mice).*

```text
- the dongle keeps per-channel PER (packet error rate) and RSSI statistics continuously
- hop table: 8–16 channels, distributed to devices inside the sync beacon — devices never
  need to negotiate channels; they follow the beacon's map
- at link-up: blacklist scan (energy detect across the band) seeds the initial map
- per-channel failure is judged per window, but the map changes only when the user asks
  (DONGLE CHANGE_CHANNELS): every node remembers the map it last heard so it re-links in
  one hop cycle after a reboot; a change rolls out one slot at a time so nodes follow it
  (changed 2026-10-23; it used to swap a failing channel on its own)
- algorithm reference: Nordic Gazell's channel model — the algorithm is ported/reimplemented
  for the ESB link layer, not linked in
```

Channel statistics are visible to the Remappr app via the control protocol (diagnostics, §27).

---

## 17. Threat Model, Security & Key Lifecycle

*v2 change: §16 of v1 said "use session crypto, be fast". v2 specifies the full threat model,
algorithms, nonce discipline, key storage, pairing UX, and production hardening.*

### Trust Model (stated explicitly)

```text
- the dongle is TRUSTED once paired (it sees plaintext HID by design — it must, to build
  USB reports)
- local host processes can reach the vendor HID interface; an OPTIONAL config-lock chord
  (physical key combo) gates config writes for the paranoid
- the wired node bus is PLAINTEXT BY DESIGN: anyone with physical access to pogo pads
  could equally solder a hardware keylogger — encrypting the bus buys nothing against
  that attacker and costs latency on every hop
- radio traffic (2.4 GHz) is always encrypted + authenticated
- BLE security = standard LE Secure Connections (Zephyr host)
```

### Pairing (2.4 GHz)

```text
- X25519 ECDH + HKDF-SHA256 → long-term key (LTK), via PSA Crypto API
  (CRACEN-accelerated on nRF54L; software fallback elsewhere)
- pairing UX: button-press TOFU with a 30 s window + RSSI proximity gate
- USB out-of-band path via the Remappr app = MITM-proof option (app relays the exchange
  over both devices' USB vendor interfaces)
- display-assisted numeric comparison where an OLED node exists: 4–6 digit code shown on
  the keyboard, confirmed in the app — true MITM resistance for ~free
```

### Session Keys & Nonce Discipline

```text
- per-session keys derived from the LTK + fresh random salts at every session start —
  traffic NEVER runs under the LTK itself
- reboot/wake = new session = nonce reuse is structurally impossible
- AES-128-CCM; nonce = 39–40-bit session counter + direction bit
- rekey at 2^24 packets (long before counter exhaustion)
- MIC: 4-byte tag on input frames (latency path), 16-byte tags on pairing/control
- crypto runs memory-to-memory via EasyDMA (not in-line in the radio pipeline) — keeps up
  at 4 Mbps
- domain separation between control and input traffic (distinct HKDF info strings or AAD)
```

### Replay Protection

Strictly-increasing counter per session, single-hop link → receiver accepts only
counter > last-seen. No window needed.

### Abuse Rate Limit

≥10 MIC failures within 10 s → drop the link, require session re-establishment. (Counters
surface in diagnostics.)

Also 6 MIC failures in a row on one class (input or control), with no frame of that
class opening in between, however slowly they arrive (`REMAPPR_SESSION_MIC_RUN_MAX`).
The receiver rebuilds the 40-bit counter from the 8-bit seq, so a sender that got 255 or
more frames ahead (frames it sealed that never arrived, such as relay requests the dongle
dropped from a full queue) fails every frame from then on. A slow sender, such as a relay
request every few seconds, never fills the 10 s window, and without this rule the relay
stays dead until a reset. A retransmitted copy of a failed frame counts once. The limit
is 6 because the dongle's downlink queue holds 4: frames still queued under a session
that a resume just replaced cannot trip it on their own.

### Key Storage at Rest

```text
- bonds/LTKs in Zephyr settings on ZMS
- nRF54L: keys wrapped into KMU slots
- STM32U5: LTK wrapped with SAES using the DHUK (device-unique hardware key)
```

### Session Resume

2-packet resume from LTK on wake/reset: **2–5 ms**. Re-pairing is never required by a reboot —
this is also the first-event-after-idle budget item (§10) and the radio-MCU reset recovery
(§14).

A device re-sends its SESSION_REQ until the RSP lands; the dongle answers a
re-sent REQ with the same RSP and keeps the keys (a new resume draws a new device
salt and replaces the session). If the dongle drops a session anyway (the MIC
abuse limit), its radio still HW-ACKs the device's frames, so beacon supervision
holds; the device resumes when the beacon ACK bit for its pipe stays clear after
its uplinks (six beacons in a row).

### Production Hardening: Debug Port Lockdown

```text
- release builds set nRF54L APPROTECT / STM32 RDP ≥ level 1 (Kconfig-gated:
  CONFIG_REMAPPR_RELEASE_LOCKDOWN)
- dev builds leave debug open
- RDP level 2 / eternal APPROTECT documented as irreversible — explicitly NOT default;
  trade-off recorded (bricks rework/refurb)
```

### Macro Secrets

```text
- per-macro `private` flag: write-only via the control protocol — the app may overwrite a
  private macro but can never read it back
- documented warning: "don't store passwords in plain macros" — private macros resist
  casual read-out, not a determined attacker with flash access
```

### Security vs Latency Modes (kept from v1)

```text
Performance Mode: session established, no per-packet handshake, no ACK on input
Pairing Mode:     heavier crypto allowed
Config Mode:      authenticated writes, ACK + validation
Update Mode:      signed images, verified chunks, latency irrelevant
```

---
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

> **As built (2026-11-14):** the schema (zod, with a JSON Schema derived from
> it) and the compiler are in
> [`remapprClientFirmware`](https://github.com/Wolffyx/remapprClientFirmware)
> (`src/config/`). This repo has neither: the June prototypes (`schema/`,
> `tools/config_compiler/`) were removed once nothing consumed them. The golden
> pairs are in `tests/config_blob/golden/`: blobs the firmware encoder writes and
> a blob the client compiler wrote from a JSON source. The firmware suite decodes
> both; the client keeps copies of the same files.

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
    node bus          (main → follower nodes, CONTROL class, priority 5)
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
- config compiler + validator (§21; in remapprClientFirmware)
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

> **As built (2026-10-12):** the tree below is the plan. The actual layout is
> described in the root [README](../README.md#repository-layout) and in each
> `app/*/README.md`. Planned but not (yet) present: the mouse sensor drivers,
> `subsys/remappr/{update,power,diag}` (diagnostics and OTA live elsewhere),
> `docs/adr/`, `docs/protocols/`, `scripts/`, `tools/packet_sniffer` and the
> `hs-usb-8k` snippet. Present but not listed: `app/cluster_node` (a simulator
> harness) and the snippets in `snippets/`.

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
├── docs/
│   ├── adr/                 # architecture decision records
│   └── protocols/           # node-bus / radio / control wire specs
│                            #   (this plan migrates here over time)
├── keys/                    # dev MCUboot signing keys (prod keys gitignored, documented)
├── tests/                   # ztest + testcase.yaml per area; twister -p native_sim
│   └── config_blob/golden/  # golden config blobs (firmware + client tests both decode)
├── tools/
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

### `boards/` policy — in-tree, one folder per board

*v2 note: settled after M1. Two recurring questions answered once.*

**Boards stay in this repo — not a separate board-support repo.** Board files are
tightly coupled to the apps, drivers and DTS bindings that live here: a pin change touches
the board overlay, the matrix shield, and sometimes a driver in the same commit. Keeping
them in-tree makes those changes atomic and single-PR, and avoids west-pin skew between a
firmware repo and a board repo. `board_root: .` (in `zephyr/module.yml`) already points
Zephyr at this tree. A separate board repo only pays off when the same boards are shared
across *independent* firmware repos — not Remappr's case (one product family, one tree).

**Each board and each shield is its own folder — this is mandatory under Zephyr HWMv2,
not a style choice.** A board folder carries `board.yml`, `<board>.dts`, `Kconfig`,
`<board>_defconfig`; a shield folder carries `Kconfig.shield`, `Kconfig.defconfig`, and the
`<shield>.overlay`:

```text
boards/
├── shields/
│   └── remappr_proto_matrix/     # M1: hand-wired devkit matrix (built and used now)
│         Kconfig.shield  Kconfig.defconfig  remappr_proto_matrix.overlay
└── remappr/                      # custom-PCB phase only (post-M3) — empty until then
    ├── remappr_kb_v1/            #   board.yml, remappr_kb_v1.dts, _defconfig, Kconfig
    ├── remappr_mouse_v1/
    └── remappr_dongle_v1/
```

Through M1–M7 the targets are upstream Zephyr devkits (`nrf54lm20dk`, `nrf54l15dk`,
`nucleo_u5a5zj_q`, `nrf52840dongle`) plus our shields, so `boards/remappr/` stays empty
until custom silicon exists. Shields applied in a sysbuild build must be scoped to the
application image (`-D<image>_SHIELD=...`); a global `-DSHIELD=` leaks the shield's
devicetree into the MCUboot image, which has no `INPUT` subsystem and fails to configure.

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
5. config blob codec + compiler           (lib/config_blob + remapprClientFirmware)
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

> **As built (2026-11-13):** CI (`.github/workflows/ci.yml`) runs its cheap half on
> every pull request: all `native_sim` suites, the same suites under ASan + UBSan,
> the apps' native_sim boot logs, the cluster-sim scenarios and the client-compiled
> golden decode (twister) (no Zephyr SDK — native_sim builds with the host gcc). The hardware
> build matrix stays manual (`workflow_dispatch`, too costly per push): every app
> preset, board, shield and snippet is a twister `build_only` scenario in
> `app/*/sample.yaml`, built through sysbuild, with a per-preset ROM/RAM table
> (`tools/ci/size_report.py`). Plain runner with an arm-only SDK, not the CI
> container. Local gate: `tools/dev/twister.sh tests app`.

GitHub Actions, container `ghcr.io/zephyrproject-rtos/ci`:

```text
jobs:
  1. twister: all native_sim test suites (unit + cluster-sim integration)
  2. build matrix: 4 apps × target boards, sysbuild (MCUboot included) — every merge
     proves every image still links and fits flash
  3. config golden tests (client-compiled blob decoded in twister, §21)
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
  in lockstep with the config schema (§21), and the config compiler npm
  package is consumed by the app directly
- live-view stream: GET_KEY_EVENT_STREAM frames map onto the app's existing live-view
  event plumbing
```

Division of labor: the firmware repo owns the schema + compiler + golden fixtures; the app
owns UI, transports, and adapter glue. The compiler package is the only shared artifact.

> **As built (2026-10-12):** the schema (Zod) and the `remappr` compiler live in
> their own package, [`remapprClientFirmware`](https://github.com/Wolffyx/remapprClientFirmware)
> (`src/config/`), which the app consumes. This repo owns the blob format
> (`include/remappr/config_blob.h`) and the decoder. The early prototypes
> (`tools/config_compiler`, `schema/`) were removed in November 2026.

---

## 39. License & Provenance

*v2 change: new section. The license was undecided when this was written.*

> **Decided:** Apache-2.0 — see `LICENSE` and `NOTICE` (commit `5898eb5`).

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
- hand-wired 3x3 matrix (remappr_proto_matrix shield)
- Zephyr input subsystem (gpio-kbd-matrix), fixed keymap, USB HID boot+NKRO
- First win: it types.
```

*v2 note (implemented): M1 runs on whatever FS-USB devkit is on hand, not just
the nRF54LM20-DK. The proto-matrix shield is board-agnostic — the matrix node and
keymap live in the base overlay; each board supplies the pins in
`boards/<board>.overlay`. Supported today:*

| Board (`-b`) | Connector | USB | Bootloader | Tier | Role |
|---|---|---|---|---|---|
| `nrf52840dk/nrf52840` | arduino_header (D2–D7) | FS | plain (no MCUboot) | A / 1 kHz | **primary M1 test board** |
| `nucleo_u5a5zj_q` | arduino_header (D2–D7) | HS | plain | A/B | split-arch main MCU (STM32U5A5) |
| `nrf54lm20dk/nrf54lm20a/cpuapp` | nordic_expansion_header | HS | MCUboot + frozen flash map | A/B | product single-chip baseline |

*Build with `-Dkeyboard_node_SHIELD=remappr_proto_matrix` (image-scoped — a global
`-DSHIELD` leaks the matrix into the MCUboot image). Borrowed test devkits build
plain (single hex, `west flash`); MCUboot + the frozen config_a/b/coredump map
apply only to product silicon. The nRF52840 dongle is an M7 target (no expansion
header, no matrix) — not an M1 typing board.*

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

10. Follower nodes send physical input events, not final actions.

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

---

## 43. Feature Enhancement Roadmap (M13+)

*Added 2026-06-16. Goal: bring remappr's keyboard feature set to parity with — and past —
external-firmware and external-firmware, while keeping the firmware's defining advantage: **everything is runtime-
configurable through the binary config blob** (§19/§21), not compile-time devicetree.*

### 43.1 Provenance / license (read first)

external-firmware is GPL-2.0. **No external-firmware code may be copied or transliterated** into this tree. external-firmware is used
only as a *feature catalogue* — what knobs exist, what semantics users expect. external-firmware is
permissively licensed (MIT) and Zephyr-based, so it is a valid *architectural* reference,
but remappr does not adopt its devicetree-as-config model. All implementations here are
clean-room: spec the behavior, then write it against remappr's own engine/blob.

### 43.2 Where remappr already wins

remappr's config model is **VIA/external-firmware-shaped, not external-firmware-shaped**: the app compiles JSON → a
binary blob; the firmware validates (§21 final gate), stages, and atomically activates it
(§19 dual-slot). That is strictly more capable than external-firmware's compile-time devicetree, and the
control transport is already transport-agnostic (USB vendor HID, BLE GATT, dongle bridge) —
external-firmware Studio's painful BLE path is a non-issue here.

What's missing is **breadth of behaviors** and a **granular live-edit layer**. This roadmap
adds both without changing the core model.

### 43.3 The composability foundation (M13.0 — prerequisite for half of the rest)

The v1 engine (`lib/behavior`) dispatches each keymap cell inline in `on_press()`. Macros,
tap-dance, and mod-morph all need **one behavior to invoke another** — a re-entrant
invocation primitive. This is the genuinely-better answer to "flat dispatch table vs. ?":
a registered dispatch table *plus* a behavior-invocation path.

Two additive pieces:

1. **`apply_behavior(e, pos, bh, now)`** — extract the `on_press()` switch body into a
   callable so composite behaviors can run a chosen sub-behavior through the full pipeline
   (output ownership, layer push, sticky, etc.). Pure refactor; existing suites stay green.

2. **Sub-behavior pool on the keymap** — `remappr_keymap.subs[] / num_subs`, mirroring how
   combos already reference a `positions[]` pool. A composite cell carries
   `sub_index`/`sub_count` into `subs[]`. This single representation serves **mod-morph
   (2 subs), tap-dance (N subs), macro (N subs + timing)**. Decoders re-validate every
   sub-index against the pool (§21).

3. **Self-describing behavior metadata** — each behavior type exposes id, name, param shape.
   This is what lets the live-edit layer (§43.7) beat VIA: the app needs **zero per-keyboard
   JSON** because the firmware describes its own capabilities over the wire.

Blob: add `REMAPPR_TBL_SUBS` (sub-behavior list) alongside the existing reserved table ids.
Unknown-table skipping (§19) makes this backward-compatible.

### 43.4 Track A — finish the half-built (highest ROI; slots already reserved)

| Feature | Blob slot | Work |
|---------|-----------|------|
| **Mod-morph** | TBL_BEHAVIOR + SUBS | *first slice, M13.0 reference* — pick sub by held mods, optional mod-suppression. Powers grave-escape, space-cadet. |
| **Tap-dance** | TBL_TAPDANCE (new) + SUBS | count taps within term → invoke sub[count-1]; reuses tap-hold timer + capture/replay. |
| **Macros** | TBL_MACRO (reserved) | step list (tap/press/release/wait/param) played via injected-time tick; behavior queue depth = Kconfig. |
| **Mouse config** | TBL_MOUSE (reserved) | runtime CPI, accel curve params, drag-scroll, auto-mouse-layer. |
| **Encoders** | TBL_ENCODER (new) + node-proto INPUT_ENCODER (reserved) | per-layer CW/CCW → behavior; wire the existing CAP_ENCODER. |
| **Aliases** | TBL_ALIAS (reserved) | named keycode aliases resolved at decode. |

### 43.5 Track B — new behaviors (clean-room from external-firmware/external-firmware catalogue)

- **caps-word** — auto-shift word, self-cancel on word-break key.
- **key-overrides** — (mods+key) → (mods+key), with negative-mod masks + per-layer gating.
- **auto-shift** — long-press of a normal key emits its shifted form.
- **autocorrect** — trie dictionary in blob; firmware does trie lookup only (no JSON).
- **repeat / alt-repeat** — re-emit last key (+ its mods); alt table for opposites.
- **leader key** — sequence (≤5) → behavior; per-key timeout.
- **toggle-layer (TG)** + **key-toggle (KT)** — trivial new dispatch cases (no SUBS).
- **conditional / tri-layer** — `if-layers → then-layer`, evaluated on layer-state change.
- **one-shot tap-to-lock** — extend sticky mod/layer with a tap-count lock.
- **output-select / BT-profile / soft-off** — expose existing profile + power paths as keys.

### 43.6 Track C — RGB + mouse depth

- **RGB**: extensible effect ids (drop the frozen 6), reactive/keypress effects, per-layer
  indication, indicator LEDs (caps/layer/profile). Effect registry mirrors the behavior
  registry so the app discovers available effects at runtime.
- **Mouse**: acceleration curve modes (accel / constant / kinetic-style — clean-room, no external-firmware
  math copied), drag-scroll, auto-mouse-layer, and a external-firmware-style **input-processor chain**
  (scale → transform → temp-layer) for physical pointing devices.

### 43.7 Track D — live-edit, better than external-firmware Studio / VIA

Built on §43.3's self-describing metadata. New control verbs (append to `enum
remappr_control_cmd`, §18) layered on top of the existing stage/commit machinery.

#### 43.7.1 Standardized request/response envelope (mandatory)

Live-edit must NOT be a pile of ad-hoc per-verb frames. Every live-edit op shares **one
versioned, self-describing envelope** so a single app grammar covers today's ops and every
future addition. It rides inside the existing §18 control frame (`u8 cmd | u8 seq | u16
arg_len | arg[]` ⇄ `u8 cmd | u8 seq | u8 status | u8 _pad | u16 data_len | data[]`); the
envelope is the `arg[]` / `data[]` body:

```text
request  body : u8 proto_ver | u8 op | u16 flags | TLV params...
response body : u8 proto_ver | u8 op | u16 result_flags | TLV results...
TLV item      : u16 tag | u16 len | u8 value[len]
```

Forward-compat rules, identical in spirit to the blob (§19):

- **TLV, not fixed structs** — params/results are tag-length-value. Readers **skip unknown
  tags**; new fields are added as new tags (append-only). Old firmware tolerates a newer app
  sending extra tags; a newer app tolerates an older firmware omitting them.
- **`op`** is a single enum across all edit operations (PATCH_BINDING, PATCH_COMBO,
  PATCH_SUB, GET_KEYMAP_META, …) — adding an op never changes the framing. Unknown op →
  stable status `ERR_OP` (reply still well-formed: echoes proto_ver + op).
- **`proto_ver`** gates breaking changes only (a tag's meaning/layout changing). Bumped
  rarely; both sides negotiate the min common version.
- **Stable status** — the outer `status` byte stays the append-only `enum
  remappr_control_status`; envelope-level detail rides a `TAG_ERROR` result TLV.
- **Self-describing** — `GET_BEHAVIOR_CATALOG` / `GET_KEYMAP_META` advertise `proto_ver`,
  the supported `op` set, and each op's accepted tags, so the app **discovers** capability
  instead of hard-coding per-firmware/per-keyboard knowledge (VIA's per-board-JSON pain
  eliminated). Every node serves the same envelope regardless of transport.
- **`seq` echo + idempotency** — response echoes the request `seq` (already in §18); patch
  ops carry a `TAG_CONFIG_VERSION` so a stale/replayed edit is rejected, not misapplied.

This one contract is what lets §43.8's later milestones add ops/fields without a wire break.

#### 43.7.2 Three message classes + the typed attribute model

Request/response alone is the wrong shape for half of what the app needs: a key press, an
encoder turn, a caps-lock LED change are **asynchronous pushes**, not replies — and a verb
per thing (SET_RGB, GET_LAYER_STATE, …) does not scale to sliders, encoders, battery, lock
LEDs. The standard is **three message classes over the one envelope (§43.7.1)** plus a
self-describing **typed attribute** namespace:

1. **Command** (app → node, req/resp, `seq`-correlated): `GET_ATTR`, `SET_ATTR`,
   `SUBSCRIBE_ATTR`, `UNSUBSCRIBE_ATTR`, `GET_CATALOG`.
2. **Notify** (node → app, async, no request): `NOTIFY_ATTR`, emitted **only while the app
   holds a subscription** for that attribute. This *is* the "gated by a flag" requirement —
   live input/encoder/slider/LED streams flow only when subscribed; unsubscribe (or
   disconnect) stops them, so the feature is off when not active. Replaces the bespoke M12.2
   `control_emit_input` gating with a uniform mechanism.
3. **Catalog** (self-describing): the node enumerates its attributes and descriptors, so the
   app carries **zero hardcoded per-keyboard knowledge**.

Everything the app observes or controls is a **typed attribute** addressed by a stable
`u16 attr_id` in a domain namespace:

```text
descriptor : u16 attr_id | u8 type | u8 access | u16 unit/range | name(TLV)
  type    = bool | u8 | u16 | i32 | enum | event | blob
  access  = bits: R(read) W(write) N(notify) ; absence of a bit = unsupported
```

| Attribute (example)              | type  | access | source                       |
|----------------------------------|-------|--------|------------------------------|
| `input.key_event`                | event | N      | matrix (stateless stream)    |
| `input.encoder[n].position`      | i32   | R N    | rotary encoder               |
| `input.slider[n].value`          | u16   | R N    | analog control               |
| `led.caps_lock` / `led.num_lock` | bool  | R N    | HID OUT report from host     |
| `rgb.effect` / `rgb.hsv` / `rgb.speed` | enum/u8 | R W N | RGB engine               |
| `layer.active` / `layer.base`    | u8    | R W N  | behavior engine              |
| `battery.level`                  | u8    | R N    | fuel gauge                   |

Two distinctions these cases force:

- **State attr vs event attr.** A state attr has a current value (gettable + notify-on-change:
  encoder position, lock LED, live RGB). An event attr is transient (notify-only, no stored
  value: a key press). The `type=event` + access=`N`-only encodes it.
- **Capability gating = presence, not a side flag.** A keyboard with no encoder simply does
  not list `input.encoder*` in its catalog (or lists access=none). The app decides "this
  feature works" by catalog membership — there is no separate enable flag to keep in sync.

This collapses today's special-case verbs — `SET_RGB`, `GET_LAYER_STATE`, the M12.2 live
input stream, profile status, battery — into `GET/SET/SUBSCRIBE/NOTIFY` over the attribute
namespace. A future capability = a new `attr_id`; an older app ignores unknown ids exactly
like unknown TLV tags (§43.7.1). This is the mature-protocol pattern (Matter cluster
attributes, HomeKit characteristics, GATT notify, MIDI-2 property exchange).

**Boundary with config editing.** Runtime *attributes* are volatile (live RGB value, encoder
position, key events) and apply immediately. *Config editing* (§43.7.3) is persistent
structure (bindings/combos/subs) staged against the dual-slot store and committed atomically
(§19). Both ride the §43.7.1 envelope, but config patch is transactional; attributes are
live. Where they overlap — e.g. RGB — the persisted *effect config* lives in the blob and the
live *effect state* is an attribute mirror of it.

#### 43.7.3 Entities, actuators, bulk payloads, real-time loops

Richer hardware — displays, motorized faders, motorized/haptic encoders (BLDC motor + a
magnetic position encoder, i.e. a "smart knob"), joysticks — does not fit a flat scalar list.
Three formalizations make the attribute model (§43.7.2) cover them:

**(a) Entity grouping (catalog gains a tier).** A physical thing is one *entity* that owns
several attributes — Matter's endpoint → cluster → attribute hierarchy.

```text
catalog : entity[] ; entity = { u16 entity_id | u16 entity_type | attr_id[] }
```

A smart encoder is one entity exposing `position`, `button`, `target`, `haptic_profile` (and
maybe an LED-ring). A joystick is one entity with `x`/`y`/`z`/`buttons`. The app renders
"Encoder 1" as a unit instead of guessing which loose attributes belong together.

**(b) Actuators split setpoint (W) from measured (R+N).** For anything the app *commands* and
that also *moves on its own*, target ≠ instantaneous value, so use two attributes:

| Entity                | attribute            | type | access | meaning                       |
|-----------------------|----------------------|------|--------|-------------------------------|
| `motor_fader[n]`      | `target`             | u16  | W      | app-commanded position        |
|                       | `position`           | u16  | R N    | measured; notifies on user grab |
|                       | `motor.profile`      | blob | R W    | travel/force/endstop config   |
| `smart_encoder[n]`    | `position`           | i32  | R N    | continuous magnetic position  |
|                       | `button`             | bool | R N    | press state                   |
|                       | `target`             | i32  | W      | detent target / snap          |
|                       | `haptic_profile`     | blob | R W    | detent count/strength, endstops |
| `button[n]`           | `state`              | bool | R N    | (trivial)                     |
| `joystick[n]`         | `x`/`y`/`z`          | i16  | R N    | axes                          |
|                       | `buttons`            | u16  | R N    | bitmap                        |

**(c) Three value shapes (the `type` field, §43.7.2).** Not everything is a scalar:

- **scalar** (bool/u8/u16/i32/enum) — rides a TLV directly.
- **structured/blob** (display framebuffer, motor/haptic profile) — **chunked** GET/SET that
  reuses the config write-chunk mechanism (§18); the descriptor advertises max size + format.
- **stream/event** (key press, raw joystick samples) — notify-only, no stored value.

**Displays** are a blob-valued entity whose descriptor advertises
`resolution | color_depth | render_mode`, with two modes both supported: *firmware-widget*
(the existing OLED service §M10c floods DISPLAY_DATA — layer name, battery) and
*app-raw-framebuffer* (the app pushes bitmaps via chunked SET). The app reads the catalog to
learn which the panel offers.

**(d) Real-time loops stay in firmware (hard boundary).** A motorized-fader servo or a
smart-knob haptic loop runs at ~kHz with force feedback; it **must not** run over the wire.
The closed loop lives on-device (alongside the behavior engine, on the fast path). The app
only *configures the profile* (detents, endstops, target) and *observes a downsampled*
`position` over the slow control path. Per-sample motor traffic never touches the protocol —
this is the same fast-path / slow-path split (§18) that keeps HID separate from control.

**(e) HID-class inputs report to the host directly AND mirror as attributes.** A joystick,
gamepad, or programmable button sends its HID report to the host on the fast path; the
attribute mirror exists only for the app to observe/configure — exactly the dual nature
keyboard keys already have (HID out to host + an attribute mirror for the editor).

#### 43.7.4 Config-editing operations

- **Granular patch verbs** — `PATCH_BINDING(layer,pos,behavior)`, `PATCH_COMBO`,
  `PATCH_SUB` — edit one cell without re-pushing the whole blob. Applied to the RAM scratch
  keymap, hot-swapped via `remappr_engine_set_keymap()` (already atomic, §19), with the
  delta journaled so a later `COMMIT_CONFIG` persists it.
- **Live-apply + instant revert** — edits take effect on the next keypress with no reflash,
  no reboot; `ROLLBACK_CONFIG` reverts to the active slot.
- **Capability/metadata introspection** — `GET_BEHAVIOR_CATALOG`, `GET_KEYMAP_META`
  (layers, positions, layout) so the editor is **generic across keyboards** — VIA's biggest
  pain (per-board JSON) eliminated.
- **Transport parity** — same verbs over USB + BLE + 2.4 GHz dongle bridge (Studio's BLE
  path is slow/fragile; remappr's is uniform).

Security: gate write/patch verbs behind the existing unlock/secure path; idle re-lock.

### 43.8 Suggested ordering

```
M13.0  composability foundation (apply_behavior + subs pool)             ✅ DONE
M13.1  mod-morph (engine + blob decode + tests)                          ✅ DONE
M13.2  tap-dance ✅ DONE ; macros ✅ DONE (engine + blob + tests)
M13.3  toggle-layer, key-toggle, caps-word, conditional layers           ✅ DONE
M13.4  repeat ✅ DONE ; auto-shift ✅ DONE ; key-overrides ✅ DONE ;
       leader ✅ DONE (engine + blob + tests) ; autocorrect  ← next
M14.0  live-edit envelope + attribute model (GET/SET/SUBSCRIBE/NOTIFY) + catalog;
       config patch verbs on top (Track D, §43.7)
M14.1  RGB effect registry + reactive/indicator effects
M14.2  mouse accel/drag-scroll/auto-layer + input-processor chain
M14.3  encoders + aliases + mouse/profile/power-as-keys
```

Every feature is: **blob table (or sub) → decoder w/ §21 re-validation → engine executor →
native_sim ztest suite → app-side TS compiler support**. The firmware side is the gate; the
app owns JSON and migration (§21).

---

## 44. Canonical JSON ↔ binary config blob (the board-config contract)

*Added 2026-06-17. The board is configured from the **remappr JSON** (the same format the
remappr-builder edits). This section is the authoritative contract that maps that JSON onto
the firmware's binary config blob (§19) so the app and firmware agree on one wire format.*

### 44.1 Repo topology + pipeline

```
remappr-builder (React/Vite, MIT)        ── visual editor; reads/writes JSON
  └─ depends on ──────────────────────────┐
remapprClientFirmware/src/config/         │ ── canonical schema + compilers (TS)
  types.ts        canonical types (CanonLayer/CanonAction/CanonTapHold/…)
  schema.ts       Zod surface schema (+ .describe() → editor tooltips)
  normalize.ts    surface → canonical (expand mod_tap→tap_hold, "Ctrl+C"→key+mods,
                  resolve keycodes + layer names)
  keycodes.ts     CanonicalKeyId catalog (name/alias → canonical id)
  compiler.ts     per-target compile; targets today: 'external-firmware' | 'external-firmware' | 'vendor-device'
  compilers/      one module per target  ← ADD a 'remappr' target here

Pipeline the board needs:
  JSON (surface) → normalize → canonical
       → NEW 'remappr' compiler target → RMBC blob bytes (§19, this firmware's wire format)
       → control transport WRITE_CONFIG_BEGIN/CHUNK/COMMIT (§18)
       → firmware validates (§21 final gate) → decodes (lib/config_blob) → activates (engine §28)
```

**The missing piece is the `remappr` compiler target** — a TS encoder that serializes canonical
config to the exact blob layout in `lib/config_blob/keymap_decode.c`. The firmware side already
decodes it; nothing in the firmware parses JSON (§21 unchanged).

### 44.2 Runtime blob vs build-time config (critical split)

The JSON `ConfigKeymap` carries **two different kinds** of data:

| JSON section | Kind | Where it goes |
|---|---|---|
| `layers`, `combos`, `tapDances`, `macros`, `modMorphs`, `holdTaps`, `conditionalLayers`, per-key RGB, `defaults`, `meta` | **runtime** | the RMBC blob, pushed/committed live (§19) — changes with no reflash |
| `keyboard.matrix`, `keyboard.pins`, `keyboard.controller`, `keyboard.hardware`, `kscan`, `transform`, `ws2812`, split | **build-time** | the firmware image (devicetree / Kconfig / board def) — needs a rebuild |
| `keyboard.keys` geometry, layout variants | **metadata** | editor + catalog only; not needed by the engine (positions are indices) |

Only the runtime rows are encoded into the blob. Build-time rows drive how the firmware is
*built* for a board (today: the nrf52840_test shield, STM32U5A5, etc.) — they are not pushed at
runtime. The contract below covers the runtime rows.

### 44.3 Action → behavior mapping

`CanonAction` (normalized) → engine `remappr_behavior` (`include/remappr/behavior_table.h`) +
blob table (`enum remappr_table_id`). ✅ = implemented, ⛔ = gap (feeds §43 roadmap).

| Canonical action | Blob encoding | Engine type | Status |
|---|---|---|---|
| bare key / `key_press {key}` | BEHAVIOR `tap`=usage | `BH_KEY` | ✅ |
| `key_press {key, mods}` (e.g. "Ctrl+C") | BEHAVIOR `tap`=usage + `hold`=mod mask | `BH_KEY_MODS` | ✅ |
| `tap_hold` / `mod_tap` | BEHAVIOR tap+hold(mods)+flavor+timing | `BH_MOD_TAP` | ✅ |
| `tap_hold` / `layer_tap` | BEHAVIOR tap+hold(layer)+flavor+timing | `BH_LAYER_TAP` | ✅ |
| `layer {mode:momentary}` | BEHAVIOR hold=layer | `BH_MOMENTARY` | ✅ |
| `layer {mode:to}` | BEHAVIOR hold=layer | `BH_TO` | ✅ |
| `layer {mode:toggle}` | BEHAVIOR hold=layer | `BH_TOGGLE_LAYER` | ✅ |
| `layer {mode:sticky}` | BEHAVIOR hold=layer | `BH_STICKY_LAYER` | ✅ |
| `sticky_key {key}` | BEHAVIOR hold=mod mask | `BH_STICKY_MOD` | ✅ |
| `transparent` / `none` | BEHAVIOR | `BH_TRANS` / `BH_NONE` | ✅ |
| `tap_dance {ref}` | BEHAVIOR(sub_index/count) + SUBS + per-tap term | `BH_TAP_DANCE` | ✅ |
| `mod_morph {ref}` | BEHAVIOR hold=mods + SUBS[2] + suppress mask | `BH_MOD_MORPH` | ✅ (¹) |
| `caps_word` | BEHAVIOR + modal state | `BH_CAPS_WORD` | ✅ |
| `key_toggle {key}` | BEHAVIOR tap=usage | `BH_KEY_TOGGLE` | ✅ |
| `key_repeat` | BEHAVIOR | `BH_KEY_REPEAT` | ✅ |
| `grave_escape` | express as `mod_morph` | `BH_MOD_MORPH` | ✅ (compile-time lowering) |
| `macro {ref, param}` | TBL_MACRO (id 6) + NAMES (id 19) + BEHAVIOR ref | `BH_MACRO` | ✅ (³) |
| `output {action, profile}` | BEHAVIOR + profile verbs (§13) | `BH_OUTPUT` | ✅ |
| `lighting {target, action, hsv}` | BEHAVIOR + RGB path (§7) | `BH_LIGHTING` | ✅ |
| `mouse_key/move/scroll` | BEHAVIOR (op in `tap`, code in `hold`) | `BH_MOUSE` | ✅ (⁴) |
| `bootloader` / `reset` / `soft_off` | BEHAVIOR (`tap`=system action) | `BH_SYSTEM` | ✅ |
| `ext_power {action}` | BEHAVIOR (`tap`=ext-power action code) | `BH_SYSTEM` | ✅ |
| `studio_unlock` | live-edit unlock | — | ⛔ Track D (§43.7) |
| `combos[]` | TBL_COMBO (positions, timeout, layer, output) | combo engine | ✅ |
| `conditionalLayers[]` | TBL_CONDITIONAL id 13 (if-layers → then-layer) | conditional eval | ✅ |
| `holdTaps[]` custom (`holdTriggerKeyPositions`, `holdTriggerOnRelease`, `retroTap`, `requirePriorIdleMs`) | BEHAVIOR flags + TBL_POSHOLD id 18 | tap-hold engine | ✅ (²) |
| encoder bindings (detent CW/CCW + press) | TBL_ENCODER id 20 + input attrs (§43.7.3) | encoder engine | ✅ (⁴) |
| slider bindings | (no blob table) | ADC `ui_input` path | ⛔ no `TBL_SLIDER` |

(¹) mod-morph: JSON `keepMods` now rides an explicit `suppress_mask = mods & ~keepMods` on the wire
(carried in the sub-behavior's `tap` slot; `tap`=0 falls back to the legacy suppress-all-trigger-mods
boolean `REMAPPR_BHF_MORPH_SUPPRESS_MODS`). Implemented — no longer a refinement.

(²) tap-hold: `trigger_positions` (positional hold) + `holdTriggerOnRelease` now decode into the
BEHAVIOR record via `TBL_POSHOLD` (id 18) and are honored by the engine (alongside
timing/flavor/retro_tap/quick_tap/require_prior_idle). Residual: a positional-hold list *inside a
composite* (mod-morph / tap-dance sub-behavior) is still dropped.

(³) macro `param`: honored host-side by cloning the macro per call-site for a single 1→1 remap; a
multi-param macro (from→to ≠ 1→1) is rejected at compile time — a documented limit, not a wire gap.

(⁴) mouse/encoder: the keymap *bindings* (`BH_MOUSE`; `TBL_ENCODER` id 20 detent/press) are wired
end-to-end; the separate `TBL_MOUSE` (id 8) carries pointer *settings*. The physical pointer/rotary
*driver glue* (hardware motion → engine) is HIL-deferred, and the keyed `encoderBindings` authoring
form is not yet lowered.

### 44.4 Keycode model

JSON keycodes are **string tokens** ("A", "KC_SPC", "Volume Up", "key.keyboard_spacebar"),
resolved by `keycodes.ts` to a `CanonicalKeyId`. The `remappr` compiler target resolves each
`CanonicalKeyId` → a **HID usage** and writes the `u16` into the blob's `tap`/`hold` fields. The
firmware stays usage-based (it never sees names) — the compiler owns the name→usage table (§21).

**Gap — usage pages.** Keyboard usages (0x04–0xE7) fit one `u16`. But `Volume Up`, media, and
system-control keys are on the **Consumer / System** HID pages, which the firmware HID layer does
not expose yet (§43, keyboard+mods only). The blob field must carry the **page** too — either a
small page tag alongside the usage, or a reserved usage-space convention. Decide before encoding
consumer keys. (Firmware-side: add the consumer/system HID interface.)

### 44.5 Versioning + identity

- JSON: `schemaVersion: 1`, `kind: "remappr.keymap"`. Blob: `schema_version` + `config_version`
  (monotonic) in the header (§19). The `remappr` target maps JSON `schemaVersion` → blob
  `schema_version`, and bumps `config_version` per push so the firmware rejects stale configs.
- `meta.vendorId/productId` → USB IDs (build-time, `REMAPPR_USBD_PID`); `meta.name` → product
  string. `external-firmware.uid`/`unlockKeys` → security identity (Track D / §43.7 unlock).
- Forward-compat: unknown blob tables are skipped (§19); the `remappr` target may emit tables the
  running firmware predates, and older firmware ignores them — same rule as the live-edit TLV
  (§43.7.1).

### 44.6 Build order

1. **Firmware**: the §44.3 behavior/table gaps are closed — macros, toggle-layer, caps-word,
   key-toggle, conditional-layers, output/lighting/mouse/system, and encoder bindings all decode +
   dispatch today. Remaining: slider input (no `TBL_SLIDER`), the consumer HID + usage-page model
   (§44.4), and the HIL-gated driver glue (physical pointer / rotary → engine).
2. **TS `remappr` target** (`remapprClientFirmware/src/config/compilers/remappr/`): canonical →
   RMBC bytes. Golden-fixture-locked against the firmware decoder (feed the same fixtures both
   sides decode — the firmware's `tests/config_blob` blobs become the cross-check).
3. **Transport**: app pushes the blob over the existing control verbs (§18); firmware already
   validates/decodes/activates. No new firmware transport needed for the basic path.

A blob the TS target emits and the firmware's `remappr_config_decode_keymap` accepts (with a
matching golden fixture on both sides) is the definition of done for "JSON configures the board".

### 44.7 Validated against a real export

Checked against `~/Downloads/my_keyboard.keymap (1).json` (a 42-key Corne, `target:"external-firmware"`):

- Root keys exactly `{schemaVersion:1, kind:"remappr.keymap", meta, keyboard, layers}`; the
  optional arrays (combos/tapDances/macros/modMorphs/holdTaps/conditionalLayers) are simply
  absent — the encoder must treat them as optional.
- `keyboard.keys` is **geometry only** (`x,y,r,rx,ry`) with **no matrix and no explicit index**.
  The binding at `layers[L].bindings[i]` maps to **physical position `i`** (array order). So
  `num_positions = keyboard.keys.length` and the encoder MUST reject any layer whose
  `bindings.length != keys.length`. (This board: 42 keys, 42 bindings.)
- Build-time block present as predicted (§44.2): `controller{board:"nice_nano_v2",
  shield:"corne_left"}`, `hardware.ws2812{spi,dataPin,chainLength}`, `firmwareConfig{ble,softOff,
  extPower,pointing,usbLogging}`, `split:true`, `lighting.underglow`. None of these enter the blob;
  they configure the firmware build. **No `matrix`** — it comes from the shield definition.
- Every binding is a **bare keycode string**, including modifiers used as plain keys
  (`"LSft","LGui","LAlt","RAlt"` → modifier HID usages; the engine's `output_usage` already routes
  `REMAPPR_USAGE_IS_MOD`) and glyph/abbrev tokens (`"␣"` space, `"←"`, `"Ret"`, `";"`, `"'"`,
  `"/"`). These resolve through `keycodes.ts` to a `CanonicalKeyId` → HID usage in the TS encoder;
  the firmware only ever sees the `u16` usage (§44.4).

Net: the contract holds unchanged. The thinnest end-to-end slice (encode this file's single
all-bare-keys layer → BEHAVIOR+LAYER+BINDING tables → RMBC blob → firmware decode golden test)
is the right first proof that JSON configures the board.
