# Wireless family slot: NXP

**Status: empty slot — no backend yet.** The config symbol
`REMAPPR_WIRELESS_FAMILY_NXP` is declared (see `../Kconfig`) but is unselectable
until this slot is filled (it `depends on REMAPPR_WIRELESS_HW_NXP`, which stays
`n`).

A real NXP port would target its **2.4 GHz proprietary** stack or **802.15.4**.
Mind the `radio_phy.h` semantic contract (pipe == device identity, hardware CRC,
base+prefix addressing, `max_payload >= REMAPPR_RADIO_PKT_MAX`). Per the
directive, choosing NXP also drives the dongle to the NXP wireless stack — both
ends follow the family.

To fill this slot, follow `docs/dev/adding-a-wireless-family.md`:
1. Add `phy_nxp_dev.c` / `phy_nxp_hub.c` here implementing the `radio_phy.h`
   vtables (copy `../mock/phy_mock.c` as the template).
2. Add `wireless_nxp.c` exporting a `remappr_wireless_family` descriptor.
3. Add `Kconfig.family` here (define `REMAPPR_RADIO_PHY_NXP`, flip
   `REMAPPR_WIRELESS_HW_NXP` to `y`) and `rsource` it from `../Kconfig`.
4. Add the source lines to `../CMakeLists.txt` and an arm to the selector ladder
   in `../wireless.c`.
5. Crypto: the stack uses PSA (portable) — reuse it, or add an NXP crypto
   backend here if PSA is unavailable on the target.
