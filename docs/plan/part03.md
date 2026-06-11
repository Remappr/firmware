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
int  radio_link_pair_start(void); / pair_stop / session_resume / get_status ...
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
                 k=3 transmit repeats for each change + 125 Hz keepalive when idle
mouse frames:    deltas; dongle ACKs every Nth frame (beacon ACK bitmap), lost deltas are
                 absorbed by the next frame
control frames:  ACKed in the contention slot
```

### Dongle HID Failsafe

If a device goes silent for **~100 ms**, the dongle sends an all-keys-up report for it to the
host. A dead radio link must never leave a stuck key on screen.

### Dongle Output

```text
USB Composite HID
  ├─ keyboard HID (boot 6KRO interface + NKRO report)
  ├─ mouse HID (16-bit X/Y)
  ├─ consumer + system controls (report IDs)
  └─ vendor/config HID (Remappr control bridge)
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
- on sustained per-channel failure: dongle swaps the bad channel out of the map and the
  next beacon carries the update (hop-on-failure)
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
