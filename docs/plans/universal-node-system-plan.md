# Universal Node System — Redesign Plan

Status: **APPROVED DESIGN v1.3** (2026-07-14). v1.1 folded in a three-lens
adversarial review (embedded/RT, migration risk, distributed-systems
completeness); v1.2 folds in the second-round findings (TDMA schedule
immutability, mode-A loss repair, held non-key state, election power term,
manual link override, downstream state plane, timesync hardening); v1.3
adds Appendix A — designs consciously rejected as overengineered *for now*,
kept on record because several become the right call as the system matures.
Incremental refactor; each phase lands independently, wire-compatible unless
explicitly flagged, bench-gatable.

Companion to `docs/plans/remappr_firmware_architecture_plan.md` (v2 plan) and
`docs/plans/improvement-roadmap.md`. This doc supersedes both where they conflict on
link/transport/role architecture. **Phase N0 must add back-pointers in those
docs' superseded sections** (notably v2-plan §7 forwarding rule and roadmap
P7) so they can't drift against this one.

---

## 1. Goals and constraints

1. **One universal firmware.** Any node binary can be master, follower, or
   standalone; role and behavior come from the config blob, never from a
   compile-time `#ifdef` (universal-config-driven mandate). A follower-only
   reduced build stays a first-class supported Kconfig for flash-tight
   targets — the universal image is the *default*, not the only, shape.
2. **Latency first — with honest arithmetic.** Budgets are per-path, p99,
   measured at the N6 gate:
   - Wired path (follower → USART → master → USB): **< 2 ms added**.
     (6-byte event at 1 Mbaud ≈ 80 µs/hop; budget dominated by queue/scheduler
     crossings, which is what this plan minimizes.)
   - Radio path (… → 2.4 GHz → dongle → USB): **< 5 ms added p99** — the
     dongle's 1 ms USB FS poll and TDMA slot wait put < 2 ms out of reach;
     claiming it would just be missed quietly. Gaming profile tightens TDMA
     slot spacing to push toward the floor.
   All timing configurable via profiles + expert overrides (§8).
3. **Incremental.** Keep HW-proven wire formats (radio pairing, RUCP, SPI link
   v2, node-bus framing) and restructure code behind stable interfaces.
   Wire additions are allowed; wire breaks need explicit justification.
   New optional wire features gate on **HELLO `caps` bits**, not version
   bumps — a caps bit can be left unset on revert; a burned version number
   cannot.
4. **All transports, all nodes.** USART node bus, 2.4 GHz ESB (native or via
   SPI coproc), BLE HOGP/GATT, USB HID/control — no silent capability gaps.
5. **Radio core lives on the radio MCU** (M7.5 ruling stands). One radio
   codebase, two mountings (in-process vs coproc).
6. **Scope: wired-bus clusters.** Wireless (ESB-direct) followers remain
   independent dongle clients with today's resolved-HID semantics; extending
   mode A / election over ESB is explicitly out of scope until the wired
   model is HW-proven. This also answers the dongle's "two input sources"
   question by fiat: one MASTER per dongle epoch (§6.4).

## 2. Decisions record

| Topic | Decision (v1.1 delta in bold) |
|---|---|
| Rework scope | Incremental refactor behind stable interfaces |
| Role source | Config blob sets master; runtime-editable; fallback negotiation. **Precedence: blob flag > Kconfig default > standalone; blob-absent = Kconfig, so upgrades can't brick roles** |
| Transport architecture | Two-plane: per-transport data plane + unified RUCP control plane |
| Latency budget | **Per-path**: wired < 2 ms, radio < 5 ms p99, configurable |
| Latency config | Named profiles + expert overrides, **firmware-owned constraint table** (§8) |
| Node-bus topology | Chain **and** star, config/DT-driven |
| Radio core placement | Always radio MCU |
| Failover | Degrade-first, promote-second. **N5 ships degrade-only; promote follows with explicit ownership-handover protocol and demotes cluster to mode B until app re-push** (§6) |
| Follower forwarding | Config-selectable. **Absent field / mixed-version = mode B (today's proven behavior); mode A opt-in until failover HIL-proven** (§5.2) |

## 3. Target layer model — two planes

```
┌────────────────────────────────────────────────────────────┐
│ Apps: keyboard_node · mouse · dongle · radio_coprocessor    │
├────────────────────────────────────────────────────────────┤
│ CONTROL PLANE (unified)         │ DATA PLANE (fast path)    │
│  RUCP dispatcher (control.c)    │  behavior engine          │
│  shared FRAG lib      (once)    │  host-link arbiter (§4.2) │
│  shared owner-lease   (once)    │  hid_sink vtable   (§4.1) │
│  shared link_queue    (§7)      │  node-bus fwd      (§5.2) │
├─────────────────────────────────┴───────────────────────────┤
│ Transports: node_bus(USART) · radio(LOCAL|SPI) · ble · usb  │
├────────────────────────────────────────────────────────────┤
│ Pure cores (lib/*): node_proto · radio_proto · radio_link · │
│ spi_link · dongle_hub · control_frag · control_auth · hid_report │
└────────────────────────────────────────────────────────────┘
```

Data plane stays per-transport at the wire (ESB k-repeat, USART fire-and-
forget, USB/BLE stack-native) but presents one interface to the engine.
The binding reason is ESB airtime, not hand-waved "latency": a 28-byte
frame is already ≈112 µs at 2 Mbps with no margin (`radio_proto.h`
"airtime honesty") — a unified header genuinely does not fit there, and
once one transport can't carry it, a universal frame is a fiction. Control
plane is RUCP everywhere.

## 4. Data plane refactor

### 4.1 Unified HID sink interface

`subsys/remappr/host_link/include/remappr/hid_sink.h` vtable (`ready/set_key/set_modifiers/submit/
consumer/sysctrl/mouse`, NULL = unsupported) registered by USB, BLE,
RADIO(LOCAL), RADIO(SPI). Kills the 5-6 hand-copied fan-out loops in
`kb_sinks.c`.

**Sink contract (normative — the review's biggest catch):**
- `submit()` and every setter are **non-blocking, bounded-latency, engine-
  thread-callable**. No sink may sleep, busy-wait, or take a lock shared
  with ISR/RX threads on this path. Today's SPI backend violates this
  (3 ms pacing `k_usleep` + up to 150 ms credit busy-wait on the hot path,
  `radio_link_spi.c:62,320`); the arbiter→sink boundary therefore gets a
  per-sink TX queue (the §7 `link_queue`) and the SPI waits move behind it.
  Without this, N1 just relocates the stall.
- `submit()` is per-report-kind, not transactional across kinds. Replay
  ordering on link switch is fixed: **modifiers → keys → consumer → mouse**
  (prevents consumer-up-before-key-down inversions on non-atomic backends).
- **Release covers all report kinds.** Today `kb_host_link_release` scrubs
  keys + modifiers only, while consumer usages pick their link per-edge at
  event time — a media key held across a link switch strands its press on
  the old link. The arbiter keeps per-link held state for consumer/sysctrl/
  mouse buttons and scrubs them in the same release pass.
- Priority is **not** a struct field. The arbiter owns a config-fed
  `sink-class → priority` map (config loads after boot-time registration);
  the struct carries only a stable class ID. This is what actually kills the
  two-encodings problem instead of re-baking it.

BLE consumer/media support is **not** part of the N1 refactor: it changes
the HOGP report map, which bonded hosts cache — it needs Service Changed /
re-bond handling and its own bench gate (bonded macOS/Windows host). Own
slice, N1.5 (§9).

### 4.2 Host-link arbiter as a subsystem

`subsys/remappr/host_link/`: picks exactly one ready sink by config-driven
priority; release-all on old, replay settled state on new (order per §4.1);
publishes link state via observer callbacks (election score, LED/RGB,
diagnostics, app events). Single priority table shared with
`node_election.h` scoring — **N1 carries a BUILD_ASSERT/test that the
unified table reproduces both current encodings exactly**; deliberate
re-scoring waits for the failover bench (N5), so election never inherits
un-benched scores.

**Concurrency model (normative):** link-state changes from USB
ISR / BT RX / radio threads are *queued* and applied only at the
`engine_report` boundary (single arbiter context). Release-and-replay never
interleaves with a live key event — this is the same stuck-key class the
recursive `kb_report_lock` guards today, owned properly.

**Debounce:** sink-not-ready is a debounced condition (profile-tuned,
~250 ms default) before failover, *except* definitive down-events (USB
suspend, bond deleted, session lost), which switch immediately. Prevents
BLE profile-slot switching (`lib/profile_slots`) from double-firing
release/replay; BLE signals "switching", not "down". USB-suspend/unplug
fallback (PR #55) moves here.

**Manual override:** the arbiter accepts a sticky user/app-selected
transport that outranks the priority table until cleared or the selected
link dies — the commercial expectation when a user hits "BT profile 2"
while USB is plugged is that output *moves*, and today priority would
silently win. A BLE profile-slot switch is an intra-sink link switch and
fires the same release-all/replay path. Override state is visible in
diagnostics (§10).

**Output reports flow back through the arbiter:** host LED state
(Num/Caps/Scroll) arrives on whichever link is active; the arbiter is the
one component that knows which — it forwards LED/output reports to the
role manager for downstream fan-out (§5.4).

### 4.3 Radio backend parity (LOCAL vs SPI)

- Shared `lib/radio_proto/kbd_accum.c` for the duplicated keyboard-state
  accumulation (`radio_link.c:496` vs `radio_link_spi.c:210`).
- **SPI link v3**: read-back verbs `GET_SHORT_ID`, `GET_ERROR_COUNTERS`,
  `GET_LINK_STATS`. Mixed-flash rule (coproc and main are flashed
  separately, skew is routine): main probes the negotiated version and
  keeps graceful `-ENOTSUP` stubs when talking to a v2 coproc. HIL gate
  includes a deliberately mismatched-flash test.
- **SPIS pacing/credit fix moves here from the old N7** — the 3 ms pacing +
  150 ms busy-wait gate both the latency budget and the §4.1 sink contract;
  fixing them last would pollute every earlier latency measurement. Only
  cosmetic padding cleanup stays in the debt phase.
- **Test fixture is a named deliverable, not a footnote**: a coproc
  *simulator* behind Zephyr `spi-emul` (seeded from the existing
  `tests/radio_link_spi/` capture emulator) implementing handshake, credits,
  and per-verb replies, so the radio contract suite runs against both
  backends on native_sim. It is real work; it is budgeted.

## 5. Node bus (USART)

### 5.1 Topology: chain + star, config-driven

As before: every `remappr,node-bus-port` DT instance serviced; star = master
with N UARTs, chain = up+down ports; hop-count and port roles config/DT-
driven. Per-hop budget < 0.5 ms at profile baud.

### 5.2 Forwarding model: config-selectable, **mode B default**

Per-node config field `fwd_mode` (lives in the personality/role table, §5.3;
wire layout specified there because it is compiler-visible — client mirrors
in the same phase).

**Mode B — resolved HID (default, today's proven behavior).** Follower
resolves its own keymap, master OR-merges. Absent config field = mode B;
mixed-version link = mode B. Must be *completed* — modifier usages
0xE0–0xE7, mouse, encoders are un-forwarded TODOs today (consumer landed
`9bcc872`); these follow the same pattern and ship first (N2a) because
"follower Ctrl/Shift silently lost" is a live defect.

**Mode A — physical events (opt-in until N5 failover is HW-proven).**
Follower sends raw position events (node-relative position + edge +
timestamp delta); master resolves the whole-cluster keymap. Cross-node
layers/combos/hold-taps work; one event format forwards everything.
Honest sizing — this is the plan's long pole, not a bullet:
- **Cluster keymap**: master's engine must address Σ(all nodes' positions).
  New blob table `TBL_CLUSTER`, keyed by **hardware UID** (short_ids are
  assigned dynamically at join and are not stable across reboots): UID →
  position base + rows×cols + encoder/pointer index bases. Events from a
  node absent from the table are dropped with a diagnostics counter.
  (Superseded in part by §8.1: a node absent from the table is now *placed*
  from the geometry it declares at join, and the table is optional.)
  Engine table sizing moves from local DT to config. Version-gated table
  change; TS/app/CLI/builder mirrors budgeted in the phase row.
- **Wire precision**: `struct remappr_input_event` is *already*
  position-shaped (`input_id`, edge, 16 µs timestamp) — mode B repurposes
  `input_id` to carry a HID usage, and a receiver cannot tell which
  semantics apply from the frame alone. The mode-A caps bit therefore
  declares `input_id` = position *per-link*; it is not a new frame, it is a
  negotiated reinterpretation. Followers also start stamping `timestamp`
  (unset today) — new plumbing, not existing behavior. Revertable caps
  bit; `fwd_mode=A` on an old-master bus degrades to mode B + diagnostic
  flag — never a dead node.
- **Loss repair (new in v1.2 — mandatory for mode A):** input events are
  fire-and-forget (CRC-8, 3-bit seq, drop-oldest TX queue). Mode B already
  suffers stuck keys from a lost release; mode A is worse — a lost *press*
  silently corrupts combos/hold-taps the master is timing. Three
  mechanisms, all cheap: (a) periodic full-bitmap refresh frame from each
  follower (profile-tuned cadence), (b) seq-gap-triggered resync request
  from the master, (c) master-side per-source failsafe (all-inputs-up
  after silence, analogous to the dongle's 100 ms HID failsafe).
- **Mixed mode is supported by construction**: the master's merge layer
  accepts physical events and resolved reports simultaneously (per-node
  effective mode = caps ∧ config), so rolling upgrades and A/B clusters
  are one code path, not a special case.
- **Timesync binding + hardening**: event timestamps are **root-clock**,
  composed across relay hops via the existing
  `remappr_timesync_to_root()`; combo windows are 30–50 ms, hold-tap
  130–200 ms, so target accuracy is ±1 ms per hop, validated over 1-hop
  and 2-hop chains at the N4c bench. The current filter needs hardening
  first: it accepts every sample regardless of delay (delay-gated
  rejection needed), stamps t2/t3/t4 in the glue thread after COBS
  reassembly (move to RX boundary — a config-sync burst currently skews
  offsets by milliseconds), and the 16-bit 16 µs stamp wraps at ~1.05 s
  (spec a max queue-hold for input frames). Events arriving before a
  port's sync has converged fall back to arrival time — degraded timing,
  never dropped. Resync cadence is a §8 profile knob.

**Standalone fallback (both modes).** Parent lost → follower resolves its
own local keymap and drives its own best host link. Mode A followers
therefore always carry their local keymap even when they normally don't run
it.

### 5.3 Runtime role, not `#ifdef`

- One runtime `enum remappr_node_role` owned by a role manager (extends the
  Gap-7 `hub_node_set_role`/ROSTER_SYNC path). **Precedence: config blob
  flag > `CONFIG_REMAPPR_NODE_BUS_MAIN` (demoted to default-provider +
  build-size opt-out) > standalone.** Blob-absent falls back to the Kconfig
  so existing deployments upgrade without role changes; STM32
  storage-survives-reflash means a *stale* blob can pin a wrong role, so
  role is re-assertable at runtime via ROSTER_SYNC/app.
- `engine_report`'s three `#if`-selected paths become one runtime branch.
- Complete the config-sync join step (real impl exists in
  `node_bus_config_sync.c`; main-side join action stubs it).
- UID: derive from hardware unique ID (kill `{node_id,0xAA,0x55}`).
  HEARTBEAT: both payload shapes stay parseable forever
  (length-discriminated); new shape emitted only when HELLO permits — the
  Kconfig-keyed fork is a silent wire break if "unified" naively.

### 5.4 Downstream state plane (master → follower)

The data plane is not upstream-only; three downstream flows exist or are
already half-wired, and the role refactor must own them:

- **Host LED state** (Num/Caps/Scroll): `REMAPPR_PKT_HID_LED_STATE` is
  defined but unused; `hid.c` logs the LED output report and drops it. The
  arbiter forwards output reports from the active link (§4.2) to the role
  manager, which broadcasts LED state on the bus — a follower with a
  caps-lock LED finally shows it.
- **Layer state**: `REMAPPR_PKT_LAYER_STATE` reserved; master broadcasts
  active-layer changes so follower RGB/displays can indicate them.
- **RGB_SYNC is already bus-wired** (`subsys/remappr/ui/rgb_led`). Its
  broadcast ownership is currently implicit in the compile-time main; the
  N4b role manager takes explicit ownership so a runtime role change does
  not orphan or duplicate the broadcast — regression test in N4b.
- Generic `NODE_INDICATE {kind, payload}` (haptic pulse, display hint):
  message type **reserved now** to avoid another one-off path like consumer
  forwarding was; implemented on first feature-ask or in N7.

All drop-oldest QoS, caps-gated.

### 5.5 Node onboarding

Blank follower: joins bus → JOIN carries hw-UID + matrix dimensions →
master (or app via master) assigns a persistent node_id (settings-stored) →
node reports local keymap hash. If the master lacks that node's keymap
(mode A), the node runs mode-B fallback with its own defaults and the app
is notified via the §10 event channel — degraded but functional out of the
box, consistent with the standalone-fallback philosophy.

## 6. Role failover (master death)

Degrade fast, promote deliberately — **shipped in that order** (N5a/N5b),
because promote turned out to need protocol that doesn't exist yet, not
just wiring.

1. **Degrade (N5a, local decision).** Parent-loss timeout → standalone
   (local keymap + own best host link). Timeout floor is **not 100 ms
   blind**: a master doing config COMMIT stalls 0.5–0.7 s on flash erase
   (the exact lesson the radio layer's grace constants encode —
   `radio_link.h:116`). Master announces planned outages with a
   BUSY/hold-off heartbeat flag before erase; followers suspend the timer.
   Unannounced silence uses a floor ≥ worst measured stall. Sleep intent
   (§8.1) uses the same flag. **Cadence coupling**: the degrade timeout and
   heartbeat period are not independent knobs — the profile derives cadence
   so the window always holds ≥ 3 heartbeats (one late beacon under a
   config-sync burst must not trip standalone), and re-join carries
   hysteresis so a marginal link doesn't oscillate
   standalone↔joined↔release-all.
   **Local state on entry**: a follower entering standalone starts from a
   clean engine state and re-evaluates physically-held keys against the
   local keymap as fresh presses (held keys keep working; in-flight
   hold-tap decisions are abandoned, not guessed). Host-side stuck keys
   from the dead master's link: the dongle's HID failsafe covers the radio
   path; a direct-USB/BLE host of the dead master has **no** failsafe —
   stated limitation, not silently ignored.
2. **Promote (N5b, coordinated).** Election (`remappr_election`, shared
   priority table) among reachable nodes; winner becomes acting master.
   **The score gains a power term** (wall-powered ≻ battery bucket ≻
   existing transport-class ≻ UID tie-break) — today's score would happily
   crown a coin-cell follower. **Ownership handover is an explicit new
   sub-protocol** (roster + config-sync ownership transfer — today
   config-sync assumes a fixed main). Graceful handovers (config change,
   low battery) consume the already-defined `MAIN_HANDOVER`
   {epoch, layers, pressed} snapshot so layer/held state survives; cold
   election starts clean. Acting master without peers' keymaps **demotes
   the cluster to mode B** until the app re-pushes — honest and cheap;
   full cluster-blob replication to master-capable nodes is a later opt-in
   (flash budget permitting). Config-designated master wins ties and
   reclaims on return.
3. **Split-brain.** Quorum-guarded claim on the bus, *plus* — because 2.4 GHz
   means both partitions can still reach the same dongle — **dongle-side
   arbitration**: the dongle accepts one MASTER per epoch; REPORT_ROLE
   carries the election term/score; the loser is NAKed (new hub verb
   carrying the incumbent's identity) and demotes. Without this, two
   masters interleave reports at the host (stuck keys, doubled modifiers).
   On a master flip, the incumbent's relay owner-lease (§7) is dropped with
   the NAK — control sessions do not silently migrate. Partition heal →
   re-election + config reconciliation (§11.1).
4. **Election trust (new).** The bus is plaintext; once promote exists,
   election is a privilege boundary — a rogue UART speaker could win
   mastership and (mode A) receive the cluster's raw keystrokes. Election
   CLAIM/quorum and ROSTER_SYNC/config-sync ctrl messages carry a short MAC
   (CMAC-AES, pure-C `lib/` discipline) keyed by a cluster secret derived
   at config-sync join; config-sync chunks additionally carry the existing
   §19 seal so followers verify blob *provenance*, not just CRC. Bus auth
   is gated behind a config bit so bench clusters stay frictionless. Input
   events stay unauthenticated (latency) but are accepted only from joined
   node_ids. Residual risk stated plainly: physical UART access on an
   unlocked bus = keylogger regardless; the MAC protects the *privilege*
   path, and full bus privacy is out of scope.

## 7. Control plane consolidation

Split into a pure-move phase and a behavior phase — the review's strongest
process point: don't bundle rewrites of the HW-proven relay path (three
debugging campaigns' worth) with mechanical cleanups, or a regression
bisect has four suspects.

**N2 (pure moves, byte-identical wire):**
- **DONE** — `include/remappr/wire_constants.h` — single home for frozen RUCP
  tags/UCH/auth verbs (killed the `dongle_hub.h` copy-paste that was kept in
  sync by comments; `control.h`/`dongle_hub.h` alias the one source; a new
  `static_assert` ties the auth-verb enum to it). Byte-identical, suite 55/55.

Two further extractions were planned here; **investigating the code showed
both are false duplication and were rejected** (see Appendix A.11/A.12). The
smell scan read a shared *invariant/policy* as shared *code*; the actual
implementations are correct, already-factored, transport-appropriate
mechanisms, and forcing a merge would add a leaky abstraction over HW-proven
paths for zero real dedup:
- ~~One owner-lease FSM `lib/control_session/`~~ — **rejected.** The node
  guard (`lib/control_auth`, session-lifetime, no TTL — the node sees the
  session close) and the dongle relay guard (`lib/dongle_hub/hub_relay.c`,
  per-pipe TTL lease — the relay is *blind* to session close, so it must
  auto-expire) are already pure, native_sim-tested libs. They share the
  invariant "one owner, only the owner re-handshakes", not the mechanism
  (lifetime vs TTL, token vs origin, global vs per-pipe). The block check is
  ~1 line each.
- ~~`lib/link_queue/`~~ — **rejected as an extraction.** The "drop-oldest-
  input / never-drop-control" policy shows up as *three different
  mechanisms*: node_proto `remappr_tx_queue` (a bounded ring buffer,
  already a reusable lib), SPI `spi_link/flow.c` (per-class **credit**
  accounting, not a queue), and the radio k-repeat path (idempotent
  full-state shipping). Only the policy is shared. A future arbiter→sink TX
  queue (N3 SPI-pacing fix) can **reuse `remappr_tx_queue` directly** — no
  new lib, no touching the proven credit/k-repeat paths.

**N2b (behavior changes, own PRs, relay HIL recipe as entry AND exit gate):**
- One FRAG engine: `lib/control_frag` becomes the only splitter/reassembler
  (dongle `host_send_reply`, node `control_frag_send`). The radio-link
  `ctrl_q` FIFO is **excluded** — it is TX pacing, not fragmentation;
  conflating them was a v1.0 error.
- Kill `radio_normalize_relayed_target`: teach the universal router that a
  relayed frame's target is authenticated by the relay leg. This is an
  **auth-path behavior change wearing a cleanup costume** — own PR, own
  security review, relay bench regression before merge.

**Node-bus relay leg (reserved design):** the RUCP relay today reaches
radio-bonded nodes only; an app connected to the master over USB cannot
address a follower's control plane (follower GET_DIAGNOSTICS, per-node
RGB/haptic verbs, follower CLEAR_STORAGE). The universal router's relay
mechanism gains node-bus as a hop type — one relay mechanism for both
radio and bus. Design reserved here so N2b's router rework leaves the seam
open; implemented alongside N4c or on first feature-ask.

## 8. Latency profiles + expert overrides

`TBL_LINK_PROFILE` in the config blob: profile byte (`gaming` / `balanced` /
`power-save`) + optional per-knob override records (timing-defaults
pattern). Knobs: USART baud + coalescing window, node-bus retry budget,
radio keepalive, beacon-loss/grace, BLE conn interval, parent-loss timeout
(+ derived heartbeat cadence, §6.1), election settle, arbiter debounce,
mode-A refresh/resync cadence.

**Knobs deliberately excluded (v1.2 corrections):**
- **TDMA grid / k-repeat**: the hop dwell/grid is a *shared schedule* —
  `radio_proto.h` says outright it "MUST match on the device and the
  dongle — not a per-build knob". No mechanism exists to switch grids
  atomically across dongle + all nodes, and a node rebooting with a stale
  profile desyncs permanently. Until grid parameters are carried in the
  session handshake with version gating (a separate, real project), these
  stay compile-time. A "gaming" grid change is a wire break and gets
  planned as one, or not at all.
- **USB poll preference**: dead knob — the nRF52840 dongle is full-speed
  USB, interrupt-endpoint floor is 1 ms regardless of preference.
  Documented as the fixed ≥1 ms the radio path carries (§1.2). Revisit
  only with HS-capable hardware.

**Runtime baud change needs a protocol, not a write**: HELLO advertises
`max_baud` but nothing renegotiates a live port. Profile COMMIT that
changes baud runs a `BAUD_SWITCH` handshake — command at old baud,
confirm at new baud, silence-timeout falls both ends back to the default
baud (else one missed frame deafens the bus until re-DETECT).

- **Constraint table is firmware-owned and machine-checkable**: per-knob
  min/max plus cross-knob dependency formulas (beacon-loss ≥ flash-stall
  bound, keepalive ≤ 25 Hz PHY cap, TDMA slot ≥ PHY turnaround) live in one
  header next to the defaults, enforced at COMMIT, **and exported via the
  limits/GET_DEVICE_INFO facade** so the app can't submit invalid combos
  blind. The hardware floors are real (NVMC stall, ESB re-init deafness);
  they become profile *defaults with enforced floors*, not folklore in
  comments.
- **Default-equivalence invariant**: blob without `TBL_LINK_PROFILE` ⇒
  effective knob values are bit-identical to today's `#define`s, proven by
  a contract test. Existing hand-tuned radio timing must not silently
  change on upgrade.
- Mirrors: protocol.ts + control_cli.py + app UI (profile dropdown + expert
  panel) + builder — same phase, per standing rule.

### 8.1 Power interaction (new)

- Parent-loss / degrade timers respect announced sleep: a node entering
  sleep sets the BUSY/sleep-intent heartbeat flag (§6.1) with its interval;
  peers hold timers ≥ that interval. No spurious standalone churn from a
  napping cluster.
- Profiles carry a power tier: `gaming` is wired/charging-only, enforced at
  COMMIT like every other constraint (P2 battery lib provides the state).
- Chain-relay duty: mid-chain nodes advertise a `relay-capable` bit tied to
  power budget; UART wake uses START-bit wakeup (STM32 UESM / nRF UARTE)
  so STOP-mode followers remain reachable.
- Full PM policy remains P2's scope; this section only pins the contract
  points where the node system touches it.

## 9. Phased roadmap

Each phase = one PR train sized for review, twister-green + native_sim
contract tests; HIL gates marked; **Mirrors column is normative** (the
standing rule made visible). Mixed-version behavior stated for every
wire-touching phase. Rule: a wire capability and its consumer land in the
same PR as the HIL-gated glue, gated on a caps bit that reverts clean.

**Commit discipline (normative):** every phase is committed before the next
begins — no phase starts on top of another's uncommitted working tree.
Concretely: each phase gets its own branch off `main` (`feat/nX-<slug>`);
within a phase, commit at each green checkpoint (twister passing) rather
than one monolithic end-commit, so a failed HIL gate reverts to the last
green state, not to zero. A phase merges to `main` only after its HIL gate
(where it has one); the next phase branches from the updated `main`. A
phase that splits (N4a/b/c) commits and — where independently shippable —
merges each sub-phase separately. This keeps the "no phase half-lands wire
semantics" rollback guarantee (§12) mechanically true: the git history is
the rollback boundary.

> **Status (2026-10-12): N0–N6 have shipped; N7 is partly done.** N1 host-link
> arbiter `70c1036`; N1.5 BLE consumer PR #105; N2 wire constants `6fb8248`;
> N2b PRs #102/#107; N4b runtime role and `GET_CLUSTER_DIAG` (`8165fcb`…`f617704`,
> PR #75); N4c mode A PRs #86–#116 and follow-up fixes through #151; N5a failover
> `c6ed2b7`, `55234fe`; N5b election PRs #101/#106; N6 link profile and baud
> switch PRs #104/#108/#109; N7 pointer through the arbiter `fddafb6`, PR #103.
> The "Remaining" notes in the table are historical. Hardware results are in
> [../hil/2026-10-audit-verification.md](../hil/2026-10-audit-verification.md).

| Phase | Content | Wire | Mixed-version | Mirrors | HIL gate |
|---|---|---|---|---|---|
| **N0** | Land in-flight work — **mostly done 2026-07-14**: p7 node-bus branch merged (PR #67), bench14 shield merged (PR #66). Remaining: confirm #55 (usb-suspend) merged + unplug retest; supersession back-pointers in v2-plan §7 + roadmap P7. (This doc ships on its own branch.) | none | — | none | (already proven) |
| **N1** | `hid_sink` vtable + host-link arbiter subsystem (**keyboard_node only**; mouse app adopts sinks later — no blast-radius growth in the de-risking phase). Sink contract §4.1, concurrency model + debounce §4.2, priority-map equivalence asserts. | none | — | none | link-switch smoke STM32+DK |
| **N1.5** | BLE consumer/media on HOGP (report-map change, Service Changed handling). | GATT report map | re-bond may be required; note in app | none | consumer key on *previously-bonded* macOS/Windows host |
| **N2** | Pure-move consolidation: **wire_constants.h only** — the `control_session` and `link_queue` extractions were investigated and rejected as false duplication (Appendix A.11/A.12). No relay code touched, so no relay gate. | none (byte-identical, asserted by tests) | — | none | full native_sim suite (55/55) |
| **N2b** | FRAG unification (dongle+node; `ctrl_q` excluded) + relayed-target-rewrite removal (own PR + security review). | none | — | none | relay HIL recipe as entry AND exit gate |
| **N3** | Radio backend parity: `kbd_accum`, **SPI v3 read-back verbs**, SPIS pacing/credit fix (pulled forward), coproc-simulator test fixture. | SPI v3 additive | v3 main + v2 coproc = graceful `-ENOTSUP`; mismatched-flash test | control_cli.py (stats) | split-tier stats read + deliberate skew test |
| **N4a** | Mode-B completion: modifier/mouse/encoder forwarding (follows `9bcc872` pattern). Ships first — fixes live "follower Ctrl/Shift lost" defect. | node-bus additive, caps-gated | old peer: usages absent, as today | protocol.ts | follower modifiers/mouse on P7 bench |
| **N4b** | Runtime role manager (`#ifdef`→branch, precedence §5.3), diagnostics v3 {role, election term, fwd_mode, active profile, per-port peers} + role-transition RUCP event, UID/heartbeat cleanup (len-discriminated), BUSY heartbeat flag. | node-bus additive, caps-gated | old peer ignores new flags | protocol.ts + CLI (diag v3) | role flip via app on live cluster |
| **N4c** | Mode A: position-semantics caps bit, `TBL_CLUSTER` (hw-UID→position base, now optional — self-describing join §8.1) + engine sizing from config, **loss repair (bitmap refresh + seq-gap resync + per-source failsafe)**, timesync hardening (delay gate, RX-boundary stamps, wrap bound) + ±1 ms/hop validation, config-sync join completion, onboarding §5.5. **Opt-in; absent/mixed = mode B.** | node-bus + blob table, caps/version-gated | per-link negotiate-down to B + diagnostic flag; mixed A/B cluster = one code path | protocol.ts + CLI + app + builder | cross-node layer/combo test, 1-hop and 2-hop chains; input-loss soak |
| **N5a** | Failover degrade-only: parent-loss + BUSY/sleep-aware timers, standalone fallback, dongle MASTER-claim arbitration (epoch + NAK). | REPORT_ROLE payload extended (term/score) | old dongle: first-claim-wins (today) | protocol.ts (role events) | master-unplug live-typing; master-COMMIT no-false-degrade |
| **N5b** | Promote: election on data path, ownership-handover sub-protocol, promote-demotes-to-mode-B, election/roster MAC (cluster PSK from join). | node-bus additive, caps-gated | un-MAC'd peers can't join election (default loser) | protocol.ts + app (master indicator) | kill master → acting master serves; partition-heal reconcile |
| **N6** | `TBL_LINK_PROFILE` + constraint table + limits export + default-equivalence test + power tiers §8.1 + `BAUD_SWITCH` handshake. | blob table additive; node-bus BAUD_SWITCH caps-gated | absent table = today's constants (bit-identical); old peer never offered baud switch | protocol.ts + CLI + app UI + builder | per-profile latency measurement (per-path budgets §1); baud-switch fallback test |
| **N7** | Debt: SPI padding cosmetics, handshake-cadence cleanup, NODE_INDICATE peripheral sync if not yet demanded, mouse app onto sinks if not yet done. | none | — | as needed | split-tier soak |

Dependency notes (corrected from v1.0): N4a/N4b need only N1 (single role
branch point), **not** N2/N2b — the consolidation train and the node-bus
train can proceed in parallel; N2b regressing must not stall N4. N5b needs
N4b (role manager) + N4c only for the mode-A-demote rule. N6 last-but-one
because profiles want the consolidated knobs; N3's pacing fix must precede
any latency sign-off.

### 9.1 HIL status — bench log

**2026-07-15** (STM32 U5A5 coordinator ↔ U575 follower over real USART; nRF52840-DK
coproc; DFU dongle). N4b-1 + N4a + N3 shipped to `main` (`f2527dc`); the gates below
were then exercised on silicon:

- **N4b runtime role — smoke PROVEN.** Role resolves at runtime on both boards
  (`kb_node_bus: runtime-role HID glue armed (role=coordinator/follower)`); join +
  short-id + §23 time-sync succeed; the heartbeat-loss *departure* path runs under
  the runtime role branch. A follower press forwards under the runtime
  `remappr_node_bus_is_main()` dispatch (not the old `#ifdef`):
  `forward HID usage 0x04` / `forward modifier usage 0xe1` → coordinator
  `remote HID usage 0x04|0xe1 (node 1)`.
- **N4b role-flip via pushed blob — PROVEN (follow-up bench, same day).** A
  `control_cli push` of a config blob whose `TBL_PERSONALITY` byte 1 = role_flags
  flips the boot role of one universal binary: role_flags `0x03` (VALID|COORD) →
  `role=coordinator`, role_flags `0x01` (VALID) → `role=follower`, applied by
  `kb_apply_role()` at config-load and confirmed in the boot log across reboots.
  (A personality-only blob is rejected by the engine — `ERR_ACTIVATE` — so the blob
  must carry a valid keymap; the compiled-in `safe_blob` LAYER/BEHAVIOR/BINDING set
  is the minimal one that activates.) Fixed a stale diagnostic found here: the
  `node_bus up … role=%s` line printed the compile-time `NB_IS_MAIN`, not the
  resolved `nb_role_is_main()`, so a blob-flipped follower still logged `role=main`;
  it now logs the runtime role (`main`/`node`).
- **N4b-2 HELLO caps + HEARTBEAT status tail — PROVEN (follow-up bench, same day).**
  A node advertises `REMAPPR_NODE_CAP_ROLE_STATUS` in its HELLO and appends a
  `{role u8, term u16, flags u8}` tail to its HEARTBEAT after the config-ident base;
  a reader gates the tail parse on the peer's cap (append-only, so old firmware
  ignores the trailing bytes). Two STM32s on the USART bus each observe the other's
  role: coordinator logs `dn: peer role=follower term=0`, follower logs
  `up: peer role=coordinator term=0`. `term`/BUSY are wired but reserved (0) until
  the election FSM and the degrade hold-off populate them. **Still owed:** N4b-3
  cluster-diag verb + role-transition event (`SUBSCRIBE_EVENTS`).
- **N4a modifier forwarding — PROVEN.** Left-Shift (0xE1) crosses the bus and lands
  on the coordinator's report — the exact "follower Ctrl/Shift lost" defect this phase
  fixed. Mouse/encoder forwarding remains N/A (no pointer path yet — separate slice).
- **N3 mismatch-safety — PROVEN.** A v2 coproc + v3 main negotiates down to v2
  (`SPI link negotiated v2`) and keeps the read-back stubs — the graceful `-ENOTSUP`
  path.
- **N3 v3 stats — PROVEN (follow-up bench, same day).** The earlier "coproc never
  handshakes" block was NOT an N3 regression: on current `main` the coproc boots clean
  and completes a full bidirectional handshake (coproc `RESET_NOTIFY` → master
  `Coprocessor reset — re-establishing session` → `SESSION_RESUME`). `control_cli
  err-counters` over the master's USB returns real coproc §20 counters (`tx channel
  fails: 512`) and `link-stats` returns live channel-map/PER, all over the v3 read-back
  round-trip. With mismatch-safety above, the N3 gate is fully satisfied.
- **SPI-link negotiation robustness — FIXED + PROVEN (`fix/spi-link-renegotiate`).**
  Surfaced while proving N3: the master↔coproc VERSION handshake caught only ~1/5 cold
  boots (SPIS deaf-window, per-VERSION catch ~1%), and a missed burst left
  `link_negotiated` stuck at 0 *permanently* — keystrokes still flowed (input rides
  `link_ready`) but the v3 read-back stayed dead. Root cause: the `RESET_NOTIFY` handler
  re-sent `SESSION_RESUME` but never re-ran VERSION, and the rx-thread retry was gated on
  idle timeouts that the coproc's 100 ms CREDITS kept waking. Fix: `RESET_NOTIFY` now
  re-runs `send_mode_version()` (clearing the stale negotiation) and the retry re-sends
  VERSION on a 240 ms wall-clock cadence regardless of traffic. HIL: 3/3 coproc resets
  now re-negotiate deterministically (`re-establishing session` → `SPI link negotiated
  v3 +readback`, ~24 ms). This does not change the underlying ~1% per-VERSION SPIS catch
  rate (the deferred SPIS-pacing slice) — it converts *stuck-forever* into *reliably
  recovers* (and makes a coproc reset a dependable manual recovery).

### 9.2 Mode-A CORE — build status + live-RX wiring recipe

Mode A is landing in gated, native-provable increments so the pure logic is
tested and byte-identical before any engine/HW wiring. **Done (all `main`,
default-off or unreferenced ⇒ byte-identical):**

- **Wire + decode** — `TBL_CLUSTER` (config-blob id 21; hw-UID → position /
  encoder / pointer base, 25 B stride) with `remappr_config_decode_cluster()` +
  `remappr_cluster_find()` (PR #86); `fwd_mode` personality byte 2 +
  `REMAPPR_NODE_CAP_POSITION` (1<<8), HELLO-negotiated, gated
  `CONFIG_REMAPPR_NODE_BUS_POSITION_FWD` (PR #87).
- **Pure cluster toolkit (complete):** `decode → find → resolve → validate`.
  - `remappr_cluster_resolve(cfg, uid, uid_len, local_pos, *abs)` → `OK` /
    `NO_NODE` / `OOB` — find + bound `local_pos` vs `rows*cols` + add
    `position_base` (u32-widened) (PR #90).
  - `remappr_cluster_validate(cfg, num_positions, *bad_node)` → `OK` / `OOB` /
    `OVERLAP` — the §21 final gate for the *map*: every node fits `num_positions`
    and no two ranges overlap (PR #91).
- **Cross-repo:** RMBC compiler mirror (client #82); `RemapprConfigEditing`
  get/setNode + editorFields + the app **Node & cluster** modal (client #84/#86,
  app #181).

**Remaining — the live RX wiring (HW/engine, one PR with the caps-gated glue):**

1. **Per-source short-id → UID dispatch.** `struct remappr_input_event` carries
   only `ev->src` (short-id); the roster carries no UID
   (`remappr_roster_entry` = {node_id, role, personality}). So the coordinator
   must cache the mapping at join: a child's HELLO already lands in
   `p->pending_hello` (has `uid`/`uid_len`), and the coordinator already keeps
   per-downstream-`nb_port` state (the loss-repair `pressed[]` tracker). On join,
   resolve `remappr_cluster_find(cfg, hello.uid, hello.uid_len)` **once** and
   stash the resulting `const struct remappr_cluster_node *` (or the uid) on that
   `nb_port`; at RX, dispatch `ev->src` → port → cached node. (A small
   `remappr_cluster_resolve_node(node, local_pos, *abs)` split would avoid a
   re-`find` per event — the current `resolve` re-looks-up by uid.)
2. **RX mode-A branch.** `kb_on_remote_input()` (`app/keyboard_node/src/kb_node_bus.c:52`)
   today treats `ev->input_id` as a resolved HID usage and calls
   `kb_coordinator_apply_remote()`. When the per-link effective mode is A
   (`caps ∧ config`), interpret `ev->input_id` as the follower's **local
   position**, run step 1 → `resolve` → absolute cluster position, then feed that
   position (with `ev->pressed` edge + root-clock `ev->timestamp`) into **this
   node's engine** as if it were a local key — the coordinator resolves the
   whole-cluster keymap. A `NO_NODE`/`OOB` result is a silent drop + a per-reason
   diagnostic counter (surface via the N4b-3 `GET_CLUSTER_DIAG` verb).
3. **`num_positions` provenance — DECISION: from the keymap, validated by
   TBL_CLUSTER, *not* computed from it.** The coordinator loads a whole-cluster
   keymap whose LAYER/BEHAVIOR tables already declare `num_positions`
   (`behavior_table` u16). The engine sizes from that; `KB_NUM_POSITIONS`
   (`kb_internal.h`, today the local DT matrix size) must, for a coordinator,
   track the loaded blob's `num_positions` (config-driven) rather than DT. At
   config-load, call `remappr_cluster_validate(cfg, keymap.num_positions, &bad)`
   — a non-OK map (a node overrunning the keymap, or two nodes overlapping) is
   logged with the bad node + reason and **refuses mode-A, degrading to mode-B**
   (never a dead node). This is `validate`'s live caller. (Computing sizing from a
   TBL_CLUSTER span was considered and rejected: the keymap is authoritative and a
   span computation would only duplicate it — `validate` is the consistency check
   instead.)
4. **Follower raw-position emit (inc3).** `kb_node_bus_forward()` walks the
   resolved HID bitmap today; a mode-A follower (`nb_fwd_mode == PHYSICAL`) must
   instead emit `{kind=KEY, input_id=local_position, pressed=edge, timestamp}`
   from the pre-keymap-resolve matrix scan, and start stamping `timestamp`
   (root-clock via `remappr_timesync_to_root()`, unset today). Standalone
   fallback: a mode-A follower still carries its local keymap for parent-loss
   (§5.2), so the emit path is additive, not a replacement of the resolve path.

**HIL gate (from the §9 table):** cross-node layer/combo/hold-tap resolves on the
coordinator; 1-hop and 2-hop chains; input-loss soak. Per-link negotiate-down to B
proven by a mode-A follower on a mode-B coordinator (diagnostic flag, no dead node).

### 8.1 Self-describing join — placement without per-follower config

The plan above assumes a `TBL_CLUSTER` entry exists for every follower, authored
ahead of time and keyed by a UID the author had to know. That makes adding a node
a config exercise: pair it, read its UID off a diagnostic, edit the map, push the
blob. The following increments remove that step — **a follower earns its place in
the cluster by describing itself at join.**

- **Declaration (`REMAPPR_NODE_CAP_GEOMETRY`, 1<<11).** A node appends its own
  input geometry — `{rows, cols, encoder_count, pointer_count}` — to its HELLO,
  after the UID. Append-only and gated on the capability bit, never on payload
  length: a peer without the bit sends the bare UID body and the wire is
  byte-identical, and a truncated tail reads as *no geometry* rather than a
  phantom 0×0 matrix. A node with no key space (headless / buttons-only) declares
  nothing.
- **Sliders (`REMAPPR_NODE_CAP_SLIDERS`, 1<<12; INPUT kind `SLIDER` 0x5; added
  2026-11-13, slider cluster proposal).** A node with sliders appends `u8
  slider_count` to its HELLO, after the geometry tail (or the UID without one),
  gated on the bit like geometry. A mode-A follower sends each slider move as
  `{kind=SLIDER, input_id = position 0..255 << 8 | its slider rank}` (absolute,
  so a lost event heals at the next move) and still applies it locally. The
  coordinator places the follower's sliders first-fit above its own SLIDER parts
  (`remappr_cluster_place_sliders`, host-side `slider_base`/`slider_count`, not
  on the TBL_CLUSTER wire), resolves a rank to its cluster slider index and
  applies the move through its TBL_SLIDER, whose `slider` byte counts in that
  cluster space (`CONFIG_REMAPPR_SLIDER_REMOTE_MAX` followers' sliders past its
  own). A coordinator without the kind drops it.
- **Placement.** A coordinator that cannot find a forwarded event's source in the
  map (the `NO_NODE` resolve) now *places* it instead of dropping the cluster:
  assign a position range after the coordinator's own key space and after every
  range already claimed, then resolve again. Bumping a cursor rather than filling
  holes keeps ranges disjoint by construction, so a placement needs no
  re-validation against its peers; the §21 keymap-fit gate still applies to the
  result. Placement is idempotent per UID, so a re-join keeps the range it holds.
- **Open clusters.** A blob whose keymap declares more positions than the
  coordinator's own keys activates the cluster **empty**, so mode A can run with
  no `TBL_CLUSTER` at all and followers claim space as they arrive. Without that
  headroom there is nowhere to place anyone and the node stays mode B, unchanged.
- **Multi-hop identity (`REMAPPR_PKT_NODE_DESCRIPTOR`, 0x22).** A relayed
  descendant's HELLO stops at its parent and the `ROUTE_REQUEST` carries no
  identity, so the main used to mint a short-id without learning whose it was —
  every mode-A event beyond one hop resolved `NO_NODE`. The relay now re-states
  the child's HELLO upstream at the GRANT, tagged with the granted short-id
  (payload = short-id + the HELLO payload verbatim, so identity and geometry
  cannot drift from the HELLO wire). It travels hop-by-hop toward the main like a
  `ROUTE_REQUEST`, never flooding back down. The legacy REQUEST/GRANT exchange is
  untouched — deliberately: the route decoder rejects a length that does not match
  its kind, so extending the REQUEST would make an old main reject the join
  outright rather than ignore an unknown tail.

`TBL_CLUSTER` remains the authority where it is present: a static entry wins, a
declaration only fills a gap, and a follower that declares nothing, does not fit
the keymap, or overflows the table still retracts mode A cluster-wide so its keys
work as self-resolved HID. Nothing here is host-visible — the additions are
inter-node, so no `protocol.ts` / CLI mirror is owed.

**HIL gate:** 2-node hot-plug (a follower joins a coordinator holding no map entry
for it and its keys resolve) and a 3-node chain (coordinator ← relay ← follower)
resolving the far follower's keys.

## 10. Test strategy

- Extracted libs (`link_queue`, `control_session`, `kbd_accum`, role
  manager, election MAC) = pure C, native_sim twister, per `lib/*`
  discipline.
- Transport contract tests: one suite over every `hid_sink` impl (mock
  transports) and both radio backends (LOCAL via phy_mock; SPI via the N3
  coproc simulator).
- Equivalence tests are first-class: priority-table (N1), wire-bytes (N2),
  profile defaults (N6).
- Diagnostics v3 + role-transition events (N4b) double as the bench
  instrumentation for N5 — observability ships *before* the feature that
  needs debugging.
- Client mirrors per the table's Mirrors column; lib `link:` dist rebuild
  ritual per memory.

## 11. Cluster invariants (named, testable)

1. **Single writer**: cluster-scoped config tables are writable only via
   the current master; other nodes reply with a redirect error carrying the
   master's node_id. On partition heal, config-sync compares blob
   version/hash — highest version wins, app notified via event channel.
2. **Single master per healed partition** — and per dongle epoch (§6.3).
3. **Join before trust**: control-plane bus messages accepted only from
   joined (and, post-N5b, MAC-verified) node_ids.
4. **Degrade before promote**: no node claims mastership before the degrade
   path has made every typist functional.
5. **Absent config = today's behavior**: every new field/table defaults to
   current semantics (mode B, current timing constants, Kconfig role).
6. **Caps-gated wire**: optional features negotiate per-link and revert
   clean; version numbers only for incompatible re-framings.

## 12. Operations

- **Cluster flash order** for wire-touching phases: followers first,
  master last (master is the negotiation ceiling; a new master with old
  followers negotiates every link down gracefully, the reverse leaves
  followers waiting on capabilities the master lacks). Coproc/main pairs:
  flash both before use where an SPI version bump is involved; otherwise
  skew is supported via §4.3.
- **Supported skew window**: a node must interoperate with peers at
  HELLO-negotiated protocol version ±1; a peer joined at a downgraded
  version raises a diagnostics flag so mixed clusters are visible, not
  mysterious.
- OTA (M11) inherits the same order once it ships fleet update; image
  transfer over the node bus is out of scope (per-node USB/SMP for now,
  Appendix A.7).
- Rollback: caps bits unset on revert; blob tables are skip-if-unknown by
  construction; no phase half-lands wire semantics (§9 rule).

---

## Appendix A — Rejected-for-now designs (the overengineering ledger)

Each of these was proposed (by review or by the original design space) and
consciously rejected as overengineered *for the current system size*. They
are recorded because "overengineered today" often means "correct once the
system grows" — and because a future maintainer deserves to know these were
*decisions*, not oversights. Each entry: what, why not now, the trigger that
flips the verdict, and what to build when it flips.

### A.1 Full cluster-blob replication to every master-capable node
**What:** every node that could win election carries the entire cluster's
keymaps/config, so promote keeps mode A seamlessly (no demote-to-B).
**Why not now:** flash budget on small followers; config-sync becomes
multi-blob; N5b's demote-to-B is honest and costs one app re-push.
**Trigger:** users report the mode-B demote after failover as a real
annoyance, or flash on the fleet's smallest master-capable target
comfortably fits 2× blob.
**Then build:** replication as an extra config-sync step gated on a
`master-capable` config bit; promote consumes the local replica.

### A.2 Runtime-switchable TDMA grid (grid params in session handshake)
**What:** carry hop-dwell/grid/k-repeat in pairing/session-resume so
profiles can trade radio latency vs airtime at runtime.
**Why not now:** the grid is a shared schedule across dongle + all nodes;
atomic switch needs an epoch-fenced rendezvous protocol; a stale node
desyncs permanently. Real project, small payoff while one grid serves all.
**Trigger:** a genuine product need for a low-latency radio tier (e.g.
wired-unavailable gaming) that the fixed grid can't meet.
**Then build:** grid descriptor in PAIR/RESUME + beacon-carried epoch
fence ("switch at epoch E"), version-gated; stale nodes re-pair.

### A.3 Universal frame format across all transports
**What:** one framing/header for USART, ESB, BLE, SPI, USB.
**Why not now:** ESB airtime kills it (28 B ≈ 112 µs at 2 Mbps, no
margin); every transport already has a proven codec; the win is aesthetic.
**Trigger:** effectively never for the data plane. If a sixth transport
appears (e.g. I3C inter-chip), give it its own codec behind the same
`hid_sink`/link_queue seams instead.

### A.4 "Virtual coproc" on native-nRF nodes
**What:** run the radio core behind the SPI-link verb interface even
in-process, so app firmware has exactly one radio integration path.
**Why not now:** M7.5 ruling already gives one radio *codebase*; the verb
indirection in-process adds latency and RAM for symmetry's sake. §4.3
contract tests enforce backend parity more cheaply.
**Trigger:** a third mounting appears (second coproc transport, e.g.
UART-attached radio), or backend drift keeps recurring despite the
contract suite.
**Then build:** promote `remappr/radio.h` to the verb set and make LOCAL a
degenerate in-process transport of it.

### A.5 Node-bus encryption (full bus privacy)
**What:** AEAD on all USART traffic, radio_crypto-style sessions per link.
**Why not now:** threat model — bus wires live inside one enclosure or a
desk-length TRRS cable; an attacker with connector access can tap the
matrix itself. §6.4's MAC already guards the privilege path (election,
role, config provenance); per-event AEAD costs latency on the hot path.
**Trigger:** node-bus over exposed/inter-room cabling, or a product
security requirement naming bus privacy.
**Then build:** extend the §6.4 cluster secret to AEAD sessions per port;
input events get the radio path's 4-byte MIC treatment.

### A.6 Mode A / election over 2.4 GHz (wireless cluster members)
**What:** physical-event forwarding and election participation for
ESB-attached followers — full cluster semantics without wires.
**Why not now:** doubles the state space of §5/§6 before the wired model
is HW-proven; radio input packets are HID-shaped today; dongle would need
to relay election. Scoped out by §1.6.
**Trigger:** wired mode A proven at the bench AND a real wireless-split
user need.
**Then build:** the event struct is transport-agnostic by design; add an
ESB report type for position events, dongle relays election frames as §6
relay traffic, roster already merges (Gap 7).

### A.7 OTA image distribution over the node bus
**What:** master pushes firmware images to followers over USART.
**Why not now:** M11 OTA is half-built even for single nodes; bus is
1 Mbaud (a 200 KB image ≈ minutes of bus blackout or a background-priority
drip feeding the drop-oldest queue's enemy — control starvation).
**Trigger:** sealed-enclosure products where followers have no USB.
**Then build:** background CONTROL-class transfer with per-chunk CRC into
the MCUboot secondary slot, BUSY-flagged so §6 timers hold; reuse §5
config-sync chunking discipline.

### A.8 CRDT-grade config reconciliation on partition heal
**What:** merge diverged cluster configs field-wise instead of §11.1's
highest-version-wins.
**Why not now:** config writes are rare, app-mediated, and single-writer
(§11.1); divergence needs a partition *plus* two app sessions — the app
notification covers the residue. Field-wise merge of keymap tables is
semantic quicksand.
**Trigger:** multi-app / multi-user clusters editing concurrently as a
supported workflow.
**Then build:** per-table version vectors; still prefer prompting the user
over silent merge.

### A.9 Generic pub/sub state-sync layer for downstream state
**What:** replace §5.4's enumerated messages (LED, layer, RGB_SYNC,
NODE_INDICATE) with a generic keyed state-replication bus.
**Why not now:** four message kinds don't justify a framework; enumerated
types keep wire audits trivial and match the node_proto style.
**Trigger:** §5.4 kinds exceeding ~8, or third-party/follower plugins
needing arbitrary state.
**Then build:** NODE_INDICATE is deliberately `{kind, payload}` — graduate
it into the registry-based channel; existing kinds become well-known keys.

### A.10 Per-node latency profiles
**What:** different `TBL_LINK_PROFILE` per cluster member (gaming master,
power-save far follower).
**Why not now:** cross-node timing knobs interlock (heartbeat cadence vs
degrade timeout, coalescing vs combo windows); validating N×M combinations
at COMMIT is real complexity for a niche win. One cluster-wide profile +
per-knob overrides covers the imaginable cases.
**Trigger:** a concrete need (e.g. battery numpad + wired gaming halves)
where cluster-wide overrides provably can't express the split.
**Then build:** per-node override records in TBL_CLUSTER referencing the
shared constraint table; COMMIT validates pairwise link agreements only.

### A.11 Unified owner-lease FSM (`lib/control_session/`)
*Planned in §7 as an N2 pure move; investigated 2026-07-14 and rejected.*
**What:** merge the node control-session owner guard and the dongle relay
owner guard into one FSM.
**Why not (rejected, not deferred):** they are already two pure,
native_sim-tested lib functions implementing one *invariant* via two
*mechanisms* their vantage points require. The node
(`remappr_ctrl_owner_guard_blocks`, `lib/control_auth`) is session-lifetime
scoped with no TTL — it observes the real session open/close. The dongle
(`remappr_hub_relay_handshake_blocks`, `lib/dongle_hub/hub_relay.c`) is a
per-pipe TTL lease — the relay is *blind* to session close and must
auto-expire. A shared FSM would parameterize over {lifetime vs TTL, token
vs origin, global vs per-pipe} — a leaky abstraction over two HW-proven
paths for zero dedup (the block check is ~1 line each).
**Trigger that would revive it:** a third owner vantage point appears that
genuinely matches one of the existing two's mechanism.

### A.12 Unified `lib/link_queue/` reliability primitive
*Planned in §7 as an N2 pure move; investigated 2026-07-14 and rejected as an
extraction.*
**What:** one queue/policy core for "drop-oldest input, never-drop control",
adopted by node-bus, SPI, and (later) the arbiter.
**Why not:** the policy shows up as three *different mechanisms*, each
correct for its transport — node_proto `remappr_tx_queue` (bounded ring
buffer, drop-oldest), SPI `spi_link/flow.c` (per-class **credit**
accounting, not a queue at all), radio k-repeat (idempotent full-state
shipping). Only the policy principle is shared. Forcing SPI/radio onto a
ring buffer is a behavior change to HW-proven code, not a pure move.
**The real answer:** `remappr_tx_queue` *is* the reusable queue already. A
future consumer that needs a ring buffer (the arbiter→sink TX queue for the
N3 SPI-pacing fix) reuses it directly — no new lib, no touching credit/
k-repeat.
**Trigger:** two+ transports that genuinely want the *same* ring-buffer
mechanism (not just the same policy).
