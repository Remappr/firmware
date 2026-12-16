# Device logs over the control link (plan v0.1)

Status: draft, 2026-12-16. Nothing built yet. Rulings needed: see "Open questions".

## Why

Today a board's log only reaches a host through a UART console (an ST-LINK or
J-Link virtual COM port on the bench) or SEGGER RTT (a debug probe). A real
product board has neither: a Pro Micro, a nice!nano, a dongle stick or a
finished keyboard only has its USB port, and sometimes only its radio.

The case that prompted this (2026-12-16): the `nrf52840_test` Pro Micro on the
current tree. Its LEDs animate, so the firmware runs, but it never enumerates
on USB and never pairs over the radio. Its UART pins are matrix rows and it
has no probe, so there is no way to ask it what went wrong. Every hypothesis
costs a reflash by double-tapping RESET.

## Goal

Read a board's log from the Remappr app or `control_cli` over whatever link it
already has, with no extra cable, probe or USB class:

1. Live log lines while connected (USB, BLE, through the dongle, through a
   cluster coordinator).
2. The log of the boot that failed, read after the next good boot or over the
   radio when USB is down.
3. A visible boot stage when nothing can be read at all.

## Constraints

- **No new USB endpoints.** Some images already use every endpoint the
  controller has (the U575 rig drops its pointer interface for the budget).
  A CDC-ACM console adds three endpoints and a second host driver.
- **Config-gated** (HARD RULE, config-gates-memory): only configured code is
  built; buffers sized from config; nothing in a release image unless chosen.
- **Same verbs on every transport**, so the dongle relay (§6) and the cluster
  relay (§7.3/§7.4) carry them like any other COMMON verb.
- Works on every MCU family (firmware-generic rule): Zephyr logging only, no
  vendor API.

## Design

### A. Log ring + backend (firmware)

A Zephyr log backend (`LOG_BACKEND_DEFINE`) that formats each message into a
RAM ring buffer of `CONFIG_REMAPPR_LOG_RING_SIZE` bytes (oldest lines dropped
first). It runs in deferred mode, so formatting stays off the hot paths. Each
line carries a sequence number, so a reader can resume and see what it missed.

### B. Verbs on the control link

In the COMMON namespace, next to GET_DIAGNOSTICS:

| Verb | Arg | Reply |
|---|---|---|
| `LOG_READ` | u32 from_seq | lines from `from_seq`, paged to the frame budget; next seq; lines dropped |
| `LOG_CLEAR` | – | – |
| `LOG_LEVEL` | module id or all, level | the level now (runtime filter, `log_filter_set`) |

Plus an event class for `SUBSCRIBE_EVENTS`: a `LOG_LINE` event pushes new lines
while a host listens. It is fire-and-forget like the other events and is
dropped when nobody reads, so it never blocks the device (see the June
`control_usb` blocking-send bug).

These go over the existing vendor control HID interface (usage page 0xFF52),
BLE control and both relays, with no new endpoint. Reads are plaintext; with
control auth on, `LOG_LEVEL` and `LOG_CLEAR` are mutations and need the sealed
session.

### C. Boot log that survives a reset

- A small `__noinit` RAM region holds the last N lines, the reset reason and a
  **boot stage marker**: a byte each init step writes before it starts
  (`clock`, `storage`, `config`, `crypto`, `usb`, `radio`, `main loop`).
- On a fault or watchdog reset the backend's panic mode flushes its lines there.
- The next boot exposes it as `LOG_READ` page 0 ("previous boot"). An image that
  hangs partway (as on the Pro Micro) shows the last stage it reached.

### D. When nothing can be read

- **Over the radio:** a radio node whose USB never comes up can still pair and
  answer `LOG_READ` through the dongle, so the dongle becomes the debug port.
- **Status LED code:** where the board has a status LED or RGB, a stuck boot
  blinks its stage number. Optional; config-gated.

### Host side

- `control_cli log [--follow] [--previous] [--short-id N] [--via-member N]`.
- App: a "Device log" tab in Diagnostics (live, previous boot, copy and save),
  for any connected device, node or member.

### Not chosen

- **CDC-ACM console class:** standard tools, but +3 endpoints and a second
  host driver. It stays a local debug build only (scratch conf), never a preset.
- **SEGGER RTT:** needs a probe.

## Phases

1. Firmware ring backend + `LOG_READ`/`LOG_CLEAR`/`LOG_LEVEL` + `control_cli log`;
   native_sim tests (ring wrap, paging, dropped count, relay path).
2. Boot stage markers + previous-boot log in retained RAM; reset reason.
3. App Diagnostics "Device log" tab (client verbs, then app UI).
4. Optional: LED stage codes.

## Open questions

1. Which images carry it: dev presets only, or release too at WRN level?
2. Ring size default (proposed 2 KB dev, 512 B release if on).
3. Live push events, or pull-only `LOG_READ` to start?
4. LED stage codes: wanted, and on which LED?

## Immediate use: the Pro Micro

Leading hypothesis to test first. `subsys/remappr/hid/usbd.c` enables USB on a
VBUS-sensing controller only when the `USBD_MSG_VBUS_READY` message arrives.
If that message never comes on this board (for example, VBUS already present
when the UF2 bootloader hands over), USB stays off while everything else runs,
LEDs included. The June firmware enabled USB unconditionally. The radio not
pairing is probably separate: the board may still hold a June bond to another
dongle and keep resuming it. A test image that enables USB when VBUS is already
present at init, plus a bond wipe, answers both with one reflash.
