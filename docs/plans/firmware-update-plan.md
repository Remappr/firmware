<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Firmware updates for users — plan v0.8

Status: **planning only, no code.** v0.1 (2026-10-13) was approved with rulings
D1–D4. v0.2 (2026-10-13) dropped v0.1's assumption that every board runs MCUboot
with two slots: the system must work on any board Zephyr supports, and on chips
that do not run Zephyr at all (the K5 v2's TLSR8253). v0.3 (2026-10-14) makes the
update system configured exactly like the rest of Remappr — product JSON →
board-gen → devicetree at build time, the config blob at run time, nothing
board-specific in C or in the app — and adds that an update never loses the
user's config. v0.4 (2026-10-14) takes rulings D5–D13: releases on GitHub,
built and signed by GitHub Actions; no bootloader lock unless the product JSON
asks for one; no separate loader image, the user is asked to enter DFU mode
instead. v0.5 (2026-10-14) takes D10b (MCUboot's own DFU mode on chips with no
ROM USB bootloader) and D14 (keyboards from the community server or a local
JSON: a reusable GitHub workflow now, a build service later), and adds the
*build identity* that lets the app find a device's update wherever its JSON
lives. v0.6 (2026-10-14) takes D15: hardware facts stay in the build, the blob
stays small. v0.7 (2026-10-14) adds companion track J, so that the JSON really
describes every device: a board-gen emitter for every hardware binding, a
generated build recipe, the mouse, dongle and coprocessor, and a CI coverage
check. v0.8 (2026-12-12) brings the plan in line with the code two months on
(one app with presets, the release flow of #257, new devices and transports)
and takes four rulings: the refresh itself, image class = preset, phase 1 in
three parts, and phase 6 on top of the existing release workflow. Every
decision is ruled.

Goal: a user updates any Remappr device from the app. Whatever way the board
takes new firmware — our own verbs while it runs, MCUboot, a chip's ROM
bootloader, a factory UF2 or Nordic bootloader — the app already holds the
right file for that exact unit, in the format that way needs, checked, **before
the device enters update mode**. That holds whether the app sent the device
there or the user did by hand (button, key held at plug-in, double-tap reset).
A bad or interrupted update never leaves a device that cannot be updated again.

## Where things stand

Every board in the repo, plus the planned K5 v2 port:

| Device | Board | Chip | Bootloader on the board today | Software way in today |
| --- | --- | --- | --- | --- |
| keyboard main MCU | nucleo_u5a5zj_q, nucleo_u575zi_q | STM32U5 | MCUboot (swap-using-move, the keyboard class's ECDSA P-256 dev key in `keys/dev/`, phase 1b), and ST's ROM bootloader, which is always there | none (`&bootloader` key only reboots, `kb_sinks.c:137`) |
| keyboard (one chip) | nrf54lm20dk | nRF54LM20 | MCUboot (built, no silicon on the bench) | none |
| keyboard (one chip) | promicro_nrf52840/uf2 (nice!nano class) | nRF52840 | Adafruit nRF52 bootloader (UF2 drive), factory | none declared (the bootloader takes GPREGRET `0x57`) |
| keyboard (one chip) | nrf52840dk | nRF52840 | none; the DK's J-Link | dev only |
| joystick | nrf52840dk | nRF52840 | none (app at 0x0) | none |
| radio coprocessor | nrf52840dk, nrf54l15dk | nRF52840, nRF54L15 | none (app at 0x0) | none |
| mouse | nrf52840dk | nRF52840 | none (app at 0x0) | none |
| dongle | nrf52840dongle | nRF52840 | Nordic factory Open Bootloader | `DONGLE.ENTER_BOOTLOADER` (#165) |
| dongle | nrf52840dk | nRF52840 | none | dev only |
| K5 v2 main MCU (planned) | wb32f3g71_kbd | WB32F3G71 | Westberry ROM DFU (`342d:dfa0`); 256 KB flash, no room for two slots | RAM magic + reset (port plan D10) |
| K5 v2 radio (planned) | — | TLSR8253, not Zephyr | the module's own dual-bank update | through the WB32 (port plan D12) |

Every row is one build of `app/remappr`: the image a board runs is chosen by a
preset (`prj_<preset>.conf` through `FILE_SUFFIX`: keyboard, mouse, joystick,
dongle, coproc; D2 of the universal device model), not by a separate app.

So the boards already split three ways: MCUboot boards, boards whose only way in
is a bootloader we did not write (ROM or factory), and chips that only another
chip can reach. A design that needs MCUboot on every board excludes the WB32 and
forces every nice!nano-class user to give up their UF2 bootloader.

Other facts that shape the design:

- **No image transfer exists anywhere.** No image enables mcumgr/SMP; the SPI
  link's `FW_BEGIN..FW_ABORT` / `FW_STATUS` (`spi_link.h:154`) are reserved and
  stubbed "not yet implemented" on the coprocessor (`spi_host.c:313`).
- `lib/ota` and `subsys/remappr/ota` still exist; only the `app/remappr` sim
  preset (the former `cluster_node` simulation) uses them.
- `subsys/remappr/bootloader` (#165) already reboots into a board's bootloader
  the way its `remappr,bootloader-entry` node says: write a retained marker,
  and/or pull a reset GPIO. Only the stick declares the node.
- Zephyr (NCS 3.3 tree) already has the pieces for a chip-neutral design:
  - `subsys/retention/bootmode`: `bootmode_set(BOOT_MODE_TYPE_BOOTLOADER)`,
    which MCUboot reads (`BOOT_SERIAL_BOOT_MODE`,
    `BOOT_FIRMWARE_LOADER_BOOT_MODE`).
  - MCUboot `BOOT_FIRMWARE_LOADER`: one app slot plus a separate loader image
    that MCUboot boots on request, on a pin reset, or when the app is bad.
  - MCUboot serial recovery over CDC-ACM or UART (SMP), and `BOOT_USB_DFU_*`.
  - The USB DFU class for the new device stack (`usbd_dfu`, `usbd_dfu_flash`),
    which writes slot 0 or slot 1.
  - `CONFIG_BUILD_OUTPUT_UF2`, with a UF2 family ID default per SoC series
    (nRF52840 `0xada52840`, RP2040 `0xe48bff56`, SAMD, STM32 series, i.MX RT,
    ESP32).
  - The `west flash` runners (`dfu`, `uf2`, `nrfutil`, `bossac`, `esp32`,
    `spsdk`, `teensy`, `gd32isp`, …). They are the catalogue of ways Zephyr
    boards take firmware, and the source for the route kinds below.
- Every transport carries RUCP control frames: USB vendor HID (64-byte
  reports), the dongle relay (64-byte CTRL payload, 16 pending, 1 s timeout),
  and SPI to the coprocessor (128-byte payload), and, since then, BLE (the
  control GATT service, the same frames). Chunk limits: 48 B unsealed, 16 B
  sealed (§19). Since the link speed plan (S1–S4, 2026-12) a relayed request
  through the dongle takes p50 ~9 ms, p99 ~14 ms, which sets phase 7's pace.
- Config, bonds and settings live outside the image slots. A new image must
  still read the old config blob (`REMAPPR_BLOB_READER_VERSION`).
- There is one `app/remappr/VERSION` (0.1.0) for every image; the release flow
  (#257, below) bumps it. The coprocessor reports no version.
- A release flow exists but is switched off (`vars.RELEASE_FLOW`, #257,
  `RELEASING.md`): `dev` → `main` is a release; release-please sets the version
  and tags `vX.Y.Z`; `release.yml` builds every hardware image through
  `hardware.yml` into a draft release, downloads it again to check it, and
  publishes; `beta.yml` tags `vX.Y.Z-beta.N` from `dev` as a pre-release. It
  uploads raw images: no package, manifest or signature yet.
- The app is Electron (Node: libusb, serial ports, file system) and also builds
  for the web (WebHID, WebUSB, WebSerial, File System Access, Chromium only).
- The product JSON already names a bootloader (`keyboard.controller.bootloader`:
  `stm32-dfu`, `uf2boot`, `wb32-dfu`, `rp2040`, …) and has a
  `bootloader` keymap action that reaches the blob. Nothing in the firmware
  build reads the former, and the action only reboots in practice: it calls
  `bootmode_set(BOOT_MODE_TYPE_BOOTLOADER)` (`kb_sinks.c:137`), but no image
  enables `CONFIG_RETENTION_BOOT_MODE` and nothing reads the mode.
- Runtime settings follow one pattern (device-config plan): an append-only blob
  table with a `set` bitmask, each field falling back to its Kconfig or
  devicetree default; the coprocessor takes its settings from the main MCU's
  config. Table id 27 is still free and stays reserved for `TBL_UPDATE`
  (28–32 have been taken since).

## Principles

1. **Every product board has at least one route that needs no debug probe.** CI
   fails a product board that ends up with none, derived or declared.
2. **Never overwrite a ROM or factory bootloader.** If we want more than it
   offers, our bootloader goes behind it (the stick, D2).
3. **The update path never breaks.** The `FW` verbs, the SPI `FW_*` verbs and
   `FW_GET_INFO` only gain fields. Every release can update from the one before
   it, sub-chips included.
4. **Nothing is written until the app holds the whole image for that exact
   unit**, downloaded and checked.
5. **A unit is written only when the app knows which unit it is**, or the user
   has confirmed it.
6. **Everything about updates is configuration** (the universal config-driven
   rule). Which routes a board has, their order, how each is entered, which key
   enters it, which chips a product updates together, every device-side timing:
   product JSON, devicetree, Kconfig or the blob, never a literal in C. The
   app knows bootloader *families*, never boards; what a board can do reaches
   it through `FW_GET_INFO` and the release package.
7. **Config can tune the update path, never take it away.** Routes exist
   because the build says so; the blob only adjusts them within limits, and a
   missing, refused or broken blob means defaults, not a device that can no
   longer be updated.
8. **An update never loses the user's config.** No artifact covers the config
   or settings partitions, no backend mass-erases, and the app backs the config
   up before it writes anything.

## Design

The design separates three questions:

1. **How does this board take firmware?** Its *update routes*: derived from the
   build where Zephyr already knows, otherwise declared in the product JSON,
   which board-gen turns into devicetree (see Configuration).
2. **What gets installed?** A *release package*: one manifest and, per board,
   one artifact for each route that board has.
3. **How does the host speak to it?** One *backend* per bootloader family, in
   the app and in `control_cli.py`.

A new board on a bootloader family we already support needs only its JSON. A
new bootloader family needs one catalog entry, one host backend and, if it can
be entered from software in a new way, one entry method.

### Update routes

A route is one way into the board's flash. Two kinds:

**In-app routes**: the running firmware writes the image itself.

| Kind | What writes flash | Checked on the device | Automatic revert | Transports |
| --- | --- | --- | --- | --- |
| `remappr-slot` | our `FW` verbs (D1) into MCUboot's slot 1 | yes, MCUboot signature | yes, test swap | USB, through the dongle, BLE later |
| `remappr-forward` | this chip forwards the `FW` verbs to a sub-chip (SPI) | as the sub-chip's own route says | as the sub-chip's own route says | whatever reaches the host chip |

**Bootloader routes**: the firmware only reboots into a bootloader (or the user
gets there by hand); the host writes the image with that bootloader's protocol.

| Kind | Bootloaders | Image | Checked on the device | Automatic revert |
| --- | --- | --- | --- | --- |
| `usb-dfu` | MCUboot `BOOT_USB_DFU` (D10b); DFU 1.1 vendor bootloaders | signed MCUboot image, or raw `.bin` | MCUboot: yes; vendor: no | no |
| `usb-dfuse` | ST ROM bootloader (`0483:df11`), DfuSe-compatible ROMs | raw `.bin` + load address | no | no |
| `uf2` | Adafruit nRF52, RP2040/RP2350 ROM, SAMD UF2, tinyuf2 (ESP32-S2/S3, i.MX RT, STM32) | `.uf2` with the family ID | no (family ID only) | no |
| `nordic-dfu` | nRF5 SDK bootloaders: the stick's Open Bootloader | nrfutil `.zip` | no (the Open Bootloader does not check signatures) | no |
| `mcuboot-serial` | MCUboot serial recovery (SMP over CDC-ACM or UART) | signed MCUboot image | yes | no |
| `wb32-dfu` | Westberry ROM DFU (`342d:dfa0`) | raw `.bin` + address | no | no |
| later | `esp-rom` (esptool), `sam-ba` (bossac), `nxp-isp` (blhost), `picoboot` (RP2 ROM vendor interface) | per family | — | — |

A board lists its routes in order of preference. The U5A5 keyboard has
`remappr-slot` first and the ROM's `usb-dfuse` as deep recovery; a nice!nano has
only `uf2`.

### Update levels

What the app can promise depends on the route it uses, and the app shows it:

| Level | Routes | While updating | If the new image is bad | Who checks the image |
| --- | --- | --- | --- | --- |
| **A — managed** | `remappr-slot` | device keeps working; resumable; wireless possible | MCUboot reverts at the next reset | device (signature) and app |
| **B — our bootloader** | MCUboot's own DFU mode (`usb-dfu` or `mcuboot-serial`), on chips with no ROM USB bootloader (D10b) | device offline, USB only | MCUboot will not boot it and stays in DFU mode, so the app writes again | device (signature) and app |
| **C — vendor bootloader** | `usb-dfuse`, `uf2`, `nordic-dfu`, `wb32-dfu` | device offline, USB only | the app writes the previous image back (D11); a ROM cannot be erased | app only |
| **D — through a host chip** | `remappr-forward` | as the host chip's route | as the sub-chip's route | as the sub-chip's route |

### Configuration

The update system is configured through the same layers as every other Remappr
feature, and none of them is C:

| Layer | Where | What it says | Written by |
| --- | --- | --- | --- |
| **Derived** | the build itself | `remappr-slot` when the image is built for MCUboot and has a `slot1_partition`; the UF2 family ID (`CONFIG_BUILD_OUTPUT_UF2_FAMILY_ID`); load addresses, and the address ranges an artifact may cover, from the flash partitions; the version (`VERSION`); the image class (which app was built) | nobody |
| **Bootloader catalog** | `dts/remappr/fw-update/<family>.dtsi` in this repo, one per bootloader family (and chip, where a ROM differs) | what a bootloader is: route kind, its USB id, how software enters it (marker and value, reset pin, boot mode, ROM-jump address), how a person enters it | this repo, once per family; it is chip support, like a SoC `.dtsi` |
| **Board** | the product JSON's `update` section → board-gen → shield devicetree (on the bench: a hand-written overlay with the same fields) | which catalog routes the board uses, in what order; wiring the catalog cannot know (a reset GPIO, the `key-at-plug` key); the chips the product updates together (`remappr-forward` sub-images); whether a ROM route may write the full image; the build identity board-gen computes from the JSON (D14) | the board's JSON |
| **Runtime** | config blob, `TBL_UPDATE` (27, new) | timings and policy, within limits (below) | the app |
| **Host** | app preferences | release sources (GitHub repos) and channel, prepare updates in the background or not, which levels the user allows, keep the previous version | the user |

The common case needs no update config at all: a board built with MCUboot gets
`remappr-slot`, and a board whose controller entry already names its bootloader
gets that route. The JSON only adds what neither knows. (The route is not
derived from "the build makes a UF2": any Zephyr build can make one, whether or
not a UF2 bootloader is on the board.)

The JSON names its bootloader by catalog name (`update.bootloader`). When it is
omitted, it comes from the controller entry (a `promicro`-class development
board implies `adafruit-nrf52`). An imported JSON may already carry
`keyboard.controller.bootloader` (`stm32-dfu`, `uf2boot`, `wb32-dfu`, …); the
importer maps that to a catalog name with a data table, so no foreign name reaches
the firmware (the keymap-DSL rule).

As built in 1c: the field is `board.update.bootloader` (a catalog name, or
`"none"`); the default comes from a table in the client library keyed by the
Zephyr board (`compilers/remappr/boardUpdate.ts`). Board-gen writes the catalog
include, `status = "okay"` and the `/fw-update` node, the same node path the
firmware's board files use, so the two merge (the catalog files have include
guards, so a board file's second include cannot turn the entry off again). A board's own wiring for software
entry (the U5's retained-RAM marker, the stick's reset line) stays in the
firmware's board files; without it the route is still listed, entered by hand.
There is no external keymap importer yet, so the name map waits for one. `fullImage` is
gone: since 1b every MCUboot board's package carries the full image.

Sketch (names not final): the catalog entry for ST's U5 ROM bootloader, and
what board-gen emits for a U5A5 keyboard whose JSON says
`"update": { "bootloader": "st-rom-stm32u5", "fullImage": true }`:

```dts
/* dts/remappr/fw-update/st-rom-stm32u5.dtsi — catalog, in this repo */
st_rom: st-rom {
	compatible = "remappr,fw-route";
	kind = "usb-dfuse";
	usb-id = <0x0483 0xdf11>;
	entry-rom-jump = <ROM_BASE>;    /* system memory base, from AN2606 */
	manual-entry = "boot-pin-at-reset";
	status = "disabled";
};

/* boards/shields/<product>/<product>.overlay — emitted by board-gen */
#include <remappr/fw-update/st-rom-stm32u5.dtsi>

&st_rom {
	status = "okay";
	image = "full";                 /* MCUboot + app: deep recovery */
};

fw-update {
	compatible = "remappr,fw-update";
	routes = <&st_rom>;             /* after the derived remappr-slot */
};
```

Two more boards, by their JSON alone:

- **nice!nano class:** no `update` section. The controller entry implies
  `adafruit-nrf52` (route `uf2`, marker `0x57` in GPREGRET, `double-tap-reset`),
  and the board variant already builds the UF2 with the right family ID.
- **K5 v2:** `"update": { "bootloader": "wb32-rom", "manualEntryKey": "esc",
  "subImages": [{ "image": "radio", "via": "radio-link" }] }`. board-gen
  resolves `esc` to a position, as it does for every key reference, and emits a
  `remappr-forward` route for the radio image.

The stick is a bench overlay today: `&nordic_open_dfu { status = "okay";
reset-gpios = <&gpio0 19 GPIO_ACTIVE_LOW>; };`, the reset line being board
wiring. `remappr,fw-route` takes over the two entry ways of
`remappr,bootloader-entry` (#165) unchanged, and the stick moves over in
phase 1.

Load addresses are never written by hand: the package tool takes them from the
flash partitions in the same devicetree (slot 0 for `image = "app"`, the start
of flash for `"full"`).

#### `TBL_UPDATE` (27): run-time settings

Same pattern as `TBL_RADIO`: append-only, a `set` bitmask, every field falls
back to its default. Fields (ranges not final):

| Field | Default from | Range | What it does |
| --- | --- | --- | --- |
| confirm window | Kconfig | 5–600 s | how long a new image has to pass its checks before it confirms itself; if it does not, it reverts at the next reset |
| self-confirm checks | devicetree | bitmask: USB enumerated, SPI link negotiated, radio link up, app confirmed | what must hold before the image confirms itself |
| bootloader-action route | the first route with software entry | a route this board has | which route the keymap's `bootloader` action, and `ENTER_BOOTLOADER` without a route, enter |
| lock | none | per route: `none`, `software`, `rom` | the product's bootloader lock, from the JSON's `update.lock` (D9, below) |
| boot key | devicetree | a position or none; hold 100–5000 ms | the `key-at-plug` key and how long to hold it |
| relay window | Kconfig | 2–16 | `FW_WRITE`s in flight through the dongle |
| relay share | Kconfig | 10–90 % | radio airtime an update may take while input is live |

VALIDATE refuses (`ERR_INVALID`) a value out of range, a route the board does
not have, a boot key outside the layout, a lock on an in-app route
(`remappr-slot` and `remappr-forward` reboot nowhere, so there is nothing to
lock), and any lock the next section does not allow. Sub-chips take these
settings from the host chip's config, as the coprocessor does its radio
settings.

The table is optional. Without it, or with a blob the device refuses, every
field is its default and every route still works (principle 7).

#### Locking a bootloader (D9)

Ruled: **nothing is locked by default.** A product that wants a lock asks for it
in its JSON (`update.lock`, per route), which compiles into `TBL_UPDATE`. Two
levels:

- **`software`**: the firmware stops entering that route from software
  (`ENTER_BOOTLOADER`, the keymap's `bootloader` key). Entry by hand still
  works. Undone by pushing a config without the lock.
- **`rom`**: the chip is told not to start its ROM bootloader at all, using the
  method the catalog entry declares (`lock-method`; on STM32 the option bytes
  that select the boot source). The firmware applies it when the config asks
  and reverses it when a config without the lock arrives. Only reversible
  methods are allowed: never RDP level 2, an eFuse, or anything else one-way.
  A catalog entry without a `lock-method` cannot be `rom`-locked.

Limits, checked by board-gen and again at VALIDATE:

- A lock may not leave the board without a probe-free route. The WB32's ROM is
  its only route, so it can never be `rom`-locked; a nice!nano's UF2 bootloader
  is not ours to lock at all.
- A `rom` lock on a board whose other route is `remappr-slot` means a board with
  a damaged MCUboot needs a probe. The app says so before the config is pushed.
- A lock is only as strong as control auth (§19). With auth off, as in today's
  dev builds, any host can push the unlock; the app shows that next to the
  lock.

#### Image class and keys

D4's "one key per device type" is one key per **image class**, and the image
class is the build's preset (ruled v0.8): `keyboard`, `mouse`, `joystick`,
`dongle`, `coproc`. The preset's config names its class, and sysbuild picks
that class's key file
(`SB_CONFIG_BOOT_SIGNATURE_KEY_FILE`). The class goes into `FW_GET_INFO` and,
from phase 2 where `FW_APPLY` reads it, into the image's TLVs.

As built in 1b: a sysbuild choice `REMAPPR_IMAGE_CLASS_*` in
`app/remappr/Kconfig.sysbuild`, set by each preset's `sysbuild_<preset>.conf`,
picks ECDSA P-256 and `keys/dev/<class>.pem` on MCUboot builds. The app still
derives its class from its own Kconfig; `tools/fwpkg` fails a build where the
two disagree. What the device *is* (personality, role) is what
`GET_PERSONALITY_MAP` already reports; there is no new device-type enum.

### Getting into update mode

**From software** (`COMMON.ENTER_BOOTLOADER(route)`), one of:

| Entry | How | For |
| --- | --- | --- |
| retained marker | write `value` at `offset` in a retained-memory region, reboot (exists) | Adafruit nRF52 (`0x57` in GPREGRET), nRF5 SDK bootloaders with GPREGRET entry |
| reset pin | drive a GPIO tied to RESET (exists) | the stick's Open Bootloader |
| boot mode | Zephyr `bootmode_set(BOOT_MODE_TYPE_BOOTLOADER)`, reboot | MCUboot's DFU mode (D10b) |
| ROM jump | write a magic word to no-init RAM, reset, and in an early-boot hook load the ROM's stack pointer and reset vector from `entry-rom-jump` and jump | STM32, WB32, GD32 and other Cortex-M ROM bootloaders |
| ROM call | call the ROM's own reboot-to-bootloader function | RP2040/RP2350 (`reset_usb_boot`); later |

A ROM jump goes through a reset so the ROM finds clocks and peripherals as it
expects. It is one piece of Cortex-M code, configured by devicetree, not one per
chip.

**From the user's keymap:** a key bound to the `bootloader` action (already in
the JSON and the blob) enters the route `TBL_UPDATE` names, through the same
code as `ENTER_BOOTLOADER`. Today it sets a boot mode nobody reads and reboots
(`kb_sinks.c:137`).
Any image whose config can bind a system action gets this.

**By hand**, when the firmware cannot run or a board has no software entry:
`manual-entry` names how. It is an enum, not text, and the app turns it into
instructions in the user's language: `button`, `reset-button`,
`double-tap-reset`, `boot-pin-at-reset`, `key-at-plug` (with the key from the
JSON or `TBL_UPDATE`, so the app highlights it on the keyboard's layout).
`key-at-plug` is our own firmware checking the key early at boot, so it works
only while our image still boots; it is a convenience, not recovery.

### The update is ready before the device enters update mode

1. **Prepare** while the device runs normally. The app reads `FW_GET_INFO`:
   image class, board, product, unit id, versions, routes. It picks the release
   and the artifact for the best route the user's preferences allow, downloads
   it, checks the manifest signature and the artifact's hash and compatibility,
   and stores it in its *update cache* under that unit. It also reads the
   device's active config back (`READ_CONFIG_CHUNK`) into the cache. If the
   manifest says the new image no longer reads that config's schema, the app
   compiles the config for the new reader now — from the user's JSON, or by
   decoding the backup into JSON (the client library already decodes blobs) —
   so the config is ready too. The device shows "ready to install". Nothing on
   the device has changed yet.
2. **Enter.** For an in-app route there is nothing to enter. For a bootloader
   route the app sends `ENTER_BOOTLOADER(route)`. A route with no software entry
   shows its manual-entry instructions instead.
3. **Find.** The app watches USB for the bootloader's signature: USB id,
   interface class, and for UF2 the drive's `INFO_UF2.TXT`.
4. **Match** the bootloader to the unit (next section).
5. **Write** with that route's backend, with progress.
6. **Back.** The bootloader resets into the new image.
7. **Verify.** The app reconnects and reads the version and slot state back.
   For `remappr-slot` it sends `FW_CONFIRM`.
8. **Config.** The config partitions were not touched, so normally the new
   image is running the user's config already; the app checks that the active
   config is the one it backed up. If the new image refused it, the app pushes
   the config it compiled in step 1. Only then does it mark the update done and
   drop the cache entry; the config backup stays.

The cache lives on disk, so the flow survives a pulled cable or a closed app:
the next time that unit appears, in its app or in its bootloader, the app picks
up where it stopped.

**Recovery watcher.** While the app runs, it watches for any bootloader it has a
backend for, not only during an update. When one appears:

- it is a unit with an update in progress: continue;
- it is a unit the app knows: offer to install the current release, or the last
  good one;
- it is unknown: offer "recover a device" and narrow the list with what the
  bootloader says about itself (UF2 family ID and Board-ID, the ROM's chip id,
  the DfuSe target names).

This is how a user who held the key at plug-in, or whose firmware no longer
boots, gets back to a working device without knowing which file to pick.

### Matching the unit

A bootloader does not speak RUCP, so the app ties it to the unit it saw running
by its USB serial number. `FW_GET_INFO` reports the chip's unit id (`hwinfo`);
each backend knows how its bootloader derives its serial from the chip:

| Bootloader | Its USB serial | Match |
| --- | --- | --- |
| ours (MCUboot DFU or serial recovery) | `hwinfo` id; we build it the same way as the app | exact |
| ST ROM | derived from the 96-bit UID | the backend derives it from the unit id (formula per family, to verify) |
| Nordic Open Bootloader (stick) | 12 hex digits (bench: `C8C31DCD4C2D`), apparently the BLE device address; our app's serial is the 16-digit `hwinfo` id | the backend derives it (to pin down in phase 1) |
| Adafruit nRF52 | FICR device id; `INFO_UF2.TXT` names the board | exact after formatting |
| RP2040/RP2350 ROM | the chip's unique id, which `hwinfo` also reads | exact |
| WB32 ROM | unknown | fallback below |

Fallback when the serial does not match or is missing: exactly one unit dropped
off USB and exactly one bootloader appeared within a few seconds of
`ENTER_BOOTLOADER`. Otherwise the app asks the user to confirm which device it
is, and it never writes on a guess. Bootloaders we build use their own pid.codes
PID, so they are never mistaken for an app.

### Release package

One package per build identity (below) and version, built by CI:

```
<product>-<version>.remappr-fw          zip
  manifest.json
  manifest.sig                          ECDSA P-256, manifest key (D6)
  <image>-<board>.signed.bin            MCUboot-signed app: remappr-slot, usb-dfu, mcuboot-serial
  <image>-<board>.full.bin              MCUboot + app, with load address: deep recovery over a ROM
  <image>-<board>.uf2                   family ID from Zephyr's Kconfig default
  <image>-<board>.nordic.zip            nrfutil package for nordic-dfu
  <image>-<board>.bin                   raw app, with load address: usb-dfuse, wb32-dfu
```

Per board, the manifest carries the route table copied from devicetree, so the
app knows how to find a unit in its bootloader before it has ever talked to it.
Per artifact: route kind, file, size, SHA-256, load address or family ID, image
(main, radio, …), version, the oldest config schema it reads, the SPI protocol
range (for host and sub-chip pairs), the radio protocol range, and ordering
constraints ("radio image first").

CI makes one Zephyr build per preset, board and product: the product JSON goes
through board-gen, as for any build, and which images a product has (main, a
radio coprocessor, …) comes from that same JSON. Zephyr already writes `.bin`,
`.hex` and `.uf2`, sysbuild writes the merged MCUboot + app image, and imgtool
signs. A new `tools/fwpkg` reads the build's devicetree for the routes, makes
exactly the artifacts those routes need, and writes the manifest. There is no
per-board table to keep up by hand.

An artifact covers only the address ranges of its image (MCUboot and slot 0 for
`full`, slot 0 for `app`), taken from the partitions, never a config or settings
partition. Backends erase only the pages they write and never mass-erase, so
the user's config, bonds and settings survive every route (principle 8).

The app refuses an artifact whose image class, board or product does not match
the unit before it sends a byte. MCUboot images carry the image class in a TLV,
which the device checks again at `FW_APPLY` (the TLVs sit at the end of the
image). UF2 carries the family ID.

### Releases: GitHub (D5, D6)

Ruled: releases are GitHub Releases on this repo's tags, built and signed by
GitHub Actions.

- **Tags and channels.** `vX.Y.Z` makes a stable release; `vX.Y.Z-beta.N` or
  `-rc.N` makes a GitHub pre-release, which is the app's beta channel. One
  version per release for every image; the workflow fails if the tag and
  `app/remappr/VERSION` disagree. The tags and channels exist already:
  release-please writes the version and the tag together, and `beta.yml` makes
  the `-beta.N` pre-releases (#257).
- **What a release holds.** One package per product, and an `index.json` (with
  `index.sig`): per package its build identity (board, hardware hash, source),
  version, file name and hash, and the oldest app version that can install it. The products are the JSON files in
  a new `products/` directory: the CI matrix is that directory, not a list in
  the workflow. CI runs board-gen from the published client library on each
  one, as any build does.
- **How the app finds them.** Stable:
  `https://github.com/<owner>/<repo>/releases/latest/download/index.json`, a plain
  download rather than the REST API, so the API's rate limit does not apply.
  Beta: the REST releases list, cached with ETags. Then it downloads only the
  package whose build identity matches the device. Which sources the app asks
  is an app preference: this repo by default, others addable (D14).
- **The workflow** is the existing `release.yml` and `beta.yml` (#257), extended,
  not a new one (ruled v0.8). They already run only for releases, build through
  `hardware.yml`, upload to a draft, check the download and publish; `ci.yml`
  stays manual-only. Phase 6 adds a matrix from `products/` (the builds need
  only *public* keys, so they see no secret), and package and sign jobs between
  build and upload; the upload changes from raw images to packages and the
  index, and the check from "the file is there" to every signature and hash as
  the app would check them.
- **Signing (D6), one step with two modes**, chosen per release by a workflow
  input, default `secret`:
  - `secret`: the private keys are secrets of a protected GitHub Environment,
    `release`, with a required reviewer, readable only by tag runs of this
    workflow. The sign job signs the images (imgtool), then makes the artifacts
    that contain a signed image (the full image, the UF2 or nrfutil package of
    an MCUboot board), then writes and signs the manifests and the index.
  - `offline`: the workflow stops after packaging and attaches the unsigned
    bundle to the draft. The maintainer runs `tools/fwpkg sign` on an offline
    machine, which does the same chain, and uploads the result; verify and
    publish follow.

  The order (images, then artifacts that embed them, manifest last) is the same
  in both modes, so switching mode changes nothing in the packages.
- **Keys.** One image key per image class (D4) and one manifest key. MCUboot
  builds embed only public halves. The app and `control_cli.py` carry the
  manifest public keys as a list, so a manifest key is rotated by shipping an
  app that knows the new key before the first release signed with it. An image
  key is not rotated that easily: every device of that class would need a new
  MCUboot, which only a level B or C route or a probe can write. That is why
  image keys live in a protected environment or offline. The workflow refuses
  to sign with the repo's dev keys or with MCUboot's default key (fingerprint
  check).
- **Dev and bench.** `control_cli.py` and the app's developer mode also take a
  local package. Dev packages are signed with `keys/dev/`; the app refuses them
  unless developer mode is on.

### Builds for every keyboard (D14)

Most keyboard JSONs will live on the **community server**; a user can also keep
their own JSON locally. Either way, a keyboard's firmware is built from its JSON
(board-gen turns the hardware part into the build), so this repo's releases
alone cannot cover them.

#### Build identity

What a build was made from, carried by every image and every package:

- the **firmware version** (the release tag of this repo it was built from);
- the **Zephyr board target**;
- the **hardware hash**: SHA-256 of the canonical form of exactly the JSON
  fields board-gen reads (matrix, pins, LEDs, controller, `update` section,
  sub-images). The keymap, behaviors and timings are not in it: they go into
  the blob, and changing them is a config push, never a rebuild;
- the **source**: `official:<product>`, `community:<id>`, or `local`.

board-gen computes the hash, since it knows which fields it reads, and emits the
identity into the devicetree (`remappr,build-identity`: `hw-hash`, `source`;
`FW_GET_INFO` records `0x06` and `0x07`); the build puts it in `FW_GET_INFO`, and `fwpkg`
puts it in the manifest and `index.json`. The app asks "the newest firmware for
this board and hardware hash", not "for this product", so one answer serves
every user of the same keyboard model whatever their keymaps.

If a community JSON later changes its hardware part (a pin fixed, say), the hash
changes. The app shows that as its own notice ("the hardware description of
your keyboard changed") and lets the user choose; it never moves a device to
another hardware hash as part of a firmware update.

#### Now: a reusable workflow (option a)

- This repo's release pipeline is a reusable workflow (`workflow_call`), the
  same one its own release uses, so every build of every keyboard goes through
  one pipeline.
- A new template repo holds a keyboard's JSON and a workflow that calls the
  reusable one, pinned to an official tag. It builds and publishes a GitHub
  Release, in the package format above, on a tag of its own and on a schedule
  that looks for a newer official release. So when this repo releases, the
  keyboard's repo follows without anyone pushing a button, and the app sees an
  update to prepare.
- Who runs one: the **maintainer of a keyboard on the community server** (the
  community entry names its build repo, so every user of that JSON gets builds
  from there); or **a user for their own local JSON** (the app can later create
  that repo for them).
- Keys: the repo's own, as its secrets, made by the template's setup step. The
  app trusts a source's manifest key once the user confirms it, shown with the
  repo name. On MCUboot boards, that build's MCUboot carries that repo's image
  key, so moving a device from one source to another goes through a level B or
  C route (or a probe); the app says so before it starts.
- A user without GitHub waits for option b; a developer builds locally.

#### Later: a build service on the community server (option b)

- The server (the backend's planned `POST /v1/build`) takes a hardware part,
  from its library or uploaded privately from a local JSON, and returns a
  package in the same format.
- Builds are cached by build identity. When this repo releases, the server can
  prebuild the keyboards in its library, so their updates are ready before
  anyone asks.
- To settle when b starts: whether builds run in GitHub Actions dispatched by
  the server (signing stays in D6's environment) or on the server's own
  runners; and which key signs them (the official keys, or a separate
  community-build class that MCUboot also trusts). A signature says "built by
  our pipeline from this JSON", not "this JSON is right for your hardware".

#### Hardware stays in the build (D15)

Ruled: hardware facts do not move into the blob to get one image per board.
They (pins, matrix, buses, driver chips, LED and key counts, layout) come from
the JSON through board-gen into the devicetree, and the firmware is built from
them. The blob carries only what can
change without new hardware: keymap, behaviors, timings and settings. This keeps
the blob small, and it keeps Zephyr's build-time device model (drivers and
pinctrl from the devicetree) as the only way hardware is described.

So every keyboard needs its own build, and D14 is the main path, not an edge
case:

- the hardware hash is what tells two builds apart;
- option b's cache matters: many users of one keyboard model share one build;
- in the app's JSON editor, hardware fields are marked "needs new firmware".
  Changing one changes the hardware hash, and the app starts the build path (the
  keyboard's source, or the user's own repo or the build service) instead of a
  config push. Changing anything else stays a config push.

Timings that are already tuned from the blob (matrix debounce and poll period,
behavior timings) stay there: they are settings, not hardware facts.

This only works if the JSON can describe all of a device's hardware, which it
cannot yet; companion track J closes that.

### Trust

- **Level A and B**: the device checks the MCUboot signature, with one key per
  image class (D4). A forged image does not boot.
- **Level C**: the device takes anything. That is how these bootloaders work,
  the same for any board that uses them. The app checks the manifest signature and
  the hash before writing, so a user is protected from a bad download, but not
  from someone with physical access and another tool.
- `ENTER_BOOTLOADER` is sealed (§19) when control auth is on, so a host program
  cannot quietly put a keyboard into a ROM bootloader. Entering by hand still
  works, by design.
- A board with both MCUboot and a ROM route (the U5A5) can have MCUboot
  overwritten through the ROM. We accept that (physical access); a product that
  does not can `rom`-lock it in its JSON (D9).

### Transfer for `remappr-slot`: the `FW` verbs (D1)

As ruled. They are now one route among several, present only on boards with
MCUboot and two slots.

| Verb | Sealed | What it does |
| --- | --- | --- |
| `FW_GET_INFO` | no | identity and routes (below); per image: version, hash, confirmed, pending; max image size |
| `FW_BEGIN(image, size, version, sha256)` | **yes** | erase slot 1 in slices, open a transfer |
| `FW_WRITE(offset, bytes)` | no | write at an explicit offset; idempotent, so a lost frame is resent and a transfer resumes |
| `FW_STATUS` | no | bytes received so far (resume point) |
| `FW_APPLY` | **yes** | check size, hash and the MCUboot signature header; mark slot 1 for a test swap; reboot after the reply |
| `FW_CONFIRM` | **yes** | keep the running image |
| `FW_ABORT` | no | drop the transfer, slot 1 left invalid |
| `ENTER_BOOTLOADER(route)` | **yes** | reboot into one of the board's bootloader routes; in COMMON, since every board has one. `DONGLE.ENTER_BOOTLOADER` stays answered for client #122 |

`FW_GET_INFO` is present on **every** board, including those whose only route
is a vendor bootloader: it is how the app learns the routes. Contents
(layout open, phase 1; paged like `GET_KEY_LAYOUT` if it outgrows a frame):

- image class (the signing-key class, from build config); the build identity
  (Zephyr board target, hardware hash, source); personality and role stay in
  `GET_PERSONALITY_MAP`;
- unit id (`hwinfo`, up to 16 B);
- per image (main, and each sub-chip it reaches): version, build hash, slot
  state;
- per route, derived and declared alike: kind, flags (software entry, entry by
  hand, checked on device, reverts), USB id in that mode, manual-entry kind and
  key;
- the `TBL_UPDATE` values in force, and which of them are defaults;
- compatibility: config reader version, SPI protocol range, radio protocol
  range.

Chunks ride unsealed because the MCUboot signature is the integrity check;
`FW_BEGIN`, `FW_APPLY` and `FW_CONFIRM` are sealed. Throughput on USB: a 190 KB
image in roughly 5–15 s. Device side: Zephyr's `dfu/flash_img` and
`dfu/mcuboot`, no mcumgr, no CBOR.

### Sub-chips (`remappr-forward`)

The app talks only to the host chip. The host forwards each `FW_WRITE` over SPI
into the sub-chip's inactive slot or bank, with no copy kept on the host. This
covers the nRF coprocessor (MCUboot) and the TLSR (its own dual-bank update)
alike: the SPI `FW_*` verbs are the same, and what happens behind them is the
sub-chip's business.

Order, so that an update can always continue:

- **Host at level A** (U5A5 + nRF coprocessor): write both inactive slots, then
  apply both. After the reboot each side confirms only once the SPI link has
  negotiated with the other. If either does not come up, neither confirms and
  both revert.
- **Host at level C** (WB32 + TLSR): the old host stages the sub-chip image
  first, without activating it. Then the host is written through its ROM. The
  new host finds the staged image, checks it against the manifest, activates
  it, and both confirm once the link is up. If the new host does not boot, the
  sub-chip still runs its old image, and the app writes the host's previous
  image back through the ROM (D11).

### Through the dongle (D3)

Unchanged: the same `FW` verbs relayed to a node's short-id, with a windowed
write (`TBL_UPDATE`'s relay window of `FW_WRITE`s in flight, missing offsets
resent), roughly 20–60 s per image. It exists only for level A; a node whose
only route is a bootloader needs a cable. Input keeps priority: the update gets
at most the relay share of airtime while keys or the pointer are live.

### The dongle (D2)

- **Stick:** today its route is `nordic-dfu` (level C), entered by the reset pin
  (#165). Loading MCUboot once through that route adds `remappr-slot` (level A)
  in front. The Nordic bootloader stays, as recovery.
- **Production dongle (own board):** MCUboot with `remappr-slot`, plus a last
  resort per D10b.

### Boards without room for two slots (D10)

Ruled: no separate loader image. A board that cannot hold two slots (the WB32's
256 KB, other small parts) is updated in its bootloader's DFU mode, and the app
asks the user to enter that mode. Where the board has a software entry, the app
offers it first ("restart into update mode") and falls back to the
manual-entry instructions; where it has none, the instructions are the only
way. Either way the image is already in the update cache, so entering DFU mode
is the user's last step, not the start of a download.

This costs nothing new: it is the bootloader-route flow above with the "Enter"
step done by a person. Such a board is level C (or level B, below), never A, and
the app says so on its update page.

**D10b, ruled: chips with no ROM USB bootloader** (nRF52840, nRF54L) get their
DFU mode from MCUboot itself. They need one for two cases: a board too small for
two slots, and the last resort on a two-slot board whose MCUboot or both slots
are damaged (until now only a probe helped). MCUboot's DFU mode
(`BOOT_USB_DFU`, or serial recovery over CDC-ACM; which one is measured in
phase 4) is entered by hand (a button, or a pin reset, as the catalog entry
says) and, on two-slot boards, also by `bootmode` from software. It costs
MCUboot a USB stack; the size is measured in phase 4. Boards that use it are
level B: MCUboot checks the signature and stays in DFU mode until a good image
is written.

### Host backends

The same shape in the app (TypeScript) and in `control_cli.py` (bench and CI):

```ts
interface UpdateBackend {
  kind: RouteKind;
  // Recognise this family's bootloader on USB (id, class, UF2 volume).
  sight(dev: UsbSighting): BootloaderSighting | null;
  // What the bootloader says about itself: serial, board hint, family ID.
  identify(s: BootloaderSighting): Promise<BootloaderIdentity>;
  write(s: BootloaderSighting, a: Artifact, progress: Progress): Promise<void>;
  leave(s: BootloaderSighting): Promise<void>; // reset into the new image
}
```

A registry keyed by route kind picks the backend; `remappr-slot` and
`remappr-forward` share one backend over the existing transports.
`control_cli.py update-dongle` (#165) becomes the `nordic-dfu` backend.

| Backend | Electron | Web build |
| --- | --- | --- |
| `remappr-slot`, `remappr-forward` | existing HID transport | WebHID |
| `usb-dfu`, `usb-dfuse`, `wb32-dfu`, `picoboot` | libusb (node-usb) | WebUSB |
| `uf2` | copy the file onto the mounted drive | File System Access: the user picks the drive |
| `nordic-dfu`, `mcuboot-serial`, `esp-rom` | serial port | WebSerial |

Windows has no driver for most ROM DFU bootloaders, so libusb and WebUSB cannot
open them without one (D12). Bootloaders we build carry Microsoft OS 2.0
descriptors, so Windows binds WinUSB to them with no driver step.

### Recovery

1. Bad image (crash, hang, wrong image): level A reverts at the next reset;
   level B stays in MCUboot's DFU mode; level C, the app writes the previous image
   back. In every case the device can be updated again.
2. Interrupted transfer (cable pulled): `remappr-slot` resumes from
   `FW_STATUS`; bootloader routes start the write again; the update cache keeps
   the image ready either way.
3. Firmware that no longer boots: enter the bootloader by hand; the recovery
   watcher finds it and offers the right image.

## What this covers

- **Any SoC with MCUboot support and a host link** gets level A.
- **Day-one bootloader backends** (D8: `usb-dfu`/`usb-dfuse`, `uf2`,
  `nordic-dfu`) cover the STM32 family and DfuSe-compatible ROMs, every UF2
  bootloader (nRF52 boards with the Adafruit bootloader, RP2040/RP2350, SAMD,
  tinyuf2 on ESP32-S2/S3 and i.MX RT), and nRF5 SDK bootloaders.
- Further families (`wb32-dfu` with the K5 v2, `mcuboot-serial`, `esp-rom`,
  `sam-ba`, `nxp-isp`, `picoboot`) are one backend each, added when a supported
  board needs one.

Adding a board: write its JSON (on the bench, an overlay with the same fields).
Routes that can be derived need nothing; otherwise the `update` section names a
catalog bootloader and any wiring. If those kinds already have backends, that is
the whole job: no C, and nothing new in the package tool or the app. CI refuses
the board if it ends up with no probe-free route. HIL per board: update,
interrupt, wrong image refused, software entry, the keymap's `bootloader` key,
manual entry, unit match, config intact afterwards.

Adding a bootloader family: a catalog `.dtsi`; a route kind (enum value,
mirrored in `protocol.ts` and `control_cli.py`); a host backend in both; an
artifact rule in `tools/fwpkg`; the serial-derivation rule for matching; a row
in the importer's bootloader-name map if the source format names it; the app's manual-entry
text if its hand entry is a new kind; and an entry method if software entry is
new.

## Companion track J: the JSON describes every device

D14 and D15 rest on one assumption: CI can build any device from its JSON
alone. Today that is true only for a matrix keyboard with WS2812 RGB and
encoders. Track J closes the gap. It is cross-repo (board-gen lives in the
client library), mirrored per the wire rule, and runs alongside the update
phases.

### Where it stands

Board-gen emits `remappr,kbd-matrix`, `remappr,keymap` and its layers,
`input-keymap`, `worldsemi,ws2812-spi` (with the STM32 pin mux) and `gpio-qdec`.
Everything else the firmware supports is reachable only through hand-written
overlays and snippets. The build command is not generated either: the board
target, shield and snippets are typed by hand, and leaving out
`-S remappr-radio-spi` has already silently dropped the coprocessor link on the
bench.

Every binding and every compatible the overlays, snippets and shields use, by
kind:

(The emitted / not-yet split below is the October 2026 state. Board-gen has
grown since, with the cluster sides, sliders and the coprocessor link; J1's
coverage check settles the current list.)

| Kind | Bindings and compatibles | What it needs |
| --- | --- | --- |
| **Hardware** | emitted: `remappr,kbd-matrix`, `gpio-qdec`, `worldsemi,ws2812-spi`. Not yet: `remappr,status-led`, `remappr,slider`, `remappr,extra-input`, `gpio-keys`, `remappr,battery`, `remappr,haptic`, `remappr,led-zone`, `remappr,capabilities`, `remappr,mouse`, `remappr,node-bus-port`, `remappr,spi-link`, `remappr,radio-coproc`, `remappr,radio-config`, `zephyr,bt-hci-spi`, displays (`solomon,ssd1306fb`), bus nodes and their pinctrl beyond the WS2812 one (`nordic,nrf-spim`/`-spis` and the STM32 equivalents), and the new `remappr,fw-update`/`remappr,fw-route` | an emitter each |
| **Default keymap** | emitted: `remappr,keymap`, `remappr,keymap-layer`, `input-keymap`. Not yet: `remappr,action-*`, `remappr,key-attr`, `remappr,macro`, `remappr,macro-step`, `remappr,modswap`, `remappr,multitap`, `remappr,type` | the built-in keymap used when no blob is stored: an emitter, so a factory-fresh device types its JSON's keymap, or an explicit "blob only" entry |
| **Image plumbing** | `zephyr,hid-device` (the USB HID interfaces, 43 uses across board overlays) | none per board: one app-level file, the same for every board of that app |
| **Bench only** | `zephyr,native-pty-uart`, the fixtures under `tests/hil/` | never in a product JSON; listed as bench-only |

### Steps

- **J1, the coverage check and the build recipe.**
  - A coverage list beside the bindings names every `remappr,*` binding and
    every upstream compatible used by an overlay, snippet or shield, with its
    kind and, for hardware and keymap entries, the board-gen emitter. It lives
    beside the bindings, not in them, so the bindings stay plain Zephyr YAML.
  - The client library exports the list of compatibles board-gen can emit.
  - A lightweight workflow (no Zephyr SDK, seconds, so it can run on every pull
    request, unlike `ci.yml`) fails on: a binding or used compatible missing
    from the list; a hardware entry without an emitter; an emitter for a
    compatible the firmware no longer has. A new binding without an emitter
    cannot merge unnoticed.
  - Board-gen also emits the **build recipe** (`build.json`): per image, the
    app, board target, shield, snippets, Kconfig fragments, sysbuild settings
    (MCUboot, key class) and sub-images. CI and `tools/fwpkg` build from it, and
    a small `tools/build-from-json` runs it locally. The known traps are
    encoded there once: the per-image `-D<image>_SHIELD`, snippets before `--`,
    `remappr-radio-spi` whenever the JSON has a coprocessor.
- **J2, the rest of the keyboard's hardware:** status LEDs, slider, extra inputs,
  `gpio-keys`, battery, haptic, LED zones, capabilities, displays, update routes;
  and the default-keymap tokens or their blob-only entries.
- **J3, products with two chips.** One JSON describes the main MCU and the
  coprocessor. Board-gen emits both ends of the SPI link (`remappr,spi-link` on
  the main MCU, `remappr,radio-coproc` and the SPI target on the coprocessor)
  from one description, so the two ends match by construction. The recipe
  builds both images and the package carries both (`remappr-forward`).
- **J4, the mouse:** `remappr,mouse` and the sensor's driver node on its bus,
  buttons, wheel encoder.
- **J5, the dongle:** `remappr,radio-config`, status LEDs, USB, update routes
  (the stick's reset line).
- **J6, the node bus:** `remappr,node-bus-port` for products with several
  nodes.

*Done when* every bench device (the U5A5 keyboard with its coprocessor, the
nRF52840 mouse, the stick, the promicro keyboard) builds from a JSON fixture to
a devicetree equivalent to its hand overlay, and the coverage check passes with
nothing unlisted. "Equivalent" means CI compares the normalized `zephyr.dts`,
with fixtures that state the same GPIO flags as the hand overlay (board-gen's
default flags differ from the bench shields', and both are valid). After that,
product hand overlays are deleted; bench fixtures stay.

### Order against the update phases

- J1 is part of update phase 1c: the `fw-update` emitter, the hardware hash and
  the recipe ship together.
- J2 and J3 come before phase 6: the template repo has to build a keyboard from
  its JSON alone.
- J4 and J5 come before mouse and dongle packages are built from JSON.
- J6 comes when a node-bus product ships.

## Phases

1. **Routes, identity, keys**, in three parts (ruled v0.8), each its own PR:
   - **1a, firmware.** `remappr,fw-update` and `remappr,fw-route` (the stick
     moves over from `remappr,bootloader-entry`); derived routes; the first
     catalog entries (`st-rom-stm32u5`, `nordic-open-dfu`, `adafruit-nrf52`);
     the boot-mode and ROM-jump entries; `COMMON.ENTER_BOOTLOADER(route)`;
     `FW_GET_INFO` on every image; real versions in image headers; the
     coprocessor's version over SPI. Mirrored in `control_cli` per the wire
     rule. *Done when* every board in the repo reports its routes through
     `FW_GET_INFO`, and the U5A5 enters its ROM bootloader from software.
   - **1b, keys and packages.** An image class per preset and an ECDSA dev key
     per class in `keys/dev/` (D4); `tools/fwpkg` and the package. *Done when*
     CI builds a package for each board and `tools/fwpkg` checks its own
     output. Built: `tools/fwpkg/fwpkg.py pack` makes one package per
     sysbuild build (every hardware twister scenario; one with no route is
     marked `probe_only`), `verify` checks it, and `hardware.yml` runs both.
     Route to file: `remappr-slot` (derived from MCUboot + slot 1) the signed
     app; `usb-dfuse` the MCUboot + app image over boot and slot 0 on an
     MCUboot board, else the raw app; `uf2` Zephyr's UF2; `nordic-dfu` an
     nrfutil-format zip that fwpkg writes itself. The 1b manifest holds the
     identity (hardware hash null until 1c), the routes and the files, signed
     with the dev manifest key; version ranges and ordering wait for the
     phases that read them.
   - **1c, cross-repo.** The JSON schema's `update` section, board-gen emitting
     it and the build identity (hardware hash), the importer's bootloader-name
     map, and track J1 (the coverage check and the build recipe). *Done when* a
     generated shield and a hand overlay with the same fields build the same
     routes, and a keymap-only JSON change leaves the hardware hash unchanged.
     Built: the hash is SHA-256 of `hardwareView()` (the keys' geometry and
     matrix cells, matrix, pins, hardware, controller board, display parts,
     layer count, node personality, role, sensor and sides, storage, the whole
     `board`) as JSON with sorted keys and null or missing fields dropped. A
     test strips every other field from each golden and checks board-gen's
     output does not change, so the view cannot fall behind the emitters.
     Board-gen also writes `build.json`, which `tools/recipe/build_from_json.py`
     turns into `west build`. The coverage list is `dts/coverage.yaml`, checked
     by `tools/ci/coverage_check.py` in the `coverage` workflow; the client's
     `EMITTED_COMPATIBLES` is checked against it by the client's tests.
2. **Level A on the keyboard main MCU.** The `FW` verbs on the keyboard preset;
   `TBL_UPDATE` (firmware decoder, validation, compiler target); the keymap's
   `bootloader` action through the route table; the host update core in
   `control_cli.py` (registry, update cache, unit matching, config backup and
   restore) with the `remappr-slot` backend. HIL on the U5A5: update, interrupt
   and resume, bad signature refused, crash before confirm reverts, confirm
   window from the blob honoured, config intact after the update.
   Ruled 2026-12-13 (recommendations taken), in three PRs: **2a** firmware,
   **2b** the `control_cli` host core, **2c** the client's `TBL_UPDATE`
   compiler and TypeScript mirror; HIL after all three.
   - Verbs: COMMON `0x19` `FW_BEGIN`, `0x1A` `FW_WRITE`, `0x1B` `FW_STATUS`,
     `0x1C` `FW_APPLY`, `0x1D` `FW_CONFIRM`, `0x1E` `FW_ABORT`
     (`CONFIG_REMAPPR_FW_SLOT`: MCUboot and `slot1_partition`). A sealed frame
     cannot carry a whole SHA-256, so `FW_BEGIN` takes `{u8 image, u32 size,
     8-byte id}`; the id (the file hash's first bytes) only names the transfer
     for resume. Integrity is the image's SHA-256 TLV, which `FW_APPLY`
     checks, and the signature, which only MCUboot checks.
   - Writes go through Zephyr's `flash_img` with progressive erase, in order:
     a frame below the received count is a resend and dropped, one past it is
     refused with the count. Progress and the transfer id are kept in settings
     every 16 KiB, so a transfer resumes after a reset.
   - `FW_APPLY` also checks two protected TLVs sysbuild adds through imgtool:
     `0xA0` image class and `0xA1` hardware identity (`CONFIG_REMAPPR_HW_ID`:
     board-gen's `<maker>/<device>/<node>[@rev]` from `SB_CONFIG_REMAPPR_HW_ID`,
     else the board target; `FW_GET_INFO` record `0x0B` HW_ID). An optional
     `0xA2` 8-byte hardware hash (`SB_CONFIG_REMAPPR_HW_HASH`) and a different
     hardware hash are only the host's warning (D15 changes it on purpose).
   - Confirm: a test image (MCUboot swap type `revert`) polls its checks
     (`usb`, `app`; the board's `confirm-checks`, default `app`) and confirms
     itself when they hold; past the confirm window it reboots so MCUboot
     reverts. `FW_CONFIRM` confirms at once. A hard hang waits for phase 8's
     watchdog. `FW_BEGIN` is refused while a test image is unconfirmed: slot 1
     holds the image it reverts to.
   - `TBL_UPDATE` v1: `u8 set | u16 confirm_s (5–600) | u8 checks | u8 route
     (0xFF: first software route)`, append-only; lock, boot key and relay
     fields arrive with the phases that read them. VALIDATE refuses a route
     software cannot enter. The keymap's `bootloader` action takes that route.
   - `FW_GET_INFO`: the derived `remappr-slot` route (kind 7) after the
     declared ones; records `0x08` SLOT and `0x09` UPDATE.
   - Host (2b): `tools/control_cli/fw_update.py`, a registry with
     `remappr-slot` only, `.remappr-fw` packages checked against the manifest
     key, a cache per unit id, config backup and restore; unit matching by
     unit id (bootloader serials are phase 3). HIL's crash case is a probe
     reset before `FW_CONFIRM`, not crash code in a product image.
   - HIL on the U5A5, 2026-12-13, all pass: an update over `remappr-slot`
     (275 KB in 14 s, about 20 KB/s; confirmed; config intact); a host killed
     mid-transfer resumes at the device's count; a probe reset mid-transfer
     resumes from the last 16 KiB saved; an image signed with another class's
     key is applied, refused by MCUboot at boot, and reported; a probe reset
     before `FW_CONFIRM` reverts; a 10 s confirm window from `TBL_UPDATE`
     reboots the unconfirmed image and MCUboot reverts it. A swap of this
     image takes about 9 s. Found there: a new image whose checks hold
     confirms itself before the host looks, so the host now tells success by
     the running version, not the test flag.
3. **Level C routes.** Backends `usb-dfuse` (U5A5 ROM: software ROM jump and
   BOOT0 by hand, writing the full image), `nordic-dfu` (the stick, replacing
   the `update-dongle` code path), `uf2` (needs a nice!nano-class board on the
   bench); the recovery watcher. HIL: the user enters the bootloader by hand
   and the CLI finds the unit and installs; the previous image is written back.
   Ruled 2026-12-13 (recommendations taken), in three PRs: **3a** firmware,
   **3b** `control_cli`, **3c** the client's parser; HIL after all three.
   - The device reports the USB serial each route's bootloader will show:
     `FW_GET_INFO` record `0x0A` BOOT_SERIAL `{u8 route, ASCII}`, made by the
     formula the catalog entry names (`usb-serial`): `st-uid96` (ST ROM:
     hex8(UID w0 + w2), then the top four hex digits of w1; checked against
     the bench U5A5), `nordic-deviceaddr` (nRF5 SDK Open Bootloader:
     hex4(FICR DEVICEADDR[1] | 0xC000), hex8(DEVICEADDR[0])), `hwinfo`
     (Adafruit nRF52: the hwinfo id in hex). The host compares strings; it
     knows no formulas.
   - Backends in `control_cli` drive `dfu-util` (`usb-dfuse`, the package's
     `full.bin` at its load address) and `nrfutil` (`nordic-dfu`, fwpkg's
     zip), and copy a UF2 onto its drive. The app speaks the protocols itself
     (phase 6). Bootloaders are found by the route's USB id and serial in
     sysfs (`/sys/bus/usb/devices/*`), UF2 drives by `INFO_UF2.TXT`. Changed
     from pyusb at the HIL: pyusb needs write access to read the serial
     string.
   - `update` takes the best level the unit has (`remappr-slot` first);
     `--route` forces one. After a bootloader write the host reconnects,
     checks the version and the config. Without a reported serial it takes
     only a single new bootloader, never one of several.
   - The installed package becomes the unit's last good one and the one
     before it `previous` (D11): `update --previous` puts it back.
   - `recover` is one-shot: it matches a bootloader on USB to a unit by
     serial and installs that unit's pending update or last good package; an
     unknown one needs `--package` and a single bootloader or `--serial`. The
     background watcher is the app's (phase 6).
   - `update-dongle` is now `update --route nordic-dfu` for the dongle,
     entered with COMMON `ENTER_BOOTLOADER`.
   - `uf2` has no board on the bench: unit tests only, its HIL is owed.
   - HIL 2026-12-13, automatic cases pass: the U5A5 reports BOOT_SERIAL
     `203731583936`, the ST ROM's; `usb-dfuse` entered from software found
     the ROM by serial and wrote 341 KB in 21.5 s, config intact;
     `--previous` put the older package back; the stick's `update-dongle`
     wrote 102 KB in 5.9 s, config intact, and its reported serial matches
     its bootloader's. Found there: `CONFIG_SOC_SERIES_NRF52X` does not
     exist (`CONFIG_SOC_SERIES_NRF52`), so the stick's serial was compiled
     out; and the pyusb change above. Manual entry then `recover`, all
     pass: the U5A5 with BOOT0 (PH3) high at reset, twice, and the stick
     with its reset button. Found there: `recover` reopened the unit by
     kind, so with a node attached it never found the dongle; it now tries
     every control interface for the unit's id.
4. **MCUboot on the nRF52840 images** (mouse, coprocessor, stick per D2): new
   partition maps, one probe reflash per bench board; MCUboot's DFU mode per
   D10b, with its size measured. HIL on the mouse and the stick.
   Ruled 2026-12-14 (recommendations taken; the first amended): every
   bootloader choice is a build option whose help says what it does, with
   these as defaults. A product sets them in its JSON (`sysbuild`, passed
   through by `tools/recipe`) or per build with `-DSB_CONFIG_...`.
   - Which images get MCUboot: `SB_CONFIG_REMAPPR_MCUBOOT`, default y for
     every hardware image (the sim preset has none). A build sets n where a
     vendor bootloader must stay first (the promicro's UF2) or none is wanted
     (the keyboard on a DK); the app then links where the board puts code
     without one.
   - Upgrade mode: Zephyr's `SB_CONFIG_MCUBOOT_MODE_*`, default swap with
     revert, as on the U5; overwrite-only is the smaller choice that cannot
     revert.
   - MCUboot's update mode (D10b): `BOOT_USB_DFU` on the stick and the mouse,
     none on the coprocessor (updated through the main MCU, phase 5); a
     build option in 4b. Measured on the stick (MCUboot alone, ECDSA P-256 on
     the CC310): USB DFU 57.3 KB, serial recovery over CDC-ACM 59.1 KB, both
     inside its 60 KB.
   - Nothing in the firmware names a board (ruled 2026-12-14: generic for every
     MCU; the bench boards are configured, never special-cased). The memory
     map is a config input: one devicetree overlay given as
     `-DREMAPPR_FLASHMAP` (a product JSON's `flashmap`, a test scenario,
     board-gen), which sysbuild applies to the app and to MCUboot alike;
     without it the board's own map is used. The Partition Manager is off.
     The bench maps live in `app/remappr/boards/flashmap/`: the stick has
     MCUboot at 0x1000 (60 KB), two 224 KB slots, settings and config kept
     at 0x80000-0x84000; the DK has MCUboot at 0x0 (64 KB), two 472 KB slots,
     config and settings kept in the top 16 KB, so bonds and configs keep
     their addresses. The U5 and nRF54 maps moved there from the board
     overlays and their MCUboot copies.
   - The stick gets MCUboot once through its Nordic bootloader (`nordic-dfu`,
     MCUboot and the signed app as one image at 0x1000); the DKs by probe.
   - Routes: the stick `remappr-slot`, then `usb-dfu` (SW1 held at reset),
     then `nordic-dfu`; the mouse `remappr-slot`, then `usb-dfu` (Button 1
     held at reset). The host gains a plain `usb-dfu` backend.
   - PRs: **4a** MCUboot and the flash maps, **4b** the update mode, the routes
     and the host backend, **4c** the client if it must read anything new;
     HIL after 4a and 4b on the mouse (DK 1050257535) and the stick.
   - 4b as built: `SB_CONFIG_REMAPPR_MCUBOOT_DFU` (none, or `_USB`: MCUboot's
     `BOOT_USB_DFU_GPIO` on the `mcuboot-button0` alias, plus
     `BOOT_USB_DFU_NO_APPLICATION`, serial recovery off), default none on
     every MCU; the mouse scenarios turn it on, not the stick's (HIL below).
     MCUboot enumerates as `1209:0005` "Remappr Bootloader" with the hwinfo
     serial. It writes over slot 0 (DFU alt 1: inside MCUboot, Zephyr's
     flash_img targets slot 0), so the route is checked but does not revert.
     After a DFU session MCUboot resets instead of jumping: an action hook
     (`subsys/remappr/bootloader/mcuboot_usb_dfu_reset.c`, added to MCUboot
     by this module) and `USB_DFU_REBOOT` when there was no image; without
     it the app's USB never starts (MCUboot's stack used the nRF VBUS and
     power-ready events). It has no software entry: MCUboot's USB DFU reads
     no boot mode, and on a two-slot board `remappr-slot` already covers
     that case. The route is
     the catalog entry `dts/remappr/fw-update/mcuboot-usb-dfu.dtsi`, which
     sysbuild enables in the app; FW_GET_INFO lists it after the board's
     routes. Stick MCUboot: 57.3 KB of 60 KB. On an MCUboot board the
     `nordic-dfu` artifact is now MCUboot plus the signed app from the boot
     partition (the Nordic bootloader writes at its own app start). The
     `hwinfo` serial is the last 8 bytes of the id, as Zephyr's USB stack
     makes it.
   - 4b HIL 2026-12-14: DK 1050257535 (dongle preset, the mouse preset's
     sensor answers and could move the PC cursor): Button 1 at reset ->
     `1209:0005`, `update`/`recover` over usb-dfu wrote 155 KB in 17 s,
     running v0.1.1 after, the unit back on USB by itself. Stick: MCUboot +
     app installed over `nordic-dfu`, config v28 intact (after a fix:
     `fwpkg` now pads the Nordic zip to whole words, as nrfutil does; an
     odd length failed the bootloader's CRC). The stick's MCUboot USB DFU
     is unreachable by hand: its Open Bootloader enters its own DFU on SW1
     at power-up and on RESET, and it already covers manual and software
     recovery, so the stick builds without it (ruled 2026-12-14). Later
     (2026-12-16) the stick dropped MCUboot altogether: see D2. Linux
     needs a udev rule for `1209:0005` (dfu-util opens the USB device).
5. **Sub-chips.** SPI `FW_*` into the coprocessor; paired apply and confirm, and
   the ordering rules. HIL: break either image, both revert.
6. **Releases and the app.** `release.yml` and `beta.yml` (#257) extended
   (ruled v0.8): the `products/` matrix, the package and sign jobs, packages
   and the index in place of raw images, verify by signature, both signing
   modes run once end to end with throw-away keys; the same jobs callable as a
   reusable workflow; the keyboard template repo with its scheduled
   follow-the-official-release build (D14 a; needs track J2 and J3); TypeScript port of the core and
   backends (Electron and web); fetching from GitHub (index, channels, release
   sources and their trusted keys, lookup by build identity); the update page per device
   (versions, level, progress, "enter DFU mode" guidance); the recovery page;
   the update settings (`TBL_UPDATE` and lock in the device's config editor, the
   host preferences); config migration across reader versions; hardware fields
   marked "needs new firmware" in the JSON editor, with the build path behind
   them (D15); the Windows driver step (D12).
7. **Through the dongle.** Windowed relayed writes; HIL: mouse and keyboard
   updated over 2.4 GHz.
8. **Hardening.** Watchdog confirm policy, anti-rollback counter in release
   builds, the production keys made and stored (D6), the `rom` lock on the U5A5
   applied and reversed on hardware (D9).
9. **Build service** (D14 b), with the community server: `POST /v1/build`,
   builds cached by build identity, prebuilds on each official release. Its
   runner and signing key are settled when this phase starts.

The K5 v2's `wb32-dfu` backend and TLSR forwarding land with its port plan's P11
(unified USB update), on top of phases 1–5.

## Decisions

Ruled 2026-10-13:

- **D1 Transfer protocol:** the `FW` verbs on RUCP, not mcumgr SMP. In v0.2
  they serve the `remappr-slot` and `remappr-forward` routes.
- **D2 The stick:** MCUboot behind its Nordic bootloader, installed once; the
  Nordic bootloader stays as recovery. Amended 2026-12-16 (user): no MCUboot on
  the stick. Its Open Bootloader CRC-checks the image it installed (MCUboot +
  slot 0) on every reset and ignores `NO_VALIDATION`; every MCUboot swap or
  revert rewrites slot 0, so the stick stayed in the Nordic DFU after a
  `remappr-slot` update. The app links from 0x1000 and the stick updates over
  `nordic-dfu` only (entered by software through the reset pin). HIL
  2026-12-16: one nordic-dfu install moved the stick off MCUboot (config v28
  and both bonds kept); a second update, a 70 s soak and a replug all came back
  to the app.
- **D3 Wireless:** USB first; through the dongle in a later phase.
- **D4 Signing key:** ECDSA P-256, one key per device type. In v0.3 "device
  type" is the image class, set by build config.

Ruled 2026-10-14:

- **D5 Where releases come from:** GitHub Releases on tags (see Releases).
  Local packages only for developers.
- **D6 Who signs:** GitHub Actions, with keys as secrets of a protected
  environment by default; offline signing supported as the other mode of the
  same step.
- **D7 Route model:** routes per board, derived from the build or declared in
  the product JSON, one host backend per bootloader family.
- **D8 Day-one backends:** `remappr-slot`/`remappr-forward`,
  `usb-dfu`/`usb-dfuse`, `uf2`, `nordic-dfu`; the rest when a supported board
  needs them.
- **D9 Trust and locking:** the app checks a signed manifest and the hash before
  writing; `ENTER_BOOTLOADER` is sealed under §19. Nothing is locked by default;
  a product may ask for a `software` or reversible `rom` lock in its JSON (see
  Locking a bootloader).
- **D10 No room for two slots:** no separate loader image; the board is updated
  in its bootloader's DFU mode and the app asks the user to enter it (see Boards
  without room for two slots).
- **D11 Writing the previous image back for level C:** the app keeps the last
  good package per unit and offers "put back the previous version".
- **D12 Windows drivers:** the desktop app installs WinUSB for known bootloader
  USB ids on first use (libwdi).
- **D13 Where bootloader facts live:** the catalog in this repo, as devicetree
  includes under `dts/remappr/fw-update/`.

- **D10b Chips with no ROM USB bootloader** (nRF52840, nRF54L): MCUboot's own
  DFU mode, entered by hand (and by `bootmode` on two-slot boards). See Boards
  without room for two slots.
- **D14 Keyboards whose JSON is not in this repo:** most JSONs live on the
  community server, and users may keep their own locally. Now: a reusable
  GitHub workflow and a template repo, run by a keyboard's maintainer or by the
  user (option a). Later: a build service on the community server (option b).
  The app finds updates by build identity. See Builds for every keyboard.
- **D15 Hardware facts stay in the build** (D14's option c not taken): pins,
  matrix, buses, driver chips, counts and layout go JSON → board-gen →
  devicetree; the blob holds only keymap, behaviors, timings and settings, and
  stays small. Every keyboard has its own build. See Hardware stays in the
  build.

Ruled 2026-12-12 (v0.8, recommendations taken):

- **D16 Refresh first.** The plan is brought in line with the code before any
  phase starts, as this version; no earlier ruling changes.
- **D17 Image class = preset.** `keyboard`, `mouse`, `joystick`, `dongle`,
  `coproc`, one dev key each; it refines D4 now that one app builds every image.
- **D18 Phase 1 in three parts:** 1a firmware, 1b keys and packages, 1c
  cross-repo, in that order, each its own PR.
- **D19 Phase 6 extends the release flow of #257** rather than adding a new
  workflow; the reusable workflow D14 (a) needs is the same jobs made callable.

Still to work out, not decisions:

- the exact `FW_GET_INFO` layout and verb numbers (phase 1);
- the JSON `update` field names and schema, `update.lock` included (phase 1,
  cross-repo);
- the serial derivation per bootloader (phase 1 for ours, ST and Nordic);
- the U5A5 ROM bootloader's USB pins and entry (AN2606 / AN3156: the U5 has USB
  DFU, but which pins is unconfirmed);
- which STM32U5 option bytes the `rom` lock uses, and that the firmware can set
  and clear them itself (phase 8);
- the WB32 ROM DFU protocol (from Westberry's Apache-2.0 `wb32-dfu-updater`);
- the nRF52840 partition maps, and MCUboot's size with a USB stack (phase 4,
  D10b);
- the `index.json` and manifest schemas, and the `release` environment's
  reviewers (phase 6);
- how the template repo's keys are made and stored as its secrets without the
  user handling a private key (phase 6);
- how a community entry names its build repo, and how the app shows a source
  the user has not trusted yet (phase 6, with the community server).

## Inputs from the 2026-11 audit

The November 2026 audit found these on `main` (`909e586`). They
are inputs to this plan, not fixed by the audit PRs:

- No product image calls `boot_write_img_confirmed()`; only the cluster
  simulator does (`app/remappr/src/sim/main.c:98`). Test swaps are never
  confirmed, so MCUboot rollback is never exercised, and downgrade prevention
  is not set.
- The keyboard preset has MCUboot on the nRF54 and STM32U5 boards but no SMP /
  image management.
- The radio coprocessor's `FW_*` SPI verbs are stubs
  (`app/remappr/src/coproc/spi_host.c:313`).
- A main MCU updated past the coprocessor's SPI-link version holds the link
  down for good (`subsys/remappr/radio_link/radio_link_spi.c:1035`):
  wireless stays dead until the coprocessor is reflashed over SWD. "USB updates
  both chips" has to update the coprocessor first, or the main image has to
  keep speaking the older link version.
- An update can destroy the user's config (audit #68–#70). The audit's PR J
  fixes this; "an update never loses the user's config" depends on it.
