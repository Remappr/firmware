# Link speed plan

Version 0.2, 2026-12-09. All questions in §6 ruled 2026-12-09 (the
recommendations taken). Work follows the order in §5.

**Goal.** Make every link between host, dongle and nodes as fast as the radio
allows, and expose a setting wherever speed costs battery or airtime.

## 1. What was measured (2026-12-09)

The bench: U5A5 + nRF52840 coprocessor over SPI, the dongle stick, the PC. Each
row is a GET_DEVICE_INFO round trip timed in-process (`scratch/d6dl/rtt.py`),
with a random 0–50 ms gap before each request.

| Path | n | min | p50 | p90 | p99 | max |
|---|---|---|---|---|---|---|
| U5A5 over its own USB | 200 | 1.5 | 1.9 | 2.3 | 2.4 | 3.0 ms |
| Dongle, answered by itself | 200 | 1.2 | 5.2 | 8.3 | 10.0 | 10.2 ms |
| Dongle → radio → coprocessor → SPI → U5A5 and back | 200 | 18.4 | 38.0 | 61.4 | 80.7 | 82.1 ms |

Earlier HIL numbers for comparison:

| Path | p50 | p99 |
|---|---|---|
| Wired node bus (USART, D3) | — | < 1 ms |
| ESB peer, member → coordinator (D6 8d) | < 0.26 ms | < 2.0 ms |
| BLE peer, member → coordinator (D6 BLE) | < 8.2 ms | < 32.8 ms |
| A key over the dongle, typing alone | about 1–2 ms (the 1 ms keyboard slot) | |

## 2. Where the time goes

1. **Dongle → node (downlink).** The dongle sends to a node only right behind
   its sync beacon, and the beacon goes out once per channel dwell:
   `REMAPPR_RADIO_HOP_PERIODS` (4, a fixed `#define`) × the 8 ms period = 32 ms
   (`app/remappr/src/dongle/dongle.c`, beacon window). A downlink waits 0–32 ms,
   plus another 32 ms when the node misses its window. This is the 0–64 ms
   spread in the relayed row. The dwell exists because each PTX↔PRX flip is a
   full `esb_disable()`/`esb_init()` that deafens the receiver; this is
   hardware-confirmed and not to be undone.
2. **The relayed floor, about 18 ms.** USB accounts for about 2–5 ms of it. The
   other ~13 ms is somewhere in the dongle relay, the coprocessor's SPI hop and
   the U5A5's control dispatch. It is not measured per leg yet.
3. **The dongle's own control handling.** It takes 1–10 ms against the U5A5's
   1.5–3 ms over the same kind of request, which looks like the dongle serving
   USB control from its beacon loop.
4. **Node → dongle (uplink)** is already fast: a keyboard slot every 1 ms
   (`CONFIG_REMAPPR_RADIO_TDMA_KBD_EVERY` 4 × 250 µs), and relay replies take
   the next slot.

## 3. Changes, by link

**S1. ACK-payload downlink on the dongle (the big one).** The dongle stays PRX
and puts a frame for a node into the ESB ACK payload of that node's next uplink,
so a downlink waits for the node's next frame, not the next beacon. Most of it
exists from D6:
- `phy_esb_hub.c` has the ACK-link mode (`REMAPPR_RADIO_PHY_ACK_LINK`, one armed
  payload at a time);
- `lib/peer_link/hub_queue.c` is the per-pipe queue;
- `lib/radio_link` carries node-bus frames in CTRL.

The beacon still goes out once per dwell. The beacon flip flushes an armed
payload, so the dongle re-arms it afterwards. With one payload armed at a time,
several nodes with queued downlinks take turns.

**S2. Downlink poll rate (configurable).** An ACK payload only travels when the
node transmits. An idle node sends a keepalive every 40 ms, so S1 alone still
leaves up to 40 ms. While a node has an exchange open, it sends a small poll in
its own keyboard slot every *N* ms:
- after a control request until the reply is done;
- always, for a coordinator while its cluster is coordinated over the dongle
  (row 5).

*N* is a setting; the recommendation is 1 ms while active, and the keepalive
when idle.

**S3. Relay floor: instrument, then fix.** Per-leg timestamps on one relayed
request, read like the cluster latency histograms:
- dongle USB in → radio out;
- coprocessor radio in → SPI out;
- U5A5 SPI in → dispatch → SPI out;
- coprocessor SPI in → radio out;
- dongle radio in → USB out.

Then fix whatever dominates. Likely candidates are polling instead of an
interrupt somewhere on the SPI hop, and control dispatch running on a slow
thread.

Measured (2026-12-11): leg 3, the U5A5's request-to-reply time, is 4.1 ms, and
3 ms of it is the gap the main leaves before each SPI write so the
coprocessor's thread-armed SPIS can re-arm. Fix (ruled 2026-12-12: the SPI
protocol change must be configurable): a coprocessor built with its always-armed
SPIS backend (`REMAPPR_COPROC_SPIS_ALWAYS_ARMED`) advertises the SPI link
capability `ARMED_RX`; a main built with `REMAPPR_RADIO_SPI_ARMED_GAP` then waits
`REMAPPR_RADIO_SPI_ARMED_GAP_US` (300 µs) instead of
`REMAPPR_RADIO_SPI_SEND_GAP_US` (3 ms). Either side off keeps the 3 ms gap.
Both default on (ruled 2026-12-12).
HIL: leg 3 4.1 → 1.35 ms, relayed p50 13.7 → 11.3 ms.

**S4. Dongle control service.** Answer USB control requests from their own work
item, not from the beacon loop, to bring the 10 ms p99 to about 2 ms.

**S5. Coordinated over the dongle (§6 row 5 of the device model).** The dongle
forwards node-bus bytes between two bonded pipes. It forwards bytes only and
learns nothing about keymaps. A new cluster link type, "the other half via the
dongle", and S1 + S2 on the coordinator. Estimated p99 is about 3.5–4 ms against
the 5 ms radio budget. This is what lifts row 5 from "alone only".

**S6. BLE host link parameters (configurable).** The host link asks for 7.5–15
ms with peripheral latency 30 (`CONFIG_BT_PERIPHERAL_PREF_*`). This becomes a
user choice, *fast* (7.5 ms, latency 0) or *battery* (today's values), set
through the config blob.

Sub-rulings (2026-12-12, all recommendations taken):
1. **Where.** Knob 8 `BLE_HOST_MODE` of `TBL_LINK_PROFILE` (0 battery, 1 fast),
   not `TBL_RADIO`: that table is only read with the 2.4 GHz link built in, and
   it is the one forwarded to the radio coprocessor, which has no BLE. Every
   base profile is battery; fast is an override, so it is not tied to the
   gaming profile's wired-power rule. The keyboard applies it from its own
   config consumer, so a BLE keyboard without a node bus gets it too.
2. **Live link.** The BLE glue sends the connection parameter request itself,
   once the host link is encrypted and again when the mode changes;
   `BT_GAP_AUTO_UPDATE_CONN_PARAMS` is off, or the stack's request 5 s after
   connecting would put a fast link back on battery. Battery keeps the build's
   `BT_PERIPHERAL_PREF_*` values; fast is 7.5 ms exactly, latency 0, same 4 s
   timeout. A host may refuse (Apple hosts refuse intervals under 15 ms); the
   link then keeps its parameters.
3. **Split board.** No SPI change: the BLE coprocessor image is the stock
   `bt-hci-spi` controller and the host runs on the main MCU, which sends the
   request as an ordinary HCI command.
4. **Host mirrors.** The knob name in `tools/control_cli` and the client's
   link-profile knob list and editor fields.

**S7. Already fast; no change planned.**
- The wired node bus is < 1 ms; its baud is already a link-profile setting.
- The ESB peer is < 2 ms.
- The BLE peer is bounded by BLE itself (7.5 ms minimum interval).
- USB is full speed at 1 kHz on the dongle.

## 4. What becomes configurable, and where

The house rules decide where each setting lives:
- user-facing timings live in the config blob and are app-configurable;
- hardware facts live in board JSON → devicetree at build time;
- two ends that must agree are not two independent settings.

| Setting | Where | Why there |
|---|---|---|
| Downlink poll rate while active (S2) | `TBL_RADIO`, per node | Speed against battery is a user choice; only the node acts on it |
| Keepalive when idle | `TBL_RADIO` (already there) | Unchanged |
| BLE host link mode, fast/battery (S6) | `TBL_LINK_PROFILE` knob 8 (S6 sub-ruling 1) | User choice |
| TDMA grid: tick, keyboard cadence | Kconfig today | Both ends must match; changing it needs the beacon to carry it (Q4) |
| Channel dwell | fixed `#define` | Shared schedule, hardware-limited; S1 removes the need to change it |

## 5. Order of work

1. S3 instrumentation and S4. Small, and they show where the floor is.
2. S1 + S2 with HIL: relayed p99, and the typing path unchanged.
3. S5 (row 5) on top of S1/S2, then its HIL against the 5 ms budget.
4. S6, independent; any time.

Every part goes through the gate (size budget: only the images that use a
part may grow) and a HIL with the dongle's input grabbed.

## 6. Rulings (2026-12-09, all recommendations taken)

1. **Scope.** S1–S6 as above, with S7 left alone? **Ruled: yes.**
2. **Downlink method.** ACK payload (S1) rather than more beacon windows (a
   shorter dwell would bring back the receiver-deafening flips)? **Ruled: ACK payload.**
3. **Poll rate default.** 1 ms while an exchange is open or the cluster is
   coordinated, keepalive when idle, settable per node in `TBL_RADIO`?
   **Ruled: yes.**
4. **TDMA grid settings.** Keep the grid build-time (Kconfig, both ends from
   one build), or carry it in the beacon so the dongle can change it at runtime?
   **Ruled: build-time; S1 makes the grid matter less.**
5. **Row 5.** Build S5 after S1/S2 rather than ruling "alone only"?
   **Ruled: yes, if the S1/S2 HIL shows downlink p99 ≤ 2 ms.**
6. **BLE host link mode.** Add the fast/battery choice (S6), default battery?
   **Ruled: yes, default battery, fast labelled for gaming.**
7. **Instrumentation.** Keep the per-leg timestamps as permanent
   counters behind a Kconfig option (like `CLUSTER_LATENCY`), or bench-only?
   **Ruled: Kconfig option, off in release images.**
