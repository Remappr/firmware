# Remaining Work From the Plans — Prioritized

> **Snapshot from 2026-06-21, no longer maintained.** Much of it has shipped
> since. Done after this was written, among others:
>
> - The app-side `remappr` JSON→RMBC compiler (item 1 below) exists and emits
>   every table the firmware decodes. It lives in `remapprClientFirmware`
>   (`src/config/compilers/remappr/`). The old `tools/config_compiler`
>   prototype was removed in November 2026.
> - Phase D role/personality (`1033537` and follow-ups).
> - `TBL_MOUSE` (`a609b10`) and `TBL_ENCODER` (`5f49aa8`, `0f9734e`).
> - Runtime matrix debounce and poll period from the blob (`e4bfb1b`,
>   `37673b9`, `aae4fbf`).
> - A pointer interface on `keyboard_node` (`d4930f8`).
> - Node-bus held-key snapshot (`9ea5126`) and runtime baud switch (`72b0e51`).
> - Dongle control relay (`49cb119`, `2d3a89d`).
> - BLE Battery Service with the real charge (`d08f6a3`).
> - The behavior enum now has 40 kinds (0..39, `REMAPPR_BH_STICKY_KEY` last).
>
> For what is open now, see the known gaps in [docs/README.md](README.md#known-gaps)
> and the bench checklist in [hil/2026-10-audit-verification.md](hil/2026-10-audit-verification.md).

Generated 2026-06-21. Grounds every item to a plan § + code evidence. Status legend: **blocker** = stops a daily-driver or app workflow · **feature** = real capability gap · **polish** = refinement · **HW-proof** = code exists, only hardware/host validation pending.

---

## 1. TL;DR — what actually matters next

1. **The app-side `remappr` TS compiler is the one true blocker.** Firmware decode is complete and golden-locked, but the sibling `remapprClientFirmware` repo isn't even checked out here, and its `remappr` JSON→RMBC target only emits a thin slice (bare keys / transparent / none / macros). **Every engine-complete M13 behavior is undeliverable to users until this emits the full surface** (§44.1, §43.8). Nothing else unblocks the daily-driver-via-app story.
2. ~~**Add a top-level `LICENSE` (+ `NOTICE`) file.**~~ **DONE 2026-06-24 (commit 5898eb5):** root `LICENSE` (full Apache-2.0) + `NOTICE` (Zephyr / NCS-Nordic / STM32 HAL attributions + external-firmware/external-firmware provenance). Publish blocker cleared (§39).
3. **Finish the universal-modular pivot: Phase D role/personality + boot path.** A+B+C are done and green; D is the gate that makes the config-driven "one firmware, many roles" architecture real (§42 / universal-modular memory).
4. **The §5.2 behavior catalog is now FIRMWARE-COMPLETE (2026-06-24).** All 37 `enum remappr_behavior_type` values (0..36) ship + dispatch; the keymap-dsl §5.2 TODO backlog is closed (commits `61b36ae`..`4e04239`, 810/810 native_sim, 4 MCU families). This *added* `key+mods` (BH_KEY_MODS), `ext_power`+device verbs (system actions 3..7), alt-repeat, drag-scroll, auto-mouse-layer, dynamic macros, the §J peripheral dispatch, and more — see keymap-dsl.md status box + remappr-app-client-firmware-spec.md §6.2. **Keymap-fidelity gaps for a real Corne/external-firmware export are now nearly closed (2026-06-24):** **consumer/media HID is DONE** (commits ea84226/b7a071e — new `BH_CONSUMER` + `&consumer RC_*` + consumer-control USB iface), **positional hold-tap blob decode is DONE** (commit 56fe052 — `REMAPPR_TBL_POSHOLD`; `holdTriggerOnRelease` deferred, not yet an engine field), and **system-control HID is DONE** (power/sleep/wake, GD page 0x80 — new `BH_SYS_CTRL` (39th type) + `&syscontrol RSC_*` + system-control USB iface, mirroring the &consumer slice; all 4 boards declare `hid_sysctrl`). The two genuine post-catalog behavior additions (`BH_CONSUMER` 37, `BH_SYS_CTRL` 38) bring the enum to 39 kinds (0..38). Host-visible consumer/system-control output is HW-pending and BLE/2.4G fan-out for both is a follow-up. The driver/dictionary backends behind the new dispatch types (peripheral drivers, autocorrect dictionary, per-OS unicode, full dyn-macro fidelity) are app-side / HW-gated follow-ups.
5. **Everything 8kHz / nRF54L / latency-rig / power-PMIC / OTA-image-ops is HW-gated, not on the critical path.** Defer until the relevant silicon or host tooling is on the bench. Don't spend daily-driver effort here.

---

## 2. Remaining work by theme

### A. App-side / config pipeline (the delivery bottleneck)

| Item | Plan § | Status | Effort | Blocking | Note / path |
|---|---|---|---|---|---|
| `remappr` TS compiler emits full behavior surface | §44.1, §21, §38 | partial (sibling repo absent; emits key/transparent/none/macros only) | large | **blocker** | `remapprClientFirmware` not checked out. Firmware decode side complete; this is the gate to user-visible delivery of all M13 behaviors. (The old `tools/config_compiler` prototype emitted ~7 types; removed 2026-11.) |
| Golden-lock breadth beyond the bare-keys fixture | §44.6, §35 | partial (only `golden_canonical.h` Tiny fixture locked) | medium | feature | Mechanism proven (`test_golden_canonical.c`); add fixtures per behavior so both sides freeze |
| name→HID usage table (keycodes.ts) for full keyset | §44.4 | partial (basic letters/mods proven) | medium | feature | App-side, in absent repo |
| Real-export invariants (bindings.length==keys.length, optional arrays absent) | §44.7 | partial (firmware enforces structure; TS encoder side pending) | small | feature | `keymap_decode.c:655` enforces frame size; encoder reject is app-side |
| schemaVersion→blob mapping + per-push config_version bump | §44.5 | partial (firmware header fields present) | small | feature | App-side; monotonic-reject is store's job (M3 done) |
| FirmwareAdapter / WebHID transport glue + RpcConnection | §38 | partial (firmware control_usb proven on STM32) | large | feature | App repo greenfield |

### B. Firmware gaps that block real keymaps (small, high-value)

| Item | Plan § | Status | Effort | Blocking | Note / path |
|---|---|---|---|---|---|
| ~~`key_press {key, mods}` (e.g. Ctrl+C)~~ | §44.3 | **DONE 2026-06-24 (firmware)** | small | feature | New `BH_KEY_MODS` (type 22): tap=usage, hold=mods, one report. DT/engine + tests done; TS-emit of type 22 is app-side |
| Consumer (media) HID iface on standalone keyboard_node USB | §29, §44.4 | **DONE 2026-06-24 (commits ea84226/b7a071e)** | medium | feature | New `BH_CONSUMER` engine type + `&consumer RC_*` DSL token + RC_* Consumer-page keycodes + consumer-control USB interface (`remappr_hid_consumer`, gated on the `hid_consumer` DT node, all 4 boards). Press asserts the usage, release sends 0. Host-visible output HW-pending; BLE/2.4G consumer fan-out is a follow-up |
| **System-control HID** (power/sleep/wake, GD page 0x80) on keyboard_node | §29, §44.4 | **DONE 2026-06-24** | small | feature | New `BH_SYS_CTRL` engine type (two-edge, like `BH_CONSUMER`) + `&syscontrol RSC_*` DSL token + RSC_* Generic-Desktop System Control keycodes (0x81 power / 0x82 sleep / 0x83 wake) + system-control USB interface (`remappr_hid_sysctrl`, gated on the `hid_sysctrl` DT node, all 4 boards), descriptor mirrored from the dongle's `remappr_dongle_usb_system`. Distinct from the LOCAL `BH_SYSTEM`/`REMAPPR_ACT_SYSTEM` device verbs. Host-visible output HW-pending; BLE/2.4G fan-out a follow-up (same as consumer). 4 ztests (tests/behavior/test_sysctrl.c) |
| Positional hold-tap (`trigger_positions`) | §28, §44.3 | **DONE 2026-06-24 (firmware decode)** | medium | feature | New optional `REMAPPR_TBL_POSHOLD` (id 18) carries the per-behavior position list; `decode_poshold()` patches BEHAVIOR records before the binding copy. Golden-safe (absent → NULL). `holdTriggerOnRelease` deferred — not yet an engine field (no BHF flag, unconsumed). TS-emit of POSHOLD is app-side |
| `BH_MOUSE` no-ops on keyboard_node (no composite mouse iface) | §44.3, §8 | partial (lib/mouse + mouse iface exist; not composited on kbd node) | medium | feature | `app/keyboard_node/src/main.c:860-861` — needs composite USB descriptor + per-board hid_mouse + motion-repeat timer |
| ~~`ext_power` behavior type~~ + §J platform ops | §44.3 | **DONE 2026-06-24** | small | feature | Modeled as a `system` action (`REMAPPR_SYS_EXT_POWER_TOGGLE`=3, backs `&extpower`) — also added CLEAR_STORAGE/DEBUG/NKRO/SWAP_KEYS (4..7). App emits `system` tap=3..7. **Platform ops now real firmware-side (commit 796d611):** EXT_POWER→config-driven `ext_power` DT gpio (no-op if absent), CLEAR_STORAGE→`remappr_config_store_wipe`, NKRO→6KRO rollover clamp, DEBUG→runtime log filter; SWAP_KEYS still needs an app swap table |
| Downstream flood verbs: HID_LED_STATE / LAYER_STATE / PROFILE_STATE | §7, §29 | gap (enum IDs only) | medium | feature | `hid.c:99` "wired in a later milestone"; host LED never reaches indicator nodes |
| mod-morph precise `suppress_mask` (keepMods) | §44.3(¹) | gap (boolean flag only) | small | polish | `behavior_table.h:187` suppresses ALL trigger mods; plan calls it a minor refinement |

### C. M13 §43 behaviors still unbuilt (engine side)

| Item | Plan § | Status | Effort | Blocking | Note / path |
|---|---|---|---|---|---|
| Self-describing behavior metadata / GET_BEHAVIOR_CATALOG enabler | §43.3 | partial (apply_behavior + subs pool done) | medium | feature | No catalog/descriptor code; deferred to M14.0 |
| Autocorrect (trie dictionary in blob) | §43.5 | **DONE 2026-08-11** | medium | feature | `BH_AUTOCORRECT` (type 32) toggle + `autocorrect_cb` sink, the reversed-trie matcher (`lib/autocorrect`), `TBL_AUTOCORRECT` (24) decode, the host encoder, and the app's dictionary editor. The engine flag now follows the bind, so a committed dictionary corrects without a key press. HIL-unproven |
| Runtime mouse config: CPI / accel curves / drag-scroll / auto-mouse-layer (`TBL_MOUSE`) | §43.4, §43.6, §44.3 | **partial (2026-06-24)** | large | feature | **drag-scroll** (`BH_MOUSE` DRAGSCROLL op / `&dragscroll`) + **auto-mouse-layer** (`BH_AUTO_LAYER` / `&autolayer` + `remappr_engine_pointer_active()`) DONE as behaviors. The `TBL_MOUSE` runtime-config table (CPI/accel curves) is still gap; M14.2 |
| Encoders: `TBL_ENCODER` + INPUT_ENCODER binding | §43.4, §44.3 | **partial (2026-06-24)** | medium | feature | A key can now *fire* `&encoder` via `BH_PERIPHERAL` (type 36, ENCODER kind) → peripheral sink. The **input-side** `TBL_ENCODER` binding (turn → behavior) is still gap; M14.3 |
| Aliases (`TBL_ALIAS`) | §43.4 | gap (slot 10 reserved) | small | optional | M14.3 |
| RGB depth: reactive/keypress effects, per-layer indication, effect registry | §43.6 | partial (engine + SET_RGB done) | medium | feature | M14.1 |
| ~~Alt-repeat (opposite-key table)~~ | §43.5 | **DONE 2026-06-24** | small | polish | `BH_ALT_REPEAT` (type 23) + directional reverse-pairs table (`&altrepeat`); table is the extension point for more pairs |
| One-shot tap-to-lock | §43.5 | partial (sticky primitives exist) | small | polish | No tap-count-lock extension. (Layer tap-toggle DONE 2026-06-24: `BH_LAYER_TAP_TOGGLE`/`&taptoggle`, tap-count fixed at 1) |

### D. Live-edit / attribute model (§43.7 — far future, scheduled M14.0+)

| Item | Plan § | Status | Effort | Blocking | Note / path |
|---|---|---|---|---|---|
| Versioned TLV live-edit envelope (proto_ver/op/flags/TLV) | §43.7.1 | gap | large | feature | control.h is legacy flat per-verb model |
| Typed attribute model (GET/SET/SUBSCRIBE/NOTIFY/CATALOG over attr_id) | §43.7.2 | gap | large | feature | Today's verbs special-cased (SET_RGB 0x30 etc.) |
| Entities/actuators/bulk payloads/real-time loops | §43.7.3 | gap | large | optional | Depends on .1/.2 |
| Granular patch verbs (PATCH_BINDING/COMBO/SUB) + introspection | §43.7.4 | partial (whole-blob push works; physical-layout introspection landed) | large | feature | Transactional machinery exists (WRITE/VALIDATE/COMMIT/ROLLBACK); per-cell edit + GET_BEHAVIOR_CATALOG still gap. **GET_KEY_LAYOUT** (KEYBOARD ns 0x43, per-key `code/x/y/rot` chunked) DONE 2026-06-23 — first `GET_KEYMAP_META` piece (the "layout" the generic editor needs, architecture plan §43.7.2); app-render consumer + full meta (layers/combos counts) still pending |

### E. Universal modular role/personality + boot

| Item | Plan § | Status | Effort | Blocking | Note / path |
|---|---|---|---|---|---|
| Phase D: role/personality + boot path | §42, §5 | partial (A+B+C done, green) | large | feature | `lib/role_mgr` + `lib/module_mgr` + subsys role_mgr/personality/boot exist; D is the next milestone |
| Version-incompatible node → IDLE + report on all channels | §5, §36 | unknown (primitives exist; policy unconfirmed) | medium | feature | Negotiation returns error; explicit IDLE-and-report on bus-join failure not located |

### F. BLE / election / multi-node paths not yet HW-proven

| Item | Plan § | Status | Effort | Blocking | Note / path |
|---|---|---|---|---|---|
| Literal keystroke over BLE + host-switch end-to-end | §40 M6 | partial (HOGP proven on DK) | medium | HW-proof | `main.c:932` "No explicit USB/BLE output mux yet" |
| Split HCI-over-SPI BLE controller | §13, §40 M6 | partial (uses upstream Zephyr hci_spi sample; no in-tree target) | medium | feature | radio_coprocessor is 2.4G-only; MODE_HCI rejected (`spi_host.c:156`) |
| Election hysteresis (500ms stable / 1s demotion / rate-limit) | §6 | unknown (no timing-constant hits in election.c) | medium | feature | May live in node_bus timers; needs read of service SM |
| Dual-USB loser stays enumerated + HID-silent | §6 | partial (score deterministic; state-machine glue thin) | medium | feature | HW-gated (two-USB bench) |
| Graceful handover mandatory all-keys-released on demote | §6, §41 R21 | partial (MAIN_HANDOVER serde exists) | medium | feature | Verify HID-release emission wired on demotion path |
| STATE_SNAPSHOT carries empty behavior snapshot on join | §12 | partial | medium | feature | `node_bus.c:660` "M5.5a carries empty snapshot"; held-during-join keys not replayed |
| Physical 3+ node cluster + PTP ±15µs on HW | §40 M5 | partial (sim-proven) | medium | HW-proof | CI proves election/failover/config-repl in sim only |
| TX/RX auto-crossover actual pin swap | §11 | partial (FSM resends HELLO; pin swap is TODO) | medium | feature | `node_bus.c:805` USART SWAP / PSEL re-route not implemented |
| Baud upshift to 4 Mbps post-READY | §11/§12 | gap (hardcoded 1 Mbps) | medium | feature | No upshift action in join FSM |

### G. M7.5 coprocessor / SPI link

| Item | Plan § | Status | Effort | Blocking | Note / path |
|---|---|---|---|---|---|
| Split-tier end-to-end over real SPI | §40 M7.5 | partial (code-complete, tested in sim/build) | medium | HW-proof | Prod coproc = nRF54L15, no DK on bench |
| SEND_CTRL routing on coproc + control never-dropped credit | §14 | partial (input credit done) | medium | feature | `spi_host.c:168` "not yet routed"; main has no ctrl send path |
| SLEEP/WAKE + FW_* SPI opcodes | §14 | partial (stubbed) | medium | feature | `spi_host.c:186-194` "not yet implemented"; FW_* ties to §22 OTA |
| Channel/RSSI stats → §27 diagnostics surface | §16 | gap (accepted-and-ignored on main) | medium | feature | `radio_link_spi.c:286-293` |
| Link-up energy-detect blacklist scan (seeds chanmap) | §16 | gap (static seed) | medium | feature | `dongle.c:126` "until §16 link-up energy scan lands" |

### H. OTA productionization (HW/host-gated)

| Item | Plan § | Status | Effort | Blocking | Note / path |
|---|---|---|---|---|---|
| SMP/mcumgr server + 4 custom transports | §22 | gap (confirmed: no MCUMGR/img_mgmt in prj.conf) | large | feature | ota.h state machine exists; no SMP server |
| Production signing keys + per-target pairs + anti-rollback | §22 | gap (confirmed: no `keys/` dir) | medium | feature | No .pem; security-counter unwired |
| Real flash image-ops wiring | §40 M11 | partial (injected mock ops, native_sim) | large | feature | |
| Serial recovery + retention-register HW wiring | §22 | partial (state modeled; svc-ops injected) | medium | HW-proof | `lib/ota/state.c` + safe_mode |
| MCUboot uniformly on across boards | §22 | partial (STM32/nrf54 yes; not uniform) | medium | feature | `sysbuild.conf` sets PM=n but not BOOTLOADER_MCUBOOT |
| Compatibility matrix file in docs/ | §36 | gap (confirmed: no .json/.yml in docs) | small | feature | Prose only |
| dongle_bridge control transport (host→wireless device) | §18 | gap | large | feature | Only control_usb + ble_control exist; control doesn't tunnel through dongle |

### I. Diagnostics / safety / power (mostly HW-gated or out-of-daily-driver-path)

| Item | Plan § | Status | Effort | Blocking | Note / path |
|---|---|---|---|---|---|
| Task watchdog (CONFIG_TASK_WDT) + brown-out | §26 | gap (no wdt_/POFWARN) | medium | feature | CONFIG_WATCHDOG not enabled |
| Reset-cause ring + coredump-to-flash + READ_COREDUMP/GET_HEALTH_STATUS | §26, §18 | partial (reset cause captured; no ring/coredump verb) | medium | feature | `diagnostics_collect.c:97`; no coredump partition on the U5 boards until this feature adds one (nRF54LM20 overlay parked, still has it) |
| Full firmware diagnostics (latency histograms, pkt/queue/RF stats) | §27 | partial (reset+stack only) | large | feature | Collector reports subset; no histograms |
| Dev shell on 2nd CDC-ACM | §27 | gap (no SHELL_CMD_REGISTER) | medium | optional | |
| Haptics driver (DRV2605/LRA) | §10, §34 | gap (subsys scaffold only; **no driver — confirmed**) | medium | feature | `subsys/remappr/ui/haptic/haptic.c` decodes/latches; no DRV2605 anywhere |
| Power: PMIC/charger/fuel-gauge + POWER_BUDGET req/grant + BATTERY gossip | §25, §7 | gap (proto IDs reserved only) | large | feature | No `subsys/remappr/power`; BLE BAS hardcoded 100% |
| Zephyr PM policy + USB suspend→low-power scan + remote wakeup | §25, §29 | partial (sys_poweroff wired) | large | feature | No CONFIG_PM policy layer |
| latency profiles (Extreme/Gaming/Balanced/Battery) + SET_LATENCY_PROFILE | §10, §18 | gap (rates ad-hoc) | large | feature | No profile abstraction |
| External latency validation rig (Pico/evdev) | §10, §35, §40 M8a | gap | large | optional | tools/ has sim only |
| ZERO_LATENCY_IRQS + IRQ priority map | §10 | gap | medium | optional | 8kHz-tier; HW-gated |
| fast_kbd_scan + PAW3395/PMW3360 drivers | §31, §40 M8b/M9 | gap (lib/sensors generic; no dedicated drivers) | large | feature | HW-gated (no sensor HW, no HS-USB silicon) |
| Resolution Multiplier hi-res scroll + scroll modes | §8, §29 | partial (AC Pan only) | medium | feature | No feature report / host-compat toggle |
| Mouse motion-sync off SOF + gaming button debounce | §8 | gap | medium | feature | No SOF/lead_us/eager/lockout code |

### J. Security hardening (proto done, product-silicon glue pending)

| Item | Plan § | Status | Effort | Blocking | Note / path |
|---|---|---|---|---|---|
| Debug-port lockdown (APPROTECT/RDP, RELEASE_LOCKDOWN) | §17 | gap (doc-only, no Kconfig/source) | medium | feature | Zero APPROTECT/RDP hits in code |
| Key storage at rest (KMU/SAES/DHUK wrap) | §17 | partial (plaintext settings; HW wrap deferred) | large | feature | LTKs unwrapped in flash on real silicon |
| Pairing UX hardening (RSSI gate, USB-OOB MITM-proof, OLED numeric compare) | §17 | gap (plain TOFU only; 30s window done) | large | feature | MITM-resistance features absent |

### K. License / provenance / CI

| Item | Plan § | Status | Effort | Blocking | Note / path |
|---|---|---|---|---|---|
| ~~Top-level LICENSE file (+ NOTICE)~~ | §39 | **DONE 2026-06-24 (commit 5898eb5)** | small | feature | Root `LICENSE` (full Apache-2.0) + `NOTICE` (Zephyr / NCS-Nordic / STM32 HAL attributions + external-firmware/external-firmware provenance) added |
| CI auto-run on push/PR | §37 | partial: native_sim + sanitizers + cluster-sim + compiler on every PR (2026-11-13); hardware matrix manual | medium | feature | Hardware presets (`app/*/sample.yaml`) build only on `workflow_dispatch`; no nightly yet |
| Nordic ESB/MPSL redistribution license audit | §39 | gap | small | optional | Relevant now radio binaries are built |
| external-firmware clean-room paragraph in CONTRIBUTING.md | §39 | partial (Rule 23 present) | small | polish | Confirm exact wording |
| Markdown/docs lint in CI | §37 | gap | small | polish | |

---

## 3. Superseded / no-longer-relevant given the pivot

The pivot is to **universal-modular firmware + wired-app-control + app-client**; "wireless was a detour now resolved" (per digest). Treat the following as de-prioritized or reframed:

- **`TBL_TAPDANCE (new)` separate table (§43.4)** — SUPERSEDED by the unified subs-pool design (§43.3). Tap-dance is built via `TBL_BEHAVIOR + SUBS`; no separate table needed. Plan label is stale.
- **§44.3 "new type" labels for toggle_layer / caps_word / key_toggle / key_repeat / TBL_MACRO / TBL_CONDITIONAL** — STALE. All exist in `behavior_table.h` / decode through the generic record table. Plan table predates the implementation.
- **Connector v2 8-pin pogo / electrical rules (§11), bus power-path HW arbitration (§25), per-node PMIC/PCB (§3)** — these are custom-PCB hardware deliverables, explicitly deferred past the devkit phase. Not firmware work; don't schedule against the daily-driver/app track.
- **8kHz / HS-USB tier in general (§3, §10, §15, §40 M8a/M8b)** — gated on nRF54LM20A silicon that is **build/CI-only, not on the bench**. The PHY-HAL seam (da295fa) already makes new radio MCUs drop in additively, so the work is *enabled* but should stay deferred until silicon arrives. The 2 Mbps/1kHz profile is the proven production path today.
- **nRF54LM20A single-chip + nRF54L15 split-radio HW validation (§3)** — build/CI-only; no nRF54 DK on bench. Keep as build targets, not as proof goals.
- **Custom BLE-SPI v1 commands (§13)** — already deleted by design; split tier defers to upstream Zephyr `hci_spi`. Don't rebuild a custom BLE SPI protocol.
- **§43.7.3 entities/actuators/real-time loops** — far-future; depends on an attribute model that doesn't exist. Not relevant to the near-term wired-app daily driver.
- **"Wireless host-switch / dongle as a daily driver target"** — wireless 2.4GHz + dongle is HW-proven and code-complete; further radio work is production *tuning* (hop rendezvous, input latency), not new capability. The pivot moves focus to wired USB app-control as the primary daily-driver workflow.

---

## 4. Recommended next milestone order

1. **M-License (hours):** add top-level `LICENSE` (Apache-2.0) + `NOTICE`. Unblocks publishing; trivial.
2. **M14.app-pipeline (the real unlock):** stand up / check out `remapprClientFirmware`, then extend the `remappr` TS compiler target to emit the full §44.3 behavior surface and lock golden fixtures per behavior on both sides (§44.1/.6/.7, §43.8). *Without this, all engine-complete M13 behaviors stay invisible to users.* This is the single highest-leverage milestone.
3. **M-keymap-fidelity (small firmware, do alongside #2):** close the small gaps that silently break a real exported keymap — `key+mods` on `BH_KEY` (§44.3), consumer/system HID interface on the standalone keyboard_node USB path (§29/§44.4), and positional hold-tap decode (§28/§44.3). Add `ext_power` behavior type while in the enum.
4. **M-Phase-D (universal modular):** role/personality + boot path (§42/§5) to make the config-driven role architecture real, plus the version-incompatible→IDLE-and-report policy (§36).
5. **M14.0 live-edit foundation:** GET_BEHAVIOR_CATALOG / self-describing metadata (§43.3) → typed-attribute model + TLV envelope (§43.7.1/.2) → granular patch verbs (§43.7.4). This is what turns whole-blob push into live per-cell editing in the app.
6. **M13 behavior remainder:** autocorrect (§43.5), runtime mouse config + encoders + aliases (§43.4), RGB depth (§43.6).
7. **M11 OTA productionization (host-gated, parallelizable):** signing keys + `keys/` dir, SMP transport + mcumgr, real image-ops, compatibility-matrix file, CI auto-run on push/PR.
8. **Deferred until silicon/bench:** 8kHz/HS-USB tier, nRF54L HW proofs, latency rig, PMIC/power subsystem, sensor drivers, haptics driver, debug-port lockdown / key-at-rest wrapping, split HCI-SPI, physical multi-node cluster + dual-USB proofs.

**Critical-path summary:** #1 → #2 (+#3 in parallel) is the entire near-term daily-driver-via-app story. Everything in #7–#8 is feature-breadth or HW-gated proof and should not block it.

---

## Accuracy note (verification pass)

A completeness/accuracy critic spot-checked statuses against the code: verdict **accurate-with-notes** — no status mis-marks. Minor citation nits to keep in mind: a few `file:line` references are off by ~1-2 lines; `spi_host.c` lives under `app/radio_coprocessor/src/` (not `subsys/`); the `key_press{key,mods}` gap's primary path is `lib/behavior/behavior.c` case `REMAPPR_BH_KEY` (~line 1000, the cited 528 is the combo output path) — conclusion stands; debug-port lockdown is attributed §17 here but bond_store.c comments call it §16. No item is mis-classified done-vs-gap.

