# Wireless family slot: Realtek

**Status: empty slot — no backend yet.** The config symbol
`REMAPPR_WIRELESS_FAMILY_REALTEK` is declared (see `../Kconfig`) but is
unselectable until this slot is filled (it `depends on
REMAPPR_WIRELESS_HW_REALTEK`, which stays `n`).

A real Realtek port would target its **2.4 GHz proprietary** PHY. Mind the
`radio_phy.h` semantic contract (pipe == device identity, hardware CRC,
base+prefix addressing, `max_payload >= REMAPPR_RADIO_PKT_MAX`).

To fill this slot, follow `docs/dev/adding-a-wireless-family.md`:
1. Add `phy_realtek_dev.c` / `phy_realtek_hub.c` here implementing the
   `radio_phy.h` vtables (copy `../mock/phy_mock.c` as the template).
2. Add `wireless_realtek.c` exporting a `remappr_wireless_family` descriptor.
3. Add `Kconfig.family` here (define `REMAPPR_RADIO_PHY_REALTEK`, flip
   `REMAPPR_WIRELESS_HW_REALTEK` to `y`) and `rsource` it from `../Kconfig`.
4. Add the source lines to `../CMakeLists.txt` and an arm to the selector ladder
   in `../wireless.c`.
5. Crypto: the stack uses PSA (portable) — reuse it, or add a Realtek crypto
   backend here if PSA is unavailable on the target.
