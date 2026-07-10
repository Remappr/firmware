# Wireless family slot: STMicro STM32WB

**Status: empty slot — no backend yet.** The config symbol
`REMAPPR_WIRELESS_FAMILY_STM32WB` is declared (see `../Kconfig`) but is
unselectable until this slot is filled (it `depends on
REMAPPR_WIRELESS_HW_STM32WB`, which stays `n`).

A real STM32WB port would target its **2.4 GHz proprietary** stack or
**802.15.4**. Mind the `radio_phy.h` semantic contract (pipe == device identity,
hardware CRC, base+prefix addressing, `max_payload >= REMAPPR_RADIO_PKT_MAX`).

To fill this slot, follow `docs/dev/adding-a-wireless-family.md`:
1. Add `phy_stm32wb_dev.c` / `phy_stm32wb_hub.c` here implementing the
   `radio_phy.h` vtables (copy `../mock/phy_mock.c` as the template).
2. Add `wireless_stm32wb.c` exporting a `remappr_wireless_family` descriptor.
3. Add `Kconfig.family` here (define `REMAPPR_RADIO_PHY_STM32WB`, flip
   `REMAPPR_WIRELESS_HW_STM32WB` to `y`) and `rsource` it from `../Kconfig`.
4. Add the source lines to `../CMakeLists.txt` and an arm to the selector ladder
   in `../wireless.c`.
5. Crypto: the stack uses PSA (portable) — reuse it, or add an STM32WB crypto
   backend here if PSA is unavailable on the target.
