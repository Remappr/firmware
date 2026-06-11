## 7. Data Flow

### Keyboard Cluster Mode (upstream — unchanged from v1)

```text
Satellite node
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

Satellite nodes send **physical input events**, not final actions.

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

*v2 change: v1 had no host→satellite path at all — yet LED lock state, layer indicators, RGB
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

Per-stage worst-case estimates; sums are falsifiable on paper and verified on hardware (§ rig
below). Wire times assume the v2 packet format (§12): 6 B event + COBS + CRC ≈ 9 B on wire ≈ 90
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
(reserved: INPUT_SLIDER, INPUT_TOUCH, INPUT_JOYSTICK — IDs reserved, not implemented)
```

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
