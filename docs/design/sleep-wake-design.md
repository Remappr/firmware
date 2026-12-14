# Design: device sleep, instant wake, battery display (2026-10-23)

Requirements: the user decisions recorded 2026-10-23. Everything configurable per
device; generic + descriptor-driven (no per-part lists); wire changes need user OK.

## What exists (survey 2026-10-23)
- No PM anywhere: no Zephyr PM, no idle timers. `&softoff` = sys_poweroff without a wake source.
- PAW3395: MOTION level IRQ, rest modes as ADVANCED part settings, shutdown()/wake() (shutdown disarms MOTION).
- Keyboard matrix: polling only (STM32U5 shared EXTI), poll period settable. gpio-keys / gpio-qdec / analog-axis:
  stock Zephyr, no suspend wired.
- Part API ops: ready/get/set (+run/status/metrics/results/suggest). No power op, no wake capability.
- Outputs: RGB + OLED are modules (module.h init/start/stop); RGB has set/brightness/current; OLED has no
  blank/contrast API; status LEDs are a SYS_INIT service with fact setters only. None are parts yet (P6).
- Radio node: one service thread; state (session, epoch offset, map) in RAM; no stop/sleep API; wake today =
  SEARCHING -> SESSION -> LINKED. Auto-forget after 32 unanswered resumes (to remove).
- Battery: lib (fuel gauge / ADC divider / none), no charging detection, no central sampler; radio reports SoC
  every 60 s (REPORT_BATTERY 0x0A, 1 byte); dongle roster byte; BLE BAS; GET_DIAGNOSTICS carries SoC.
  Client NodeView drops battery; Remappr client has no battery facade; app currently shows battery only for legacy targets.

## Architecture

### 1. Power core (firmware, generic)
- `lib/power/` pure state machine (native_sim tested): levels ACTIVE -> IDLE -> SLEEP -> OFF, driven by
  `activity()` and `tick(now)`; timeouts per level from settings (0 = never); "on external power" can use its
  own set (e.g. never sleep on USB). Emits level changes.
- `subsys/remappr/power/`: owns the timer, gets activity from the input path (one hook where every input
  event already passes), applies a level to every registered part and module, and to the radio.
- Settings: new config table TBL_POWER (W1) + live PART-style settings so the app edits them like the rest.

### 2. Parts follow the level (generic)
- New optional Part op `power(dev, level)`; a part without it is untouched. Each part decides what a level
  means for its hardware:
  - PAW3395: IDLE = its rest modes; SLEEP = deepest rest with MOTION armed (not shutdown, so it can wake us);
    OFF = shutdown.
  - Matrix: SLEEP = all columns driven + rows as wake interrupts where the SoC allows (nRF GPIO sense);
    where it does not (STM32U5 shared EXTI) = slow poll — the part declares its wake latency.
  - Encoder / gpio-keys / axes: Zephyr PM suspend, or interrupt-only.
  - Outputs (RGB, LEDs, OLED, status LEDs) become parts (finishes P6 for these): their descriptor carries an
    "In sleep" ENUM setting (off / dim / on; per part, per channel where it applies). Restored on wake.
- Wake capability = new descriptor flag "can wake the device" (+ declared latency), so the app shows which
  inputs wake and the core arms them. (W2)

### 3. Radio: no search, no handshake, instant first packet
- Sleep keeps RAM: session keys + counters, hop map, epoch offset, bond. Radio PHY off, thread parked.
- Wake: the waking event (motion delta / key edge) is queued, the node predicts the dwell channel from the kept
  epoch offset (32 kHz drift ~20-50 ppm << 32 ms dwell for minutes of sleep) and sends the sealed input frame at
  once — the dongle holds PRX on the dwell channel between beacons, so it is heard without waiting for a slot;
  ESB retries, then the neighbouring dwell channel, then normal resync. Target < 10 ms, expect ~1-3 ms.
- Priority: master + mice send immediately; other nodes add a small random backoff when they wake at once.
- Long idle OFF (system OFF): wake = reboot -> remembered channels (~0.1-1 s) + 2-frame session resume.
- Sticky bond: remove the 32-unanswered-resume auto re-arm; keep retrying with back-off. Dongle-side forget
  (sealed REVOKE) still drops the bond (user-confirmed). No wire change for any of this.

### 4. Battery as a part
- Battery part (class battery): metrics level %, mV, charging; settings: low threshold %, report interval,
  "show on device" (off / on demand / when low), per indicator part. Charging detection added generically
  (`charging-gpios` / gauge status in the battery binding).
- One sampler (the part) feeds radio report, BLE BAS, diagnostics.
- Radio: REPORT_BATTERY carries a flags byte (charging) after the SoC; roster gets a charging bit (W3).
- On-device: OLED battery widget drawn by firmware; LED pattern via the status-LED / RGB parts; both chosen by
  settings, shown on demand (a behavior/key) and when below the threshold.

### 5. Client + app
- Client: NodeView.battery {level, charging}; battery from the part metrics for direct devices; TBL_POWER
  compiler + parser; Part power/wake fields.
- App: Power section in device settings (idle/sleep/off times, on-USB behaviour); per-part "In sleep" options
  appear from descriptors in the existing part settings UI; battery in the dongle roster + device header; low-
  battery warning (toast + badge) using the device's threshold.

## Wire changes (need OK)
- W1 TBL_POWER = 30: {u16 set, u8 flags, u8 rsvd, u32 idle_ms, u32 sleep_ms, u32 off_ms, + same three for
  external power}; set-mask + skip-trailing like TBL_RADIO/TBL_DONGLE.
- W2 Part registry additions: setting ids SLEEP_MODE (enum off/dim/on), BATTERY_LOW_PCT, BATTERY_SHOW,
  BATTERY_REPORT_S, IDLE/SLEEP/OFF timeouts (live edit); part classes for battery / LED / display if missing;
  a descriptor flag bit "wake source" + wake latency in the PART describe reply. PART v1 is frozen: use a spare
  flag bit / appended byte the v1 parser already skips, or ns_version 2 — to check against docs/protocols/part-wire-v1.md.
- W3 REPORT_BATTERY payload: + u8 flags (bit0 charging), old dongles read byte 0 only; roster node flags
  NODE_F_CHARGING 0x10 (old clients ignore unknown bits).
- No beacon / pairing / session change.

## Phases (each: tests + HW check + commit/push feat/all-devices)
1. Power core + TBL_POWER + Part power op + radio sleep/instant wake + sticky bond; PAW3395 + matrix wake.
   HW: mouse wake latency, keyboard rig wake, sleep entry/exit, nothing lost.
2. Output parts (RGB, OLED, status LEDs) with "In sleep" settings; OLED blank/contrast.
3. Battery part: charging detect, thresholds, report flags, OLED widget + LED pattern, roster bit.
4. Client + app: power settings, battery in roster/header, low-battery warning.
5. System OFF tier with GPIO wake; current measurements per device.

## Open questions
- STM32U5 matrix (rig) cannot interrupt-wake: accept slow poll in SLEEP (latency = poll period, e.g. 10 ms)?
- "Dim": one dim level setting per output part (default 20 %), or a % per part?
- Defaults on external (USB) power: never sleep the radio / outputs, or same timers?
- Default timeouts (proposal: idle 5 s, sleep 5 min, off never on USB / 2 h on battery).

## User answers (2026-10-23)
1. STM32U5 slow poll 10 ms in sleep is OK; faster if possible. Plan: the matrix driver decides at build time
   from devicetree: if every column (input) pin has its own EXTI line not used by another interrupt pin, sleep =
   interrupt wake (~instant); else poll (10 ms default, a setting). Rig inputs: PF15, PE13, PF14, PA2 — lines
   15/13/14/2; PC13 (B1) and PC2 (BACK) share 13/2 but are polled gpio-keys (fine); still to check the
   coprocessor DATA_READY interrupt line.
2. "Dim" explained to user (lower brightness in sleep instead of off) — awaiting whether to keep it.
3. On USB power: NO timers at all — nothing sleeps while external power is present (needs VBUS detect).
   Drop the separate on-USB timer set from TBL_POWER.
4. Battery: idle 5 s, sleep 5 min accepted. Power-off tier: user unsure -> explained wake = press a key /
   move the mouse (reboot ~0.1-1 s); proposed default "never" since sleep already costs only µA.
5. (follow-up) Dim KEPT as a setting: each LED / display part offers "In sleep: off / dim / on" plus a dim
   level %; the user picks per part after configuring. Power-off tier: setting, default never.
   User said "lets start" + answered all open questions -> phase 1 started 2026-10-23 with W1-W3 as written
   (minus the on-USB timer set: on external power nothing sleeps).
6. (follow-up) Default for every LED / display "In sleep" setting = off; dim / on only when the user picks it.

## Progress
- 2026-10-23 PHASE 1 DONE, fw ddadd8f pushed feat/all-devices: lib/power + subsys/remappr/power (input-event
  activity, VBUS / no-gauge = external = no sleep, Kconfig build defaults, TBL_POWER 30 via device_config +
  keyboard paths), Part power op + GET_IO WAKE bit7 / b = latency, PAW3395 rest_hold, matrix sleep scan
  (setting 0x33 "Sleep scan period", DT sleep-poll-period-ms 10), radio sleep/wake (PHY off, RAM state kept,
  drift learnt from beacons over 10 s windows, neighbour-dwell wake probe), sticky bond (resume back-off 1 s).
  Twister 1662/1662. HW mouse DK: wake->first ACKed frame 2.0-12.5 ms (short sleeps), 2.0-2.4 ms after ~3 min.
  Bench conf tests/hil/power/bench_sleep.conf (BATTERY_ONLY, idle 2 s, sleep 30 s); wakecheck.py in relay-tools.
  Not yet: interrupt-wake matrix on nRF, split-tier (coprocessor) radio sleep, master/mouse priority on
  simultaneous wake, OFF tier (P5), client/app TBL_POWER (P4). DK back on production mouse image.
- 2026-10-23 PHASE 2 DONE, fw 49f06c1 pushed feat/all-devices: registry SLEEP_MODE 0x50 (off/dim/on) +
  SLEEP_DIM_PCT 0x51 (default 20); lib/power output_pct + remappr_power_output; shared dimmable adapter
  <remappr/part_output.h> (REMAPPR_PART_OUTPUT_DEFINE); RGB part (off = black frame + render parked, dim scales
  pixels), OLED part (blank / contrast, CONFIG_REMAPPR_OLED_CONTRAST), Status LEDs part (channel per LED, off/on,
  tick stops when all dark). PART_MAX 8, CHANNELS_MAX 4 w/ status LEDs. Twister 1673/1673. HW rig 12/12
  (relay-tools/sleepout.py). Strip "off" = black only, strip rail still powered (ext-power cut not done).
- 2026-10-24 PHASE 3 DONE, fw 05d149f pushed feat/all-devices: subsys/remappr/battery (one sampler, listener
  section REMAPPR_BATTERY_LISTENER_DEFINE, battery part class 13: 0x60 LOW_PCT 15 / 0x61 REPORT_MS 60000 /
  0x62 SHOW never|on-demand|low(default); metrics 0x20 level, 0x21 mV, 0x22 charging), charging-gpios on
  remappr,battery (edge = sample now), low hysteresis 3 %, remind 10 min, low warning held while asleep and shown
  at wake. W3 CHANGED per user (2026-10-23): old dongles REJECT a 2-byte REPORT_BATTERY (exact length check), user
  chose "2 bytes, update dongle": dongle accepts 1 or 2 B, node sends {soc, flags}; LIST_NODES flag
  NODE_F_CHARGING 0x10. Displays: OLED "Batt 73% +"/"LOW" (12 chars = 10 px font), RGB gauge (>= 1 LED), status LED
  function "battery". Show-battery key = REMAPPR_SYS_BATTERY_SHOW (11). Radio/BLE take readings from the service
  (their _REPORT_S Kconfigs removed). Also fixed phase-1 latent bug: power_svc.h only included with radio link.
  Twister 1682/1682, dongle/joy/kb_dk/mouse build. HW rig 11/11 (relay-tools/battcheck.py + lowcheck.py;
  bench tests/hil/power/bench_battery* = A5 jumper as cell x1.3, BACK = charger, LD3 = battery LED).
  NOT HW-checked: 2-byte REPORT_BATTERY over the air (needs dongle reflash + mouse DK battery bench), split-tier
  (coprocessor) nodes send no battery at all (radio_link_spi has no battery path).
- 2026-10-24 RADIO BATTERY CHECK DONE, 4/4 PASS (fw 8bfbbbf pushed, feat/all-devices): mouse DK on the battery
  bench image -> dongle roster batt=100% (cell -> VDD), 100%+chg (charging -> GND), 99% (charging off), 0% (cell -> GND).
  Bench pins MOVED off the joystick wires: cell = P0.28 (AIN4, Arduino A2), charging = P0.29 (A3); P0.03/P0.04 are
  the joystick X/Y. Commit = bench overlay + control_cli list-nodes "+chg" (flag 0x10). Mouse DK restored to
  build_hil/mouse_sensor_radio/merged.hex (online; roster keeps the stale batt=0% from the bench, no battery in that
  image). Dongle on current fw. Rig still on build_rig_batt. Phase 3 COMPLETE incl. radio.
- 2026-10-24 PHASE 4 BUILT (client a55701a + app 59ac216, LOCAL on design/review-fixes per user, NOT pushed: that
  branch is local-only in both repos and shared with the design-review session, so a push would publish its work too).
  Client: registry 0x33/0x50/0x51/0x60-0x62 + metrics 0x20-0x22; SensorIo.wake {latencyMs} from GET_IO bit7; TBL_POWER
  30 (compilers/remappr/power.ts) for device docs (mouse + joystick `power`) and keymap node.power, schema ranges =
  power.h; POWER_FIELDS/powerTimeoutLabel; canonical battery_show (alias "battery") <-> BH_SYSTEM 11 + live picker kind
  remappr:battery "Show Battery"; NodeRecord.charging + NodeView.battery; devices/battery.ts (battery part helpers);
  BatteryState shared with WirelessStatus. App: features/battery (BatteryIndicator, useDeviceBattery 30 s poll: battery
  part else wireless, useLowBatteryWarnings toast once per low spell); battery on DeviceCard + rail header, roster
  dot/tooltip, DevicePicker, DongleLanding grid; nodes re-listed every 30 s; Power section (Dim / Sleep / Power off
  after) in mouse settings + DevicePowerPanel for the joystick; withSections keeps `power`. Gates: client 1383 + tsc,
  app 1901 + typecheck + lint.
  BROWSER-VERIFIED 2026-10-24 (chrome, [::1]:5175): demo Halo M2 card/rail "82%", tooltip, picker row; real dongle ->
  node grid red 0% (stale bench report), open mouse node -> card red 0% + red strip dot + toast "battery low"; Power
  section renders, Sleep 1 min stages (header Save), back to Default -> Saved (nothing written). Fix dd89657 = one
  percent format. Battery-part path (useDeviceBattery via SensorApi) not exercised: no image with a battery part on.
  HW-VERIFIED battery-part path 2026-10-24 (mouse DK on build_batt_mouse through the dongle, app in chrome): relayed
  getSensors lists battery:Battery (lowPct 15, show 2, report 10000 ms) + metrics; P0.28->VDD card 97-100% (part 99%
  4186 mV, roster agrees); +P0.29->GND green "100% · charging" (4211 mV, charging 1); P0.29 off + P0.28->GND red
  "0% · low" + toast again (charging ended the first low spell). DK restored to build_hil/mouse_sensor_radio after.
  NOT done / open: (needs the mouse DK battery bench image
  again), push (user's call), keyboard Power UI (keymap JSON only), firmware gap: mouse/joystick have no system sink
  for BATTERY_SHOW (only keyboard_node kb_sinks.c), so show-battery is not offered on mouse/joystick buttons.
- NEXT: phase 5 OFF tier.
- 2026-10-24 PHASE 5 DECISIONS (user): mouse wakes from OFF on buttons AND movement (PAW3395 deepest rest, MOTION
  armed as a level wake); STM32U5 rig stays at SLEEP (OFF only where the chip can wake from it, i.e. >= 1 armed wake
  input on a SENSE-capable SoC); no current measurements. W4 APPROVED: REMAPPR_CAP_POWER_OFF = 1u << 18 in the hw caps
  word, set at runtime when the device can wake from off. App: Power section only with CAP_BATTERY (bit 15),
  "Power off after" only with CAP_POWER_OFF.
- 2026-10-24 PHASE 5 DONE: fw bd3c4ba PUSHED feat/all-devices (power_off.c: system off where >= 1 wake input and no
  dead wake input; gpio-keys from DT + part arm_off_wake op (PAW3395 MOTION level/SENSE); CONFIG_REMAPPR_POWER_OFF
  needs HAS_POWEROFF + nordic,nrf-gpio; retry 1 s while an input is held; &softoff via remappr_power_svc_off_now;
  CAP_POWER_OFF bit 18 at run time; tests/part_off_wake 6/6, twister 1682/1682; builds mouse/joystick/dongle/kb DK/
  rig (rig: off disabled). HW mouse DK (bench_off.conf, off at 60 s): powered off with 4 buttons + sensor armed;
  button wake and motion-only wake both rebooted, radio link up 0.49-0.51 s after boot (relay-tools/offwake.py;
  its first run mis-scored 2/4 because the baseline was taken after Enter, fixed). Client 2f65d1f + app a03c3c0
  LOCAL on design/review-fixes (Capabilities.power from hw caps; Power section only with battery, "Power off after"
  only with bit 18): browser-verified both ways (battery bench image: 3 rows; radio image: no section).
  DK restored to rebuilt build_hil/mouse_sensor_radio (phase-5 fw; no battery -> never sleeps). Open: matrix
  arm_off_wake (nRF keyboards stay at sleep), STM32 WKUP pins (declined), current measurements (skipped).
  ALL PHASES (1-5) DONE.
- 2026-10-24 UNIVERSAL WAKE (user directive): power-off wake must work on chips with dedicated wake pins AND chips
  without (any-pin), universally, configured only by the board / chip devicetree. Design: a wake backend picked by
  the chip from DT (nordic,nrf-gpio = any pin via SENSE; st,stm32-pwr wkup-pin map = dedicated lines, one source
  per line, armed with STM32_GPIO_WKUP); every input reports its wake pins (gpio-keys, matrix sense lines with the
  drive lines held active, sensor IRQ); one plan assigns lines. User answers: STRICT by default (every wake input
  must wake, else no off), board DT may opt in to partial wake; a contested line goes to the board's DT pick, else
  first in DT order; HW test on the nucleo rig OK (st-flash rig keyboard only, never the coproc DK).
- 2026-10-24 UNIVERSAL WAKE DONE, fw b4b577c PUSHED feat/all-devices: include/remappr/{off_wake,wake_backend}.h;
  lib/power/off_wake_plan.c (pure, tests/off_wake_plan 6/6); backends subsys/remappr/power/wake_any_pin.c (nRF) +
  wake_stm32.c (PWR wkup map; board &pwr okay); part ops off_wake/prepare_off/cancel_off (replace arm_off_wake;
  matrix + PAW3395); remappr,power-off binding (partial-wake, wake-first-gpios); safe-boot alias button never a wake
  input (user chose; its wake press started safe mode = OLED never blanked: the "screen stays lit" bug); backends
  log a wake at boot where the chip can tell (STM32U5 loses WUF in shutdown: nothing). Twister 1688/1688.
  HW rig (STM32U5, build_rig_off = KB_EXTRA_CONF/DTC bench_off*): 7/7 (relay-tools/rigoff.py): "2 of 4 inputs";
  CONFIRM/PSH wake (radio 0.20 s), B1/BACK/matrix stay off, stays off untouched, OLED dark each sleep. First off
  right after st-flash reboots (ST-LINK debug state) -> replug USB before bench tests. HW mouse DK (nRF): 4/4
  (offwake.py), button + sensor-only wake, radio 0.50-0.52 s. Boards restored: DK build_hil/mouse_sensor_radio,
  rig build_rig (standard, no pwr node -> no power off), both online. Open: more chip backends (ESP32 RTC GPIO,
  NXP, SAM, Nuvoton...) when hardware is at hand; no current measurements.
- 2026-10-24 PUSHED (user chose): design/review-fixes in client (2f65d1f) + app (a03c3c0), new remote branches, includes the design-review session commits. No PR (user opens). Open: show-battery sink on mouse/joystick, keyboard Power UI, more wake backends.
- 2026-10-24 SHOW-BATTERY ON MOUSE/JOYSTICK DONE: fw 5d344c3 (SYSTEM kind admitted on mouse/joystick, remappr_personality_can_system narrows to BATTERY_SHOW, others UNSUPPORTED -> default; routers call remappr_battery_svc_show), twister 1689/1689; client 45d43ea on feat/remappr-firmware-improvements (batteryShow button action = SYSTEM kind 4 verb 11 record; catalog "Show battery" in Device group when hw caps battery or bound; shared id sys:battery). App unchanged (generic picker). HW mouse DK 3/3 (relay-tools/battshow.mts bind/clear + battshow.py). DK restored to build_hil/mouse_sensor_radio, binding cleared. Joystick not HW-checked. Integration: all 4 repos merged into feat/remappr-firmware-improvements (stale branches checked by content, all present/obsolete, skipped; dev not merged). Client/app work now lands on feat/remappr-firmware-improvements (worktrees in session scratchpad).
- 2026-10-24 BATTERY = ONE DT NODE + JOYSTICK SHOW-BATTERY HW + KEYBOARD POWER UI DONE. fw cd285e3: remappr,battery node is the only declaration (io-channels + output/full-ohms = ADC divider, or fuel-gauge = <&chip> any Zephyr fuel-gauge driver; charging-gpios, ocv-curve optional); node exists -> CONFIG_REMAPPR_BATTERY default y; source def_bool from dt_compat_any_has_prop (Kconfig var DT_COMPAT_REMAPPR_BATTERY, commas break $() args); chosen remappr,battery-adc/fuel-gauge + source choice removed; both set = BUILD_ASSERT; tests/battery_fuel_gauge (emulated SBS gauge; emul refuses 0 uA) ; twister 1690/1690. Joystick show-battery HW 3/3 (build_batt_joy = joystick + shell.conf + radio_local + bench_battery; DK Button 4 = position 3 on mouse AND joystick; bound over joystick USB pid 4 because relay timed out with host link on USB; roster keeps paired personality -> NODE=<id>). Wine hidraw leak hit again (killed winedevice with user OK). Keyboard Power: client dcd81f1 (RemapprServiceDeps.hwCaps -> capabilities.power), app 49bf4da (Power tool in device group, feature probe power = battery && supportsConfigEditing, PowerSettingsModal reuses PowerSection; clear stages power {} because setNode undefined = drop staged edit). HW rig (build_rig_batt): caps {battery:true,powerOff:false}, commit applied "Timeouts: idle 20000 sleep 120000", read back, clear back to defaults (relay-tools/kbpower.py). NOT browser-verified (user dev server runs the design/review-fixes checkout). Restored: DK = mouse_sensor_radio, rig = build_rig (old standard image). All pushed on feat/remappr-firmware-improvements (fw also feat/all-devices).
- 2026-10-24 Keyboard Power dialog BROWSER-VERIFIED (chrome, worktree dev server [::1]:5176, rig on build_rig_batt): Power tool in device group, Dim + Sleep rows (no Power off: rig cannot wake from off), Sleep 1 min -> rig "Timeouts: sleep 60000", reopen shows 1 min, Default -> back to 300000. Fixed dialog never closing (commit() resolves void, saveWithToast r undefined) app 6c05e7f pushed. Same never-close bug in 6 keyboard dialogs (Autocorrect, BehaviorDefs, ConditionalLayers, LinkProfile, NodeConfig, TimingDefaults) - offered to user. Rig left on build_rig_batt.
- 2026-10-24 keyboard battery display: keyboard service lacked the SENSOR facade, so useDeviceBattery never read the battery part; client 5013071 (deps.sensor via servesSensor/buildSensorApi on direct keyboards) -> browser shows rig "0%" red + low toast. Also app 9207f0b: 6 keyboard dialogs (Autocorrect, BehaviorDefs, ConditionalLayers, LinkProfile, NodeConfig, TimingDefaults) closed never after save (commit void); fixed same way. Behind-dongle keyboard node views still get no sensor (read-only views; roster battery covers them).
