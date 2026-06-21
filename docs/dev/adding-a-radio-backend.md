# Adding a 2.4 GHz radio PHY backend

The radio PHY-HAL (`include/remappr/radio_phy.h`) is the single seam every
radio sits behind. ESB (Nordic) is the reference backend; new radios are
**additive** — no edits to `lib/radio_proto`, `lib/radio_link`,
`lib/dongle_hub`, the device service `radio_link.c`, or the dongle `dongle.c`.

## The contract

A backend implements one or both roles and exports the matching const vtable:

- **Device / PTX** (`struct remappr_phy_dev_api remappr_phy_dev`) — the node.
- **Hub / PRX** (`struct remappr_phy_hub_api remappr_phy_hub`) — the dongle.

The reference ESB backend ships the two roles as two translation units
(`subsys/remappr/radio_link/phy_esb_dev.c` and
`app/dongle/src/phy_esb_hub.c`) because the dongle app does not link the
radio_link subsys library — mirror that split for a new radio.

Each vtable points at a `struct remappr_phy_caps`. Your PHY MUST satisfy the
semantic contract in the header: pipe == device identity (not in the packet),
hardware CRC (the proto carries none), base+prefix addressing with pipe 0 =
pairing/beacon, and `max_payload >= REMAPPR_RADIO_PKT_MAX`. The
`REMAPPR_PHY_ASSERT_CAPS()` macro enforces the static half at compile time —
pass it integer constant expressions (your caps macros), NOT struct-member
reads (C forbids those in `_Static_assert`).

## Steps

1. **Copy the template.** `subsys/remappr/radio_link/phy_mock.c` is a complete
   two-role backend. Copy it to `phy_<chip>_dev.c` and/or
   `app/dongle/src/phy_<chip>_hub.c` and replace the loopback bodies with your
   radio driver calls.
2. **Fill the caps** with your radio's real numbers and keep
   `REMAPPR_PHY_ASSERT_CAPS(<max_payload>, <num_pipes>, <addr_model>, <hw_crc>)`.
   If `hw_crc` is false or `max_payload` is too small, the build fails at the
   seam and tells you exactly what to fix (add a software CRC, or shrink the
   control payload).
3. **Add a Kconfig entry** to the `choice REMAPPR_RADIO_PHY` in
   `subsys/remappr/radio_link/Kconfig`: `config REMAPPR_RADIO_PHY_<CHIP>` that
   `select`s your driver's Kconfig symbol. Do **not** touch `CONFIG_ESB` — only
   the ESB entry selects it.
4. **Wire the source(s)** with one line each:
   `zephyr_library_sources_ifdef(CONFIG_REMAPPR_RADIO_PHY_<CHIP> phy_<chip>_dev.c)`
   in `subsys/remappr/radio_link/CMakeLists.txt` and/or
   `target_sources_ifdef(CONFIG_REMAPPR_RADIO_PHY_<CHIP> app PRIVATE src/phy_<chip>_hub.c)`
   in `app/dongle/CMakeLists.txt`.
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
