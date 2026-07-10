# Wireless family slot: Espressif ESP32

**Status: empty slot — no backend yet.** The config symbol
`REMAPPR_WIRELESS_FAMILY_ESP32` is declared (see `../Kconfig`) but is
unselectable until this slot is filled (it `depends on REMAPPR_WIRELESS_HW_ESP32`,
which stays `n`).

ESP32 has no ESB-class proprietary 2.4 GHz PHY, so a real port would target
**ESP-NOW** or **802.15.4**. Note the `radio_phy.h` semantic contract: pipe ==
device identity, hardware CRC, base+prefix addressing, `max_payload >=
REMAPPR_RADIO_PKT_MAX` — a PHY lacking any of these must emulate it or the proto
must be extended.

To fill this slot, follow `docs/dev/adding-a-wireless-family.md`:
1. Add `phy_esp32_dev.c` / `phy_esp32_hub.c` here implementing the `radio_phy.h`
   vtables (copy `../mock/phy_mock.c` as the template).
2. Add `wireless_esp32.c` exporting a `remappr_wireless_family` descriptor.
3. Add `Kconfig.family` here (define `REMAPPR_RADIO_PHY_ESP32`, flip
   `REMAPPR_WIRELESS_HW_ESP32` to `y`) and `rsource` it from `../Kconfig`.
4. Add the source lines to `../CMakeLists.txt` and an arm to the selector ladder
   in `../wireless.c`.
5. Crypto: the stack uses PSA (portable) — reuse it, or add an ESP32 crypto
   backend here if PSA is unavailable on the target.
