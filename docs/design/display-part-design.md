# Design: Display part P6 (multi-display, own content, host sync) — APPROVED 2026-11-12

User ask (2026-11-12): display part with brightness + invert + rotation, show user-chosen content on the screen,
"computer sync" while the Electron app is open, multi-display now.
Parent plan: [part-interface-design.md](part-interface-design.md) (P6 output parts). Wire spec to extend: fw `docs/protocols/part-wire-v1.md`.

## 0. Today (fw b86ae9a)

- `subsys/remappr/ui/oled/oled.c`: ONE display = chosen `zephyr,display`, Zephyr CFB (static single instance,
  `char_fb` in cfb.c -> cannot do two panels), 4 text slots from LIGHTING.SET_DISPLAY 0x34 (host) + a battery
  overlay. Kconfig hardcodes OLED_WIDTH_PX / ROW_PX / CONTRAST.
- `oled_part.c`: DISPLAY part (class 11) via REMAPPR_PART_OUTPUT_DEFINE: "In sleep" settings only, no GET_IO
  entry, no own settings.

## 1. Split (Part = hardware, personality/config = meaning)

| layer | owns | where |
|---|---|---|
| Display part (one per panel) | panel, frame buffer, brightness / invert / rotation, sleep dim, size (GET_IO) | `drivers/display/remappr_display_adapter.c` + `remappr,display.yaml` |
| Canvas lib | 1-bpp drawing (text, rect, bar, bitmap), rotation + invert at flush, pixel-format conversion | `lib/canvas/` (pure C, unit-tested) |
| Screen service | what each panel shows: widgets from the config (TBL_DISPLAY), device values, host values; legacy 4 slots | `subsys/remappr/ui/screen/` (replaces oled.c) |
| Host values | values the computer pushes (time, CPU, media...) with expiry | `subsys/remappr/host_values/` + HOST ns |

A new panel type = a Zephyr display driver (exists upstream) + one `remappr,display` node. Nothing else.

## 2. Firmware: Display part

**Binding** `dts/bindings/remappr/remappr,display.yaml` (include `remappr,part.yaml`, wiring only):
```
display:   phandle, required   # any Zephyr display driver node (sh1106, ssd1306, st7789v, ...)
```
plus the usual `remappr,setting-defaults` (e.g. `<REMAPPR_SENSOR_ROTATION 2>` for a panel mounted upside down).
One part per okay node (DT_FOREACH_STATUS_OKAY). Board with no `remappr,display` node but a chosen
`zephyr,display` -> one implicit part over it (existing boards + the OLED rig keep working unchanged).

**Descriptor** (per instance, built from DT): class 11 DISPLAY, name "Display", channels 1,
GET_IO `{kind 0x84 DISPLAY, first_ch 0, count 1, flags, a = width px, b = height px}` (panel's DT
`width`/`height`, physical, before rotation); flags bit0 COLOUR (pixel format not MONO*), bit1 TOUCH reserved.

**Settings** (new registry ids, append-only, no ns_version bump — §0 of part-wire-v1 allows it):
| id | name | type | applied by |
|---|---|---|---|
| 0x70 | BRIGHTNESS | INT % 1..100, default 100 | `display_set_brightness`, else `display_set_contrast` (pct of 255); a panel with neither keeps the value, unchanged |
| 0x71 | INVERT | BOOL, default 0 | canvas flush (every driver) |
| 0x72 | ROTATION | ENUM 0 = 0°, 1 = 90°, 2 = 180°, 3 = 270°, default 0 | canvas flush (software, every driver); 90/270 swap the logical w/h widgets see |
| 0x50/0x51 | SLEEP_MODE / SLEEP_DIM_PCT | as today | brightness × dim |
All ADVANCED except BRIGHTNESS. Rotation in software = works on SH1106/SSD1306 which refuse `set_orientation`.

**Frame buffer**: per part `w*h/8` bytes, 1-bpp (128×64 = 1 KiB). Colour panels draw the same 1-bpp canvas
with a fg/bg colour (band conversion, 1 row band at a time -> no full colour buffer). Kconfig
`REMAPPR_DISPLAY_FB_POOL` caps the total (default 2 KiB = two 128×64). Fonts: our own in `lib/canvas`
(6×8, 8×16; ASCII 0x20-0x7E), no CFB dependency.

**Part API**: no new op on the wire. Internally the screen service draws into each part's canvas and calls
`remappr_display_part_flush(idx)`.

## 3. Content: TBL_DISPLAY (config table id 31, version 1) — WIRE, needs OK

What each display shows is config (meaning), written by the app's display editor, saved with Save like the
keymap. Absent table = legacy layout (4 text lines from SET_DISPLAY + battery overlay) on part 0.
```
u8  page_count            ; total pages across all parts
u8  widget_count
u16 strings_len           ; string pool bytes
u16 bitmaps_len           ; bitmap pool bytes
u16 reserved (0)
repeat page_count (4 B):  u8 part, u8 first_widget, u8 widget_count, u8 flags (bit0 default page)
repeat widget_count (12 B):
  u8  kind                ; 1 TEXT, 2 VALUE, 3 BAR, 4 IMAGE, 5 CLOCK, 6 RECT
  u8  flags               ; bit0 invert, bits1-2 align (0 left, 1 centre, 2 right), bit3 frame
  u8  x, u8 y, u8 w, u8 h ; logical px (after rotation)
  u8  font                ; 0 small 6×8, 1 large 8×16
  u8  source              ; VALUE/BAR: §3.1 source id; CLOCK: format (0 HH:MM, 1 HH:MM:SS, 2 date)
  u16 arg                 ; TEXT: string offset; IMAGE: bitmap offset; VALUE: host key / layer etc.
  u16 arg2                ; TEXT: string len; BAR: max; IMAGE: w | h<<8
string pool (UTF-8 subset -> ASCII rendered, others '?'), bitmap pool (1-bpp rows, MSB first, row-padded)
```
Validated at VALIDATE_CONFIG: part exists + is DISPLAY, widget inside the logical panel, offsets inside pools.
Size: 32 widgets ≈ 400 B + pools; one 128×64 image = 1 KiB.

### 3.1 Value sources (registry, append-only)
0x01 ACTIVE_LAYER name, 0x02 BATTERY %, 0x03 CHARGING, 0x04 CONNECTION (USB / 2.4G / BT n), 0x05 CAPS LOCK,
0x06 NUM LOCK, 0x07 WPM (later), 0x08 DEVICE NAME, 0x40+k = HOST value key k (§4).
A page switch is a keymap action later (`display next page`), not in this step.

## 4. Host sync: HOST namespace 0x0B — WIRE, needs OK

Values the computer pushes while the app is connected; the device renders them locally (sync by state, not pixels).
| op | verb | arg | reply |
|---|---|---|---|
| 0x01 | GET_HOST_KEYS | — | u8 ver(=1), u8 n, n × u8 key (keys the stored pages use: the app only pushes those) |
| 0x02 | SET_HOST_VALUE (sealed) | u8 key, u8 type, u8 off, u8 total, data ≤ 20 B | — |
| 0x03 | CLEAR_HOST_VALUES (sealed) | — | — |

type 0 INT (i32), 1 TEXT (chunked by off/total, ≤ 64 B total), 2 TIME (u32 unix local seconds; device keeps
ticking from k_uptime). Every value expires `ttl` after its last set (Kconfig, default 5 s; TIME 24 h) -> widget
shows "--". Keys (registry): 0x01 TIME, 0x02 CPU %, 0x03 RAM %, 0x04 MEDIA_TITLE, 0x05 MEDIA_ARTIST,
0x06 VOLUME %, 0x07 NOTIFICATION, 0x10-0x1F user text slots (app-defined). Relays through the dongle like any
universal verb (node targets).

LIGHTING.SET_DISPLAY 0x34 stays (legacy 4 slots) for one release.

## 5. Client / app

- Client: registry ids 0x70-0x72 + source/key tables generated from fw headers; GET_IO DISPLAY parse (already
  generic); `DisplayApi` facade: `displays()` (parts + size + settings), compile/decode TBL_DISPLAY from a
  `display` section of the keymap document (`node.displays[]: {part, pages: [{widgets}]}`), `pushHostValues()`.
- App: "Display" panel in device settings: one canvas preview per display part (same widget model, drawn at
  1:1 px scale ×N), widget list editor (text / value / bar / image upload -> 1-bpp dither / clock), part
  settings (brightness, invert, rotation) via the generic part settings rows. Save = normal commit.
- Electron main: host-values service — every 1 s while a device with HOST keys is connected: time, CPU %
  (os.cpus deltas), RAM %, media title/artist + volume (Linux MPRIS over the existing dbus-next; mac/win later),
  user slots from the editor. Only keys the device asked for (GET_HOST_KEYS). Stops on disconnect / app close
  (values expire on the device by themselves).

## 6. Phases (each green: twister + client + app gates)

| D | what | wire | HW |
|---|---|---|---|
| 1 | canvas lib + display adapter + binding + implicit chosen part; oled.c draws through it (legacy slots); settings 0x70-0x72 | registry ids | OLED rig: rotation 0/180, invert, brightness |
| 2 | TBL_DISPLAY + screen service + device value sources | table 31 | rig: config with widgets |
| 3 | HOST ns + host values store + expiry | ns 0x0B | rig: control_cli host values |
| 4 | client: registry, DisplayApi, compiler/decoder, host push | — | node harness |
| 5 | app: display editor + preview + part settings; Electron host-values service | — | app on rig |
| 6 | multi-display HW: second panel on the rig | — | needs a 2nd panel |

## 7. Open questions

1. OK the wire: registry 0x70-0x72, TBL_DISPLAY id 31 layout (§3), HOST ns 0x0B (§4)?
2. Second panel for the multi-display HW test: which one do you have (another SH1106 / SSD1306 128×32 / colour TFT)?
3. First host values: time, CPU, RAM, media, volume, user text — anything to add or drop?

## 8. Decisions (user, 2026-11-12)
1. Wire approved as written (0x70-0x72, TBL_DISPLAY 31, HOST ns 0x0B). Build D1 -> D5 in order, commit + push each.
2. Multi-display: code + unit/native_sim only for now; user has a 2nd SH1106 128x64 but no breadboard yet -> HW later.
3. Host values first cut: time/date, CPU + RAM %, media title/artist + volume, user text slots.

## Progress
- 2026-11-12 D1 DONE + pushed (fw 23dba25 feat/all-devices, client 83a34bd design/review-fixes registry names); HW rig
  SH1106 10/10 (relay-tools/displaycheck.py; control_cli needs --pid 0x0001 for the rig). Details: `lib/ui/canvas` (canvas.c + own 5x7 font generated by
  tools/fonts/gen_font.py from tools/fonts/remappr_5x7.txt; pack to MONO vtiled/htiled + bytes-per-pixel; rotation
  coefficient table; tests/canvas 6/6), `subsys/remappr/ui/display_part` (+ subsys/remappr/ui/include/remappr/display_part.h,
  dts/bindings/remappr,display.yaml): one part per remappr,display node else chosen zephyr,display; settings
  0x70-0x72 + sleep; GET_IO DISPLAY w x h; one lock + shared band buffer; begin/end + redraw listener;
  part_output gained apply_to/user. OLED service draws via display parts (CFB + oled_part.c + OLED_ROW/WIDTH/
  CONTRAST Kconfigs gone; DISPLAY_PART_FULL replaces CONTRAST). tests/display_part 5/5 (two dummy-dc panels).
  Rig image builds (build_disp). GET_IO flags bit0 COLOUR not set yet (desc is const; left 0).
- 2026-11-12 D2 DONE + pushed fw 93e73f2 (HW rig 4/4, relay-tools/displaypage.py; rig config now v66 = v61 content): config-consumer registry (subsys/remappr/config_consumer/include/remappr/config_consumer.h, keyboard store gate + activation +
  device_config walk it; new tables need no edit there); TBL_DISPLAY view/check in lib/config_blob/decode_display.c
  (include/remappr/screen.h = wire types + source ids); screen service subsys/remappr/ui/screen (copy on apply, check
  page part = DISPLAY + widgets inside max(w,h); redraw on change + 250 ms tick while a live widget shows; display part
  skips unchanged frames by CRC); value sources via REMAPPR_SCREEN_SOURCE_DEFINE: battery_svc (0x02/0x03), hid_state
  (caps/num), keyboard kb_screen.c (active layer). OLED service = the screen's fallback drawer (slots when no page).
  Tests: config_blob display_decode 4, screen 3. HW script relay-tools/displaypage.py (appends TBL_DISPLAY to the
  saved v61 blob, restores after).
- 2026-11-12 D3 DONE + pushed fw 51d7e65 (HW rig 8/8 via relay-tools/hostsync.py; rig config v70 = v61 content): lib/host_values (pure store: 16 slots, TEXT in ordered pieces, TTL 5 s, TIME 24 h + ticking;
  tests/host_store 5/5); HOST ns 0x0B in control core (subsys/remappr/control/control_host.c, ops table like PART;
  manifest + plaintext/sealed routes); subsys/remappr/host_values (ops -> store, screen source 0x41-0x7F,
  remappr_host_values_control_wire from kb_control + device_config); screen remappr_screen_host_keys (CLOCK = TIME).
  tests/screen host suite (GET_KEYS, TIME/INT/TEXT, CLEAR, bad key). control_cli host-keys/host-set/host-clear.
  HW script relay-tools/hostsync.py.
- 2026-11-12 D4 DONE + pushed client 6366a45 (design/review-fixes) + fw 42e1e23 (clock placeholder per format):
  screenRegistry.ts (kinds, sources incl. host.<key>, host keys), ConfigDisplay types + DisplaysSchema (node.displays,
  device displays), compilers/remappr/display.ts (encode/decode, golden = HW hostsync bytes), TableId.Display 31,
  HostValuesApi (keys/set/clear) on keyboard/mouse/joystick services when HOST listed. HW via relay-tools/
  clientdisplay.mts (real client over hidraw): ALL PASS. Rig config v75 = v61 content.
- 2026-11-12 D5 DONE + pushed client 6d2eaf0 + app 5e1b2e0 (both design/review-fixes). Client: ScreensApi on the
  keyboard/mouse/joystick services where HOST is served (displays() = DISPLAY parts + GET_IO size, sources, render,
  panelToLogical/panelBox, image() dither, problems()); screenPreview.ts mirrors canvas.c + screen.c (own 5x7 font copied
  to screenFont.ts, keep in step); screenImage.ts Floyd-Steinberg + pack; NEW document field displays[].settings
  (brightness/invert/rotation/sleep) -> TBL_PART entries for that part, read back on decode; mouse sensor decode skips
  display parts; keyboard reads parts at commit when a display has settings (refused value -> warning). App: Displays
  tool (keyboard, gated on service.screens + config editing) -> DisplaysModal (setNode + commit); mouse/joystick Device
  settings DeviceDisplaysPanel (staged draft); features/display/* (editor, preview canvas with click-to-pick, widget
  fields incl. picture upload + dither, page tabs/default page, generic SensorSettings rows, problems block Save,
  past-edge note). Host feed: renderer useHostFeed (App) -> keys() every 5 s, push 1 Hz only asked keys; time here,
  user0..15 from hostTextStore (persisted), cpu/ram/mediaTitle/mediaArtist/volume via IPC host:stats-read (main
  host-stats.ts: os.cpus deltas, /proc/meminfo MemAvailable, MPRIS over session D-Bus via dbus-next Message calls,
  wpctl/pactl volume; mac/win media+volume = none). Missing value not pushed -> device expires to "--". Tests: client 1582,
  app 2448. Browser: editor mounted in the running edev renderer (preview, select, picture dither, rotation 90) OK.
  MPRIS/volume probed live on this machine OK. `pnpm edev` restart needed (main+preload).
- 2026-11-12 D5 HW-VERIFIED on the rig (app 32031be: host-stats readers split from Electron so bench scripts run the
  app's own feed + readers). relay-tools/displayeditor.mts (page + settings brightness 30 / rotation 180 saved + read
  back, part runs them, panel == ASCII preview, expiry to --, rotation 0 + invert, restore) + hostbisect.mts (A-E incl.
  the real app feed: ALL PASS) + hostsettings.mts (real feed with rot180+b30, rot180, b30: ALL PASS). One earlier
  "feed not shown" answer was a misread of the upside-down panel (bisect + repro found no fault). Note: a widget that is
  itself inverted shows dark-on-light inverse when the part's INVERT is on (correct). Bench scripts must end with
  SIGKILL (a parked hidraw read keeps exit, and tsx swallows SIGTERM). Rig restored (config v88 = v61 content).
- 2026-11-12 D5 IN-APP VERIFIED (desktop edev on the rig, driven over CDP): host:stats-read live from main, rig connected
  with service.screens, Displays dialog lists the part + settings, page built in the editor (clock, CPU, Text 1, media title;
  preview showed live values), Save -> config v89, keys time/cpu/user0/mediaTitle, user confirmed all four live on the panel.
  Found + fixed: long selects opened past the window top (Tailwind 4 ignores max-h-[--var]) -> remappr-ui a7a1fee.
  Rig restored (v90 = v61 content). D5 COMPLETE.
- 2026-11-12 D6 SKIPPED (user): multi-display stays code + unit/native_sim only (fw tests/display_part two dummy panels);
  no second-panel HW test planned. P6 display part DONE.
