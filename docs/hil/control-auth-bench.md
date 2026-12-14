# §19 Control-plane auth — HIL bench procedure

On-device test plan for the §19 control-plane authentication that is currently
**software-complete but HIL-unproven** (native_sim suites pass; zero on-device
runs). The keyboard board confs force `CONFIG_REMAPPR_CONTROL_AUTH=n` for
development, so every build below needs
`-DCONFIG_REMAPPR_CONTROL_AUTH=y -DCONFIG_REMAPPR_CONTROL_AUTH_SVC=y` added. Run this once hardware is on the bench. Each step lists the
expected result and the failure signal to watch for.

Covers: BLE security elevation/bonding, GATT MTU exchange, single-active-control
connection ownership, owner-disconnect session reset, encrypted notify, the
cross-transport owner guard, and the §17 private-macro read-back redaction.

## Targets & build/flash

| Board | Personality | Build |
|---|---|---|
| nRF54LM20DK | single-chip BLE + control auth | `west build -b nrf54lm20dk/nrf54lm20a/cpuapp app/remappr -S remappr-ble -- -DFILE_SUFFIX=keyboard -DREMAPPR_FLASHMAP=boards/flashmap/nrf54lm20dk.overlay` |
| Nucleo-U5A5ZJ-Q (STM32U5A5) | split-tier BLE + control auth | `west build -b nucleo_u5a5zj_q/stm32u5a5xx app/remappr -S remappr-ble -- -DFILE_SUFFIX=keyboard -DREMAPPR_FLASHMAP=boards/flashmap/nucleo_u5a5zj_q.overlay` |
| Pro Micro nRF52840 | USB-only control auth | `west build -b promicro_nrf52840/nrf52840/uf2 app/remappr -- -DFILE_SUFFIX=keyboard -DSB_CONFIG_REMAPPR_MCUBOOT=n` |

Flash recipes per board live in memory: STM32U5A5 `st-flash` (openocd can't flash
U5), nRF DFU/JLink. Serial console is the primary observability — if the sandbox
console is dead, fall back to the status LED (LD1 link blink) for liveness.

Host side: the app-side control tool is greenfield (see the wired-app-control
track). Until it exists, drive GATT with `nRF Connect` (mobile/desktop) or
`bluetoothctl` + `gatttool`/`btmgmt`, and the USB vendor path with a small
`hidapi`/pyusb script. Vendor UUIDs: service `52454d50-5200-4354-4c00-000000000001`,
control char `…0002` (Write+Notify), event char `…0003` (Notify).

## A. BLE security elevation + bonding

1. Power on a factory-fresh board (no stored bond). Connect from the host.
   - **Expect:** on connect the device requests security; pairing/bonding
     completes (Just Works or passkey per board config). The control + event
     CCC descriptors and the control characteristic are `*_ENCRYPT` — reads/
     writes/subscribes **fail until the link is encrypted**.
   - **Fail signal:** able to write the control char or subscribe before
     bonding → encryption gating broken.
2. Disconnect, reconnect with the same host.
   - **Expect:** re-encryption from the stored LTK (no re-pairing prompt).
3. From a *second, different* host, connect and attempt to use control.
   - **Expect:** must bond on its own; it cannot ride the first host's encryption.

## B. GATT MTU exchange

1. After connect, observe the ATT MTU negotiation.
   - **Expect:** device initiates/accepts an MTU exchange; negotiated MTU ≥ the
     64-byte control frame (snippet sets `BT_L2CAP_TX_MTU=247`, `BT_GATT_CLIENT=y`).
   - **Fail signal:** MTU stuck at 23 → a 64-byte control frame is fragmented or
     rejected; the §19 handshake (`BEGIN` returns a 32-byte pubkey + header) must
     still fit a single notify.

## C. §19 handshake + sealed mutation (per transport)

Run on **BLE** and again on **USB**.

1. Send `CONTROL_AUTH_BEGIN`. **Expect:** OK + 32-byte device pubkey.
2. Complete ECDH host-side, send `CONTROL_AUTH_FINISH` with the host pubkey.
   - Factory-fresh **or** safe-boot button held at power-on → TOFU bind, OK,
     bond persisted (NVS). Reboot and confirm the bond survives (re-FINISH with
     the same key is accepted; a *different* key is rejected unless the rebind
     window is open).
3. Plaintext mutating verb (e.g. `WRITE_CONFIG_BEGIN`) **without** a sealed
   envelope. **Expect:** `ERR_AUTH` even with an established session (possession
   is proven only by the AEAD envelope, not by the session existing).
4. Sealed `WRITE_CONFIG_BEGIN → CHUNK → VALIDATE → COMMIT`. **Expect:** OK; the
   new keymap activates (keys remap live). Tamper one ciphertext byte → `ERR_AUTH`;
   replay a prior counter → `ERR_AUTH`.

## D. Single-active-control connection (BLE)

1. Host A connects, bonds, writes the control char (claims ownership), runs a
   handshake to ESTABLISHED.
2. Host B connects + bonds concurrently, then writes the control char.
   - **Expect:** B's control writes are **ignored** (only A owns the channel);
     B receives **no** control responses and **no** input-event telemetry.
   - **Fail signal:** B can drive control, or B receives A's response/keystroke
     notifies → broadcast/ownership leak.
3. With A still owning, have B send `CONTROL_AUTH_BEGIN`.
   - **Expect:** A's session is **not** torn down (B is a non-owner; even if it
     reached dispatch the cross-transport guard refuses a foreign handshake).

## E. Owner disconnect → session reset

1. Host A owns + ESTABLISHED. Drop A's BLE link (power off the host / move out of
   range).
   - **Expect:** the device clears the owner, and on the next dispatch tick
     resets the auth session (deferred from the BLE disconnect callback to the
     dispatch thread via `pending_reset`). The freed channel can be claimed by a
     new connection.
   - **Fail signal:** a stale session lingers and a new host inherits A's
     established session, or a crash/UAF on disconnect-during-notify.
2. Cross-transport: establish on **USB**, then connect+disconnect a BLE peer that
   only issues a read (never a handshake).
   - **Expect:** the USB session is **untouched** (BLE held no ownership).

## F. Encrypted notify (sniffer check)

1. With a BLE sniffer (nRF Sniffer / Ellisys) capturing, run a sealed config
   read-back and trigger input-event telemetry (press keys).
   - **Expect:** all control responses + event notifies are over the encrypted
     link — the sniffer sees ciphertext only, never plaintext keystrokes or
     config bytes.

## G. §17 private-macro read-back (per transport)

1. Push a config whose macro table is **v2** and contains one macro flagged
   `PRIVATE` (write-only) alongside a public macro.
2. Read the whole config back with `READ_CONFIG_CHUNK` (walk all offsets,
   including a chunk boundary that lands inside the private macro).
   - **Expect:** the private macro's **step bytes read back as zero**; its
     structural fields (count, num_steps, flags) and the public macro's steps are
     intact. Re-pushing then reading a public macro round-trips unchanged.
   - **Fail signal:** any non-zero private step byte in the read-back → secret
     leak. Verify across a chunk that straddles the public/private boundary.

## Sign-off

- [ ] A. security elevation + bonding (both BLE boards)
- [ ] B. MTU ≥ 64 (both BLE boards)
- [ ] C. handshake + sealed mutate (BLE + USB)
- [ ] D. single-active-conn ownership (BLE)
- [ ] E. owner-disconnect reset + cross-transport survival
- [ ] F. encrypted notify (sniffer)
- [ ] G. private-macro redaction (BLE + USB)
