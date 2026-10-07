# October 2026 audit: bench checks and deferred work

A full read-through of the firmware (memory leaks, memory safety, RAM/flash,
dead paths, hot paths) produced the fixes in this change set. Every one is
covered by the native_sim twister suites (66 configurations, 1239 cases) and
the seven CI images build. What native_sim cannot show is listed below: run
these on the bench before calling the affected features proven.

## Bench checks

### Keyboard node (U5A5 bench14 unless noted)

- [x] Autocorrect: `teh` types `the` (the typo's last key now goes out and is
      released before the correction; before, the host could see `te`).
- [ ] General typing and tap-hold feel. The engine now skips a report identical
      to the last one sent, and every deadline compare is wrap-safe.
- [ ] Soak past 72 minutes of uptime (the µs clock wraps at 2^32): tap-hold,
      combos, sticky keys and macros still behave across the wrap.
- [ ] COMMIT while a media key, mouse button or mouse-move key is held: the
      host sees it released.
- [ ] COMMIT of a blob that validates but fails to decode (e.g. more than 64
      SUBS): the board keeps typing on the built-in keymap and logs an error.
- [ ] COMMIT without matrix overrides after one with: debounce and poll period
      return to the devicetree defaults.
- [ ] `&setbasesaved` survives a COMMIT (base layer is re-applied).
- [ ] On the adapter builds, `&unpair`, `&extpower_on/off` and `&indicator` act.
- [ ] RGB: effects animate, static frames hold, the ext-power toggle recovers in
      about a second, and a per-key map swap on COMMIT does not glitch.
- [ ] RGB boot effect shows on a node-bus build.

### Control plane

- [ ] Sealed GET_KEY_LAYOUT returns one entry per round-trip; a sealed reply
      too large for one frame comes back as a sealed ERR_ARG (it used to be
      fragmented and unreadable).
- [ ] App works with GET_LIMITS `max_outstanding = 4` (was 16 over a 4-deep
      queue).
- [ ] Control USB: replies and FRAG chains still pace correctly; a reply that
      the host never read now makes the next one return -EBUSY instead of being
      overwritten in flight.

### USB / BLE

- [x] STM32 USB unplug still falls through to the dongle (the suspend latch
      moved into `usbd.c`, shared by keyboard, mouse and dongle).
- [ ] Fast taps with the failover snippets (non-blocking HID now uses a ring of
      in-flight buffers per interface).
- [ ] Caps Lock LED mirrors to followers on a node-bus coordinator (published
      from the system workqueue now, not the USB thread).
- [ ] BLE profile switch, clear and reconnect with two hosts, including a host
      that connects to the old slot during a switch (now dropped, never adopted).

### Node bus (U5A5 coordinator + U575 follower)

- [x] Mode-A tap-hold on a follower key past 27 s of uptime (the follower
      timebase no longer wraps every 26.8 s on SysTick boards).
- [ ] Physical DETECT unplug releases the cluster range and, with FAILOVER,
      degrades; repeated hot-plugs reuse short-ids and identity slots.
- [x] Keys held while a follower rejoins arrive once the link is READY.
- [ ] Forwarded pointer edges work.

### 2.4 GHz / split tier / dongle

- [x] Split tier: relayed reads and read-back verbs while typing (the main now
      reads MISO on writes, so frames clocked during a write are no longer lost).
- [x] Split tier: bursts above 8 events per 100 ms, mouse plus keyboard, media
      key release — nothing stuck (pending input is latched, latest wins).
- [x] Coprocessor→main latency for read-backs drops from ~20 ms (NOP retry).
- [ ] Relayed control through the coprocessor's push hook (the polling thread
      is gone).
- [ ] Pairing still bonds; a lost PAIR_DONE recovers within the 2 s replay grace.
- [ ] Dongle: typing, mouse and media on a live host; BIOS with NKRO on (must
      not freeze); host suspend/resume keeps beacons running and sends the latest
      state after resume; VBUS plug/unplug unchanged.
- [ ] Relay downlinks under loss: no node MIC failures from out-of-order retries.

### Bench results (2026-10-07)

U5A5 + bench14, nRF52840-DK coprocessor over SPI, nRF52840 USB-stick dongle.

- Autocorrect (dictionary `wsa` → `was`, as the bench14 keymap has no `t`/`h`):
  the typo's last key goes down and up before the three backspaces.
- Read-back: `GET_ERROR_COUNTERS` over USB → SPI → coprocessor, median 8.0 ms
  against 6.0 ms for a USB-only verb, so the SPI read-back costs about 2 ms.
- Relayed reads through the dongle → coprocessor → main: 30/30 idle; about
  95 % without host retries under burst load (median 32 ms).
- Bursts of 12.5 events per 100 ms over the split tier while relayed reads ran
  left a key stuck on the host in 7 of 11 runs. The main sent the final
  release, the coprocessor never processed it: a write issued right after a
  read (the input flush on a CREDITS refill) reached the SPIS before it had
  re-armed. Fixed in `radio_link_spi.c` (3 ms gap before every write, latest
  input re-sent on the next two refills): 0 of 15 runs stuck. Above about
  70 reports/s, taps closer together than the uplink can carry still merge
  (latest state wins, by design), and under relay load releases can arrive a
  few ms late, so up to four keys briefly overlap.

### Node bus results (2026-10-07)

U5A5 coordinator and U575 follower on the CN9 "USART" pins (USART2, TX/RX
crossed, asynchronous, 1 Mbaud). Neither port has a DETECT line.

- Mode-A tap-hold with the follower up 273 s: 60/120 ms presses tap, 300/500 ms
  presses hold.
- A follower away for more than about 2 s (held in reset while flashing, or
  booted after the coordinator) never rejoined: after two unanswered HELLOs the
  coordinator waited for a DETECT edge that a pinless port never produces, and
  a child only answers a parent HELLO. The coordinator now re-probes an
  abandoned port every `REMAPPR_NODE_BUS_REPROBE_MS` (1 s): rejoin about 1 s
  after a 16 s absence, about 0.3 s across quick resets, short-ids recycled.
- After a coordinator reboot every follower tap resolved as a hold for at least
  15 s: the reboot is shorter than the heartbeat timeout, so the follower kept
  its pre-reboot clock offset and the averaging filter took tens of seconds to
  correct it. The follower now restarts its time sync when the parent restarts
  the join: 15 of 15 taps right after a reboot.
- A key held across a coordinator reboot comes back only with
  `REMAPPR_NODE_BUS_INPUT_REFRESH`, which is now on by default.
- The U575 Nucleo has no HSE crystal; its MSI ran 1.2 % fast because the LSE
  calibration never engaged at boot. `REMAPPR_STM32_MSI_PLL_RELOCK` re-arms it
  (-668 ppm after the fix).
- Not covered: DETECT unplug and FAILOVER (no DETECT line, FAILOVER not in this
  build); forwarded pointer edges (needs a follower blob with a mouse binding).

### Not exercisable on today's bench

- Battery ADC path (no board declares a battery ADC).
- Haptic / OLED on keyboard_node (no board enables them).
- nrfx always-armed SPIS backend (opt-in, compile-only).

## Deferred (found, not changed)

| Area | Item | Why deferred |
| --- | --- | --- |
| host_link | When every link fails, the report is dropped and nothing re-sends it once a link recovers (a release can stick). | Needs a host_link retry hook; the engine's duplicate-report skip removed only an incidental retry. |
| behavior | Due timers fire by category, not strictly in time order (a release and a tap-hold term due in the same tick). | Behavior-sensitive; needs its own tests. |
| behavior | Decoded cells copy whole behaviors (~5.6 KB on keyboard_node could become a u16 index per cell). | Engine/keymap API change. |
| behavior | `replay_captured` copies 512 B of stack per nesting level. | An in-place ring reorders nested replays; needs a different design. |
| hid_report | Usages above 0x77 (e.g. `RK_KPCOMMA`) cannot be typed. | Needs a wider NKRO descriptor (wire change). |
| node_bus | Nodes built with the same `NODE_ID` get identical election UIDs (two permanent mains). | UID should come from `hwinfo`; changes test expectations. |
| node_bus | Runtime baud switch can reconfigure before its ACK has left. | HIL-gated (2-node run still owed). |
| node_bus | 10 ms idle tick; per-message HMAC key import; 1 KB config-sync reassembly buffer; TX slots sized for the worst-case frame. | Power/RAM work, not correctness. |
| radio_link | Device-side WAIT_DONE CONFIRM retry is unbounded (the dongle side is fixed). | Needs a pairing-timeout design. |
| keyboard_node | Matrix scan busy-waits `settle-time-us` per column on the system workqueue. | Move to its own thread; interrupt-idle is the known TODO. |
| keyboard_node | `charging` is never reported, so WIRED-tier link profiles are refused on gauge-equipped nodes. | Needs a charger-status source. |
| rgb_led | Two pixel buffers (logical + strip). | Backend API change for ~192 B. |
