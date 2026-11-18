# nrf52840_test — single-MCU Remappr node

Remappr port of the external-firmware board [Wolffyx/nrf52840_test](https://github.com/Wolffyx/nrf52840_test):
a 14-key macropad (4×4 matrix, col2row) with WS2812 underglow on a nice_nano_v2-class
nRF52840 module. Runs **standalone on one chip** — USB HID keyboard + vendor-HID control
interface + per-key RGB — with no node bus and no 2.4 GHz radio.

## Hardware

| Function | Pin(s) |
|----------|--------|
| Matrix rows (in, pull-down, active-high) | P1.15, P1.13, P0.09, P0.10 |
| Matrix cols (out, active-high strobe)    | P0.31, P0.29, P0.02, P1.11 |
| WS2812 data (SPIM3 MOSI)                 | P0.06 (14 LEDs, GRB) |
| Status LED (alive blink)                 | P0.15 (onboard) |

Layout (row,col → key): `1 2 3 / Q W E / A S D F / Z X C V`.

## Build & flash

The target is `promicro_nrf52840/nrf52840/uf2` — its Adafruit UF2 (SoftDevice-v6)
flash map matches the nice_nano_v2, so the output `.uf2` drops onto the bootloader drive.

```sh
cd <workspace>            # the west workspace, not this repo
source .venv/bin/activate
export ZEPHYR_BASE=$PWD/zephyr
west build -p always -b promicro_nrf52840/nrf52840/uf2 \
    remappr-firmware/app/remappr -d build/nn \
    -- -DFILE_SUFFIX=keyboard -Dremappr_SHIELD=nrf52840_test
```

Output: `build/nn/remappr/zephyr/zephyr.uf2`.
Double-tap the reset button → a `NICENANO` USB drive appears → copy the `.uf2` onto it.
The board reboots into firmware.

## What to expect

- **Typing**: the 14 keys type `1 2 3 / Q W E / A S D F / Z X C V` over USB.
- **RGB**: the strip shows a scrolling rainbow on boot (default effect). Pushing a
  config blob with a per-key RGB table (TBL_RGB) overrides it for the active layer.
- **No USB serial console**: the HID device owns the USB controller, so the CDC-ACM
  console is disabled. Use an SWD/RTT probe if you need logs.

> Notes: pins are raw SoC references, so the shield works on any nRF52840 board.
> A dedicated `nice_nano_v2` board definition is not in the workspace; `promicro/uf2`
> is the maintained drop-in equivalent.
