# Remappr Firmware — Architecture Plan v2

> **v2 note:** This revision integrates the findings of a full design review (87 critiques, 45
> additions) and a set of confirmed hardware/scope decisions. The core architecture of v1 —
> satellite→main physical-event model, fast/slow path split, JSON→binary configuration,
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
SATELLITE
ROUTER
USB_OUTPUT
RADIO_OUTPUT
IDLE
```

### STANDALONE_MAIN

The node is not connected to a cluster and sends its own HID reports.

### CLUSTER_MAIN

The node coordinates the connected keyboard cluster.

### SATELLITE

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
- 3 consecutive missed heartbeats → satellites declare main lost → new election (epoch+1).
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
    become(SATELLITE | ROUTER);
} else {
    become(STANDALONE_MAIN);
}
```

(Illustrative only — the real implementation is the scored election above.)

---
