# Adding a 2.4 GHz radio PHY backend

The radio PHY-HAL (`subsys/remappr/wireless/include/remappr/radio_phy.h`) is the single seam every
radio sits behind. ESB (Nordic) is the reference backend; new radios are
**additive** — no edits to `lib/radio_proto`, `lib/radio_link`,
`lib/dongle_hub`, the device service `radio_link.c`, or the dongle `dongle.c`.

PHY backends live in the vendor-family partition
`subsys/remappr/wireless/<family>/`. This guide covers the **PHY contract**
itself; if the radio belongs to a *new vendor family* (its own folder, family
Kconfig knob, and coproc transport), start with
[`adding-a-wireless-family.md`](adding-a-wireless-family.md), which wraps these
steps.

## The contract

A backend implements one or both roles and exports the matching const vtable:

- **Device / PTX** (`struct remappr_phy_dev_api remappr_phy_dev`) — the node.
- **Hub / PRX** (`struct remappr_phy_hub_api remappr_phy_hub`) — the dongle.

The reference ESB backend ships the two roles as two translation units
(`subsys/remappr/wireless/nordic/phy_esb_dev.c` and
`subsys/remappr/wireless/nordic/phy_esb_hub.c`), both in the family's folder in
the wireless library. Role Kconfig gates them so the device backend builds only
on nodes/coprocessors (`REMAPPR_RADIO_LINK_SVC`) and the hub only on the dongle
(`REMAPPR_DONGLE_HUB`) — mirror that split for a new radio.

Each vtable points at a `struct remappr_phy_caps`. Your PHY MUST satisfy the
semantic contract in the header: pipe == device identity (not in the packet),
hardware CRC (the proto carries none), base+prefix addressing with pipe 0 =
pairing/beacon, and `max_payload >= REMAPPR_RADIO_PKT_MAX`. The
`REMAPPR_PHY_ASSERT_CAPS()` macro enforces the static half at compile time —
pass it integer constant expressions (your caps macros), NOT struct-member
reads (C forbids those in `_Static_assert`).

## Steps

1. **Copy the template.** `subsys/remappr/wireless/mock/phy_mock.c` is a
   complete two-role backend. Copy it to
   `subsys/remappr/wireless/<family>/phy_<chip>_dev.c` and/or
   `phy_<chip>_hub.c` (both roles live in the family folder now) and replace the
   loopback bodies with your radio driver calls.
2. **Fill the caps** with your radio's real numbers and keep
   `REMAPPR_PHY_ASSERT_CAPS(<max_payload>, <num_pipes>, <addr_model>, <hw_crc>)`.
   If `hw_crc` is false or `max_payload` is too small, the build fails at the
   seam and tells you exactly what to fix (add a software CRC, or shrink the
   control payload).
3. **Add a Kconfig entry.** Define `config REMAPPR_RADIO_PHY_<CHIP>` in your
   family's `subsys/remappr/wireless/<family>/Kconfig.family` (the family arm in
   `wireless/Kconfig` `select`s your driver — do **not** touch `CONFIG_ESB`,
   which only the Nordic family selects). See `adding-a-wireless-family.md` for
   the family-knob wiring.
4. **Wire the source(s)** with one role-gated line each in
   `subsys/remappr/wireless/CMakeLists.txt`, e.g.
   `zephyr_library_sources_ifdef(CONFIG_REMAPPR_RADIO_LINK_SVC <family>/phy_<chip>_dev.c)`
   (device) and
   `zephyr_library_sources_ifdef(CONFIG_REMAPPR_DONGLE_HUB <family>/phy_<chip>_hub.c)`
   (hub, guarded by `if(CONFIG_REMAPPR_RADIO_PHY_<CHIP>)`). No `app/remappr/src/dongle`
   edit — the hub builds in the wireless lib the dongle already links.
5. **Prove the structural contract.** `tests/radio_phy` compiles the mock and
   asserts the proto's invariants (caps floors, vtable completeness,
   `-ENOTCONN` before bond, `-EINVAL` over-cap, pairing-pipe identity, channel
   discipline). The **delivery** round-trips in that suite rely on the mock's
   synchronous loopback; a real radio delivers RX from an IRQ via a queue, so
   validating a real backend's delivery needs a host/HW shim (a pump/poll the
   test flushes before asserting), not the native_sim suite.
6. **Build + flash.** Add the board `.conf`/overlay that selects the tier
   (`REMAPPR_RADIO_LOCAL` for a node, `REMAPPR_DONGLE_HUB` for a dongle) plus
   `CONFIG_REMAPPR_RADIO_PHY_<CHIP>=y`.

## Capability descriptor and tick rate

The TDMA tick derives from `caps->rate_bps` via `remappr_radio_phy_tick_us()`
for a future 4 Mbps-class radio; today both call sites pass the literal 250 µs
to keep ESB timing byte-identical. A faster PHY can lower the tick (and the
keyboard report rate ceiling) without touching the pure logic.

## What stays Nordic / what is portable

The pure logic (TDMA, pairing FSM, §17 session crypto, the dongle hub) is
MCU-agnostic and reused unchanged. Only the PHY backend is radio-specific.
ESB is Nordic-only; a non-Nordic main MCU can still get wireless via the SPI
radio-coprocessor tier (`REMAPPR_RADIO_SPI`, `radio_link_spi.c`), where a small
nRF runs the ESB backend and the main MCU drives it over SPI link v2.
