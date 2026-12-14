<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# PAW3395 motion sensor driver — plan v0.1

Status: **built 2026-10-16: the whole datasheet (§7 below), tracking on the
DK; rulings in §3.**
Rulings: the power-up table lives in the repo as data citing DS v0.8 §6.2 (the
repo will go public; the documents are public on the internet and no NDA was
signed); DPI is set in the sensor; motion sync off SOF is deferred. A Remappr-written
driver for the PixArt PAW3395DM-T6QU, behind the mouse image, first on the
nRF52840 DK. No code is taken from any third-party driver; those were read only
to cross-check hardware facts against the datasheet. Logic lands in `lib/` with
a `tests/<module>` suite first, the Zephyr glue in `drivers/input/` next, and the
mouse app last ([CONTRIBUTING](../../CONTRIBUTING.md)). No wire or table change.

## §0 Where things stand

- **The sensor tracks.** On the joystick DK (mouse image) it boots to
  "tracking" 0.5 s after reset, moves the cursor normally, and every register
  read back matches the datasheet (§7). An early 12-second capture looked like
  noise; it was taken hand-held, off the surface (hand tremor and lift), not a
  driver fault.
- **On a printed base (2026-10-16).** SQUAL 154-159 resting on the pad
  (103-109 hand-held), a clean 36 × 36 frame of the pad's weave. Lift
  calibration passed on the first run (VarA 0x0D, VarB 0x0C, VarC 0x30); the
  aided pass counted its 3000 bursts in about 3.5 s and kept them (no unique
  surface); `lift cal` read back every §7.5.2 register. Lift-off measured on
  card rails (about 0.78 mm a card, sliding): `lift 1` and `lift cal` stop
  tracking between 0.8 and 1.6 mm, `lift 2` between 1.6 and 2.3 mm, and
  nothing tracks from 2.3 mm. DPI over 100 mm along a ruler: X 807 at 800 and
  1592 at 1600 (within 1 %); Y read about 4 % low at both, likely the slide,
  to redo over a longer run. Reports run at 1000 per second with no errors
  (samples and reports equal) once reads were paced start to start (§2);
  before, 833.
- **Before:** a bring-up probe read Product_ID 0x51 and Inverse_Product_ID
  (0x5F) 0xAE over SPIM3 mode 3 at 2, 4 and 8 MHz, 32/32 clean, but nothing
  loaded the power-up register setting.
- **The mouse app** takes motion from any input device as `INPUT_REL_X`
  (sync false) then `INPUT_REL_Y` (sync true) (`app/mouse/src/main.c` input
  callback, 16-deep queue), scales it in software from `remappr,mouse`
  `native-cpi`, and paces reports to the set rate. The USB submit blocks for
  about one poll interval. Today motion comes only from the input shell.
- **No sensor driver** exists in the repo, Zephyr or NCS for this part. The
  architecture plan reserves `drivers/input/paw3395` (M9).

## §1 Hardware facts, and where they come from

Primary source: PixArt *PAW3395DM-T6QU Product Datasheet* v0.8 (13 Jan 2021,
11075EN) — the only register-level PixArt document found; it is marked
"PixArt Confidential". The v1.0 product brief and the LCSC v1.2 datasheet have
electrical and timing data only. Every fact below is checked against v0.8;
nothing here rests on third-party code alone.

- **SPI.** Mode 3, MSB first, SCLK ≤ 10 MHz. Read: address with bit 7 = 0,
  wait tSRAD 2 µs, clock the data. Write: address | 0x80, then the data.
  Between accesses tSWW / tSWR 5 µs after a write, tSRW / tSRR 2 µs after a
  read. NCS→SCLK 120 ns; SCLK→NCS 120 ns on a read. NCS must therefore stay low
  across the address, the tSRAD gap and the data — the driver drives NCS itself.
- **Power-on** (§6.1). Supplies up, ≥ 50 ms, NCS high→low, Power_Up_Reset
  (0x3A) ← 0x5A or an NRESET pulse (≥ 100 ns; same full reset), ≥ 5 ms, the
  power-up register setting (§6.2), then read 0x02..0x06 once.
- **Power-up register setting** (§6.2). 144 steps: register writes, several of
  them bank switches through 0x7F, then a poll of 0x6C every 1 ms (±1 %) for
  0x80, up to 60 reads, with a three-write fallback when it never comes, then a
  five-write tail. Mandatory: without it the IDs read but the sensor does not
  track. Any reset after it undoes it.
- **Motion burst** (§5.7). Lower NCS, send 0x16, wait tSRAD, read up to 12
  bytes: Motion, Observation, ΔX L/H, ΔY L/H, SQUAL, RawData_Sum, Max, Min,
  Shutter upper/lower. Raise NCS ≥ tBEXIT 500 ns. Deltas are 16-bit two's
  complement, low byte first.
- **Motion register** 0x02: bit 7 motion, bit 3 lifted, bits 1:0 run/rest.
  The MOTION pin is active low and level-held until the deltas are read.
- **Resolution.** RESOLUTION_X 0x48/0x49 and _Y 0x4A/0x4B = CPI / 50 − 1
  (0x0063 = 5000 default, 0x0207 = 26000 max), then SET_RESOLUTION 0x47 ← 0x01.
  Ripple control (0x5A bit 7) recommended from 9000 CPI.
- **Other knobs.** Performance modes (0x40, with mode tables in §7.3: high
  performance, low power, office, corded gaming), lift cut-off 1 mm / 2 mm
  (banked 0x0C4E plus a short sequence), axis control 0x5B (swap, invert X,
  invert Y), angle snap 0x56, rest-mode timing 0x77..0x7E, shutdown 0x3B.
- **Not confirmed by PixArt, left out:** a trailing 0x68 ← 0x01 ("step 145")
  seen in several third-party drivers; extra 0x22 writes after the poll in one
  other. Tried on hardware only if tracking misbehaves.

## §2 Shape

```
lib/paw3395/            pure C, no Zephyr: what to send and what it means
  seq.c                 power-up sequencer: step table → next action
  motion.c              burst decode, CPI encode, axis-control byte
  init_table.c          the §6.2 setting as data (see decision 1)
lib/paw3395/include/remappr/paw3395_proto.h   the lib's API (headers stay flat)
tests/paw3395/          native_sim ztest of all of the above
drivers/input/remappr_paw3395.c   Zephyr glue: SPI, NCS, MOTION, work items
drivers/input/include/remappr/paw3395.h         runtime setters for the app
dts/bindings/input/pixart,paw3395.yaml
tests/paw3395_driver/   native_sim, spi-emul fake sensor (as tests/radio_link_spi)
```

**Sequencer (lib).** The power-up setting is data: `{op, reg, val}` steps,
ops WRITE, DELAY_MS, POLL(reg, want, every_ms, max, fallback). A pure state
machine hands the driver one action at a time — write, read, wait, done,
failed — and takes the read value back. Tests walk it with a fake that answers
the poll on the first read, on the 60th, and never (fallback taken). The
driver never needs to know the table's contents.

**Decode (lib).** `remappr_paw3395_decode()` turns the 12 burst bytes into
`{dx, dy, motion, lifted, squal, shutter}`. `remappr_paw3395_res()` maps a CPI
to the register value (clamped 50..26000, rounded down to a 50 step) and says
whether ripple control applies. `remappr_paw3395_axis()` composes 0x5B from
swap / invert flags without disturbing its other bits.

**Driver (drivers/input).**
- Init is asynchronous on a delayable work item, so boot does not wait the
  ~50 ms + 144 steps + up to 60 ms of polling. NRESET pulse when the board
  wires it, else Power_Up_Reset; product ID checked (0x51) before the setting
  is loaded; refuse anything else (no PAW3950 until we have its facts).
- Each access drives NCS from the bus's `cs-gpios` entry by hand, with the
  datasheet gaps as `k_busy_wait`s.
- MOTION is a **level** interrupt (nRF port SENSE: no GPIOTE channel; the DK
  buttons already use four). The ISR masks it and queues a work item; the work
  does one burst read and, when moving and not lifted, reports
  `INPUT_REL_X` (sync false) and `INPUT_REL_Y` (sync true), then re-arms the
  interrupt **no sooner than one report period later**, counted start to
  start on a fixed timeline (an absolute deadline one period after the last
  read's slot; a quiet line starts a fresh one). Counted from the end of the
  read, the read time, tick rounding and a relative timeout's extra tick made
  1000 us about 1200 us (833 Hz on the DK). The sensor keeps
  summing deltas meanwhile, so nothing is lost and the app's 16-deep queue
  sees at most one sample per report. (Zephyr's paw32xx re-submits while the
  pin is held, which would overrun that queue behind the blocking USB submit.)
- Runtime setters in `drivers/input/include/remappr/paw3395.h`: CPI, and the read period
  (the mouse app's report-rate code calls it when the rate changes).

**Devicetree.** On the DK, the mouse overlay gains, on `&arduino_spi` (SPIM3):

```
paw3395: paw3395@0 {
	compatible = "pixart,paw3395";
	reg = <0>;
	spi-max-frequency = <8000000>;
	motion-gpios = <&gpio1 10 (GPIO_ACTIVE_LOW | GPIO_PULL_UP)>; /* D8 */
	reset-gpios = <&gpio1 11 GPIO_ACTIVE_LOW>;                    /* D9 */
	zephyr,axis-x = <INPUT_REL_X>;
	zephyr,axis-y = <INPUT_REL_Y>;
};
```

`cs-gpios` stays the board's D10. Binding properties: `motion-gpios`
(required), `reset-gpios`, `res-cpi` (default 1600), `swap-xy`, `invert-x`,
`invert-y` (board mounting, applied in the sensor), `performance-mode`
(high-performance | low-power | office | corded-gaming; default high
performance), `lift-height-2mm`, `angle-snap`. The user's swap / invert stays in
the app's motion settings, on top. The compatible names the hardware; should
Zephyr ever ship its own, we move to it.

## §3 Decisions (ruled 2026-10-15: 1a, 2a, 3 deferred)

1. **Where the power-up table lives.** It is 144 steps of PixArt data from a
   datasheet stamped "Confidential … shall not be reproduced". The repo is
   private today and Apache-2.0. Options:
   - **(a, ruled)** `lib/paw3395/init_table.c` in the repo, as data in our
     own form, citing DS v0.8 §6.2. Stays when the repo goes public.
   - **(b)** keep it out of git: a git-ignored `init_table.c` generated from
     your copy of the datasheet; without it the driver builds, logs "no
     power-up table" and does not track. Safe for a public repo, one manual
     step per checkout and in CI.
   (Several MIT projects publish the same table; that does not change what the
   datasheet says.)
2. **DPI in hardware or in software.**
   - **(a, ruled)** the sensor runs at the DPI in force: the mouse app
     calls the CPI setter on every DPI change (stage, sniper, SET_DPI) and sets
     its software scale to 1:1. Native PixArt steps of 50, up to 26000.
   - **(b)** the sensor stays at a fixed `res-cpi` equal to `native-cpi`, and
     the app keeps scaling in software as today. No app change, but scaling up
     past `res-cpi` loses precision.
   Either way `cpi-max` in the DK's `remappr,mouse` node rises from 3200 to
   the sensor's 26000 (and its step to 50) — a board value, not a wire change.
3. **Motion sync off USB SOF** (architecture plan "Motion Sync") — **deferred**
   (ruled): there is no SOF hook in the HID stack yet. v1 reads on
   MOTION, paced to the report period. SOF lead-time scheduling is a later,
   separate change.

## §4 Steps

1. `lib/paw3395` + `tests/paw3395`: sequencer, decode, CPI, axis — tests first.
2. Binding + `drivers/input/remappr_paw3395.c` + Kconfig/CMake (the
   kbd-matrix pattern: default y on `DT_HAS_PIXART_PAW3395_ENABLED`, select SPI).
3. `tests/paw3395_driver`: spi-emul fake sensor — init walks the table and the
   poll, a burst yields one REL_X/REL_Y pair, a held MOTION line yields one
   sample per period, a wrong product ID yields nothing.
4. Mouse app: DK overlay node; per decision 2, the CPI hook in `mouse_config.c`
   and the 1:1 scale; the read-period hook in `mouse_rate.c`.
5. Hardware, on the joystick DK (`--dev-id 1050257535`), mouse image over USB:
   cursor moves; axis signs (the datasheet's +Y points at the buttons, HID's
   +Y down — expect `invert-y`); SQUAL and lift on a pad; DPI 400 / 1600 /
   26000 by cursor travel; 1000 Hz with no "queue full" drops; then the radio
   image through the dongle.

Gates: twister (new suites), the mouse built for native_sim and the DK,
`control_cli` unchanged (no wire change).

## §5 Later, not in v1

Motion sync off SOF / the radio slot; using rest and shutdown for battery
(architecture plan "Sensor wake", ≤ 2 ms wired / ≤ 10 ms wireless first event
— the driver has both, the radio image does not drive them yet); the sensor's
settings (mode, lift and its calibration, angle snap and tune, rest timings),
SQUAL and the RawData frame in the app (a TBL_MOUSE / diagnostics change, so
a wire change — today they are driver calls and the bench shell); PAW3950
(product ID differs; needs its facts).

## §6 Bench note

The joystick image and the mouse image share the DK's config slots: a mouse
config push can evict the joystick's. Restore the joystick with
`make_joystick_blob.py` + `push` afterwards (its calibration lives apart and
survives).

The DK's J-Link OB dropped about one byte in twenty of the shell's output
(no `frame` dump came through whole) until its mass-storage drive was turned
off: `MSDDisable` in `JLinkExe -SelectEmuBySN <serial>`, then a replug of the
debug USB (`MSDEnable` undoes it).

The Motion register's lift bit has hysteresis: held still near the cut-off it
keeps the state it had (set down from the air, it stays lifted), and a lift
setting change starts it on the surface. Lift-off is therefore measured while
sliding, on spacer rails either side of the lens, not resting on stacks.

## §7 Datasheet coverage

Every section of the PAW3395DM-T6QU datasheet v0.8 that firmware can act on,
where it lives, and what checks it. "lib" is `lib/paw3395` (pure, tested in
`tests/paw3395`), "driver" `drivers/input/remappr_paw3395.c` (tested in
`tests/paw3395_driver`, burst and register-read builds), "API" a call in
`drivers/input/include/remappr/paw3395.h`, "shell" a `paw3395 …` bench command
(`tests/hil/mouse/shell.conf`), "DT" a `pixart,paw3395` property.

| Datasheet | What | Where | Checked |
|---|---|---|---|
| §2.4, §5.1-5.6 | SPI mode 3, ≤ 10 MHz, tSRAD 2 µs, tSWW/tSWR 5 µs, tSRW/tSRR 2 µs, NCS→SCLK, write NCS hold 1 µs | driver bus layer, constants in lib header; `spi-max-frequency` build-asserted | DK: IDs, reads and writes |
| §5.2, MOTION_CTRL | MOTION level interrupt; polarity (MOT_Set) from the `motion-gpios` flags | driver, `motion_ctrl_steps` | lib, driver |
| §5.7, §7.5.1.1 | Motion burst, 12 bytes (15 with SQUAL2), tBEXIT | driver `paw_burst`, lib `decode` | lib, driver, DK |
| §8.2 Motion | Register procedure: Motion, the deltas in order, Shutter upper before lower | driver, `CONFIG_REMAPPR_PAW3395_MOTION_REGISTERS` | driver (second build) |
| §6.1 | Power-on: 50 ms, NCS high→low (on the CS line), Power_Up_Reset or NRESET, 5 ms, the setting, read 0x02-0x06 | driver stages, `setup_steps` | driver, DK boot |
| §6.2 | The 144-step setting; 0x6C poll at a precise 1 ms (spun), 60 reads, fallback | lib `tables.c`, sequencer | lib (position-weighted sum + spots), DK ("tracking"; rest registers read the post-setting defaults) |
| §6.3 | NRESET pulse ≥ 100 ns | driver | DK |
| §7.1 | RawData grab: 36 × 36 7-bit pixels; Performance restored from Var_Mode (§8.3) | lib tables, API `grab_frame`, shell `frame` | lib, driver, DK |
| §7.2 | Shutdown (0x3B), wake = power-up from step 2 | API `shutdown` / `wake`, shell | lib, driver, DK |
| §7.3 | High performance, low power, office, corded gaming; 0x40 bits kept | lib tables, API `set_mode`, DT `performance-mode` | lib, driver, DK |
| §7.4 | Universal lift 1 / 2 mm (Lift_Config 0x0C4E) | API `set_lift`, DT `lift-height-2mm` | lib, driver, DK |
| §7.5.1 | Manual lift calibration: start, stop, status poll, pass / fail tables, VarA-C | lib tables, API `lift_cal_start` / `_stop`, shell `liftcal` | lib (as printed), driver, DK |
| §7.5.1.1 | Firmware-aided calibration: 3000 moving bursts, SQUAL2 ratio, unique surface | lib `liftcal.c`, API `lift_cal_aid` | lib, driver, DK |
| §7.5.2 / §7.5.3 | Enable / disable the calibrated setting | lib tables, API `set_lift(CALIBRATED)`, DT `lift-calibration` | lib (as printed), driver, DK (registers read back; lift-off on rails, §0) |
| §7.6, §8.2 0x77-0x7E | Rest timings and multipliers, ms ↔ registers | lib `rest.c`, API `set_rest` / `get_rest`, DT `*-ms` | lib (datasheet defaults decode exactly), driver, DK |
| §8.2 Performance | AWAKE (rest modes off) | API `set_awake`, DT `force-awake` | lib, driver, DK |
| §8.2 Resolution | X and Y, 50-26000 in 50s, RES_MOD separate, SET_RESOLUTION; ripple from 9000 | lib, API `set_cpi` / `set_cpi_xy`, DT `res-cpi` / `res-cpi-y` | lib, driver, DK |
| §8.2 Angle snap / tune | 0x56 EN; 0x0577 signed degrees ±30, 0x0578 EN | API, DT `angle-snap` / `angle-tune` | lib, driver, DK |
| §8.2 Axis_Control | Swap / invert, written absolutely from the power-up 0x40 | API `set_axis`, DT | lib, driver, DK |
| §8.2 SQUAL, RawData_Sum, Max/Min, Shutter | Decoded per read; features = SQUAL × 4, average pixel | lib, API `sample` / `get_stats`, shell `stats`, `CONFIG_REMAPPR_PAW3395_DIAG_MS` log | lib, driver, DK |
| §8.2 Chip_Observation | Clear, wait Tdly_obs (Rest3 period + 10 %), expect 0xB7 / 0xBF; optional periodic check reloads the sensor | API `observe`, `CONFIG_REMAPPR_PAW3395_HEALTH_S` | lib, driver, DK |
| §8.1 note 2, §8.3 | Banked registers; read-modify-write of reserved bits | sequencer SET_BITS, API `reg_read` / `reg_write` | lib, driver, DK |
| §8.2 Product / Revision / Inverse ID | ID check with retries; IDs kept | driver, API `get_ids` | driver, DK |

Not firmware: §1 (overview), §2.1-2.3 and §2.5 (ratings, supplies, currents),
§3 (mechanics, lens, packing) and §4 (reference schematic) — board design; the
binding repeats the supply, MISO pull-up and LED notes.

Where the datasheet is ambiguous, the driver follows the reading noted in the
code: RES_MOD at bit 1 (the field row and the 0x02 default), the §7.5.1
failure path's 0x4E write in the bank still selected (as printed), and §7.1
step 12 restoring the saved Performance instead of writing 0x00.

