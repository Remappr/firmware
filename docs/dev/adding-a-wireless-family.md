# Adding a wireless MCU family

The 2.4 GHz stack is partitioned by **MCU vendor family** under
`subsys/remappr/wireless/<family>/`. A family is the coherent bundle of one
vendor's radio backends — the device/hub PHY (behind `subsys/remappr/wireless/include/remappr/radio_phy.h`),
its coprocessor transport, and its crypto if it can't use PSA. Exactly one family
is compiled into an image, chosen by the `REMAPPR_WIRELESS_MCU_FAMILY` Kconfig
choice. **The dongle follows the same family as its nodes** — the choice drives
both ends.

This layer sits **above** the PHY-HAL. If you are adding a single radio to the
existing Nordic tooling, you usually want the PHY-backend guide
(`adding-a-radio-backend.md`); come here when the radio belongs to a *new vendor
family* (ESP32, STM32WB, Realtek, NXP, …) that needs its own folder, family knob,
and — on a non-Nordic main MCU — its own coproc transport.

## Compile-time, not runtime

Selection is compile-time on purpose. Linking five vendors' radio stacks into one
image to switch at runtime is wrong for firmware, so `wireless.c` resolves the
one linked family with a preprocessor ladder and only that family's translation
units are built. `remappr_wireless_family()` returns a thin const descriptor
(`struct remappr_wireless_family`) for bring-up logging, diagnostics and
capabilities — it does not dispatch. The real per-role dispatch stays the
`remappr_phy_dev` / `remappr_phy_hub` vtables from the PHY-HAL.

## Layout

```
subsys/remappr/wireless/
  Kconfig              # the family choice + the REMAPPR_WIRELESS umbrella
  wireless.c           # the family switch (#if ladder) + bring-up log
  nordic/              # the reference family (ESB)
    Kconfig.family     #   REMAPPR_RADIO_PHY_ESB + folded ESB driver defaults
    phy_esb_dev.c      #   device/PTX PHY  (node + coprocessor)
    phy_esb_hub.c      #   hub/PRX PHY     (dongle)
    phy_esb_common.h esb_phy_caps.h
    wireless_nordic.c  #   the family descriptor
  mock/                # the "none" family — native_sim loopback template
    Kconfig.family phy_mock.c
  esp32/ stm32wb/ realtek/ nxp/   # declared slots (README + a gated choice arm)
```

`subsys/remappr/wireless/include/remappr/wireless.h` declares the descriptor and accessor. The umbrella
`CONFIG_REMAPPR_WIRELESS` gates `add_subdirectory(remappr/wireless)` in
`subsys/CMakeLists.txt`, so the lib builds on the node, the coprocessor **and**
the dongle; role Kconfig (`REMAPPR_RADIO_LINK_SVC` vs `REMAPPR_DONGLE_HUB`) keeps
the device PHY out of the dongle and the hub PHY out of the nodes.

## Why the choice is safe on native_sim

The choice **defaults to `NONE`** and only the `NORDIC` arm `select`s the ESB
driver. `NONE` selects nothing vendor-specific, so native_sim / wired / BLE-only
builds pull no radio driver. (A `choice` that hard-`select`ed ESB previously
broke native_sim: a `DONGLE_HUB` build there y-selected `NRFX_GPPI` with unmet
`HAS_NRFX`.) **Always set the family in a real board's `.conf`, never in a shared
`prj.conf`.** A non-Nordic main MCU driving a Nordic coprocessor over SPI
(`REMAPPR_RADIO_SPI`) correctly stays `family=none` — the radio lives on the
coprocessor.

## Filling a slot

The four non-Nordic families are **declared but unselectable**: their config
symbols exist (so the family is "declared", greppable, documented) but each
`depends on REMAPPR_WIRELESS_HW_<X>`, a hidden gate that stays `n` until you flip
it. To fill `esp32/` (same shape for the others):

1. **PHY backend(s).** Copy `mock/phy_mock.c` to `esp32/phy_esp32_dev.c` and/or
   `esp32/phy_esp32_hub.c` and implement the `radio_phy.h` vtables against your
   radio driver. Honour the semantic contract (pipe == device identity, hardware
   CRC, base+prefix addressing, `max_payload >= REMAPPR_RADIO_PKT_MAX`) and keep
   `REMAPPR_PHY_ASSERT_CAPS(...)`. See `adding-a-radio-backend.md` for the PHY
   details — that guide's per-file steps now point at `wireless/<family>/`.
2. **Descriptor.** Add `esp32/wireless_esp32.c` exporting
   `const struct remappr_wireless_family remappr_wireless_family_esp32`
   (`.name = "esp32"`, `.phy = "esp-now"`, roles from `IS_ENABLED(...)`).
3. **Kconfig.** Add `esp32/Kconfig.family` defining `REMAPPR_RADIO_PHY_ESP32`
   and flipping `REMAPPR_WIRELESS_HW_ESP32` to `y` (this makes the family arm
   selectable). `rsource` it from `wireless/Kconfig`. Have the family arm
   `select` your driver + any clock/payload knobs so a board sets one knob.
4. **CMake.** Add the source lines to `wireless/CMakeLists.txt`, role-gated like
   the Nordic ones.
5. **Selector.** Add an `#elif defined(CONFIG_REMAPPR_WIRELESS_FAMILY_ESP32)` arm
   to the ladder in `wireless.c`.
6. **Crypto.** The stack uses PSA (portable — `lib/crypto_core`,
   `lib/radio_crypto`). Reuse it. Only add a family crypto backend if PSA is
   unavailable on the target.
7. **Dongle.** No dongle-app change: its hub PHY builds from
   `wireless/<family>/` via `REMAPPR_DONGLE_HUB`, so selecting the family on the
   dongle board gives it the matching hub.

## Verifying

- the `dongle` preset on `native_sim` must stay boot-log only (family=none, no ESB/NRFX).
- A board `.conf` with only `CONFIG_REMAPPR_WIRELESS_FAMILY_<X>=y` must resolve
  the whole driver bundle — check the generated `.config`.
- `tests/radio_phy` (the PHY conformance suite) compiles `mock/phy_mock.c`.
