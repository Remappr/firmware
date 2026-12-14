# Boards and JSON config plan — v0.1 (draft, 2026-12-14)

Status: **plan only, nothing implemented.** Decisions D1–D12 (§9) wait for the user.
Everything stays at **v0.1** (pre-release) until the firmware's first `v0.1.0` release.
This revision incorporates: `socs/` + `controllers/` + `parts/` + `devices/` layout,
minimal default-free canonical JSON (no `$ref` imports), `communication` (including
`coproc`, `nodeBus`, `wireless`, and split transports), standalone modular nodes and
dongles, strengthened D8 image identity (`0xA1` + `0xA2`), D10 PR/naming rules,
firmware-side Kconfig guards, and contributor UX tooling (`tools/new-device`,
`tools/explain`, hardware linter).
Base: firmware `main` 22761c5 (after #305, #307); client `design/review-fixes` 6c99f12.

Rules this plan follows (2026-12-14 rulings and standing rules):

- Firmware is generic for every MCU. No board names or board special cases in
  Kconfig, CMake or C. Bench boards are config inputs only.
- Only the radio SDKs are vendor-specific, and cross-vendor links must still work.
- Hardware facts flow JSON → board-gen → devicetree at build time, never into the
  runtime config blob.
- Only configured code is built.

---

## 1. What is wrong or duplicated today

### 1.1 JSON config (client `src/config`)

| # | Problem | Where | Effect |
|---|---|---|---|
| J1 | **The board target is set in three places.** `keyboard.hardware.board` (deprecated), `keyboard.controller.board`, and `board.controller` (string or `{custom, soc, name}`). | `types.ts` (`ConfigHardware`, `CanonController`, `ConfigBoard`), `controller.ts` `resolveController`, `boardPins.ts` `boardOnly` | board-gen warns when they differ and picks `board.controller`. `hardwareView` hashes all three, so a no-op move between fields changes the hardware hash. |
| J2 | **Storage is set in two places.** `board.storage` and `firmware.remappr.storage`. | `board.ts` `storageDefconfig`, `boardUpdate.ts` `hardwareView` | Two fields, one meaning. |
| J3 | **Per-board knowledge is hard-coded in the client, keyed by board name.** `BOARD_BOOTLOADER` (board → bootloader), `SOC_NAMES` (regex on the board name → SoC family), legacy pin maps / pin aliases / `boardFootprint` (pin tables), `PROVEN_FRAMES` (WS2812 timings per SoC). | `boardUpdate.ts`, `boardPins.ts`, `pinmaps.ts`, `boardHardware.ts` | This is the client-side form of the board special cases #305 removed from firmware. Adding a board means a client release. A board whose name the regex does not match gets SoC `unknown`. |
| J4 | **A board-gen bundle has no memory map unless the user writes one.** `board.update.flashmap` is "an overlay file in the bundle", but the bench maps live in the firmware's `app/remappr/boards/flashmap/`, and board-gen never writes one. | `boardUpdate.ts` `updateRecipe`; golden `remappr_bench14/build.json` has no `flashmap` | A product on a U5A5 built from `build.json` gets the board's stock map: **no `config_a_partition`, so `Kconfig.hw` turns the config store off without saying so.** The twister scenario for the same shield passes `REMAPPR_FLASHMAP` by hand. |
| J5 | **The JSON schema exists only as zod in the client** (`schema.ts`, ~2.4k lines). The `board.*` section is open (`[k: string]: unknown`). | `schema.ts`, `types.ts` | No language-neutral schema that a boards repo, an editor or the firmware's `tools/` can check against. Typos in `board.*` pass. |
| J6 | **`board.*` and `keyboard.hardware.*` overlap for remappr.** `keyboard.hardware.{kscan,ws2812,battery,transform}` (legacy fields shared with external compilers) vs `board.{matrix,ledZones,battery}`. | `types.ts` | Two ways to say "matrix pins" or "battery pin". External compilers need the `keyboard.*` side, so it cannot just be deleted. |
| J7 | **No board-gen CLI.** board-gen runs only inside the app or vitest. | `bundle.ts`, `board.golden.test.ts` | Firmware twister, the boards repo and scripts cannot regenerate a shield from JSON, so committed shields drift (F3). |

### 1.2 Firmware board files

| # | Problem | Where | Effect |
|---|---|---|---|
| F1 | **Bench board overlays leak into products on the same Zephyr board.** Zephyr reads `app/remappr/boards/<board>_<preset>.overlay` *instead of* `app_keyboard.overlay` when it exists. A product built by board-gen on `nucleo_u5a5zj_q`, `nrf52840dk` or `promicro_nrf52840/uf2` gets the bench's choices: status LED on `blue_led_1`, the `st-rom-stm32u5` route plus `confirm-checks`, `&iwdg` enabled, USB forced to full speed, `uart0`/`pwm0` disabled for the `nrf52840_test` wiring. The nRF52840 DK keyboard overlay also leaves out the control interface. | `app/remappr/boards/*_keyboard.overlay`, `app_keyboard.overlay` | Same JSON, different firmware depending on whether a bench file exists for that board. The fw-update route is written twice (bench overlay and board-gen `emitUpdate`); they merge into one `/fw-update` node only by luck. |
| F2 | **Controller facts and bench-rig wiring share one file.** Facts that belong to the controller board (safe-boot button, status LED, fw-update route and its retained RAM, watchdog node, USB full-speed, U575's six-endpoint limit → `hid_mouse` off) sit beside rig wiring (node-bus USART, coproc SPIS, sim overlays). | `app/remappr/boards/` (25 files), `snippets/remappr-{ble,radio-spi,node-bus-main,onboard-btn}/boards/nucleo_u5a5zj_q.*` | Products cannot reuse the facts without the rig wiring. The U575 endpoint limit, a real hardware fact, is a `.conf` line plus an overlay comment, invisible to board-gen. |
| F3 | **Committed generated shields drift from board-gen.** `boards/shields/remappr_bench14` says "generated by remappr" but no longer matches the client golden (`CELL()` vs `MATRIX_KEY()`, no `fw-update` include, no `max-layers`). | `boards/shields/remappr_bench14/`, client `__golden__/remappr_bench14/` | The bench builds a shield the generator no longer makes. Nothing checks it. |
| F4 | **Hand-written shields with per-board overlays.** `remappr_proto_matrix` carries `boards/{nrf52840dk,nrf54lm20dk,nucleo_u5a5zj_q}.overlay`; `nrf52840_test` is a 165-line hand-written shield. | `boards/shields/` | The same 14-key matrix on three controllers is three hand-kept files instead of one JSON per wiring. |
| F5 | **Memory maps are per board in the firmware tree.** Six `boards/flashmap/*.overlay`, two of them for one board (`nrf52840dk.overlay`, `nrf52840dk_keyboard_store.overlay`). | `app/remappr/boards/flashmap/` | Board data living in the firmware. Board-gen cannot point at them (J4). |
| F6 | **`sample.yaml` repeats board + map + shield + preset by hand.** 55 scenarios, 33 `REMAPPR_FLASHMAP=` lines, each map path typed out. | `app/remappr/sample.yaml`, `CMakePresets.json` (32 presets) | A map move touches dozens of lines. Scenarios and board-gen recipes can disagree (J4 is one case). |
| F7 | **A mouse or joystick image with only the control HID builds a boot-log stub without saying so.** | `app/remappr/src/node/mouse/CMakeLists.txt` (real sources gated on `REMAPPR_HID_MOUSE`) | A board-gen product that forgets the pointer interface flashes a dead device. |
| F8 | **Image identity is the Zephyr board target** (TLV 0xa1 = `${BOARD}${BOARD_QUALIFIERS}`, checked by `fw_slot.c`). Audit item A4, still open. | `app/remappr/sysbuild.cmake:41`, `subsys/remappr/bootloader/fw_slot.c` | Two products on `promicro_nrf52840` accept each other's images. Becomes important once boards are shared through a catalog. |
| F9 | **Stale docs.** `keymap-dsl.md` §0.5 still describes `board.json → <board>.overlay + <board>.conf`. The real output is a shield plus `build.json`, and the controller board is not generated. | `docs/keymap-dsl.md` | Misleading for anyone adding a board. |

---

## 2. Model: board data layers

What a build needs comes from distinct owners. Most of the duplication above comes
from mixing them.

| Kind | What it says | Owner | Form | Examples today |
|---|---|---|---|---|
| **SoC** | What the silicon chip *is*: pin naming, USB controller & usable endpoint count (excluding EP0), flash geometry, WS2812 timings, ROM bootloader. | Boards repo | `socs/<vendor>/<family>/family.json` + `<soc>.json` | `stm32u5a5`, `stm32u575`, `nrf52840`, `nrf54l15`, `rp2040` |
| **Part** | Reusable off-the-shelf component preset (no datasheet math in device JSON). | Boards repo | `parts/<category>/<part>.json` | `ws2812b`, `ec11`, `pmw3360`, `lipo-1s` |
| **Controller** | What a reusable dev board or plug-in module *is*: references a SoC, Zephyr target (+ optional variants), pin labels, fixed parts (LEDs, buttons), bootloader, memory maps. | Boards repo | `controller.json` + memory-map overlays + optional `controller.dtsi` | `nucleo_u5a5zj_q`, `nrf52840dk`, `nrf52840dongle`, `promicro_nrf52840`, `nice_nano_v2`, `seeed/xiao_ble`, `rpi_pico` |
| **Device** (product / node) | What someone built: a standalone board, dongle, modular node, split keyboard, or bare-MCU custom PCB. Declares hardware + `communication` capabilities; never hardcodes future peers or dongles. | Boards repo (catalog) or the user's own JSON | Standalone `device.json` (no `$ref` imports) | `remappr_bench14`, `custom_dongle`, `split_u5`, vendor keyboard port, modular trackball |
| **Bench rig** | How the bench is wired for tests: node-bus USART between two Nucleos, coproc SPIS, sim overlays, the Nucleo-only snippets. | Firmware repo (test config) | Hand-written overlays and confs | `nucleo_u575zi_q_sim.overlay`, `nrf52840dk_nrf52840_coproc.overlay`, `snippets/remappr-*/boards/` |

Rule: **SoCs, parts, controllers and devices are data in the boards repo; rigs stay
in the firmware tests; the firmware code knows none of them.** Hardware capabilities
live in `device.json` (build time); which boards pair into a cluster or connect to a
dongle is decided at runtime.

---

## 3. What is generated and what stays hand-written

### 3.1 Generated by board-gen from a device JSON

Everything about a product, in its bundle (`boards/shields/<slug>/` + `build.json`):

- The shield: matrix, parts, LEDs, sensors, ports, sides, keymap layout, `max-layers`,
  build identity (today).
- **New:** the controller's facts, from the controller descriptor: safe-boot alias,
  status LEDs, fw-update route (with its retained-RAM entry and `confirm-checks`),
  watchdog node, USB speed, and interfaces turned off for the endpoint budget.
  Board-gen writes them only when the device does not override them.
- **New:** `build.json.flashmap`, filled from the controller's default map (or the
  device's choice), with the map copied into the bundle. This fixes J4.
- **New:** an error when the endpoint budget does not fit (U575: 5 usable IN/OUT
  endpoints excluding EP0) instead of a firmware boot failure. This is F2's endpoint
  limit as data.
- **New:** an error when a mouse/joystick personality has no pointer/gamepad
  interface (F7, client side; the firmware side is §8 step 9).
- **New (firmware `Kconfig.hw` guards):**
  - Default `CONFIG_REMAPPR_SAFE_MODE_SVC=y` when the `safe-boot` DT alias is present
    (so board-gen only emits DT, no `.conf` fragment; similarly, disabling `&hid_mouse`
    in DT already disables `REMAPPR_HID_MOUSE` via `src/node/Kconfig`).
  - Fail or warn loudly when a hardware preset has no `config_a_partition` unless
    explicitly opted out (`CONFIG_REMAPPR_NO_CONFIG_STORE=y` for `sim`/coproc), so
    manual `west build` calls also catch J4.
- **New (multi-image output):** a device with a `coproc` or `split` sides emits one
  shield per image (`boards/shields/<slug>[_<node>]/`) and one `build.json` with an
  `images[]` entry per image.

The committed shields become **generated output**, checked against the generator:
`remappr_bench14`, the proto matrix (as one device JSON per controller, see D4) and
`nrf52840_test`.

### 3.2 Stays hand-written in the firmware

- Bench-rig wiring: `*_sim.overlay`, `*_coproc.overlay`, `*_mouse_node_bus.overlay`,
  `*_esb_peer` / `*_ble_peer` / `*_control` overlays, the dongle rig confs, and the
  Nucleo-only snippets' `boards/` files.
- `native_sim_*` overlays (test platform).
- `app_<preset>.overlay` (HID interfaces every image of the preset needs).
- `dts/remappr/*.dtsi` (Remappr's own catalog: HID sets, fw-update routes, tokens).

These move from `app/remappr/boards/` to `tests/rigs/<rig>/` (D5) and are passed to
twister scenarios explicitly (`EXTRA_DTC_OVERLAY_FILE` / `EXTRA_CONF_FILE`). Then a
product build on a bench board never picks up rig files (F1). `app/remappr/boards/`
ends up empty.

### 3.3 Moves to the boards repo as controller data (hand-written there)

- `app/remappr/boards/flashmap/*.overlay` → `controllers/<vendor>/<id>/flashmap/`.
- The controller part of today's bench overlays (safe-boot button, status LED,
  fw-update route, watchdog, USB speed, endpoint budget) → `controller.json`, with an
  optional `controller.dtsi` for what JSON cannot express.
- The client's `BOARD_BOOTLOADER`, `SOC_NAMES`, legacy pin tables,
  `boardFootprint`, `PROVEN_FRAMES` (per-SoC defaults) → `controller.json` fields
  and `socs/<family>.json`. The client keeps a resolver, not the data (J3).

---

## 4. The `Remappr/boards` repo

### 4.1 Layout

```
Remappr/boards
├── README.md                  how to add a controller / a device
├── LICENSE                    (D7)
├── .github/
│   ├── PULL_REQUEST_TEMPLATE.md   checklist for new controllers / devices
│   └── CODEOWNERS             maintainer review on schema/, socs/, controllers/
├── zephyr/module.yml          name: remappr_boards, board_root: generated/, dts_root: .
├── schema/
│   ├── soc.schema.json
│   ├── controller.schema.json
│   ├── part.schema.json
│   └── device.schema.json     exported from the client's zod schema (D3)
├── socs/
│   ├── st/stm32u5/
│   │   ├── family.json        pin-label form "PA3", WS2812 frames, ROM DFU
│   │   ├── stm32u5a5.json     USB HS endpoints, flash/RAM
│   │   └── stm32u575.json     USB FS 5 usable IN/OUT endpoints (excl. EP0)
│   ├── nordic/nrf52/
│   │   ├── family.json        pin-label form "P0.13", WS2812 frames, ADC facts
│   │   └── nrf52840.json
│   ├── nordic/nrf54l/
│   └── raspberrypi/rp2040/
├── controllers/               reusable off-the-shelf dev boards & plug-in modules ONLY
│   ├── st/
│   │   ├── nucleo_u5a5zj_q/
│   │   │   ├── controller.json
│   │   │   ├── controller.dtsi       optional: DT the JSON cannot express
│   │   │   ├── flashmap/default.overlay
│   │   │   └── README.md             photo/pinout link, bench notes
│   │   └── nucleo_u575zi_q/
│   ├── nordic/
│   │   ├── nrf52840dk/  (flashmap/default.overlay, flashmap/store.overlay)
│   │   ├── nrf52840dongle/
│   │   ├── nrf54lm20dk/
│   │   └── nrf54l15dk/
│   ├── nicekeyboards/nice_nano_v2/
│   ├── generic/promicro_nrf52840/    (optional variants for uf2 / other bootloaders)
│   ├── seeed/xiao_ble/
│   └── raspberrypi/rpi_pico/
├── parts/                     reusable component presets (no datasheet math in device JSON)
│   ├── leds/ws2812b.json
│   ├── sensors/pmw3360.json
│   └── power/lipo-1s.json
├── devices/
│   ├── _examples/             validated reference templates (never rot)
│   │   ├── minimal-macropad/device.json
│   │   ├── split-wireless/device.json
│   │   └── custom-mcu-pcb/device.json
│   ├── remappr/
│   │   ├── bench14/device.json
│   │   ├── proto-matrix-u5a5/device.json     (D4)
│   │   ├── nrf52840-test/device.json
│   │   └── custom-dongle/device.json
│   └── <maker>/<device>/
│       ├── device.json        always named device.json (never a date in filename)
│       ├── board/             optional: bare-MCU custom PCB flashmap/DT
│       ├── images/            optional: photo, layout diagram
│       └── README.md
├── generated/                 board-gen output, deterministic (D2)
│   ├── VERSION                pinned client commit
│   └── boards/shields/<slug>[_<node>]/ + <slug>.build.json
├── index.json                 generated catalog: socs, controllers, parts, devices
│                              with id, name, soc, personality, path, updatedAt (from git)
└── tools/
    ├── check                  schema, canonical-json, hw-lint, generate, dtc, index
    ├── explain                print resolved defaults, pins, USB budget, routes
    ├── new-device             interactive CLI scaffold for a new device/node
    └── new-controller         scaffold a controller folder
```

Naming and ownership rules:

- **SoC id** = the chip name (`stm32u5a5`, `stm32u575`, `nrf52840`), grouped under
  `socs/<vendor>/<family>/` with shared `family.json`.
- **Controller id** = the Zephyr board name without qualifiers (`nucleo_u5a5zj_q`).
  The qualifier variant (`promicro_nrf52840/nrf52840/uf2`) is `target` inside (with
  optional `variants` if one physical board ships with multiple bootloaders/flashmaps).
  Only reusable dev boards and plug-in modules live in `controllers/`; custom
  integrated PCBs live under `devices/<maker>/<device>/` and reference `soc` directly.
- **Device folder** = `devices/<maker>/<device>/device.json` (kebab-case folder,
  fixed filename `device.json`, never a date in the filename). Shield slugs stay
  snake_case (`remappr_bench14`, `remappr_split_u5_left`).
- **No JSON-in-JSON imports (`$ref`)** — every `device.json` is standalone.
- **PR required** for every new controller, part, or device on `Remappr/boards`
  (`main` protected). Personality is a field in `device.json`, not a folder.

### 4.2 JSON formats (minimal, default-free; illustrative values)

Every JSON carries `$schema` (for editor autocomplete/validation) and `schema: 1`.
Saved `device.json` files contain **only author intent** — defaults, inherited
controller facts, empty `{}`/`[]` blocks, and timestamps (`updatedAt`) are stripped
on save (`canonicalizeDeviceJson`) and hydrated on load.

**SoC** (`socs/st/stm32u5/stm32u575.json`, inherits shared facts from `family.json`):

```json
{
  "$schema": "../../../schema/soc.schema.json",
  "schema": 1,
  "id": "stm32u575",
  "family": "stm32u5",
  "usb": { "controller": "zephyr_udc0", "speed": "full", "endpoints": { "in": 5, "out": 5 } }
}
```
*(Usable endpoints **excluding EP0**, so endpoint-budget math has no off-by-one bugs across vendors.)*

**Controller** (`controllers/st/nucleo_u5a5zj_q/controller.json`):

```json
{
  "$schema": "../../../schema/controller.schema.json",
  "schema": 1,
  "id": "nucleo_u5a5zj_q",
  "name": "ST Nucleo-U5A5ZJ-Q",
  "soc": "stm32u5a5",
  "target": "nucleo_u5a5zj_q",
  "pins": { "labels": { "D2": "&arduino_header 2" } },
  "reservedPins": [{ "pin": "PA13", "use": "swd" }, { "pin": "PA14", "use": "swd" }],
  "safeBoot": "user_button",
  "statusLeds": [{ "led": "blue_led_1", "function": "link" }],
  "watchdog": "iwdg",
  "update": {
    "bootloader": "st-rom-stm32u5",
    "retainedEntry": "fwu_retained",
    "confirmChecks": ["usb"],
    "flashmaps": { "default": "flashmap/default.overlay" }
  }
}
```

**Device — standalone keyboard with `communication` (`nodeBus` main + `coproc` for dongle/wireless):**

```json
{
  "$schema": "../../../schema/device.schema.json",
  "schema": 1,
  "name": "My U5 Keyboard",
  "controller": "nucleo_u5a5zj_q",
  "personality": "keyboard",
  "matrix": { "rows": ["PA0", "PA1", "PA2"], "cols": ["PB0", "PB1", "PB2", "PB3"] },
  "leds": { "part": "ws2812b", "pin": "PA7", "count": 14 },
  "communication": {
    "nodeBus": { "role": "main", "transport": "usart", "bus": "usart2" },
    "wireless": {
      "protocols": ["esb", "ble"],
      "coproc": { "controller": "nrf54l15dk", "bus": "spi1", "cs": "PA4", "irq": "PA5" }
    }
  }
}
```
- **`coproc`** lives inside its host node's `communication.wireless.coproc` (it is a
  companion radio MCU on the same board, not a standalone user device). Board-gen
  emits both `main` and `coproc` images in `build.json`.
- **Standalone dongle** (`devices/<maker>/<dongle>/device.json`): sets
  `"personality": "dongle"` and `"communication": { "wireless": { "role": "receiver", "protocols": ["esb"] } }`.
  Never lists client devices; any Remappr board pairs at runtime.
- **Standalone modular node** (numpad, trackball, macropad): its own `device.json`
  with `"communication": { "nodeBus": { "role": "follower", "transport": "usart", "bus": "usart2" } }`
  and/or `"wireless": { "protocols": ["esb"] }`. Never listed inside the main
  keyboard's JSON; plugs into any `nodeBus` main or pairs to any dongle at runtime.
- **Split + multi-node** (`devices/<maker>/<split>/device.json`): tightly coupled
  left/right halves live inline in one `device.json` (`split: { link, main }`,
  `sides: { left, right }`), and the main half can also declare `nodeBus` / `wireless`
  to host modular followers or connect to a dongle.
  - Supported `split.link` and `nodeBus.transport` values: `esb`, `usart` (automatically
    falls back to `uart` on SoCs/controllers without a USART peripheral), plus `ble`,
    `i2c`, and `spi` reserved for later.
- **Custom bare-MCU PCB**: sets `"soc": "stm32u5a5"`, `"target"`, `"boardRoot": "board"`,
  and `"flashmap": "board/flashmap.overlay"` directly instead of `"controller"`.

Every field maps to something board-gen already emits or the firmware already
reads (`remappr,status-led`, `safe-boot` alias, `remappr,fw-update`, `REMAPPR_FLASHMAP`).
No new firmware concepts.

### 4.3 How the firmware consumes it

**West project** (recommended; D1): `west.yml` adds `Remappr/boards` at a pinned tag
under `modules/remappr-boards`. Its `zephyr/module.yml` makes `generated/` a
`board_root`, so `-DSHIELD=remappr_bench14` works with no `BOARD_ROOT` flag.

Memory maps by name: `REMAPPR_FLASHMAP` keeps accepting a path (anything containing
`/` or ending in `.overlay`), and also takes `<controller>[:<map>]`
(`nucleo_u5a5zj_q`, `nrf52840dk:store`). `sysbuild.cmake` resolves it under
`${ZEPHYR_REMAPPR_BOARDS_MODULE_DIR}/controllers/*/<controller>/flashmap/<map>.overlay`
and asserts `list(LENGTH ... 1)` so missing or ambiguous controller IDs fail loudly.
That is a lookup of a name the build was given, like `BOARD`; the firmware still
names no board. `sample.yaml` lines shrink to `REMAPPR_FLASHMAP=nucleo_u5a5zj_q`
(F6).

`tools/recipe/build_from_json.py` keeps reading `build.json` and **always** passes
`-DBOARD_ROOT={bundle}` so catalog, private, and local bundles follow one identical
code path and a freshly generated bundle never picks up a stale shield from the
west module.

The module is only for the firmware's own tests (twister builds every catalog
device). A user build never needs it: a board-gen bundle carries everything the
build reads (shield, controller `dtsi`, memory map), so a bundle made from a
private source builds on a stock firmware checkout (§4.7).

### 4.4 How board-gen consumes it

**Built-in snapshot + sources loaded at run time** (recommended; D1). The client
cannot import the catalog only at build time, because private sources (§4.7) are
known only to the user's app. So:

- **Built-in snapshot.** The client's `package.json` takes
  `"@remappr/boards": "github:Remappr/boards#v<x.y.z>"` (pnpm installs a tag from git;
  nothing is published, so no CI service is needed). At client build, the global
  catalog is bundled as a JSON module. It is the offline default and what tests use.
- **Sources at run time.** The app hands the client a list of sources (§4.7). The
  client loads each one, checks it against the schema, and merges them into one
  `Catalog` object.
- **Board-gen stays synchronous and pure.** It receives the resolved `Catalog` as an
  argument (`compile(config, { catalog })`), never fetches anything itself.

The client keeps the code: the pin resolver (driven by `socs/*.json` +
`controller.json.pins`), the emitters, the schema. It drops the tables (J3). A board
the catalog does not know still works as a custom controller
(`board.controller: {custom, soc, name}`), as today.

The app gets the board picker from `index.json` through the client.
No direct dependency.

### 4.5 Versioning

- Everything stays at **v0.1** (pre-release) until the firmware's first `v0.1.0`
  release; semver tags on `Remappr/boards` start at `v0.1.0` with that release.
  Afterward: adding a controller/part/device = minor; changing a field's meaning or
  removing one = major, and `schema` goes up.
- `schema` integer in every JSON. The client refuses a `schema` it does not know,
  naming the version it reads.
- Firmware pins a tag/rev in `west.yml`; client pins the same tag/rev in `package.json`.
  A boards change that needs firmware or client code lands as: boards pin, then
  firmware PR bumping the pin, then client PR bumping the pin.
- A private source declares the same `schema` integer; the client reads it with the
  same rule. A private source does not need tags: it is read at a ref (branch, tag
  or commit), and the bundle records the commit it was read at.
- `generated/` is deterministic (sorted keys, LF line endings, no timestamps or
  absolute paths) and made by one client version. `generated/VERSION` records the
  client commit, and `tools/check` refuses to regenerate with a different one
  unless told to (D2).

### 4.6 CI and contributor tooling

GitHub Actions is blocked by billing, so CI is a local gate run before push, like the
firmware's twister gate:

1. `tools/check schema`: every JSON (including `devices/_examples/`) against `schema/` (ajv).
2. `tools/check canonical`: every JSON matches canonical minimal form (no defaults,
   inherited controller facts, empty blocks, or unsorted keys).
3. `tools/check lint`: hardware-aware linter (pin conflicts, reserved pins, USB
   endpoint budget, missing link transports, missing pointer interface).
4. `tools/check generate`: regenerate `generated/` with the pinned client, fail on diff
   (the drift guard F3 lacks today).
5. `tools/check dtc`: compile each generated shield with cpp + dtc against the pinned
   firmware + Zephyr (the client's `dtcHarness.ts` already does this).
6. `tools/check index`: regenerate `index.json` (deriving `updatedAt` from `git log`),
   fail on diff.
7. Optional, slow: `west build` one device per controller through `<ws>/lowprio`.

Contributor UX tools:
- `tools/new-device`: interactive CLI scaffold (5–6 questions → minimal canonical
  `device.json` + `README.md`, then runs `tools/check`).
- `tools/explain <device>`: prints a 1-screen resolved summary (controller/SoC,
  hydrated defaults, pin map, USB endpoint budget, update routes, image IDs) so
  minimal JSON stays 100% transparent.

The firmware's twister gate covers the firmware side: the catalog devices' scenarios
in `sample.yaml` build from the module.

When Actions billing is back, the same `tools/check` runs as a workflow. The plan
does not depend on it.

### 4.7 Private board sources

A user may keep controllers and devices in their own repo and never share them.
Remappr/boards is the default source, not the only one.

**A source** is any folder with the §4.1 layout and the same `schema`. Kinds:

| Kind | Example | Read | Write (save a device back) |
|---|---|---|---|
| `builtin` | the snapshot bundled in the client | yes | no |
| `github` | `Remappr/boards@v0.1.0`, `acme/keyboards@main` (private) | GitHub API (`index.json` + lazy blob-SHA cache), token for private repos | PR branch through the API (D10) |
| `git` | any git URL (GitLab, Gitea, self-hosted) | desktop app only, through the system `git` | desktop app only, commit + push by the user (D10) |
| `folder` | a local checkout | desktop app: file system; browser: File System Access API | write the file; the user commits |

**The source list** lives in the app's settings, never in a device JSON:

```json
"boardSources": [
  { "id": "acme", "kind": "github", "repo": "acme/keyboards", "ref": "main", "auth": "token:acme" },
  { "id": "bench", "kind": "folder", "path": "~/work/my-boards" },
  { "id": "remappr", "kind": "github", "repo": "Remappr/boards", "ref": "v0.1.0" }
]
```

Order is priority. The built-in snapshot is always last, so the app works offline
and with no sources configured.

**References.** A device names its controller as `board.controller: "<id>"` or
`"<source>:<id>"`. A bare id is looked up through the sources in order. When two
sources define the same id, the first one wins and the app shows a warning naming
both, so a private repo can override a global controller on purpose (a fixed memory
map, a board revision) without renaming it.

**Secrets.** A token is stored by the app in the OS keychain (Electron
`safeStorage`); settings hold only a name for it (`"auth": "token:acme"`). A token
never goes into a device JSON, a bundle, `build.json`, a log line, or the firmware.
Recommended token: GitHub fine-grained, one repo, *Contents: read* (plus *write* only
if save-back is turned on). The browser build keeps a token for the session only (D9).

**What the firmware learns.** Nothing about the source. The bundle is
self-contained (§4.3), so the firmware build never reads the private repo. The
build identity's `source` field (today a hard-coded `"local"` in
`boardUpdate.ts emitIdentity`) becomes `official` (built-in or Remappr/boards at a
tag), `private` (any other source) or `local` (a JSON with no source). The repo
name, URL and ref never reach the image, because any host can read
`FW_GET_INFO` (D11).

**Updating board config.** A user changes their device or controller in the builder
and saves it back to its source (D10): a folder source writes the canonical
`device.json` (no date in filename; local download exports may use
`<device>-YYYY-MM-DD.json`); a GitHub source pushes to branch
`remappr/<maker>-<device>` (reusable across follow-up edits) and opens the compare/PR
link — never straight to `main`. New boards on `Remappr/boards` always go through a PR.

**Starting a private repo.** Remappr/boards is marked a template repository, so
"Use this template" gives a private copy with the same layout, schemas and
`tools/check`. A private repo may hold only devices that use global controllers;
the controllers resolve through the source order.

**Caching & rate limits.** GitHub sources fetch `index.json` first (1 HTTP request)
to populate the picker, then lazy-load individual `controller.json` / `device.json` /
`flashmap/*.overlay` files on demand (or via Git Trees API), cached by commit/blob
SHA so an offline app still builds from the last read. "Refresh" re-reads the ref.

**Safety guards.** `BoardSource.read(path)` rejects `..` and absolute paths in
`controller.json` / `device.json` references (`flashmaps`, `controller.dtsi`,
`boardRoot`). The builder displays a clear badge when a third-party controller
includes a raw `controller.dtsi`.

---

## 5. JSON config fixes (client)

1. **One board target** (J1): `board.controller` is the one field for remappr. It is a
   catalog id, or `{custom, soc, name, target}`. `keyboard.controller.board` stays for
   external compilers only; a remappr config that sets both to different values is an
   error, not a warning. `keyboard.hardware.board/shield` (deprecated) are migrated on
   load and dropped on save. `hardwareView` hashes the resolved target once.
2. **One storage field** (J2): `board.storage`. `firmware.remappr.storage` is read on
   load, moved, and dropped on save.
3. **Tables out** (J3): `BOARD_BOOTLOADER`, `SOC_NAMES`, the pin tables and
   `PROVEN_FRAMES` read from the boards catalog. The SoC comes from the controller,
   never from a regex on its name.
4. **Memory map always set** (J4): board-gen writes `build.json.flashmap` from the
   controller (or `board.update.flashmap`), and copies the overlay into the bundle. A
   controller with config slots but no map is an error.
5. **JSON Schema export** (J5): generate `device.schema.json` from the zod schema
   (zod 4 `z.toJSONSchema`) into the boards repo. Close `board.*` (drop
   `[k: string]: unknown`) after the catalog devices pass.
6. **`keyboard.hardware` vs `board`** (J6): no merge in this plan. Document which one
   remappr reads (`board.*`), and have board-gen warn when a remappr config sets only
   the `keyboard.hardware` form of something.
7. **Board-gen CLI** (J7): `remappr-board-gen <device.json> --out <dir>` in the client
   (a bin entry over the existing compiler). The boards repo's `tools/check` and the
   firmware can then regenerate without the app.
8. **Minimal canonical JSON & hardware linter**:
   - `canonicalizeDeviceJson(doc, controller)` strips schema defaults, inherited
     controller facts, empty/disabled containers (`null`, `[]`, `{}`), legacy/UI
     fields, and timestamps, and sorts keys deterministically. `hardwareHash` is
     always computed over the *hydrated/resolved* hardware view so stripping or
     adding defaults never changes the hash.
   - Shared hardware-aware linter (used by CLI `tools/check lint` and Builder UI)
     reports pin conflicts, reserved pins, USB endpoint-budget overflows, missing
     link transports, and missing pointer interfaces in plain English.
   - `communication` unifies `nodeBus` (with `usart` auto-falling back to `uart` when
     no USART exists, plus `i2c`/`spi` reserved for later), `wireless` (`esb`,
     `ble`), and `wireless.coproc` (emitting a second `coproc` image in `build.json`).

---

## 6. Bench test matrix for the JSON config

Goal: every board on the bench is built **from a device JSON only** (board-gen →
`build.json` → `build_from_json.py`), flashed, and checked. No hand-written
overlay takes part. This is the proof that the JSON config is complete, and it
finds J4 and F1 on real hardware.

### 6.1 Boards

| Row | Device JSON (client golden today) | Controller | Bench HW | Level |
|---|---|---|---|---|
| R1 | bench14 keyboard (`remappr_bench14`) | `nucleo_u5a5zj_q` | Nucleo-U5A5 + 14-key matrix + RGB | HIL |
| R2 | split pair, node bus (`split_u5`) | `nucleo_u5a5zj_q` main + `nucleo_u575zi_q` follower | U5A5 + U575, USART wired | HIL |
| R3 | 2.4 GHz keyboard (`radio_nrf`) + receiver (`custom_dongle`) | `nrf52840dk` + `nrf52840dongle` | DK + Dongle | HIL |
| R4 | BLE peer pair (new JSON) | `nrf52840dk` ×2 | both DKs | HIL |
| R5 | nrf52840_test macropad (`promicro_uf2`) | `promicro_nrf52840/uf2` | the user's nice_nano-class macropad | HIL (UF2 drag-drop, no probe) |
| R6 | buttons, inputs, output, power (`buttons_nrf`, `inputs_nrf`, `output_nrf`, `power_nrf`, `power_u5`) | DK / U5A5 | as wired today | HIL where the part exists on the bench, else build |
| R7 | mouse (`pointer`) | `nrf52840dk` | no motion sensor on the bench (to confirm) | build |
| R8 | proto matrix on nRF54LM20, coproc on nRF54L15 | `nrf54lm20dk`, `nrf54l15dk` | not on the bench | build |
| R9 | `native_sim` devices | — | — | build + run (twister) |

Not covered: the nRF5340 DK (no controller entry yet; add one if wanted) and the
ESP32 (no Remappr port).

### 6.2 Checks per row

| Check | What | How | Needs HW |
|---|---|---|---|
| C1 build | The bundle builds with no other input; size gate holds | `build_from_json.py --run` through `<ws>/lowprio`, outputs in `<ws>/builds/json/<row>` | no |
| C2 devicetree | `zephyr.dts` has what the JSON says: config slots, fw-update route, status LEDs, safe-boot alias, ports, parts; nothing from a bench file | Python script reading Zephyr's `build/.../zephyr/edt.pickle` via `edtlib` against the JSON (no fragile regex parsing) | no |
| C3 enumerate | USB IDs and the interface list match the JSON | `control_cli info` | yes |
| C4 identity | `FW_GET_INFO` hw-hash == `hardwareHash(json)`, `source` as §4.7 | `control_cli` vs the client CLI | yes |
| C5 config store | push a config, reboot, read back the same CRC | `control_cli` | yes |
| C6 inputs | each key/button/encoder in the JSON reaches the engine | engine events over the control interface, never HID to the PC (bench rule); the F13–F24 soak blob where a HID path must be seen | yes |
| C7 links | node bus / radio / BLE peer per JSON come up | `control_cli` link stats, roster | yes |
| C8 fw-update | the route the JSON names is reported, and one update runs | `control_cli update` (phase 4 tooling) | yes |

Bench rules hold: J-Link only on the DKs (no `nrfjprog`), boards on the PC get the
control interface only, one heavy build at a time.

### 6.3 Where it lives

- `tests/hil/json/` in the firmware: one script per row (`run_row.sh R1`), reading the
  device JSON from the boards module (or the client goldens until it exists) and
  writing a report to `<ws>/builds/json/<row>/report.md`. Multi-device rows (R2
  node-bus pair, R3 keyboard + dongle) reference two standalone `device.json` files
  directly — no coupling inside the device configs.
- C1 + C2 for every catalog device also run without HW in the twister gate (rows
  R7–R9 stop there).

### 6.4 Order

1. **Baseline (step 0, can start now):** R1, R3, R5 with today's code, to record what
   fails. Expected: R1 has no config store (J4), R5 and R1 pick up bench overlays (F1).
   The report is the test matrix's first entry and the regression list for steps 5–8.
2. After step 8: all rows, every check. That run closes the plan.

---

## 7. Builder app, app and client changes

### 7.1 Client (`remapprClientFirmware`)

- `config/boards/`: the `Catalog` type, the schema check, the source merger with
  priority and clash warnings, and `BoardSource` (`list()`, `read(path)`, optional
  `write(path, text, message)`). Built in: `builtin` and `github` (plain `fetch`, the
  token passed in by the host). `folder` and `git` are given by the host, since the
  client stays browser- and Node-safe.
- board-gen takes `{ catalog }`; the tables in J3 go.
- §5 items 1–7.
- `emitIdentity` writes the `source` class from §4.7.
- CLI (J7) takes `--source <dir>` repeatable, so the boards repo's `tools/check` and a
  private repo's copy of it work the same way.

### 7.2 Builder (`remapprBuilder`, `src/features/builder`)

- `meta-sections/ControllerSection.tsx`: the controller picker lists the merged
  catalog, grouped by source, with a "private" badge; a custom controller is still
  allowed.
- `PinsPanel.tsx`, `PinBoard.tsx`, `PinTable.tsx`, `pinSource.ts`, `builderPins.ts`,
  `devicePins.ts`: pin labels, footprint and reserved pins from `controller.json`
  (replaces `boardPinLabels` / `boardFootprint`).
- `LibraryModal.tsx` / `builderPresets.ts`: "start from a device" lists catalog
  devices from all sources. The layout presets (Corne, ortho, …) stay as layout
  starters.
- `BuilderExportModal.tsx`: the bundle is self-contained (shield, map, `build.json`);
  "Save to source" (canonical minimal JSON, no date in repo filename; local download
  exports may include `<device>-YYYY-MM-DD.json`) and "Open from source" (D10).
- Guided "New Device" wizard (controller pinout click-to-assign, live hardware linter
  feedback) + read-only "Resolved Summary" tab (same resolved view as `tools/explain`)
  so stripped defaults stay transparent.
- Gate: the app's `pnpm typecheck` + `vite build` of the builder, as today (the
  builder's own typecheck is JSX noise).

### 7.3 App (`remappr-app`)

The builder's stores and settings are symlinked from the app, so these land in the
app repo:

- Settings store: `boardSources` list; a "Board sources" settings page (add a GitHub
  repo + token, a folder, a ref; refresh; remove; shows the last commit read).
- Token storage through Electron `safeStorage` over IPC; the renderer never sees a
  stored token after it is saved.
- `folder` and `git` `BoardSource` implementations for the desktop build.
- Device info: shows `source` (official / private / local) from `FW_GET_INFO`.

### 7.4 Backend

Not in this plan. The `/v1/library` and `/v1/share` stubs could later host shared
devices; nothing here depends on them.

---

## 8. Migration order (one PR per step)

Firmware PRs target `main`; client, builder, and app PRs target `design/review-fixes`.
Nothing is created or pushed without the user's word; the boards repo is created only
after D1/D7.

| Step | Repo | PR | Depends on | Check |
|---|---|---|---|---|
| 0 | fw (tests only) | **Bench baseline** (§6.4): R1, R3, R5 built from today's client goldens with `build_from_json.py`, flashed, checks C1–C8; report only, no code fix. | — | the report. |
| 1 | fw | **Rigs out of `app/remappr/boards`** (F1, F2): rig overlays/confs move to `tests/rigs/`; `sample.yaml`/`CMakePresets.json` pass them explicitly; controller facts stay in `app/remappr/boards/<board>_<preset>.overlay` for now. | — | twister HW 55/55 + native, `.config`/`zephyr.dts` diff = none for every scenario. |
| 2 | client | **One board target + one storage field** (J1, J2): load-time migration, save drops the old fields, hash computed once. | — | vitest; goldens unchanged except the hash where a test JSON used two fields. |
| 3 | client | **Board-gen CLI** (J7). | — | vitest; CLI output == golden bytes. |
| 4 | boards (new) | **Repo skeleton**: layout §4.1 (`socs/`, `controllers/`, `parts/`, `devices/_examples/`), schemas, `tools/{check,explain,new-device,new-controller}`, `.github/{PULL_REQUEST_TEMPLATE.md,CODEOWNERS}`, controllers for every bench board + common dev boards, memory maps copied from fw. No catalog devices yet. | D1, D3, D7, user OK to create repo | `tools/check schema canonical index`. Pre-release `v0.1` (tags start at `v0.1.0` with first fw release). |
| 5 | client | **Catalog in** (J3, J4): add the git dependency, read bootloader/SoC/pins/frames/parts/flashmap from it, delete the tables, write `build.json.flashmap` + copy the map; add `canonicalizeDeviceJson` + hardware linter. | 4 | vitest; goldens change only by `flashmap` (+ map file in bundle). |
| 6 | client | **Controller facts, `communication` & closed schema** (§3.1, J5): emit safe-boot, status LEDs, fw-update route with `confirm-checks`/retained entry, watchdog, USB speed; `communication` (`nodeBus` with `usart`→`uart` fallback, `wireless`, `coproc`, `split`); endpoint-budget and missing-pointer errors; export `device.schema.json` and close `board.*` *before* populating catalog devices. | 5 | vitest goldens; dtc harness; `device.schema.json` validates all examples. |
| 7 | boards | **Devices**: bench14, proto matrix (per D4), nrf52840-test, custom dongle, plus the client goldens that are real products (each standalone `device.json`, no `$ref`); `generated/` from the pinned client. | 6 | `tools/check` all steps (schema, canonical, lint, generate, dtc, index). |
| 8 | fw | **Consume the module + `Kconfig.hw` guards** (F3, F4, F5, F6, J4): `west.yml` adds `remappr_boards`; `REMAPPR_FLASHMAP` takes `<controller>[:<map>]` (asserting 1 match); auto-enable `REMAPPR_SAFE_MODE_SVC` from `safe-boot` alias; guard missing `config_a_partition`; delete `boards/shields/*`, `app/remappr/boards/flashmap/`, and controller-fact overlays now generated; `sample.yaml` uses names. | 7 | twister HW + native; per-scenario `zephyr.dts` diff reviewed (expected: only node order and the double `/fw-update` gone); size gate; symbol absence. HIL: U5A5 bench14 boots, types, takes a config push; fw-update route reported. |
| 9 | fw | **Pointer stub fails loudly** (F7): a mouse/joystick image with no pointer/gamepad HID is a build error, not a boot-log stub (or the stub is an explicit preset, D6). | — | twister; the stub scenario becomes a negative test. |
| 10 | fw | **Docs** (F9): `keymap-dsl.md` §0.5 and `universal-device-model.md` §3.1/§3.6 describe soc/part/controller/device/rig and the boards repo; `app/remappr/README.md` how to build a catalog device. | 8 | — |
| 11 | fw + client | **Image identity** (F8, audit A4, D8): `SB_CONFIG_REMAPPR_HW_ID` (`0xA1`, hard check, strict ASCII `[a-z0-9/_:@-]+`, max `sizeof(board)`) set by board-gen to `<maker>/<device>/<node>[@rev]` (defaulting to board target); advisory `0xA2` 8-byte `hw_hash` TLV checked by the app before `FW_BEGIN`; `FW_GET_INFO` mirrors `hw_id` + `hw_hash`. Note: one-time wired/DFU flash needed to transition bench units from old `CONFIG_BOARD_TARGET` checks. | D8 | twister; HIL update refuses another product/side's image and warns on pinout-hash mismatch. |
| 12 | client | **Board sources** (§4.7, §7.1): `Catalog`, `BoardSource`, `builtin` + `github` (`index.json` first + lazy blob-SHA cache, path-traversal guard), merge order and clash warnings; CLI `--source`; identity `source` class. | 5 | vitest with a fake private source (override, clash, unknown schema, missing token, traversal blocked). |
| 13 | app | **Sources settings + token storage** (§7.3): settings page, `safeStorage` IPC, `folder` + `git` sources. | 12, D9 | app typecheck + vitest; manual: add a private GitHub repo with a read-only token. |
| 14 | builder | **Catalog, wizard & summary in the builder** (§7.2): controller picker, pins from `controller.json`, start from a catalog device, guided New Device wizard, Resolved Summary tab, `controller.dtsi` badge. | 12, 13 | app typecheck + builder `vite build`. |
| 15 | builder + app | **Save / open from source** (§7.2, D10): canonical save to folder or PR branch `remappr/<maker>-<device>`. | 14, D10 | manual: edit a device, save to a folder and to a private GitHub repo, rebuild from it. |
| 16 | fw (tests) | **Bench JSON test matrix** (§6): `tests/hil/json/`, C1 + C2 (`edt.pickle`) in the twister gate; full HIL run of R1–R6. | 8 | the reports; R1–R6 pass. |

Steps 0, 1, 2, 3 and 9 have no dependencies and can go in parallel (step 0 is HIL, so
it runs alone on the bench). Step 8 is the only
risky one (every bench build changes inputs); it is a pure move, gated on an
unchanged-DT check per scenario plus a short HIL pass.

---

## 9. Decisions for the user

**D1. How the firmware and client consume the boards repo.**
Recommend: west project for the firmware (its tests only); for the client a built-in
snapshot from a pinned git tag (pnpm git dependency) plus sources loaded at run time
(§4.4, §4.7). Alternatives: git submodule in both (simpler, but no `west update`
and manual pin bumps), or an npm package on a registry (needs publishing, i.e. CI
that is blocked today).

**D2. Commit generated shields in the boards repo, or generate at build time.**
Recommend: commit `generated/`, with `tools/check` failing on drift. Firmware
twister then builds catalog devices without Node. Alternative: generate in the
firmware build (needs Node + the client in every firmware checkout).

**D3. Where the device JSON schema is the source.**
zod is the TypeScript library the client uses to describe the JSON's shape once
(`src/config/schema.ts`): it checks a loaded JSON at run time and gives the
TypeScript types from the same description. It is code, so only TypeScript can use it
directly; a JSON Schema file is the language-neutral form other tools (editors,
Python, `ajv`) can read.
Recommend: zod in the client stays the source, exported to JSON Schema into the boards
repo on each client release. Alternative: JSON Schema in the boards repo as the
source, client types generated from it (larger client change).

**D4. The proto matrix.** It is one 14-key wiring on three controllers.
Recommend: three device JSONs (`proto-matrix-u5a5`, `-nrf52840dk`, `-nrf54lm20dk`),
because the pins differ per controller. Alternative: one JSON with per-controller pin
sets (new schema feature).

**D5. Where bench rigs live after step 1.**
Recommend: `tests/rigs/<rig>/` in the firmware, passed explicitly by `sample.yaml`.
Alternative: keep them in `app/remappr/boards/` and accept that products on bench
boards inherit them (today's F1).

**D6. A mouse/joystick image with no pointer/gamepad interface.**
Recommend: build error. Alternative: keep the stub as a named preset for
radio-only bring-up.

**D7. Repo visibility and license.** Public or private; license for board data
(firmware is Apache-2.0; client is MIT). Recommend: public, Apache-2.0 for
`dtsi`/overlays and CC0 or MIT for the JSON, so vendors can copy device files freely.
This also decides the order: the repo is created only after this is answered.

**D8. Image identity** (audit A4). Do it in this plan (step 11), or leave the board
target as identity. Recommend: do it after step 8 — `0xA1` hard-checked as
`<maker>/<device>/<node>[@rev]` (protects products, split sides, and PCB revisions)
plus advisory `0xA2` 8-byte `hw_hash` TLV (app pre-flight warning on pinout mismatch),
both mirrored in `FW_GET_INFO`.

**D9. How the app signs in to a private GitHub repo.**
Recommend: a fine-grained personal access token per source (one repo, contents
read, write only for save-back), kept in the OS keychain. Alternative: a Remappr
GitHub App with OAuth device flow (nicer sign-in, but a GitHub App to register and
run). The browser build keeps a token for the session only, or uses folder sources.

**D10. Saving a device back to its source and PR workflow.**
Recommend: canonical `device.json` with **no date in the filename and no `updatedAt`
inside the JSON** (`index.json` derives `updatedAt` from `git log`; local download
exports may use `<device>-YYYY-MM-DD.json`). Folder sources write the canonical file
(the user commits); GitHub sources push to reusable branch `remappr/<maker>-<device>`
and open the compare/PR link, never straight to `main`. New boards on `Remappr/boards`
always require a PR.

**D11. What the image says about where its board came from.**
Recommend: only the class (`official` / `private` / `local`) plus the hw-hash; no
repo name, URL or ref, since any host can read `FW_GET_INFO`. Alternative: also
the source id, for support.

**D12. Start step 0 (bench baseline) now?**
It builds R1, R3 and R5 from today's goldens and flashes them; nothing in the
code changes. Recommend: yes, before any fix, so later steps have a measured
before/after.

---

## 10. Not in this plan

- SPI work and firmware-update phase 5 (parked by the user until this is done).
- Merging `keyboard.hardware.*` into `board.*` (J6): external compilers read the
  `keyboard.*` side; a merge is its own plan.
- Vendor ports: they become device
  entries once the repo exists.
- A web board browser. `index.json` makes one possible later.
