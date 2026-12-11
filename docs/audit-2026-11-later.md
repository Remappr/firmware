# Later audit, November 2026: generator, tools, client and app

This is the follow-up to [audit-2026-11.md](audit-2026-11.md). It sweeps the
four areas that report left for later (L1–L4):

- the board generator,
- the Python tools,
- the TypeScript client (`remapprClientFirmware`),
- the host app (`remappr`).

Snapshots audited:

| Repo | Ref | Commit |
| --- | --- | --- |
| Firmware | `main` | `909e586` |
| Firmware, newer wire | `feat/intl-keys`, top of the open fix stack | `fb8abd3` |
| Client (`Wolffyx/remapprClientFirmware`) | `feat/remappr-firmware-improvements` | `5013071` |
| App (`Wolffyx/remappr`) | `feat/remappr-firmware-improvements` | `9207f0b` |

All sweeps were read-only. Each finding has an id, a size (S small, M medium,
L large) and a confidence. **C** means confirmed by reading the code; for drift,
both sides were read. **S** means suspected: it needs a test or a bench check
that reproduces it before it is fixed, and it is dropped if it does not
reproduce. Line numbers are as of the commits above.

Location prefixes:

- `client:` is a path in `remapprClientFirmware`.
- `app:` is a path in `remappr`.
- `bench-tools:` is the workspace bench scripts, which are outside every repo.
- Bare paths are in this firmware repo.

Client and app findings are fixed in their own repositories. Those PRs base
`feat/remappr-firmware-improvements`.

Checks run during the sweep:

- `py_compile` on every tool passes.
- `ruff`, read-only, gave 13 hits; the real ones are listed below.
- The `tools/config_compiler` tests pass 5/5.
- `gen_font.py` output matches `lib/ui/canvas/font_5x7.c`.
- A 65-cell `REMAPPR_MATRIX_KEYMAP` fails `dtc` (see L1.1).
- The client and app tests were not run, because the extracted trees have no
  `node_modules`.

## The firmware wire owed to the hosts

`feat/intl-keys` (the open PR stack #168–#177) changes the wire in six places.
Where each one stands on the host side:

| Item | Firmware | Host status |
| --- | --- | --- |
| Radio report `KBD_EXT` = `0x0C` (usages 0x78..0xA7) | `lib/radio_proto/include/remappr/radio_proto.h` | No host decodes radio reports. Nothing owed. |
| SPI link `CAP_KBD_EXT` = bit 2 | `lib/spi_link/include/remappr/spi_link.h` | Firmware-internal. Nothing owed. |
| NKRO report 22 B (`[mods][21-byte bitmap]`, usages 0..0xA7) | `lib/hid_report/include/remappr/hid_report.h` | The client and app never parse HID reports. The bench soak checker does: **L2.25**. |
| Part setting `0x34` eager-press | `include/dt-bindings/remappr/sensor.h` | `control_cli` has it on intl-keys. **Missing** from the client registry (**L3.14**), so the app part-settings UI cannot show it (**L4.20**). |
| BLE mouse report id 4 | `subsys/remappr/ble/ble.c`, `hid_report_desc.h` | The hosts only use the vendor control GATT service. Nothing owed. |
| 0x77 usage clamp | `REMAPPR_KBD_USAGE_MAX` 0x77 → 0xA7 | No host clamps at 0x77, so there is nothing to relax. The hosts go the other way: they accept usages 0xA8..0xDD that the firmware drops silently (**L3.21**), and one doc comment still says 0x77 (**L3.22**). |

Also on intl-keys: the commit trailer makes the config capacity 16 B smaller,
a failed COMMIT now reverts, and version `0xFFFFFFFF` is refused. No host
checks capacity before a push (**L3.9**, **L2.9**) or re-reads the version
after a failed commit (**L3.8**).

Found clean:

- **Universal framing and §9.2 fragment reassembly** in both `control_cli` and
  the client.
- **Every reply decoder.** GET_DEVICE_INFO, GET_LIMITS, link limits, error
  counters, cluster diag, the rate verbs, unicode, key/input layout, the MOUSE,
  JOYSTICK, PART and DONGLE records.
- **The §19 handshake crypto** on both hosts.
- **The RMBC container and table layouts** in the client compiler and the
  Python builders. Every table they emit matches its decoder byte for byte;
  the joystick builders only lag a version behind (L2.16, L3.19).
- **The emitted kbd-matrix, input-keymap and keymap properties**, and the three
  old generator bug classes (#70, #93, #102) stay fixed.
- **Terminology.** No "satellite" anywhere, and no other firmware's names in the Remappr
  keymap path.

## L1 — Board generator (`client:src/config/compilers/remappr/board.ts`, JSON → shield DT)

| # | Finding | Where | Size | Conf |
| --- | --- | --- | --- | --- |
| L1.1 | A board with more than 64 keys produces an overlay that does not compile. `REMAPPR_MATRIX_KEYMAP` is built on `FOR_EACH_IDX`, and Zephyr caps that at 64 arguments. Reproduced: 64 cells pass `dtc`, 65 give a syntax error, so every TKL or full-size board fails. Emit explicit `MATRIX_KEY()` entries or a chunked macro, and add a >64-key test. | `client:src/config/compilers/remappr/board.ts:260,311-313`, `include/dt-bindings/remappr/layout.h:103` | M | C |
| L1.2 | The STM32 WS2812 frames are still `0xF0`/`0xC0`. Commit `85b9eea` (HW-verified) moved bench14 to `0x78`/`0x60` because LED 1 stuck on green. The generator brings that bug back, its comment calls the old value "bench-proven", and `board.test.ts:264` locks it in. The frames are also fixed constants while `spiMaxFrequency` can be set, so another clock gives wrong bit timing. | `client:src/config/compilers/remappr/boardHardware.ts:80-84,113-114`, `client:src/config/compilers/remappr/board.test.ts:264`, `boards/shields/remappr_bench14/remappr_bench14.overlay:92-99` | S | C |
| L1.3 | Pin labels are resolved inconsistently; this is the same class as the #102 ST-label bug. Encoder pins skip the ST fallback, so `PA0` goes out verbatim. nRF `P0.xx` labels are never resolved for matrix, encoder or sensor pins, although `parseNrfPin` exists and the WS2812 pin uses it. Fix: one shared resolver, gated on the SoC. | `client:src/config/compilers/remappr/boardHardware.ts:42-58`, `client:src/config/compilers/remappr/board.ts:74-91`, `client:src/config/pinmaps.ts:158-164` | S | C |
| L1.4 | Errors that guarantee a broken build are only warnings: an unresolved label emitted verbatim, missing pins, a cell index past the GPIO count. `board.ts` never raises an error. With no matrix pins (a mouse, joystick or dongle, or wiring given only in `hardware.kscan`), it still emits `remappr,kbd-matrix` without the required GPIOs. | `client:src/config/compilers/remappr/board.ts:85-90,230-241,298-307`, `client:src/config/compilers/remappr/boardHardware.ts:52-57,264-268` | M | C |
| L1.5 | `board.controller` is documented and named in the generator's own diagnostics, but is never read. `keyboard.hardware.kscan` is the schema's validated wiring, including debounce and `direct`, and is ignored too. | `client:src/config/compilers/remappr/board.ts:86,219-231`, `client:src/config/controller.ts:14-28`, `client:docs/json-config.md:282-284`, `client:src/config/schema.ts:669-688` | S | C |
| L1.6 | Missing validation. Cells are not checked against the row/col GPIO counts (fails a firmware BUILD_ASSERT). A duplicate `[r,c]` cell silently kills one key. Duplicate pins are not caught (a row equal to a column, or the encoder, sensor or WS2812 pin reusing a matrix pin). Pins that collide with buses the board already owns (coprocessor SPI, console or node-bus UART) are not caught either. | `client:src/config/compilers/remappr/board.ts:230-260`, `client:src/config/schema.ts:1435-1470` | M | C |
| L1.7 | `emitWs2812` on a board that is neither nRF nor RP2040, such as an STM32 without `ws2812.stm32`, emits `compatible = "nordic,nrf-spim"` and a FIXME pinctrl. That overrides the STM32 SPI controller node. | `client:src/config/compilers/<target>/hardware.ts:248-256,416-417`, `client:src/config/compilers/remappr/boardHardware.ts:159-160` | S | C |
| L1.8 | Free strings reach the DT unchecked. `meta.name` goes into a `/* */` comment, so a `*/` breaks the file. `board.encoders` has no schema at all. A leading `&` in `ws2812.spi` or `sensor.bus` gives `&&spi3`. | `client:src/config/compilers/remappr/board.ts:270`, `client:src/config/schema.ts:886-902`, `client:src/config/compilers/remappr/boardHardware.ts:90,228-229,315-317` | S | C |
| L1.9 | The placement is a bare `KEY()` per key, with rows guessed from `Math.round(y)`. All geometry is lost (2u keys, split gaps, rotation), so GET_KEY_LAYOUT shows the app the wrong board. `max-layers` equals the number of authored layers, so a one-layer bootstrap can never take a second layer from the app. | `client:src/config/compilers/remappr/board.ts:52-64,257-261,324-327`, `include/dt-bindings/remappr/layout.h:7-23` | M | C |
| L1.10 | Keys with `element: "encoder"` or `"slider"` get fake matrix cells and positions instead of extra-input or slider nodes. A derived fake cell can collide with a real key. | `client:src/config/compilers/remappr/board.ts:256-261`, `client:src/config/types.ts:205-208` | M | C |
| L1.11 | Most firmware DT features cannot be generated: node-bus-port (so a split cannot be one device), input-layout, extra-input, slider, display, battery, power-off, status-led, haptic, capabilities, bootloader-entry, `remappr,mouse`, radio and SPI-link, led-zone, channel defaults, and direct-pin matrices. Only `poll-period-ms` is emitted for the matrix; settle time, debounce, sleep poll and intl-keys `debounce-press-mode` cannot be set; the qdec timings are hardcoded. Every product beyond a matrix with a strip, a qdec or one sensor is still hand-written DT, which breaks the JSON → board-gen rule. | `dts/bindings/*.yaml`, `client:src/config/compilers/remappr/board.ts:263-266,295-297`, `client:src/config/compilers/remappr/boardHardware.ts:230-232` | L | C |
| L1.12 | A generated `gpio-qdec` is not recognised by capability inference, which only knows `nordic,nrf-qdec`, so the device reports no `CAP_ENCODERS`. `board.sensor` emits no `remappr,mouse` node, so there is no `CAP_POINTER` and the mouse app finds no node. | `subsys/remappr/capabilities/caps_dt.c:61-69`, `client:src/config/compilers/remappr/boardHardware.ts:197-247,304-342` | S | C |
| L1.13 | A generated shield links only on the five boards that already have an `app/keyboard_node/boards/*.overlay`: `hid.c` needs `hid_kbd` and the shield emits no HID node. A custom board, which the docs promise, fails, and nothing says so. | `subsys/remappr/hid/hid.c:147`, `client:src/config/bundle.ts:536-548` | M | C |
| L1.14 | The client's pin-map table is a hardcoded list of legacy boards matched by exact string. It has none of the firmware's boards (promicro, nrf52840dk, nucleo_u5a5zj_q, nrf54lm20dk) and no Arduino-header nexus. These are hardware facts in host code. | `client:src/config/pinmaps.ts:47-59,109-117` | M | C |
| L1.15 | `chain-length` is never compared with the key count or an LED map, and no `remappr,led-zone` is emitted. `board.storage` can force NVS on 16-byte-write-block flash, which the firmware Kconfig already chooses correctly on its own. | `client:src/config/compilers/remappr/boardHardware.ts:112,157-160`, `client:src/config/compilers/remappr/board.ts:199-214` | S | S |
| L1.16 | No test runs cpp and `dtc` on the output, and there are no golden files; every assertion is a `toContain` substring. That is how #70, #93, #102 and L1.1 got through. bench14 says it was "generated by remappr" but has drifted, with no regeneration check. | `client:src/config/compilers/remappr/board.test.ts:118-390`, `boards/shields/remappr_bench14/remappr_bench14.overlay:1-10` | M | C |
| L1.17 | `schema/remappr.keymap.schema.json` calls itself the "single source of truth" but is the June M3 schema, with `additionalProperties: false` and no `keyboard`, `board` or `node`. It rejects every board-gen input. Regenerate it from the client's zod schema, or delete it. | `schema/remappr.keymap.schema.json:1-13` | M | C |

## L2 — Python tools and the firmware-tree compiler (`tools/`)

| # | Finding | Where | Size | Conf |
| --- | --- | --- | --- | --- |
| L2.1 | The persistent X25519 owner key is written to `/tmp/remappr_hil/host_id.key` with mode 0644, in a 0755 directory. Any local user can complete the §19 handshake as the owner. `/tmp` is a RAM tmpfs, so the key is also lost on every reboot and the device needs a rebind. Store it under `$XDG_CONFIG_HOME` with mode 0600, and add `--key`. | `tools/control_cli/control_auth_cli.py:60,111-117`, `tools/control_cli/relay_auth_cli.py:58,196-201` | S | C |
| L2.2 | `relay_auth_cli` takes the first frame it reads as the reply, with no request-id match and no FRAG reassembly. After an ERR_STATE retry it can accept a stale reply. LIST_NODES with more than 3 nodes is truncated, and the leftover fragments pollute the next read. | `tools/control_cli/relay_auth_cli.py:115-130,221-237` | S | C |
| L2.3 | `relay_auth_cli` prints the firmware version from `d[4..6]`, which are schema-low, schema-high and fw_major; the version is at `d[6..8]`. Every run prints a wrong version. | `tools/control_cli/relay_auth_cli.py:243,254,288,315`, `subsys/remappr/control/control.c:217-224` | S | C |
| L2.4 | Sealed replies are decrypted at the length the host expects. A short sealed ERR_ARG raises an uncaught InvalidTag traceback, and the real status is lost. The device-to-host counter is never checked, so a replayed reply is accepted. | `tools/control_cli/control_auth_cli.py:160-176`, `tools/control_cli/relay_auth_cli.py:174-179`, `subsys/remappr/control/control.c:1858-1878` | S | C |
| L2.5 | Firmware verbs with no CLI command: GET_CAPABILITIES, GET_MANIFEST, ROLLBACK_CONFIG, READ_CONFIG_CHUNK, QUERY_STAGE_OFFSET, GET_CONFIG_METADATA, SET_BASE_LAYER/GET_LAYER_STATE, SET_RGB, the whole PROFILES namespace and PART GET_IO. The mirror rule is only partly met, and config read-back exists only as ad-hoc copies (`control_auth_cli`, `bench-tools:cfgdump.py`). | `tools/control_cli/control_cli.py:49-101`, `subsys/remappr/control/include/remappr/control.h:52-170,833-866` | M | C |
| L2.6 | `SENSOR_SETTING_IDS` lacks `deadband` (0x45) on main and on intl-keys, so `sensor-set 0 deadband 3` crashes on `int("deadband", 0)`. `INPUT_KIND_NAMES` stops at pointer, so consumer, sysctrl and slider print as raw hex in `monitor`. | `tools/control_cli/control_cli.py:219-230,314`, `include/dt-bindings/remappr/sensor.h:70`, `lib/node_proto/include/remappr/node_proto_msg.h:95-113` | S | C |
| L2.7 | The PID picker breaks relayed use. `change-channels` is not in `relay_cmds`, so it opens the keyboard. `get-inputs`, `unicode-mode`, `set-unicode` and `host-*` take `--short-id` but open the keyboard PID and send a nonzero target on a direct attach, which is refused. Fix: any nonzero short id means relayed. | `tools/control_cli/control_cli.py:2066-2086` | S | C |
| L2.8 | Per-family PIDs are hardcoded (sensor → 0x0003, joystick → 0x0004). The PID is a per-board `CONFIG_REMAPPR_USBD_PID`, and 0x0003 is set on one board only. Pick the device by enumerating VID 0x1209 control interfaces and reading GET_PERSONALITY_MAP. | `tools/control_cli/control_cli.py:38-42,2083-2086` | M | C |
| L2.9 | `push` hardcodes 16-byte alignment and never reads GET_LIMITS (`blob_align`, `max_config_bytes`), so an oversize blob fails mid-stream. On intl-keys the capacity is 16 B smaller. | `tools/control_cli/control_cli.py:1844-1862`, `subsys/remappr/control/control.c:961-975` | S | C |
| L2.10 | `sensor-cal --watch --ch N` polls GET_PROCEDURE_STATUS without the channel byte, so it reads channel 0. `sensor-get` has no `--ch`. | `tools/control_cli/control_cli.py:1279-1290,1375-1379,2000-2002` | S | C |
| L2.11 | `haptic` and `display` are mutations but retry when relayed, so a pulse can fire twice. Retry is decided by `"timeout" in str(e)`. | `tools/control_cli/control_cli.py:614,1014-1015,1028-1029` | S | C |
| L2.12 | The legacy `request()` raises on the first cmd/seq mismatch, so a late reply to a timed-out request aborts the next command. The universal path skips stale frames; this path should too. | `tools/control_cli/control_cli.py:441-458` | S | C |
| L2.13 | `cmd_get_master` has a dead "no master node" branch: the dongle answers ERR_STATE, never an empty reply. | `tools/control_cli/control_cli.py:782-785`, `app/dongle/src/dongle_relay.c:335-344` | S | C |
| L2.14 | `import hid` at the top level means `make_mouse_blob --sensor`, which only needs a constant table, requires hidapi. The parsers cannot be unit-tested without it. Split the constants and parsers into a hid-free module. | `tools/control_cli/control_cli.py:33-36`, `tools/control_cli/make_mouse_blob.py:145` | S | C |
| L2.15 | The `redact` check computes `same_prefix` and never uses it (ruff F841). It also ignores the read-back macro flags, so a corrupted header still passes. | `tools/control_cli/control_auth_cli.py:335-349` | S | C |
| L2.16 | `make_joystick_blob` emits only TBL_JOYSTICK v1 with shaping inside. The firmware moved shaping to TBL_PART, and v1 is read for one release only. | `tools/control_cli/make_joystick_blob.py:81-95`, `lib/config_blob/include/remappr/config_blob.h:1055-1084` | M | C |
| L2.17 | `make_mouse_blob` writes only TBL_PART v1, with channel 0. No builder range-checks its inputs (`u8()` masks `--hid-submit-ms` 300), so errors surface only after the push. | `tools/control_cli/make_mouse_blob.py:154-168`, `tools/control_cli/make_dongle_blob.py:45-54` | S | C |
| L2.18 | `make_cluster_blob` hardcodes bench hardware: the 14-key bench14 matrix plus the button, per-label usages, and the follower UID format copied from `nb_send_hello`. That breaks the JSON → board-gen rule. | `tools/control_cli/make_cluster_blob.py:51-61,239-241,265-277` | M | C |
| L2.19 | The RMBC encoder exists five times (`make_cluster_blob`, `control_auth_cli`, `config_compiler/blob.ts`, the client's `blobWriter.ts`, and C `blob_builder.h`). Hidraw discovery and the §19 session exist three times, and the relay copy has already drifted (L2.2). Fix: one shared Python transport and auth module. | `tools/control_cli/control_auth_cli.py:59-77,104-199`, `tools/control_cli/relay_auth_cli.py:59-71,190-201` | M | C |
| L2.20 | `tools/config_compiler` is a stale M3 subset: 7 behaviors, 4 tables, keys up to 0x52, and `configVersion` 0 by default, which a device with any config rejects. The client compiler is the live one. This package survives only as the CI golden generator, so `test_golden.c` freezes an ABI no product compiler emits. Take the golden from the client compiler, then delete the package. | `tools/config_compiler/src/blob.ts:14-37`, `tools/config_compiler/src/keycodes.ts:8-23`, `.github/workflows/ci.yml:300-338` | M | C |
| L2.21 | `cluster_sim/run.sh` binds only `main` and `kbd`, so the four three-node scenarios (`mid`, `leaf`) fail locally with "no --bin". | `tools/cluster_sim/run.sh:23-27` | S | C |
| L2.22 | The cluster_sim success marker is matched from t=0, not after the cut, so a startup `ELECTED MAIN` can pass the failover scenario. `--latency-ms` sleeps in the shared pump thread and serialises both directions. | `tools/cluster_sim/cluster_sim.py:47-52,108-109,213-230` | S | S |
| L2.23 | No Python tool has a unit test (FRAG reassembly, parsers, builder round-trip), and CI never lints `tools/`. Fixture-driven pytest would catch most of this table. | `tools/` | M | C |
| L2.24 | The `control_cli` README is stale. Its get-layout output description and proto range are wrong, it says blobs come from `tools/config_compiler`, and it omits the auth tools and their `cryptography` dependency. | `tools/control_cli/README.md:96-139` | S | C |
| L2.25 | `bench-tools:oct2026/union_check.py` decodes NKRO only at exactly 16 bytes and usages up to 119. The 22-byte intl-keys reports (owed item 3) are all skipped, so the phantom-key soak passes on "0 reports". `kbmon.py` and `dec.py` treat any report of 8 bytes or more as a boot report. | `bench-tools:oct2026/union_check.py:12-17`, `bench-tools:kbmon.py:26`, `bench-tools:oct2026/dec.py:13-24` | S | C |

## L3 — TypeScript client (`remapprClientFirmware`)

### Wire, transport and auth

| # | Finding | Where | Size | Conf |
| --- | --- | --- | --- | --- |
| L3.1 | No sealed 0xE2 call can go straight to the device. The client has no builder for the direct sealed form, and `universalRoundTrip` throws on such a reply. Every namespace-scoped mutation therefore goes out as plaintext: MOUSE SET_*, JOYSTICK set and calibrate, PART SET_SETTING and RUN_PROCEDURE, SET_UNICODE_MODE, SET_REPORT_RATE, and LIGHTING haptic and display. A keyboard built with `CONFIG_REMAPPR_CONTROL_AUTH=y` answers all of them ERR_AUTH, even after a handshake. It works today only because every bench board has auth off; it blocks release profile F. Also, `routeFrame` reads `frame[3]` as UCH flags, but in a direct sealed reply that byte belongs to the counter. | `client:src/clients/remappr/rpc.ts:198-201,366-368`, `client:src/clients/remappr/mouse.ts:51-56`, `subsys/remappr/control/control.c:2151-2155,2278-2280,2573-2576` | L | C |
| L3.2 | `openRelay` always decrypts a fixed 34 bytes (`RELAY_SEAL_PLAIN + TAG`). The node seals exactly `UCH + inner` bytes (14 for an ack), so the CCM length differs and every real relayed sealed reply fails its MAC: `unpairRadio` always throws. `relay.test.ts` pads the reply to 34, which hides the bug. | `client:src/clients/remappr/auth.ts:373-383`, `client:src/clients/remappr/protocol.ts:35`, `client:src/clients/remappr/relay.test.ts:101-106`, `subsys/remappr/control/control.c:2478-2481` | S | C |
| L3.3 | `readConfigBlob` treats any non-OK status as end of file and returns a truncated blob. `loadDeviceConfig` then fails to decode it, quietly swaps in a blank default config, and the editor offers to commit that, which overwrites the user's real config on the device. Stop only on OK with 0 bytes, throw on an error, check the length against the RMBC header, and never offer a commit over an undecodable read. | `client:src/clients/remappr/configRead.ts:51-67,133-152`, `client:src/clients/remappr/geometry.ts:143-146` | M | C |
| L3.4 | A late reply poisons the next call. After a timeout, `callPlain` and `callSealed` take the stale frame from `respBuffer` without matching cmd/seq. Example: a slow GET_CAPABILITIES reply is taken as the CONTROL_AUTH_BEGIN answer. | `client:src/clients/remappr/rpc.ts:216-222,261-287,310-342` | S | C |
| L3.5 | Sealed replies are opened at a length the caller must predict (default 0), and `service.writeCall` never passes one. This works only while every sealed verb replies with a bare header. The device-to-host counter is never checked, so a captured COMMIT "OK" can be replayed to fake success. | `client:src/clients/remappr/auth.ts:251-310`, `client:src/clients/remappr/service.ts:903-907`, `lib/control_auth/control_auth.c:269-281` | M | C |
| L3.6 | There is no session recovery. After the device's auth session resets, every sealed write returns ERR_AUTH, and `commit()` surfaces it without re-handshaking; only a full reconnect clears it. | `client:src/clients/remappr/service.ts:903-918`, `client:src/clients/remappr/adapter.ts:227-240` | S | C |
| L3.7 | Commit is decode → edit → re-encode, so anything the client cannot read is dropped on the first app save. Lost tables: TBL_SENSOR (emitted, never decoded), TBL_CLUSTER_SEC (the writer is dead code, so an authenticated cluster loses its PSK), TBL_SLIDER, TBL_DISPLAY. Lost behaviors: SYSTEM clear_storage, debug, nkro and swap_keys; dragscroll; multi-mod sticky; HOLD_WHILE_UNDECIDED; sticky release-after; per-layer RGB. Keep unknown tables and behaviors verbatim, or refuse to commit. | `client:src/clients/remappr/service.ts:866-872`, `client:src/config/compilers/remappr/decode.ts:332-389,586-603,699-945`, `client:src/config/compilers/remappr/blobWriter.ts:1073-1083` | M | C |
| L3.8 | After a COMMIT error, `commit()` does not resync. On main firmware, ERR_ACTIVATE leaves version N+1 active, so every later commit gets ERR_VERSION until a reconnect. intl-keys reverts and refuses `0xFFFFFFFF`, and the client handles neither case. Re-read GET_DEVICE_INFO after any failure. | `client:src/clients/remappr/service.ts:866-896`, `subsys/remappr/control/control.c:230-250` | S | C |
| L3.9 | Commit pushes without a size check. `preflightConfigBlob` is exported but never called, and it checks the unpadded length. An oversize blob fails mid-stream and leaves staging open (no ROLLBACK). intl-keys capacity is 16 B smaller. Commit also ignores the compiler diagnostics (`const { blob }`), so error-level NONE placeholders get pushed. | `client:src/clients/remappr/service.ts:872-882`, `client:src/config/preflight.ts:58-90` | S | C |
| L3.10 | The HOST namespace (0x0B) is missing (GET_KEYS, SET_VALUE, CLEAR). The firmware and `control_cli` have it, so the mirror rule is broken and the app cannot push host values to screens. | `client:src/clients/remappr/protocol.ts:188-205`, `subsys/remappr/control/include/remappr/control.h:443`, `lib/host_values/include/remappr/host_values.h:36-47` | M | C |
| L3.11 | `Cap` lacks HAPTIC, DISPLAY, ERR_COUNTERS and MOUSE (bits 8–11), so nothing can gate on them. `InputClass` lacks DISPLAY (10) and `InputShape` lacks SCREEN (15), so a display input is silently dropped from the rendered layout. | `client:src/clients/remappr/protocol.ts:117-130,323-354`, `client:src/clients/remappr/inputLayout.ts:226`, `subsys/remappr/control/include/remappr/control.h:218-221`, `lib/input_layout/include/remappr/input_layout.h:39,61` | S | C |
| L3.12 | Verbs with constants but no wrapper, or no constants at all: GET_DIAGNOSTICS, GET_MANIFEST, QUERY_STAGE_OFFSET (an interrupted push cannot resume), GET_CONFIG_METADATA (its parser is unused), SET_RGB, layer state, PROFILES, DONGLE GET_MASTER. `PLAINTEXT_CMDS` is stale and has no caller. | `client:src/clients/remappr/protocol.ts:46-85,216-237,848-858`, `client:src/clients/remappr/rpc.ts:571-574` | M | C |
| L3.13 | `maxLayers` is hardcoded (16, or 8 on proto v1), although GET_KEYMAP_BOUNDS returns the real value and `geometry.ts` reads it and throws it away. The client never reads GET_MANIFEST or `ns_version`, so a JOYSTICK (provisional, version 0) or HOST layout bump would mis-parse silently. | `client:src/clients/remappr/configRead.ts:154-156`, `client:src/clients/remappr/geometry.ts:47-55`, `client:src/clients/remappr/discovery.ts:111-134` | M | C |
| L3.14 | The part-setting registry lacks 0x34 eager-press (owed item 4), 0x45 deadband and 0x70–0x72 display brightness, invert and rotation. Documents store settings by name, so these fall back to hex keys, and those keys change once the entries are added, which breaks saved documents. `node.sensor.defaults {"eager-press": …}` is dropped from the generated DT. | `client:src/clients/remappr/sensorRegistry.ts:57-305`, `client:src/config/compilers/remappr/boardHardware.ts:283-292`, `include/dt-bindings/remappr/sensor.h:70,82-84` | S | C |
| L3.15 | The relay chunk sizes 48 and 58 are hardcoded instead of read from `limits.maxUnsealedChunk`, and two comments disagree on whether the dongle forwards FRAG chains. | `client:src/clients/remappr/configRead.ts:19-27`, `client:src/clients/remappr/geometry.ts:61-65` | S | C |
| L3.16 | `deviceKind` maps the RECOVERY personality (3) to "keyboard", so a §G recovery image gets the full editor with Save. | `client:src/clients/remappr/deviceKind.ts:13-28`, `include/remappr/role.h:71` | S | S |
| L3.17 | `feedback.ts` (haptic, display) and `nodes.getErrorCounters` are tested but never exported or reached. Untested wire paths: late replies, FRAG loss, the relay retry and fast-fail, the `readConfigBlob` loop, link limits, CAP_AUTH gating, a sealed MAC failure. `rpc.test.ts` has 7 happy-path cases. | `client:src/clients/remappr/feedback.ts:24-60`, `client:src/clients/remappr/nodes.ts:221-239`, `client:src/clients/remappr/rpc.test.ts:112-297` | M | C |

### Config compiler (JSON → RMBC)

| # | Finding | Where | Size | Conf |
| --- | --- | --- | --- | --- |
| L3.18 | §17 private macros cannot be authored and are destroyed on commit. The writer always emits TBL_MACRO v1, `CanonMacro` has no `private` flag, and the reader discards the v2 flags byte. The firmware redacts private steps on read-back, so the next commit stores an empty, non-private macro. Carry the flag, write v2, and refuse to re-commit redacted steps. | `client:src/config/compilers/remappr/blobWriter.ts:888-903`, `client:src/config/compilers/remappr/decode.ts:1319-1345`, `lib/config_blob/decode_macros.c:98-170`, `lib/config_blob/keymap_encode.c:178-198` | M | C |
| L3.19 | The client writes and reads only TBL_JOYSTICK v1, and `device.ts` rejects v2 with TABLE_VER. The firmware moved to v2, with shaping in TBL_PART per channel, and reads v1 for one release only. | `client:src/config/compilers/remappr/blobWriter.ts:851-867`, `client:src/config/compilers/remappr/device.ts:250-256`, `lib/config_blob/include/remappr/config_blob.h:1072-1087` | M | C |
| L3.20 | No TBL_SLIDER or TBL_DISPLAY writer, reader or JSON section. `layers[].sliderBindings` passes the schema and is then dropped with no diagnostic. | `client:src/config/compilers/remappr/blobWriter.ts:22-53`, `client:src/config/compilers/remappr/index.ts:1207-1247`, `lib/config_blob/decode_sliders.c`, `lib/config_blob/decode_display.c` | M | C |
| L3.21 | No keycode range check. The compiler and the codec accept every page-7 usage in the catalog, including 0xA8..0xDD, and on main firmware 0x78..0xA7 too, which the firmware drops silently (`usage > REMAPPR_KBD_USAGE_MAX`). Users can bind keys that do nothing. Warn above 0xA7. The firmware exposes no bit telling a 0x77 build from a 0xA7 one, so add a `GET_LIMITS` feature bit for KBD_EXT. | `client:src/clients/remappr/codec.ts:9-27`, `client:src/config/compilers/remappr/index.ts:603-655`, `lib/hid_report/include/remappr/hid_report.h` (intl-keys) | S | C |
| L3.22 | The doc comment still says keyboard actions use "usage 0x04..0x77". Other stale comments: MOUSE (8) is called reserved, and the behavior-type count is off by one. | `client:src/config/types.ts:704`, `client:src/config/compilers/remappr/blobWriter.ts:20-21,202` | S | C |
| L3.23 | The key-override layer mask `mask \| (1 << li)` is written as a u16. A layer ≥ 16 is silently dropped, and an override listing only such layers becomes "any layer". A combo with more than one `layers` entry is silently compiled as any-layer (0xFF). | `client:src/config/compilers/remappr/index.ts:1191-1194,1270-1277`, `lib/config_blob/decode_key_overrides.c:50-54`, `lib/config_blob/decode_combos.c:52` | S | C |
| L3.24 | Limits the firmware enforces but the compiler does not: `numLayers` > 255, link-profile overrides > 8, and leader and autocorrect caps that are hardcoded although Kconfig can change them. A custom hold-tap whose hold is `&to` or `&tog` is silently lowered to a momentary LAYER_TAP. | `client:src/config/compilers/remappr/index.ts:520-533,1111-1123,1299-1305`, `client:src/config/schema.ts:1192-1199`, `client:src/config/compilers/remappr/autocorrect.ts:25` | S | C |
| L3.25 | Per-binding timings the engine honours cannot be expressed, so the compiler always writes 0: sticky release-after, the auto-shift timeout, quick-tap and prior-idle, and the tap-toggle term. Only the global defaults are configurable, which breaks the "every timing app-configurable" rule. | `client:src/config/compilers/remappr/index.ts:763-788,879-913`, `lib/behavior/behavior.c:545-553,605-617` | M | C |
| L3.26 | The part index is hardcoded to 0: `node.sensor.defaults` always targets part 0 and the reader keeps only the first part. On a board whose matrix is not part 0, the settings land on the wrong part and VALIDATE refuses the whole config. | `client:src/config/compilers/remappr/index.ts:1366-1369`, `client:src/config/compilers/remappr/sensor.ts:115-140` | S | S |
| L3.27 | The decode readers are not bounded to their table frame: a short table reads into the next one, and bytes past the end read as 0. A trailing remainder under 8 bytes is accepted, which the firmware rejects. | `client:src/config/compilers/remappr/decode.ts:149-179,686-695`, `lib/config_blob/config_blob.c:79-83` | S | C |
| L3.28 | The cross-repo golden lock covers three tiny LAYER/BEHAVIOR/BINDING fixtures. No test decodes a firmware-produced blob (`keymap_encode.c` output: v3 LAYER tail, v2 MACRO, NAMES), which is what a fresh device returns, and the fuzz test is TS → TS only. | `client:src/config/__tests__/remappr.compile.test.ts:94-112`, `tests/config_blob/src/golden_canonical.h:13-55` | M | C |

## L4 — Host app (`remappr`)

### Connection and transports

| # | Finding | Where | Size | Conf |
| --- | --- | --- | --- | --- |
| L4.1 | Switching devices from the sidebar breaks under Electron. `switchToDevice` opens the new device before closing the old one, but the main process holds one global connection (`activeKind`). Opening B closes A; A's `TRANSPORT_CLOSE` then closes whatever is active, which is B. B is shown on a dead transport ("No active HID connection"). During the handshake both adapters also receive B's bytes, because `CONNECTION_DATA` has no connection id. `connectTransport.test.ts:108` asserts the broken order. Fix: close before opening under Electron, or tag connections with an id end to end. | `app:src/renderer/src/features/connection/connectTransport.ts:127-158`, `app:src/main/ipc-handlers.ts:86-87,231-240`, `app:src/main/hid.ts:188-190`, `app:src/renderer/src/transport/adapter/ipc-adapter.ts:60-85` | M | C |
| L4.2 | When node-hid raises `error` (unplug or read failure), the handler drops `activeConnection` but never calls `device.close()`. Every unplug leaks the hidraw fd and node-hid's read thread, which matches the hidraw-minor leak seen under Wine. | `app:src/main/hid.ts:217-224` | S | C |
| L4.3 | `HID_CONNECT`, `SERIAL_CONNECT` and `BLUEZ_CONNECT` each close only a previous connection of their own kind, so mixing kinds leaks the other port or link. With `activeKind` null, `TRANSPORT_SEND_DATA` falls through to serial and reports "No active serial connection" for a dropped HID device. | `app:src/main/ipc-handlers.ts:119-130,193-228` | M | C |
| L4.4 | A BlueZ connect that fails after its signal handlers are installed never removes them. After the next connect, every notification reaches the renderer twice. Each connect also wraps `bus._signals.emit` again and never unwraps it. | `app:src/main/bluez.ts:298-353,396,461` | M | C |
| L4.5 | `disconnectGattDevice` always calls `Device1.Disconnect()`, even when the OS made the connection. Closing the app session therefore drops the BLE keyboard's OS HID link, which contradicts the module's own comment. | `app:src/main/bluez.ts:5-9,235-238,524-530` | S | C |
| L4.6 | WebHID ignores a per-device `disconnect`, so an unplugged device never fires `onClosed` and the editor sits on it until an RPC times out. Under Electron, hotplug is detected only for serial (a 2 s poll, plus `ioreg` about every 6 s on macOS). A Remappr device, which is HID-only, does not appear or disappear until a manual Refresh. | `app:src/renderer/src/transport/web-hid.ts:63-130,167-176`, `app:src/renderer/src/electron/hid.ts:42-59`, `app:src/main/serial.ts:69-108,284-323` | M | C |

### Node roster and identity

| # | Finding | Where | Size | Conf |
| --- | --- | --- | --- | --- |
| L4.7 | The firmware reports every node as STANDALONE_MAIN (firmware #17), so DongleLanding puts a "Master" crown on every node, and the label should read coordinator. Show the badge only when one node of a multi-node cluster is the coordinator. | `app:src/renderer/src/features/connection/DongleLanding.tsx:350-359`, `lib/dongle_hub/hub_relay.c:405-415` | S | C |
| L4.8 | Open and Unpair are gated on `online`, but the client says control must be gated on `secured`, and `toNodeView` drops `secured`. The owner-sealed Unpair is offered on nodes the dongle cannot seal toward, and fails with a generic toast. | `app:src/renderer/src/features/connection/DongleLanding.tsx:337,390-396`, `client:src/clients/remappr/nodeView.ts:65-81` | S | C |
| L4.9 | Sidebar node entries are clickable when offline and call `void entry.open()`, so a failed relayed discovery is an unhandled rejection with no toast. | `app:src/renderer/src/features/sidebar/useDeviceRoster.ts:223`, `app:src/renderer/src/features/sidebar/DevicePicker.tsx:52-55` | S | C |
| L4.10 | There are two roster sources. DongleLanding lists once and goes stale; the sidebar re-lists every 30 s. Both replace the roster with `[]` after a single failed LIST_NODES, such as a busy relay, so every node vanishes. Fix: one shared polled roster that keeps the last good list. | `app:src/renderer/src/features/sidebar/useDeviceRoster.ts:80-110`, `app:src/renderer/src/features/connection/DongleLanding.tsx:53-73` | S | C |
| L4.11 | "Forget node" runs without a confirmation while "Clear bonds" asks for one. The confirmations that exist use `window.confirm`, not the in-app dialog. | `app:src/renderer/src/features/connection/DongleLanding.tsx:153-167,197-204`, `app:src/renderer/src/features/device/DongleRadioPanel.tsx:59-63` | S | C |
| L4.12 | Per-device state (snapshots, auto-connect, recents, roster keys) is keyed by the OS path (`/dev/hidrawN`, tty) or the WebHID `vid:pid:index`, because Remappr `DeviceInfo` has no serial and a constant name. A replug changes the path, so auto-connect silently misses and the state is orphaned, and nothing prunes it. Identical boards can swap identities. Nodes are keyed by `shortId`, not by the device id tail. Fix: key by the discovery device id or the USB serial. | `app:src/renderer/src/hooks/use-connection.ts:255-262`, `app:src/renderer/src/stores/devicePreviewStore.ts:92-95`, `app:src/renderer/src/features/sidebar/useDeviceRoster.ts:182,199-214`, `client:src/clients/remappr/adapter.ts:91-103` | M | C |

### Config push and error reporting

| # | Finding | Where | Size | Conf |
| --- | --- | --- | --- | --- |
| L4.13 | Each settings dialog (Power, Autocorrect, Behaviors, Conditional layers, Link profile, Node, Timing defaults) stages its section and then calls `service.commit()`, which pushes the whole staged config. In manual-save mode, the dialog's Save also writes the user's unsaved keymap edits without saying so. A failed section stays staged after the dialog closes and rides along on the next save. | `app:src/renderer/src/features/firmware/PowerSettingsModal.tsx:46-66` (and six sibling dialogs), `client:src/clients/remappr/service.ts:866-896` | M | C |
| L4.14 | Nothing serialises `commit()`. The auto-save timer, Header Save and the dialog saves can interleave their BEGIN/CHUNK/VALIDATE/COMMIT sequences on the device. Fix: a per-service commit mutex. | `app:src/renderer/src/lib/saveMode.ts:129-141,222-229`, `app:src/renderer/src/layout/toolbar/HistoryTools.tsx:71-77` | M | S |
| L4.15 | The auto-commit timer is not cancelled on disconnect or on a node, parent or device switch. An edit made just before leaving commits against a closed transport, or against the wrong view. | `app:src/renderer/src/lib/saveMode.ts:124-141`, `app:src/renderer/src/stores/connectionStore.ts:310-350,378-412` | S | S |
| L4.16 | The bug class fixed in `9207f0b`/`6c05e7f` survives in other dialogs: they check `r !== undefined` on a `Promise<void>` setter, so the UI keeps the old value after a successful save. Affected: Unicode Input, Advanced snap-click/NKRO, Wireless NKRO. | `app:src/renderer/src/features/firmware/UnicodeInputModal.tsx:94-104`, `app:src/renderer/src/features/firmware/AdvancedSettingsModal.tsx:96-114`, `app:src/renderer/src/features/firmware/WirelessSettingsModal.tsx:87-95` | S | C |
| L4.17 | Production builds turn every log call into a no-op, including `console.error`, and nothing is written to a log file. Many failures go only to the console (list-nodes, battery reads, BlueZ, HID), so they are invisible in the field. | `app:src/shared/logger.ts:38-65`, `app:src/main/index.ts:25` | M | C |
| L4.18 | Device status codes reach the user raw (`WRITE_CONFIG_BEGIN failed: ERR_AUTH`) with no remediation, and there is no UI for §19 ownership problems. | `app:src/renderer/src/lib/saveWithToast.ts:13-17`, `app:src/renderer/src/layout/toolbar/HistoryTools.tsx:94-100` | S | C |
| L4.19 | The debounced RGB effect writes are fire-and-forget, so a rejected write leaves the UI in a state the device never took. DongleRadioPanel polls every 1 s while a channel change is in progress, and if reads fail it keeps polling forever. | `app:src/renderer/src/features/firmware/RgbSettingsModal/DeviceRgbControls.tsx:44-53`, `app:src/renderer/src/features/device/DongleRadioPanel.tsx:30-51` | S | C |

### Owed firmware items in the UI

| # | Finding | Where | Size | Conf |
| --- | --- | --- | --- | --- |
| L4.20 | A keyboard's matrix part settings (0x30–0x34: scan period, debounce, sleep scan, and the new eager-press) cannot be reached. `SensorSettings` renders only under a mouse's tracking section, and `DeviceSettings` has no keyboard panel, so the #175 setting is not user-configurable. Fix: a keyboard "Scanning" panel that renders the part's described settings generically. This needs L3.14 first. | `app:src/renderer/src/features/devices/inspector/ControlInspector.tsx:438-452`, `app:src/renderer/src/features/devices/DeviceSettings.tsx:20-46` | M | C |
| L4.21 | `DOM_KEY_TO_HID` has no international or LANG codes (IntlRo 0x87, KanaMode 0x88, IntlYen 0x89, Convert, NonConvert, Lang1 0x90, Lang2 0x91 …). Press-to-assign and the macro recorder therefore drop the keys the intl-keys firmware now sends, and `keyCategory` files 0x87–0x91 as "system". | `app:src/renderer/src/lib/keypress/domKeyToHidMap.ts:97-122`, `app:src/renderer/src/lib/keymap/keyCategory.ts:105-131` | S | C |

### Electron security, performance, tests

| # | Finding | Where | Size | Conf |
| --- | --- | --- | --- | --- |
| L4.22 | The preload exposes `@electron-toolkit/preload`'s `electronAPI` as `window.electron`, beside the whitelisted `window.api`. It gives unrestricted `ipcRenderer` send, invoke and on (bypassing the channel whitelist) and `process.env`, which leaks env tokens such as `GITHUB_TOKEN`. Nothing in the renderer uses it. Drop it. | `app:src/preload/index.ts:3,12,58,64` | S | C |
| L4.23 | The GitHub artifact proxy checks the host but not the protocol, so an `http://api.github.com/…` URL sends the bearer token in cleartext. | `app:src/main/github-artifact.ts:33-58` | S | C |
| L4.24 | When `safeStorage` is unavailable, the §19 host identity and the GitHub token silently fall back to plaintext localStorage. | `app:src/renderer/src/lib/secretStore.ts:46-75`, `app:src/main/secret-store.ts:69-84`, `app:src/renderer/src/lib/hostSecretStore.ts:13-20` | S | C |
| L4.25 | The lazy client loader has no effect: the `@firmware` barrel imports every client eagerly. Electron HID works only because of that eager load, since `getTransports()` caches on the first render and returns null for HID if discovery is still empty. | `app:src/renderer/src/transport/adapter/firmwareClients.ts:23,78-94`, `app:src/renderer/src/lib/transports.ts:35-39`, `app:src/renderer/src/electron/hid.ts:49-50` | S | S |
| L4.26 | Untested: the main-process transports and routing (`hid.ts`, `serial.ts`, `bluez.ts`, `activeKind`), the IPC adapter, the DongleLanding node actions, the roster, DongleRadioPanel, and every settings-dialog save path (the `9207f0b` regression had no test). | `app:src/main/*.ts`, `app:src/renderer/src/features/firmware/*.tsx` | M | C |

Found clean in the app:

- **Window hardening.** `contextIsolation`, no `nodeIntegration`, no webview, origin-gated device permissions, navigation lockdown and a production CSP.
- **IPC validation.** IPC byte payloads are size-checked, and connect accepts only enumerated paths.
- **Stale-service guards** in `connectionStore`.
- **Commit rollback.** VALIDATE → ROLLBACK runs on failure.
- **The `9207f0b` and `6c05e7f` fixes** are correct in all seven dialogs.
- **Hardware facts.** No matrix, LED or node counts are hardcoded.

## Proposed fix PRs

The ids are this report's. Firmware PRs base `main`. Client and app PRs base
`feat/remappr-firmware-improvements` in their own repositories, and each one
that follows a firmware wire change lands after that change merges.

| Order | PR | Repo | Findings | Why first |
| --- | --- | --- | --- | --- |
| 1 | **Config safety: never overwrite or lose the device config.** Preserve unknown tables and behaviors on re-encode; carry private macros (v2); stop treating read errors as EOF; resync the version after a failed commit; preflight the padded size; refuse to commit on compiler errors. | client | L3.3, L3.7, L3.8, L3.9, L3.18, L3.27 | These lose user data on the first app save. |
| 2 | **App save flow.** Commit mutex; cancel the auto-save on leave; a dialog save must not push other staged edits silently; the `r !== undefined` dialog bug; map status codes to user text. | app | L4.13–L4.16, L4.18 | Same data-loss class, app side. Needs PR 1. |
| 3 | **App transports.** Close-before-open on switch; one close-any-transport step; close node-hid on error; BlueZ cleanup and disconnect only our own links; WebHID disconnect and Electron HID hotplug; tests with a fake node-hid and dbus. | app | L4.1–L4.6, L4.25, L4.26 (transport part) | Dead sessions and fd leaks on every unplug. |
| 4 | **Host-side auth.** The direct sealed 0xE2 path; open relay replies at their real length; trial-open by length, or have the firmware pad sealed replies; device-counter replay check; re-handshake on ERR_AUTH. Python: key out of `/tmp` with mode 0600, rx counter, InvalidTag handling. | client + tools | L3.1, L3.2, L3.5, L3.6, L2.1, L2.4 | Blocks the release profile (firmware group F). If the firmware is changed to pad sealed replies, that lands first. |
| 5 | **App security.** Drop `window.electron`; https-only token proxy; no silent plaintext secrets. | app | L4.22–L4.24 | Small and independent. |
| 6 | **Client wire mirror.** Request correlation for plain and sealed calls; the HOST namespace; Cap bits 8–11; InputClass DISPLAY and InputShape SCREEN; the registry entries 0x34, 0x45 and 0x70–0x72; GET_KEYMAP_BOUNDS `maxLayers`; manifest and `ns_version` gating; chunk sizes from GET_LIMITS; RECOVERY kind; wire or delete the dead verbs; failure-path tests. | client | L3.4, L3.10–L3.17 | Closes the mirror-rule drift. The 0x34 entry needs intl-keys #175 merged. |
| 7 | **Compiler coverage.** Joystick v2 with TBL_PART; slider and display tables; usage range warning above 0xA7; layer mask and combo layer checks; enforce the firmware limits; per-binding timings; part index from JSON; firmware-produced golden fixtures shared by both repos. | client (+ firmware tests) | L3.19–L3.26, L3.28 | Needs a firmware GET_LIMITS bit for KBD_EXT (L3.21). |
| 8 | **App UI for the new firmware.** A keyboard Scanning panel (eager-press); intl and LANG keys in press-to-assign; the coordinator badge; gate on `secured`; offline nodes and the rejection toast; one polled roster; confirm Forget; stable device identity; prod error log; RGB and radio-poll error paths. | app | L4.7–L4.12, L4.17, L4.19–L4.21 | Needs PR 6 for the registry entries and `secured`. |
| 9 | **Board-gen correctness.** A >64-key keymap; the WS2812 `0x78`/`0x60` frames; one pin resolver (ST and nRF) for every pin kind; hard errors instead of warnings; no matrix without pins; read `board.controller` and `hardware.kscan`; validate cells, duplicates and reserved pins; the STM32 WS2812 path; escape free strings; geometry in `KEY()`; `max-layers`; a `dtc` smoke test and golden shields. | client (+ firmware `layout.h` if the macro changes) | L1.1–L1.10, L1.15, L1.16 | Every TKL board fails today. |
| 10 | **Board-gen feature reach.** Generate node-bus ports, extra-input and slider, battery, power-off, status LED, display, haptic, the mouse node, the radio and SPI link, LED zones and the matrix timings; qdec capability inference; a common HID dtsi so any board links; pin maps from JSON. | client + firmware | L1.11–L1.14 | Large. This is what the JSON → board-gen mandate needs; split it per feature. |
| 11 | **Python tools.** Fix the relay_auth reply matching and version print; the verb coverage gaps (caps, manifest, pull, rollback, layer, rgb, profiles); deadband and input-kind names; relayed PID selection and personality-based device pick; `push` reads GET_LIMITS; the sensor channel bugs; no retry on mutations; skip stale legacy frames; a hid-free constants module; joystick v2 and mouse part v2 builders with range checks; the README; one shared transport and auth module; pytest fixtures. | firmware | L2.2, L2.3, L2.5–L2.17, L2.19, L2.23, L2.24 | Mirror rule plus bench reliability. Auth fixes ride in PR 4. |
| 12 | **Firmware-tree leftovers.** Take the CI golden from the client compiler and delete `tools/config_compiler`; regenerate or delete the M3 JSON schema; drop the bench14 facts from `make_cluster_blob`; cluster_sim `run.sh` and marker timing; the bench-tools NKRO decoder for 22-byte reports. | firmware (+ bench-tools) | L2.18, L2.20–L2.22, L2.25, L1.17 | Cleanup; do it after PR 7, so the golden comes from the live compiler. |
