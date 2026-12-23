# Remappr Universal Request/Response Control Protocol (RUCP)

Status: Recommended specification (synthesis of three candidate designs)
Audience: firmware authors, host-app / TS-compiler authors, dongle bridge authors
Wire convention: **all multi-byte fields are little-endian (LE)**. Byte-order test
vector: the u32 `0x01020304` encodes on the wire as `04 03 02 01`.

---

## 1. Goals & non-goals

### Goals
1. **One control protocol for every personality** — keyboard, mouse, joystick,
   audio, dongle/hub, radio-coprocessor — with no opcode collisions and no
   renumbering as personalities are added.
2. **One protocol for every transport** — USB vendor-HID, BLE GATT, and the
   2.4 GHz dongle relay — with identical framing, demultiplexed on byte 0 of the
   transport frame exactly as today.
3. **First-class node addressing** so the app can reach a *specific* node behind
   the dongle (and a multi-hop node behind a relay) without inventing a second
   address space.
4. **Self-describing discovery**: a host learns device class, personality,
   hardware capabilities, the served verb set, frame/chunk limits, and pipelining
   depth *before* sending any personality-specific verb or parsing a config blob.
5. **Preserve the HW-proven security and data planes unchanged**: the §19 sealed
   AEAD envelope (X25519 ephemeral-static ECDH → HKDF-SHA256 → AES-128-CCM,
   `counter | ciphertext | tag`) and the §21/§24 dual-slot RMBC config pipeline
   are reused **byte-for-byte**. The proven STM32 end-to-end push/commit/activate
   flow and the reference Python clients keep working against an upgraded device.
6. **Strictly incremental migration**: every change is additive and gated on the
   already-present `proto_max` field; v1-only hosts and v1-only firmware
   interoperate forever.

### Non-goals
- Replacing the RMBC blob container or the dual-slot store (those are reused).
- Replacing the AEAD crypto core or the bond/presence glue (reused unchanged).
- Negotiating a new cipher suite *in v1* (a clean seam is reserved for v2; see §8).
- A high-throughput bulk endpoint distinct from the chunked config pipeline.
- Runtime USB re-enumeration (a separate, orthogonal personality concern).

---

## 2. Survey summary (current state, one paragraph)

Today's control plane (`subsys/remappr/control/include/remappr/control.h:41-42`,
`subsys/remappr/control/control.c:484-585`) is a stateless, transport-agnostic
request/response dispatcher: request = `u8 cmd | u8 seq | u16 arg_len | arg`
(4-byte header), response = `u8 cmd | u8 seq | u8 status | u8 _pad | u16 data_len
| data` (6-byte header), with a single flat verb enum `0x01..0x61`
(`control.h:45-95`) and a single global, presence-gated AEAD auth session. Mutating
verbs are refused in plaintext (`ERR_AUTH`) and served only inside a `0xE1`-tagged
sealed envelope (`counter | ciphertext | 16B CCM tag`, `control_auth.h:49-55`);
reads and the handshake stay open (`cmd_open_plaintext`, `control.c:463-481`). The
config data plane stages an RMBC blob (`config_blob.h:40-46`, magic `0x43424D52`)
into a dual-slot store with atomic, monotonic-version activation. USB vendor-HID
(64-byte reports) and BLE GATT (64-byte frames) are HW-proven; the 2.4 GHz dongle
relay is **stubbed** — decrypted control fragments are dropped at
`app/dongle/src/dongle.c:230-232` ("§18 control bridge is a later milestone"). The
protocol is keyboard-centric: it has no per-personality namespacing, no node
addressing behind a dongle, `seq` is an echo rather than a correlation id, the
64-byte frame size is hardcoded and undiscoverable, and device class / personality
are reachable only by parsing the active blob or the optional diagnostics frame.

---

## 3. Design choice (synthesis rationale)

Of the three candidate designs, the **HYBRID** approach is the strongest base: it
preserves the proven 4/6-byte frame and the sealed envelope *byte-for-byte*, adds
universality through one new transport tag (`0xE2`) that joins the existing byte-0
demux family, and lands node addressing in the already-greenfield dongle bridge.
It is the only design where v1 frames never enter new code, so the proven contract
and the Python reference clients keep working with zero change.

From the **CLEAN-SLATE TLV (RUCP)** design we graft the three ideas that the
Hybrid base under-specifies:
- an **8-bit `request_id`** that is **independent of the inner `seq`** for
  pipelining and async correlation (the radio relay round-trip needs this; `seq`
  alone cannot correlate across a multiplexed link — see the §10 router-map
  discipline);
- a **downloadable manifest** (`GET_MANIFEST`) so discovery is data-driven rather
  than a hand-maintained guess;
- **MTU-awareness** — the 64-byte cap becomes a *reported* limit, not a constant,
  so BLE can use its full negotiated MTU.

From the **EVOLUTIONARY** design we graft the **append-only forward-compat law**
(unknown namespace/verb → `ERR_CMD`, mirroring the RMBC "skip unknown table" rule),
the **discovery-verbs-on-every-transport** mandate, and the **explicit
`GET_LIMITS`** answer to the hardcoded-64 gap.

We keep the protocol byte name **RUCP** ("Remappr Universal Control Protocol") for
the *upgraded* (proto≥2) behavior. The wire object is the **Universal Control
Header (UCH)** carried after a new `0xE2` tag.

Decisive calls made here (rationale in-line):
- **UCH is 8 bytes, not 12.** The RUCP 12-byte header spent 2 bytes on a 16-bit
  verb and 2 on a separate length. We keep the existing 1-byte `cmd` (now scoped
  *within* a namespace, giving 128 verbs per personality, which is ample) and the
  existing `arg_len`/`data_len` in the inner frame, so the only new cost is the
  8-byte UCH. This preserves the proven inner frame verbatim.
- **The UCH is sealed inside the AEAD plaintext for mutating verbs**, so namespace
  and target are authenticated end-to-end and a relaying dongle cannot redirect a
  write (the Hybrid design's key security improvement, kept).
- **`request_id` does not replace `seq`, and the two are independent.** `seq`
  stays for the unchanged inner dispatcher and is echoed by it untouched;
  `request_id` is the transport/router correlation id and lives only in the UCH.
  They are **not** pinned equal: pinning them would force `request_id` to inherit
  `seq`'s legacy aliasing (`0xFF` is a legal echoed `seq`), defeating the very
  disambiguation §10 needs. The router correlates exclusively on
  `(transport, target_node, request_id)`; `seq` is never consulted for routing.
  See §10 for the router-map discipline.
- **No dual addressing of legacy verbs, and all new verbs are `0xE2`-only.** A v2
  host addresses layer/RGB/profile verbs through their namespaces; the flat v1
  numbers remain valid only on the *legacy* (no-`0xE2`) path. We do **not** also
  map them under COMMON, to avoid the permanent ambiguity the Hybrid design flagged
  as a con. Conversely, **every NEW verb introduced by this spec (COMMON `0x04`-`0x08`,
  `0x16`, `0x17`, and every namespaced verb) is reachable ONLY through `0xE2`/UCH.**
  They are deliberately kept OUT of the legacy flat switch (`control.c:507-577`),
  which therefore continues to `ERR_CMD` them on the no-`0xE2` path. A new verb
  number that happens to fall in the `0x01-0x7F` legacy-response range (e.g. COMMON
  `0x04`) is never ambiguous on the wire, because it is only ever interpreted under
  a known UCH `namespace`.

---

## 4. The recommended universal envelope

Three concentric layers. **Layers 1 (sealed envelope) and the inner frame are
unchanged from today.** Only the byte-0 demux gains one member and a new 8-byte
UCH is inserted.

### 4.1 Layer 0 — transport demux byte (one new member)

`byte[0]` of every transport frame selects the frame class, exactly as
`app/keyboard_node/src/main.c:719` and `control_usb.c:36-50` already do:

| byte[0]     | class                                         | status        |
|-------------|-----------------------------------------------|---------------|
| `0x01-0x7F` | plaintext **legacy** RESPONSE (echoes v1 cmd) | unchanged     |
| `0xE0`      | EVENT frame                                   | unchanged     |
| `0xE1`      | SEALED **legacy** envelope                    | unchanged     |
| `0xE2`      | **UNIVERSAL (UCH-wrapped) frame**             | **NEW (RUCP)**|
| `0xE3-0xEF` | reserved transport tags                       | reserved      |

A v1-only host never emits `0xE2`. A v1-only device that receives `0xE2` hits the
default-deny path and replies `ERR_CMD` (safe). The four high tags
(`0xE0/0xE1/0xE2`) remain trivially distinguishable from any namespace cmd
(`0x00-0x7F`).

### 4.2 Layer 1 — Universal Control Header (UCH), 8 bytes, LE

Appears immediately after the `0xE2` tag (plaintext UCH) **or** as the first
8 bytes of the AEAD plaintext (sealed UCH; see §8).

```
off  size  field            meaning
0    u8    uch_version      = 2 (the RUCP/proto-v2 marker; bump only on UCH layout change)
1    u8    namespace        personality/feature namespace (§5)
2    u8    flags            bit0 RESP (1 = response, 0 = request)
                            bit1 EVENT (unsolicited; request_id = subscription id)
                            bit2 FRAG_MORE (more fragments follow for this request_id)
                            bit3 FRAG_FIRST (first fragment of a multi-frame message)
                            bits4-7 reserved = 0
3    u8    request_id       host-chosen correlation id (0x00-0xFE), echoed verbatim
                            in RESP and in EVENTs answering a subscription. It is
                            INDEPENDENT of the inner `seq` (§4.3). 0xFF = reserved
                            fire-and-forget sentinel: it is NEVER a valid in-flight
                            request_id, so the router's (transport,target_node,
                            request_id) table never keys on 0xFF and 0xFF can never
                            alias a live correlation. A device MUST suppress the RESP
                            for a request whose request_id == 0xFF (still echoing the
                            inner `seq`); a host MUST NOT issue 0xFF when it needs a
                            reply. The usable correlation window is therefore
                            0x00-0xFE (255 ids), bounded further by
                            GET_LIMITS.max_outstanding_requests (= 16, frozen for
                            Phase 1; §12 Q1).
4    u16   target_node      0x0000 = the directly-attached endpoint;
                            0x0001..0xFFFE = a node short-id (§6);
                            0xFFFF = broadcast/flood (== REMAPPR_CTRL_BROADCAST, node_proto.h:193)
6    u8    frag_index       0-based index of this fragment within a FRAG_* chain;
                            0 on a single-frame reply (§9.2)
7    u8    frag_count       total fragments in the FRAG_* chain; 0 = not fragmented
                            or a legacy emitter with no sequence (§9.2)
```

Note the synthesis call: `request_id` is **8-bit** (off 3), not 16-bit, and is
**independent of the inner `seq`** (§4.3). The usable correlation window is
0x00-0xFE (255 ids; 0xFF is the fire-and-forget sentinel), bounded in practice by
the advertised `GET_LIMITS.max_outstanding_requests` (**frozen at 16 for Phase 1**, §12 Q1).
A single host driving a handful of nodes behind one dongle stays far under this
ceiling. Keeping it 1 byte preserves the 8-byte UCH and uses off 6-7 for the
fragment sequence (`frag_index` / `frag_count`, §9.2): a receiver checks the
indices arrive contiguously to detect a fragment dropped in transit instead of
silently reassembling a truncated response. (If a deployment ever needs >255
outstanding requests, a `uch_version` bump to 3 would re-purpose these bytes.)

### 4.3 Layer 2 — the existing inner frame, byte-for-byte

Immediately after the 8-byte UCH sits the current request or response frame,
**unchanged** from `control.h:41-42`:

```
REQUEST  : u8 cmd | u8 seq | u16 arg_len | arg[arg_len]      (4-byte header)
RESPONSE : u8 cmd | u8 seq | u8 status | u8 _pad | u16 data_len | data[]  (6-byte header)
```

- `cmd` is now interpreted **within** the namespace from UCH off 1. The same byte
  value means different verbs in different namespaces (collision-free).
- `seq` is retained so the unchanged inner dispatcher
  (`remappr_control_dispatch()`, `control.c:484`) still echoes it. `seq` and the UCH
  `request_id` are **independent fields**: the host owns `seq` (any value, echoed by
  the dispatcher untouched) and owns `request_id` separately. The router **MUST
  NOT** rewrite either field and **MUST NOT** assume any relationship between them;
  it correlates replies purely on `(transport, target_node, request_id)` (§10).
  This is the deliberate fix for the `0xFF` aliasing trap: because `request_id`'s
  fire-and-forget sentinel is its own value and the router never inspects `seq`, a
  legacy `seq == 0xFF` can never collide with an in-flight correlation.
- `_pad` (resp byte 3) stays reserved-zero. (We deliberately do **not** repurpose
  `_pad` as the Evolutionary design proposed — namespace is carried in the UCH,
  which is cleaner and avoids the "host asserted `_pad==0`" hazard.)

### 4.4 Relationship to the current 4-byte / 6-byte headers

The current headers are **unchanged and still shipped**. A legacy frame is exactly
today's bytes (no `0xE2`, no UCH). A universal frame is `[0xE2][UCH:8][legacy
frame]`. The dispatcher core, the RMBC pipeline, and the crypto see the **same
inner bytes** they see today; the UCH is peeled in the transport/router glue and
never reaches `remappr_control_dispatch()`. This is what makes the migration
additive (§9).

### 4.5 Worked examples (64-byte transport frame, zero-padded)

**Plaintext universal read — COMMON `GET_DEVICE_INFO`, directly attached:**
```
[E2] [02 00 00 17] [00 00] [00 00] | [01 17 00 00] | 00...
 tag   v2 ns=0 fl=0 rid=0x17  tgt=0   rsv  | cmd=01 seq=17 arg_len=0
```
**Its response (16-byte info payload):**
```
[E2] [02 00 01 17] [00 00] [00 00] | [01 17 00 00 10 00] [<16 info bytes>] | 00...
 tag   v2 ns=0 fl=RESP rid=0x17 tgt=0 | cmd=01 seq=17 status=0 _pad=0 data_len=16
```
**Sealed universal write — mutating verb, directly attached** (UCH + inner request
are the AEAD plaintext, so namespace + target are authenticated):
```
[E2] [E1] [ctr:4 LE] | AEAD-CCM( UCH[8] || inner_req[var] ) || tag[16]
 ^univ ^sealed
```
Inner plaintext budget on a 64-byte frame for the *direct-attach* sealed path:
`64 - 1(0xE2) - 1(0xE1) - 4(ctr) - 16(tag) = 42` bytes for `UCH(8) + inner`, i.e.
**34 bytes for the inner request** (vs an inner-request budget of 43 on the legacy
sealed path — note this 43 is the *inner-request plaintext budget*, not the
blob-bytes-per-chunk figure GET_LIMITS reports, which is 32 after the 4-byte inner
header and 16-byte flash alignment; see §7.4 and §9.1). See §10 for why large
config chunks stay on the legacy `0xE1` sealed path to preserve throughput, and §7
for how the host learns these numbers instead of hardcoding them.

---

## 5. Namespacing & opcode map

The 1-byte UCH `namespace` selects a personality/feature verb space. Each
namespace owns its **own** `0x00-0x7F` opcode space, so the existing keyboard verb
numbers are preserved verbatim — they simply move under named namespaces.
`0x80-0xFF` opcode values within a namespace are reserved (they would alias the
transport-tag space if ever flattened).

### 5.1 Namespace registry (append-only, wire-frozen once shipped)

| id   | namespace      | served by                         |
|------|----------------|-----------------------------------|
| 0x00 | COMMON         | every personality (lifecycle/config/auth/diag/discovery) |
| 0x01 | KEYBOARD       | KEYBOARD_NODE                     |
| 0x02 | MOUSE          | MOUSE_NODE                        |
| 0x03 | JOYSTICK       | JOYSTICK_NODE (provisional, §5.5) |
| 0x04 | AUDIO          | AUDIO_* (reserved, §29)           |
| 0x05 | LIGHTING       | any node with RGB/LEDs            |
| 0x06 | PROFILES       | BLE/dongle multi-host roles       |
| 0x07 | DONGLE         | ROLE_DONGLE only                  |
| 0x08 | RADIO          | ROLE_RADIO_COPROCESSOR only       |
| 0x09 | INPUT          | every personality (input layout, §5.12) |
| 0x0A-0x7F | reserved   | future personalities (append-only)|
| 0x80-0xFF | reserved   | never a valid namespace           |

**Forward-compat law** (mirrors RMBC "skip unknown table", `config_blob.h:13`):
- unknown namespace → `ERR_CMD`;
- unknown opcode within a known namespace → `ERR_CMD` (default-deny, exactly
  today's `control.c:574`);
- a personality that does not serve a namespace returns `ERR_CMD` for every opcode
  in it. A host discovers what is served up-front via the manifest (§7), so it
  never has to probe.

Because each namespace is a fresh space, the per-personality handler-wiring pattern
already in the firmware (`remappr_control_set_rgb_handler`,
`remappr_control_set_layer_ops`, …, `control.c:69-114`) maps 1:1: a node only
wires its personality's handlers, and unwired namespaces naturally `ERR_CMD` with
no new gating code.

### 5.2 COMMON namespace (0x00) — current verbs mapped in unchanged

Every current verb keeps its **exact opcode**, now reachable under COMMON:

| opcode | verb                     | note                                    |
|--------|--------------------------|-----------------------------------------|
| 0x01   | GET_DEVICE_INFO          | 16-byte payload **unchanged** (§7)      |
| 0x02   | GET_SCHEMA_VERSION       | unchanged                               |
| 0x03   | GET_CAPABILITIES         | 4-byte control-verb bitmask, unchanged  |
| **0x04** | **GET_PERSONALITY_MAP**| **NEW** — role/personality/hw caps (§7) |
| **0x05** | **GET_MANIFEST**       | **NEW** — full verb manifest (§7)       |
| **0x06** | **GET_LIMITS**         | **NEW** — frame/chunk/pipelining limits (§7) |
| **0x07** | **SUBSCRIBE_EVENTS**   | **NEW** — event subscription (§7)       |
| **0x08** | **UNSUBSCRIBE**        | **NEW**                                 |
| 0x10   | WRITE_CONFIG_BEGIN       | unchanged data plane                    |
| 0x11   | WRITE_CONFIG_CHUNK       | unchanged                               |
| 0x12   | VALIDATE_CONFIG          | unchanged                               |
| 0x13   | COMMIT_CONFIG            | unchanged (monotonic activation)        |
| 0x14   | ROLLBACK_CONFIG          | unchanged                               |
| 0x15   | READ_CONFIG_CHUNK        | private-macro + cluster-key redaction; with them present the header CRC is the redacted view's (§7.6.1) |
| **0x16** | **QUERY_STAGE_OFFSET** | **NEW** — resume support; returns u32 stage_off |
| **0x17** | **GET_CONFIG_METADATA**| **NEW** — 20-byte RMBC header, active/staged (§7.6) |
| **0x49** | **GET_CONFIG_REVISION**| **NEW** — open read: revision + guarded-write support (§7.6.1) |
| **0x4A** | **WRITE_CONFIG_BEGIN_GUARDED** | **NEW** — sealed: BEGIN bound to a base revision (§7.6.1) |
| **0x4B** | **PRESERVE_ADD**       | **NEW** — sealed: carry one secret into the new blob (§7.6.1) |
| **0x4C** | **PRESERVE_MAP**       | **NEW** — sealed: old -> new macro index for carried CALL steps (§7.6.1) |
| **0x4D** | **GET_PRIVATE_CALLS**  | **NEW** — sealed read: macros a private macro calls (§7.6.1) |
| 0x50   | GET_DIAGNOSTICS          | unchanged 49-byte frame (gated build)   |
| 0x51   | GET_ERROR_COUNTERS       | §20 error counters — the v2 diagnostics frame has no payload headroom left (56 of 58 B), so these take their own verb: `u8 version(=1) | u8 flags(bit0 radio valid, bit1 relay tail) | u32 mic_fail | u16 tx_chan_fail | u16 link_resync` (LE, free-running since boot). With flags bit1 a relay tail follows (no version bump; a reader that stops at byte 10 is unaffected): 16 × u16 LE counting what became of each control frame the dongle relayed to the node and of each reply, in `include/remappr/relay_stats.h` enum order — rx_ok, rx_not_linked, rx_replay, rx_auth, rx_bad, rx_abuse, rx_evt_full, rx_q_full, tx_q_full, tx_stage_fail, tx_staged, tx_acked, tx_retry, tx_gave_up, tx_superseded, tx_link_lost. Answered by the keyboard and, since the relay counters, the mouse; the tail is left out where it does not fit (a sealed single-frame reply) and on the split-tier keyboard (the relay runs on the coprocessor). Manifest-listed only when a source is wired |
| 0x60   | CONTROL_AUTH_BEGIN       | unchanged (32-byte device pubkey)       |
| 0x61   | CONTROL_AUTH_FINISH      | unchanged (32-byte host pubkey)         |
| 0x62/0x63 | reserved BEGIN_V2/FINISH_V2 | **reserved** for cipher agility (§8) |

The config pipeline (0x10-0x17), diagnostics (0x50), and auth (0x60-0x63) are
device-agnostic and therefore live in COMMON, not in a personality namespace.

**`0xE2`-only NEW verbs (normative).** The five NEW COMMON verbs `0x04`-`0x08` and
the two NEW config-introspection verbs `0x16`/`0x17` are reachable **only** through
the `0xE2`/UCH path. They are deliberately **absent from the legacy flat dispatch
switch** (`control.c:507-577`): a v1-framed (no-`0xE2`) request carrying any of
these numbers hits the switch's `default` and returns `ERR_CMD`
(`control.c:574`). This is required because `0x04`-`0x08`, `0x16`, `0x17` sit in the
`0x01-0x7F` legacy-response range; keeping them out of the flat switch is what
prevents a legacy client from accidentally invoking them and is what keeps the
legacy byte stream unchanged. The same rule applies to every namespaced verb in
§5.3-§5.10: namespaced verbs are `0xE2`-only and `ERR_CMD` on the flat path.

### 5.3 KEYBOARD namespace (0x01) — current verbs mapped in

| opcode | verb            | note                          |
|--------|-----------------|-------------------------------|
| 0x40   | SET_BASE_LAYER  | unchanged (arg u8 layer)      |
| 0x41   | GET_LAYER_STATE | unchanged (3-byte payload)    |
| **0x42** | **GET_KEYMAP_BOUNDS** | **NEW** — `u8 max_layers | u8 active_layers | u16 num_positions` (layer/position budget; see below) |
| **0x43** | **GET_KEY_LAYOUT** | **NEW** — physical layout for app render (chunked; see below) |
| 0x44   | GET_UNICODE_MODE | `u8 mode | u8 supported` (&unicode input method) |
| 0x45   | SET_UNICODE_MODE | arg `u8 mode` (sealed, mutating) |
| **0x46** | **GET_BEHAVIORS** | **NEW** — built and inert behaviors (paged; see below) |
| **0x47** | **GET_TABLE_LIMITS** | **NEW** — limits of every config table (paged; see below) |
| **0x48** | **GET_OP_SUPPORT** | **NEW** — which concrete operations the image runs (paged; see below) |
| 0x49-0x7F | reserved     | per-key/macro live verbs      |

(The flat values 0x40/0x41 remain valid v1 verbs on the legacy path; v2 hosts
reach them via KEYBOARD ns, per the §3 "no dual mapping" decision — the legacy path
is the *only* flat-space path.)

**GET_KEY_LAYOUT (0x43, NEW).** A read (plaintext-open, `0xE2`-only, absent from
the legacy flat switch) that returns the board's physical key layout so the app
can draw it. The data is the devicetree keymap (position == engine position
index), not the runtime config blob. It is **chunked like `READ_CONFIG_CHUNK`** so
it scales to any keyboard from a fixed one-frame buffer and never depends on the
§9.2 FRAG path:

```
arg : u16 start                          (first position index; absent/short => 0)
data: u16 total | u16 start | u8 count |
      count x { u16 keycode | u16 x | u16 y | u16 w | u16 h |
                u16 rot | u16 rotx | u16 roty }
```

`keycode` is the key's `RK_*` HID usage (one keycode namespace, keymap-dsl §5.3).
`x`/`y` are the keycap **top-left**, `w`/`h` its size, and `rotx`/`roty` the
rotation pivot — all in 1/100 key-unit (100 = 1.0u); `rot` is 1/100 degree
(0..35999, clockwise). `rotx`/`roty` default to the key centre when unrotated.
All LE. Each 16-B entry means a chunk holds `count <= 2` per 64-byte transport
frame, and the host re-issues with `start += count` until `start >= total`.
Served only when keymap ops are wired
(`remappr_control_set_keymap_ops`); availability is reported by the `KEYMAP` bit
of `GET_CAPABILITIES`. A node that does not serve it returns `ERR_CMD`, per the
§5.1 forward-compat law.

**GET_KEYMAP_BOUNDS (0x42, NEW).** A read (plaintext-open, `0xE2`-only) that
returns the layer/position budget so the app knows how many layers it may fill:

```
data: u8 max_layers | u8 active_layers | u16 num_positions   (LE)
```

`max_layers` is the firmware's compiled layer **capacity** (keymap-dsl §5.4) —
the app can fill/edit layers up to this; needing more requires a reflash.
`active_layers` is how many layers the board currently defines (≥1), and
`num_positions` is the engine position count (== the `GET_KEY_LAYOUT` total).
Served only when keymap ops with a `bounds` fn are wired; `ERR_CMD` otherwise.

**GET_BEHAVIORS (0x46, NEW).** A read (plaintext-open, `0xE2`-only, paged like
`GET_KEY_LAYOUT`) that lists the behaviors this image builds and the ones the
active keymap binds but the image lacks, so a host can grey out what the device
cannot do and show which keys do nothing:

```
arg : u8 start                           (first entry; absent => 0)
data: u8 total | u8 start | u8 count | u16 inert_cells |
      count x { u8 id | u8 flags | u8 missing | u8 name_len | name }
```

Entries are in behavior-ID order (`behaviors/ids.lock`). `flags`: bit 0 built,
bit 1 used by the active keymap, bit 2 an output it needs is missing. `missing`
is the host outputs the behavior needs that the image does not count — bit 0
keyboard, 1 consumer, 2 pointer, 3 lighting, 4 sysctrl — and a host push that
binds such a behavior is refused at VALIDATE (`ERR_INVALID`), as one the image
lacks is.
`inert_cells` counts the keys bound to a behavior the image lacks (saturating);
they do nothing. `name` is the keymap token without `&`, empty for a behavior
the image lacks and for all of them in an image built without
`CONFIG_REMAPPR_BEHAVIOR_NAMES`. The host re-issues with `start += count` until
`start >= total`. Served only when keymap ops wire `behaviors`; `ERR_CMD`
otherwise.

**GET_TABLE_LIMITS (0x47, NEW).** A read (plaintext-open, `0xE2`-only, paged) that
reports what each config table can hold, so a host can fit an edit before it
pushes it. The values are the decode pools and engine bounds the config decoder
and VALIDATE enforce, not Kconfig defaults. Served only when keymap ops wire
`table_limits`; `ERR_CMD` means the limits are **unknown** (older firmware), never
zero.

```
arg : u16 start                          (first record; absent/short => 0)
data: u8 version(=1) | u16 total | u16 start | u16 count |
      count x { u8 length(=8) | u8 table | u8 resource | u8 unit | u8 kind | u32 max }
```

`length` counts the bytes after it, so a reader skips a record it does not know,
or a longer future one, by length. Records are ordered by `(table, resource)`.
The host re-issues with `start += count` until `start >= total`; a page must start
where asked and make progress, and `total` must not change between pages (else
discard the listing). `start` past the end returns `count = 0`. A table is listed
only when the image can store it; only a complete listing proves absence.
Zero is a real limit (macro call depth 0 = calls built out).

`table` is the config-blob table id (`config_blob.h`; 33 = alt-repeat pairs, 34 =
definition directory), or 0 for a limit that spans tables. `unit`: 0 count,
1 bytes, 2 depth. `kind`: 0 pool (shared by every record), 1 per-item (one record),
2 constraint. `resource`: 0 primary capacity, 1 aggregate children (macro steps,
combo positions, leader usages, conditional ifs, trigger positions), 2 per-item
child count, 3 depth, 4 recording slots, 5 recording length, 6 layer stack,
7 newest table format version decoded.

| table | records |
|---|---|
| 0 global | depth = composite hops; layer stack = momentary layers held at once |
| 3 BINDING | primary = cells (layers × positions) |
| 4 BEHAVIOR | primary = behavior records |
| 5 COMBO | primary = min(pool, engine `COMBO_MAX`); children = positions; per-item = keys per chord |
| 6 MACRO | primary = macros; children = steps; per-item = steps per macro; depth = nested calls; recording slots and length; version = 2 |
| 12 SUBS | primary = sub-behaviors; depth = composite hops |
| 13 CONDITIONAL | primary = min(pool, 32) (u32 active mask); children = ifs; per-item = ifs per rule |
| 14 KEY_OVERRIDE | primary = overrides |
| 15 LEADER | primary = sequences; children = usages; per-item = usages per sequence |
| 18 POSHOLD | primary = lists (one per behavior record); children = trigger positions; per-item = positions per list |
| 20 ENCODER / 32 SLIDER | primary = bindings (only where the table decodes) |
| 33 ALT_REPEAT | primary = pairs (`CONFIG_REMAPPR_BEHAVIOR_ALT_REPEAT_PAIRS`, listed only when > 0); version = 1 |
| 34 definition directory | primary = 65535 (the u16 wire ceiling; config bytes bound it in practice); version = 1. The firmware keeps the table's bytes verbatim and never reads them. |

Byte capacity and geometry stay in `GET_LIMITS` and `GET_KEYMAP_BOUNDS`.

**GET_OP_SUPPORT (0x48, NEW).** Same framing and availability rule as
`GET_TABLE_LIMITS`, for the operations the output flags of `GET_BEHAVIORS` cannot
tell apart. A generic behavior such as `&peripheral` exists on every image, but
whether it can run a joystick, haptic or MIDI action depends on the driver:

```
arg : u16 start                          (first record; absent/short => 0)
data: u8 version(=1) | u16 total | u16 start | u16 count |
      count x { u8 length(=8) | u8 domain | u8 op | u8 flags | u8 missing |
                u16 arg_min | u16 arg_max }
```

`domain` 1 is a peripheral action: `op` is the peripheral kind (the behavior's
`tap`: 0 encoder, 1 dipswitch, 2 haptic, 3 audio, 4 joystick, 5 midi, 6 steno,
7 sequencer, 8 wpm, 9 rawhid) and the argument is the behavior's `hold` (u16). Every
kind is listed, available or not. `flags` bit 0 = available (a driver in this
build handles it — the same mask VALIDATE refuses a push against). `missing` bit 0 =
driver absent. `arg_min`/`arg_max` are the argument's encoding bounds, 0..65535;
per-driver ranges are not reported. A reader skips an unknown domain or op by
`length`.

**Per-key behaviors are config-blob content, NOT KEYBOARD opcodes.** The full
per-key behavior catalog — the keymap-dsl §5.2 actions, **all 37
`enum remappr_behavior_type` values (0..36), complete as of 2026-06-24** — is
authored into the **RMBC config blob** and pushed via the COMMON-namespace
`WRITE_CONFIG_BEGIN/CHUNK/VALIDATE/COMMIT` transaction (§5.2), **not** via
individual KEYBOARD opcodes. The authoritative byte-level encoding (the 16-byte
BEHAVIOR record; the extended system-action / lighting-target / mouse-op enums; the
lock-action and peripheral-kind enums; which behaviors fire host-side sinks; and the
rule that the DT/JSON **sugar `≥0x80` pseudo-types never appear on the wire** — the
blob carries only `type` 0..36, and `&type "…"` is emitted as a normal MACRO) is
`docs/protocols/remappr-app-client-firmware-spec.md` §6.2. The reserved `0x44-0x7F` KEYBOARD
opcodes are earmarked for *future* granular live-edit (PATCH_BINDING / per-cell GET,
architecture plan §43.7.4) — **not built**; today a behavior change is a whole-blob push.

### 5.4 MOUSE namespace (0x02)

Landed (control core hooks: `remappr_control_set_mouse_ops`). MOUSE opcodes are
**namespace-scoped** (they reuse low numbers) and are served ONLY via the
0xE2/UCH router — never the legacy flat path; dispatch is on the (ns, opcode)
pair. Each verb is manifest-listed only when its op is wired (ERR_CMD
otherwise); wiring any op raises `CAP_MOUSE` (1<<11) and adds the namespace to
the personality map.

| opcode | verb                | arg / data                         |
|--------|---------------------|------------------------------------|
| 0x01   | GET_MOTION_CONFIG   | no arg → `u8 version(=1) \| u8 rsvd \| u16 dpi_min \| u16 dpi_max \| u16 dpi_step \| u16 dpi \| u8 accel_profile \| u8 scroll_mode` (LE, 12 B). Plaintext-open read |
| 0x02   | SET_DPI             | arg: u16 dpi LE (sealed, mutating); ERR_ARG outside min..max |
| 0x03   | SET_ACCEL_PROFILE   | arg: u8 profile (sealed, mutating): 0 flat, 1 the config's acceleration curve |
| 0x04   | SET_SCROLL_MODE     | arg: u8 mode (sealed, mutating): 0 normal, 1 inverted wheel |
| 0x05-0x7F | reserved         |                                    |

On the mouse image these are live tweaks: one stands until a different config
becomes active, and survives a reboot (device-config plan, step 3).

### 5.5 JOYSTICK namespace (0x03) — provisional

Landed ([input-layout plan](../plans/input-layout-joystick-plan.md) §4; control core hook:
`remappr_control_set_joystick_ops`). **PROVISIONAL**: the manifest describes the
namespace with `ns_version` 0 until first hardware bring-up freezes these shapes
(instead of the never-defined `proto_minor`); a host treats ns_version 0 as
"may change". Opcodes are namespace-scoped and served only via the 0xE2/UCH
router. Each verb is manifest-listed only when its op is wired; wiring any op
raises `CAP_JOYSTICK` (1<<15) and adds the namespace to the personality map.
`axis` in an argument is the **analog input** index (0..5, the order of the
board's analog-axis children), not the report axis it maps to.

| opcode | verb            | arg / data |
|--------|-----------------|------------|
| 0x01   | GET_AXIS_STATE  | no arg → `u8 version(=1) \| u8 n \| n × {i16 raw, i16 value} \| u32 buttons \| u8 hat` (LE). raw = the input's ADC count (before the noise filter), value = what it puts on its report axis (-32767..32767); hat 0..7 from up clockwise, 8 centred. Plaintext-open read |
| 0x02   | SET_AXIS_MAP    | arg: `u8 axis \| u8 out_axis (0..5 = X Y Z Rx Ry Rz, 0xFF off) \| u8 flags (bit0 invert, bit1 radial: with its partner input axis ^ 1, the two take their deadzones and curve on the stick's distance from centre)` (sealed, mutating). Live until the next COMMIT, never stored |
| 0x03   | SET_DEADZONE    | arg: `u8 axis \| u8 inner_pct \| u8 outer_pct`, inner + outer < 100 (sealed, mutating). Live until the next COMMIT |
| 0x04   | CALIBRATE       | arg: `u8 axis (0xFF = every input) \| u8 step` (sealed, mutating): 0 begin (sweep the stick round its rim, let it go from each side), 1 centre (it rests), 2 finish (apply and store), 3 cancel, 4 reset (the board default, stored), 5 undo (back to the calibration the last FINISH, RESET or UNDO replaced, stored; kept until the unit restarts). ERR_ARG for an input or step out of range; ERR_STATE for a step out of turn, a sweep under 64 counts a side or nothing to undo. FINISH centres each input on the midpoint of its rests and sizes its noise filter from their jitter, then replies the deadzones the capture suggests: `u8 version(=1) \| u8 n \| n × {u8 inner_pct, u8 outer_pct}` (0xFF = none measured; inner = the furthest rest plus its jitter + 1 %, outer = the edge band past the weakest held end + 1 %; a radial stick's two inputs carry the stick's: its rests as one distance, and the weakest rim direction). The other steps, and firmware without the measurement, reply nothing |
| 0x05   | GET_AXIS_CONFIG | no arg → `u8 version(=1) \| u8 hat_ways \| u8 n \| n × {u8 out_axis \| u8 flags \| u8 curve \| u8 inner_pct \| u8 outer_pct \| i16 min \| i16 centre \| i16 max}` (LE, 11 B each), then `n × {u8 fuzz \| u8 cal_flags}`: the noise filter in raw counts (capped at 255; 0 = off) and bit0 = an UNDO is kept. A reader that stops after the entries is unaffected. Plaintext-open read |
| 0x06-0x7F | reserved     |            |

`curve`: 0 linear, 1 aggressive, 2 relaxed, 3 precise. The calibration (raw
min, centre, max and the noise filter) belongs to the unit: it is stored in its own settings key, so
a COMMIT never resets it, and it is never in a config (`TBL_JOYSTICK` carries
the mapping, curve and deadzones).

### 5.6 AUDIO namespace (0x04) — reserved (§29, ACT_AUDIO)
`GET_GAIN`, `SET_GAIN`, `SET_MUTE`, `SET_PHANTOM`, `SET_SAMPLE_RATE`,
`GET/SET_ROUTING`, `SET_MONITOR_MIX`, DSP controls. Audio may exceed 128 verbs over
its lifetime; the convention is **sub-opcode in `arg[0]`** for grouped controls
(e.g. SET_DSP `arg[0]` = DSP block id). A verb that uses this convention sets its
manifest `has_sub_opcode` flag (§7.3) and lists each sub-opcode with its **own
`requires_seal`/`mutating` flags and `min_arg`** — so the seal model is
per-sub-opcode (a single `arg[0]`-dispatched verb can have read sub-opcodes that
stay plaintext and write sub-opcodes that require the seal). The seal gate evaluates
`requires_seal` **after** decoding `arg[0]`, on the resolved (verb, sub-opcode)
pair (§8.2). **PROVISIONAL** until first HW bring-up.

### 5.7 LIGHTING namespace (0x05)

| opcode | verb           | arg / data                              |
|--------|----------------|-----------------------------------------|
| 0x30   | SET_RGB        | arg: `u8 effect,hue,sat,val,speed` (unchanged 5-byte form; sealed) |
| 0x31   | GET_RGB_STATE  | data: current effect state              |
| 0x32   | SET_PER_KEY    | per-key map (chunked if large; sealed)  |
| 0x33   | HAPTIC_PULSE   | arg: `u8 effect, u8 intensity, u16 duration_ms` (== the §7 HAPTIC_TRIGGER body; sealed). The node fires it cluster-wide: §7 flood + self-apply (without a node bus, on itself) |
| 0x34   | SET_DISPLAY    | arg: raw DISPLAY_DATA body `u8 slot, u8 flags, u8 len, len×text` (§7 codec; sealed). Cluster-wide push like HAPTIC_PULSE |

SET_RGB keeps opcode 0x30 and its exact 5-byte arg, so the existing RGB handler
(`control.c:276-289`) is wired under LIGHTING with no change. HAPTIC_PULSE /
SET_DISPLAY ride LIGHTING as the wider "output feedback" family (one namespace
for everything the host pushes at the cluster's indicators) rather than minting
a namespace per actuator; each verb appears in the manifest only when its
handler is wired, so a board without the hardware simply doesn't list it.

### 5.8 PROFILES namespace (0x06)

| opcode | verb               | arg / data                          |
|--------|--------------------|-------------------------------------|
| 0x20   | GET_PROFILE_STATUS | data: `u8 count,active,flags[count]`|
| 0x21   | SELECT_PROFILE     | arg: u8 slot (sealed)               |
| 0x22   | CLEAR_PROFILE      | arg: u8 slot (sealed)               |

### 5.9 DONGLE namespace (0x07) — served by ROLE_DONGLE, `target_node=0`

| opcode | verb             | data                                              |
|--------|------------------|---------------------------------------------------|
| 0x01   | LIST_NODES       | per node: `u16 short_id | u8 personality | u8 pipe | u8 flags(bit0 online=radio-live §15, bit1 bonded, bit2 secured=session-up & online, bit3 master) | u8 hop_count | i8 rssi | 6B device_id_tail | u8 battery_soc(0xFF=unknown) | u8 role` |
| 0x02   | GET_NODE_INFO    | arg: u16 short_id → one LIST_NODES record         |
| 0x03   | OPEN_PAIR_WINDOW | arg[0]: 1 open (default) / 0 close → u8 state. Gated by local-USB possession (same trust boundary as the physical pair button — the dongle holds no §19 session, §7.2) |
| 0x04   | FORGET_NODE      | arg: u16 short_id — revoke (sealed, live session) + unbond, in RAM and at rest. Same possession gate |
| 0x05   | CLEAR_ALL_BONDS  | no arg — factory-clear pipes 1..7 → u8 count unbonded. Same possession gate |
| 0x06   | GET_MASTER       | no arg → node record of the topology master (§5 election role — seeded by the v3 PAIR_REQ at bond time, kept live by the node's `REMAPPR_RADIO_REPORT_ROLE` uplink on every node-bus election/handover); ERR_STATE when none |
| 0x07   | SET_NKRO         | arg[0]: 1 = NKRO interface / 0 = boot 6KRO (default, BIOS-safe); **no arg = query** → u8 current state. Persists in the settings store |
| 0x08   | GET_LINK_STATS   | no arg → §16 hop map + live PER window: header `u8 version(=1) | u8 map_count | u8 map_gen | u8 pool_count | u16 window | u8 fail_pct | u8 flags`, then map_count × `u8 channel | u8 last_fail_pct | u16 ok | u16 fail`. flags bit0 = a CHANGE_CHANNELS roll-out is running; last_fail_pct = failure % of the channel's last full window (0xFF = none yet). Both bytes were reserved 0 before 2026-10-23, so an older reader still parses the reply. map_gen bumps once per changed slot (wraps at 256); ok/fail are the current window (reset per verdict). The dongle never changes the map on its own |
| 0x09   | GET_PIPE_TABLE   | no arg → raw radio pipe table, every pipe 1..7 bonded or not: header `u8 version(=1) | u8 count(=7) | u8 pair_window | u8 pair_pipe(0=none)`, then count × `u8 pipe | u8 flags(bit0 bonded, bit1 session_up, bit2 online, bit3 has_device_id, bit4 ctrl_leased §6.4) | u16 short_id(0=unassigned) | u8 device_type | u8 node_role | u8 ctrl_owner(0xFF=unleased) | u8 hop_count`. The diagnosis view LIST_NODES hides: incomplete bonds (short_id 0, unforgettable via FORGET_NODE), stuck pairing reservations and control leases |
| 0x0A   | ENTER_BOOTLOADER | arg = the 4 ASCII bytes `DFU!` (anything else → ERR_ARG). Replies OK, then ~200 ms later reboots into the board's own bootloader so a host can load new firmware (`control_cli.py update-dongle`). Only on a board with a firmware update route software can enter (a `remappr,fw-update` node; listed in the DONGLE verb mask only then); elsewhere ERR_CMD. Enters the first such route; COMMON `ENTER_BOOTLOADER` (0x0B, arg route + `DFU!`) picks one, and COMMON `FW_GET_INFO` (0x0A) lists them (firmware update plan, phase 1a). Same local-USB possession gate as the other DONGLE mutations. The dongle relays nothing until it is reflashed or replugged |
| 0x0B   | CHANGE_CHANNELS  | arg `u8 mode`: 0 = replace the channels whose last window failed (`last_fail_pct > fail_pct`) with pool channels, best first; 1 = `u8 mode | u8 n | n × u8 channel`, an explicit map (n = map_count, each a map or pool channel, no repeats; kept channels keep their slot). Reply `u8 version(=1) | u8 planned | u8 map_gen_when_done | u8 map_count | map_count × u8 channel` (the map being rolled out; planned 0 = nothing to change). The dongle then moves ONE slot every 3 hop cycles, each bumping map_gen in the beacon, so a node that misses one beacon still shares the other channels and follows; the map is stored, so it survives a dongle reboot. Malformed / refused arg → ERR_ARG; a roll-out already running → ERR_STATE. Same local-USB possession gate as the other DONGLE mutations |

A node record's `personality` is `enum remappr_personality` (keyboard 1,
mouse 2, joystick 5), mapped from the pipe's radio device type; a config tool
reads 0. GET_PIPE_TABLE carries the raw device type instead. Dongles from
before the joystick radio leg wrote the device type, which agrees for keyboard
and mouse.

The §5.9 space is append-only; the next new verb takes 0x0A.

### 5.10 RADIO namespace (0x08) — served by ROLE_RADIO_COPROCESSOR
Pairing window, channel/hop control, session stats. SPI link-management verbs.

### 5.11 Reserved-range summary

| space                         | meaning                                  |
|-------------------------------|------------------------------------------|
| namespace 0x0A-0x7F           | future personalities (append-only)       |
| namespace 0x80-0xFF           | never valid                              |
| COMMON opcode 0x62/0x63       | BEGIN_V2/FINISH_V2 (cipher agility)      |
| any-ns opcode 0x80-0xFF       | reserved (alias of transport-tag space)  |
| transport byte0 0xE3-0xEF     | reserved transport tags                  |

### 5.12 INPUT namespace (0x09)

Personality-neutral input verbs ([input-layout plan](../plans/input-layout-joystick-plan.md)
§2). Landed (control core hook: `remappr_control_set_input_ops`). Opcodes are
namespace-scoped and served only via the 0xE2/UCH router. The namespace joins
the manifest and the personality map once a layout source is wired; ERR_CMD
otherwise.

| opcode | verb             | arg / data |
|--------|------------------|------------|
| 0x01   | GET_INPUT_LAYOUT | arg: u16 start (absent = 0) → `u8 version(=1) \| u8 form \| u16 total \| u16 start \| u8 count` + count × 20-B entry `u8 class \| u8 shape \| u16 input_id \| u16 position \| u16 x, y, w, h \| i16 rot \| u16 rotx, roty` (LE; 1/100 key-unit, top-left; rot 1/100 deg clockwise). Plaintext-open read, paged like GET_KEY_LAYOUT: plaintext packs the whole buffer (§9.2 FRAG), sealed one entry per frame |
| 0x02-0x7F | reserved      |            |

`form`: 0 from the personality, 1 keyboard, 2 macropad, 3 mouse, 4 gamepad,
5 flightstick. `class`: KEY 0, BUTTON 1, ENCODER 2, WHEEL 3, SENSOR 4, STICK 5,
TRIGGER 6, HAT 7, AXIS 8, SLIDER 9. `input_id` = (class << 8) | ordinal within
the class (0xFFFF past 255). `position` = binding position (a keymap position, a
mouse button's HID index, a joystick button's place among the gpio-keys
children; 0xFFFF = none). A joystick STICK's position is its click; a HAT's is
its up direction, with down, left and right on the next three; the n-th STICK
reads analog inputs 2n and 2n + 1. A keyboard serves its keymap
positions first, then any `remappr,input-layout` inputs.

---

## 6. Node addressing for the app → dongle → node relay leg

`target_node` (UCH off 4, u16 LE) is the **single universal address**, reusing the
node-bus short-id space (`remappr_ctrl_header.src/dst`, `node_proto.h:200-201`) so
the control plane and the data plane share one address namespace and one allocator
(ROUTE_UPDATE, `node_route.h`).

```
0x0000           the directly-attached endpoint.
                   - USB/BLE single node: that node.
                   - dongle: the dongle ITSELF (DONGLE-ns verbs target 0x0000).
0x0001..0xFFFE   a specific node, by the short-id its relay assigned at join.
0xFFFF           broadcast/flood (== REMAPPR_CTRL_BROADCAST); responses suppressed.
```

### 6.1 Direct attach (the common, zero-cost case)
The transport glue sees `target_node == 0x0000`, skips routing entirely, and hands
`UCH || inner` straight to the local dispatcher (`control.c:484`). No table lookup,
no relay.

### 6.2 App → dongle → node (closes the `dongle.c:232` drop)

1. **Discover.** Host issues `DONGLE.LIST_NODES` (`ns=0x07, verb=0x01,
   target_node=0`). The dongle returns one record per bonded node (§5.9), built at
   pairing/join time — this is the pipe↔short-id table the survey flags as missing.
2. **Address (radio CTRL leg, exact bytes).** Host issues e.g.
   `KEYBOARD.SET_BASE_LAYER` with `target_node = 0x0007`. The dongle's router sees
   `target_node != 0 && != self`, looks up the pipe for short-id 7, and — **without
   terminating the frame** — places the entire `0xE2` frame (UCH + inner, already
   AEAD-sealed end-to-end if mutating) as the **CTRL report payload, with `0xE2` as
   byte 0 of that payload and NO extra dongle/relay header**. The on-air packet is
   exactly `[REMAPPR_RADIO_HDR_LEN:2][CTRL payload][REMAPPR_RADIO_MIC_CTRL:16]`
   (`radio_proto.h:124,126,140`); the CTRL payload is the `0xE2` frame verbatim and
   is capped at **`REMAPPR_RADIO_CTRL_MAX = 64` bytes** (`radio_proto.h:135`). So
   the budget arithmetic in §9.1 (e.g. 22 blob bytes/chunk on the universal-sealed-
   relay row) holds **only because `0xE2` is byte 0 of the 64-byte CTRL payload with
   no interposed header** — this is normative, not incidental. The injection is done
   by a new `remappr_hub_tx_control(hub, pipe, frame, len)` (the survey's exact
   recommendation for the missing reverse path); it MUST reject `len > 64` with the
   chunk being re-sized by the host from `GET_LIMITS` (§7.4).
3. **Node-bus hop (multi-hop, exact contents).** If the addressed node is behind a
   relay, the first-hop relay re-injects the **`0xE2` frame verbatim** (the same
   `[0xE2][UCH_outer?][0xE1?][ctr?]AEAD(UCH_inner||inner)[tag?]` byte string it
   received over radio CTRL) as the **payload** of a node-bus CONTROL packet, with a
   fresh 14-byte CONTROL header it builds itself: `type = REMAPPR_PKT_*` CONTROL
   selector, `dst = target_node`, `src = relay short-id`, `hop_limit` per
   `node_proto.h:418-420`, routed by `remappr_forward_control`
   (`node_proto.h:416-423`). **The `0xE2` tag and both UCHs ride INSIDE the CONTROL
   payload; they are NOT rebuilt from, mirrored in, or derived from the 14-byte
   node-bus header.** The node-bus header is throwaway transport addressing; the
   relay reads `UCH_outer.target_node` only to set `dst`, never copying namespace,
   request_id, or flags out of the UCH. The CONTROL payload cap is
   **`REMAPPR_CTRL_MAX_PAYLOAD = 128` bytes** (`node_proto.h:192`), comfortably
   larger than the 64-byte radio CTRL frame it carries, so the radio leg is always
   the binding constraint. The RUCP frame is thus **opaque** to every relay — it
   just carries bytes, exactly as radio CTRL already does.
4. **Dispatch at the node.** The target node hands the inner `0xE2` frame to the
   **same** `control_dispatch_one` USB/BLE uses. Its auth session is with the
   *app*, not the dongle (the dongle cannot open the inner AEAD).
5. **Response.** The node builds the `0xE2` response (UCH `flags.RESP` set,
   `request_id` echoed, its own short-id stamped in `target_node`), seals it if the
   request was sealed, and sends it back as a CTRL uplink.
6. **Match.** The dongle keys a small pending table on `(origin_transport,
   target_node, request_id)` to route the async reply back to the right host link,
   with a 1000 ms timeout that emits a synthetic `ERR_STATE` response (see §10; no
   new wire code) for a dropped node. **`target_node` is part of the key** so two
   concurrent requests from the same host link to different nodes that reuse the
   same `request_id` do not collide. The radio hop's 16-byte MIC + the
   contention-slot ACK provide hop integrity; the host-side timeout/retry is keyed
   on the same `(target_node, request_id)` tuple.

### 6.3 Sealed-frame routing rule (the one transport-specific wrinkle)
A sealed envelope hides the UCH, so the relay cannot read `target_node` from inside
the ciphertext. Therefore on the **relay path only** the sealed universal frame
carries a **cleartext outer UCH** in front of the sealed body, and an **identical
UCH copy sealed inside**:
```
[0xE2] [UCH_outer:8] [0xE1] [ctr:4] AEAD( UCH_inner:8 || inner_req ) [tag:16]
```
The relay routes on `UCH_outer.target_node`; the node **MUST** compare **all 8
bytes** of `UCH_outer` against the decrypted `UCH_inner` and reject (`ERR_AUTH`) on
any mismatch. The comparison is byte-for-byte over the entire UCH —
`uch_version | namespace | flags | request_id | target_node(2) | reserved(2)` — so
the relay can route but cannot lie about the target, namespace, **flags** (it
cannot flip `RESP`/`EVENT`/`FRAG_*` to confuse reassembly), **request_id** (it
cannot splice a reply onto another request), or the reserved bytes without breaking
the 16-byte CCM tag. This full-UCH equality check is the load-bearing
authenticated-addressing guarantee and **MUST** be covered by a dedicated
mismatch-rejection test per byte (§11.3 Phase 2 lists the mandatory test). For
**direct-attach** sealed frames
(`target_node == 0`) the outer UCH is **omitted** to preserve the full sealed
budget; the form is then `[0xE2][0xE1][ctr]AEAD(UCH||req)[tag]`. A receiver
distinguishes the two by byte 1: `0xE1` ⇒ no outer UCH; anything else ⇒ outer UCH
present (its first byte is `uch_version = 2`).

**Open-failure reply framing (relay).** When the AEAD fails to open (tamper, replay,
or no session) there is no *authenticated* inner UCH to echo — but on the **relay
path** the reply still **MUST** be a universal frame, or the dongle (which correlates
replies on the cleartext outer UCH's `request_id`/`namespace`) cannot route it and
the host sees a relay **timeout** instead of `ERR_AUTH`. The node therefore replies
`[0xE2][UCH_outer'(RESP)][plaintext inner ERR_AUTH]`, echoing the **cleartext outer
UCH** the dongle routed on (the address the host itself sent) with the `RESP` flag
set. This binds no trust and leaks nothing — the verb never ran — it only lets the
rejection reach its origin. The reply is **plaintext** (no session to seal under), so
it carries no inner `0xE1`. Direct-attach keeps the bare short plaintext `ERR_AUTH`
(the attached host reads it with no correlation needed). HW-verified: a tampered
relayed sealed frame returns `ERR_AUTH` in ~25 ms instead of a 1 s timeout.

### 6.4 Per-node sessions
The host runs **one X25519 session per target node** (just as if each were plugged
in directly). The device's single global auth session (`main.c:478`) is therefore
correct per node: each node sees exactly one session from the host-via-dongle, and
the dongle is a dumb relay holding no session for traffic it forwards.

**Owner token per `(origin_transport, target_node)`.** The node's owner guard
(`remappr_ctrl_owner_guard_blocks`, `control_auth.c:159-166`) keys on the *token*
the transport adapter presents. If the dongle presented a single per-link token for
all forwarded traffic, then a second concurrent handshake (host → dongle → node B
while node A's session is live) would carry the *same* token and the node would
read them as one owner — but worse, on a *single node reached via two paths* the
guard would block the second handshake. To keep concurrent through-dongle sessions
independent, **the dongle MUST mint a distinct owner token per
`(origin_transport, target_node)` pair** and present that token on every frame it
forwards for that pair (and on the synthetic owner context for the matching reply
path). Each target node then sees exactly one stable owner per host-via-dongle
session, satisfying `owner == token` for that session's own handshakes
(`control_auth.c:159-166` returns false → not blocked) while a genuinely different
host/path still presents a different token (→ blocked, single-active-connection
preserved). The token is an opaque relay-local handle; it is **not** the
`request_id` (which varies per request) and never crosses the AEAD boundary.

**Primary enforcement is at the node, not the dongle (2026-06-22 correction).**
An adversarial review showed the dongle token alone is *insufficient*: it keys on
`origin_transport`, but the dongle has a single host transport (one vendor-HID
interface), so two concurrent host processes share one origin and the relay guard
cannot tell them apart. Worse, the original FSM made **`AUTH_BEGIN` reset the live
session before the FINISH bond gate** (`control_auth.c`), so *any* foreign BEGIN —
direct USB/BLE or relayed — DoS'd the established host's session even though that
host would be rejected at FINISH. The real single-active-connection guarantee is
therefore enforced **end-to-end at the node**: `remappr_control_auth_begin()`
issued while `ESTABLISHED` **stages** a new ephemeral aside and leaves the live
session serving traffic; the replacement is committed by
`remappr_control_auth_finish()` **only after the bond gate passes** (and is
discarded, live session preserved, on any failure). This closes the DoS for every
transport at one chokepoint, independent of how many hosts share a transport.

The dongle per-`(origin_transport, target_node)` guard
(`remappr_hub_relay_handshake_blocks` / `_relay_owner_after`, a relay-local lease
on `struct remappr_hub_pipe.ctrl_owner`) remains as **defense-in-depth**: it
early-refuses a barge-in handshake from a *different origin* before it ever
reaches the air. With a single host origin it is inert; it becomes load-bearing
once a second origin (BLE-host-via-dongle) is wired. Cross-*node* misdelivery is
already prevented by the §6.3 full-UCH AEAD bind, so the lease adds nothing there.

### 6.5 Handshake over the relay
The §19 session **MUST** be establishable through the dongle, or a wireless-only
node could never be configured. Because a handshake is what *establishes* the seal,
`AUTH_BEGIN`/`AUTH_FINISH` cannot themselves be sealed — they travel as a
**plaintext** inner COMMON verb in a universal frame:
```
[0xE2] [UCH(ns=COMMON, target=<node short-id>, request_id≠0xFF)] [0x60/0x61 | seq | arg_len | arg]
```
The dongle relays this **verbatim** (it is the same opaque CTRL payload it already
forwards); the node's relay ingress zeroes the outer `target_node` (it IS the
endpoint) before the router peels the UCH, so the plaintext direct-attach invariant
(`target == 0`) still holds. `AUTH_BEGIN`'s reply carries the 32-byte device
pubkey as a normal plaintext universal response (≤ 47 B, one frame); the dongle
correlates it by `(origin, target_node, request_id)` like any relayed reply, so the
`request_id` MUST NOT be the fire-and-forget sentinel `0xFF`.

**Owner-guard peek.** The cross-transport guard (§6.4) must recognise a relayed
handshake even though `req[0]` is the `0xE2` tag, not the verb. The pure predicate
`remappr_ctrl_frame_is_handshake()` peeks the inner verb when
`req[0]==0xE2 && req[1]==uch_version`; the two sealed universal forms
(`[0xE2][0xE1]…` and `[0xE2][UCH][0xE1]…`) are excluded by construction (a handshake
is never sealed). A relayed BEGIN/FINISH therefore claims/defends the per-`(origin,
target)` owner token exactly as a legacy USB/BLE handshake does.

**End-to-end guarantee.** The X25519 ECDH is between the app's static key and the
node's ephemeral key; the dongle sees only **public** keys and never the derived
session key, so it cannot read or forge the session it relays — identical to the
direct-attach guarantee. After establishment, mutating verbs use the §6.3 sealed
relay form, whose AEAD binds the full 8-byte UCH (incl. `target_node`) **app↔node**,
not app↔dongle.

**Misdirection posture (the one residual exposure).** A *plaintext* BEGIN/FINISH has
no AEAD-bound UCH, so a buggy/stale dongle `short_id→pipe` table (or a malicious
relay, which can already drop/reorder anything it routes) could land a handshake on
a *different* node than the host intended. This is a **routing-honesty** concern,
not a confidentiality/integrity one (the ECDH still prevents content MITM). The
firmware relies on **detect-on-first-sealed-frame**: the first post-`FINISH` sealed
§6.3 frame AEAD-binds `target_node`, so if the session was established with the wrong
node, that node's key differs and the host sees `ERR_AUTH` on its first mutating
verb — zero new wire/transcript bytes, and the proven legacy handshake stays
byte-for-byte identical. A stronger **bind-node-identity-into-the-FINISH-transcript**
variant (wrong-node detection *at* `FINISH`, before any sealed verb) is reserved as
future hardening; it changes the HKDF transcript and so must be conditionalized to
preserve the legacy byte-compat.

---

## 7. Capability & verb discovery

Layered, additive, and **mandatory on every transport** (COMMON 0x01 and 0x04
MUST answer over USB, BLE, and the dongle relay so a host can identify any device
class regardless of link). All discovery verbs are in the always-open plaintext
read set (`cmd_open_plaintext`, `control.c:463-481`).

### 7.1 GET_DEVICE_INFO (COMMON 0x01) — version + negotiation, **unchanged 16 bytes**
```
u16 proto_min | u16 proto_max | u16 schema_version | u8 fw_major | u8 fw_minor |
u8 fw_patch | u16 hw_rev | u8 has_active | u32 config_version
```
This is byte-identical to today (`control.c:120-150`) so the v1 client's fixed
parse is preserved. **Negotiation lives here**: a UCH-capable device sets
`proto_max = 2`. A host's very first call is the existing 16-byte
`GET_DEVICE_INFO` in **plain legacy framing** (no `0xE2`); if `proto_max >= 2` it
may use `0xE2`, otherwise it stays on the flat v1 protocol forever. No handshake,
no extra round-trip. **`GET_DEVICE_INFO` is NOT widened** — the role/personality
fields live in `GET_PERSONALITY_MAP` (0x04) instead, so the v1 parse never breaks.

**`proto_min` is pinned to 1 for every `proto_max >= 2` build (normative).** The
§7.7 bootstrap requires that the *very first* call always succeeds in **plain legacy
framing**, which is the `proto == 1` wire form. If a future build raised `proto_min`
above 1, that first legacy `GET_DEVICE_INFO` would no longer be a supported version
and the bootstrap would break (a host could never discover that it must speak a
newer floor). Therefore `REMAPPR_CONTROL_PROTO_MIN` MUST remain `1`
(`control.h:38`) for as long as `proto_max >= 2`; the legacy flat protocol is the
permanent, always-supported bootstrap floor. A genuinely incompatible future floor
must instead be introduced as a *new* `proto_max` value with `proto_min` still 1,
never by raising `proto_min`.

### 7.2 GET_PERSONALITY_MAP (COMMON 0x04, NEW)
Closes the device-class / hardware / personality-feature gaps in one round-trip:
```
u8  role             (enum remappr_role,        role.h:50-56)
u8  personality      (enum remappr_personality, role.h:65-71)
u8  proto_major      (= 2)
u8  namespace_count
namespace_count × {
    u8  namespace_id
    u16 verb_mask    (bit n set ⇒ opcode (namespace<<0 | n) for n in 0..15 is served;
                      for wider spaces the manifest (0x05) is authoritative)
}
u32 hw_caps_bitmask  (enum remappr_capability, lib/capabilities/include/remappr/capabilities.h:
                      bits 0..16 USB/USB_HID/RADIO_2G4/BLE/BUTTONS/MATRIX/
                      ENCODERS/SLIDERS/TOUCH/POINTER/IMU/RGB/LEDS/DISPLAY/HAPTIC/
                      BATTERY/FLASH_STORAGE, 17 ANALOG_AXES, 18 POWER_OFF
                      (powers off and an input wakes it), 24 HID_GAMEPAD.
                      Every image fills it from remappr_caps_runtime(): the
                      board's devicetree plus the build — keyboard, mouse and
                      dongle alike; docs/plans/input-layout-joystick-plan.md §1)
```
Hardware caps (`hw_caps_bitmask`) and control-verb caps (`GET_CAPABILITIES`) are
now **distinct** (the survey flagged that today's single bitmask conflates them).
For behind-dongle discovery the host issues the same verb with `target_node` set to
each node from `DONGLE.LIST_NODES`, building a per-node capability picture through
the relay.

### 7.3 GET_MANIFEST (COMMON 0x05, NEW) — the authoritative verb manifest
For device+personality combinations whose verb set exceeds the 16-bit `verb_mask`
quick-look, the manifest is the source of truth. TLV body, reusing the RMBC
skip-unknown discipline (`[type u16][len u16][value]`):
```
NS_DESC TLV (one per served namespace):
   u8 namespace | u8 ns_version | u16 verb_count |
   verb_count × { u8 verb | u8 flags(bit0 requires_seal, bit1 mutating,
                                     bit2 has_sub_opcode) | u16 min_arg |
                  [if has_sub_opcode] u8 sub_opcode_count | sub_opcode_count × {
                      u8 sub_opcode | u8 flags(bit0 requires_seal, bit1 mutating) |
                      u16 min_arg } }
LIMITS TLV (see 7.4, duplicated here so the manifest is self-contained)
```
The `has_sub_opcode` flag + nested sub-opcode list make the `arg[0]` sub-opcode
convention (AUDIO §5.6) **manifest-representable**: a host learns each sub-opcode's
seal requirement and min-arg without probing, and the seal model is per-sub-opcode
(see §8.2). A verb with no sub-opcodes omits the nested block.

**Mandatory fragmentation for discovery verbs.** `GET_MANIFEST` and
`GET_PERSONALITY_MAP` (§7.2) are mandated on *every* transport (§7), including the
tight 64-byte relay frame, yet both can exceed one frame. Fragmentation is
therefore **normative (not optional)** for these two verbs on every transport that
serves them: the device **MUST** emit them as a `FRAG_FIRST`+`FRAG_MORE` chain over
`0xE2` (§9.2) keyed on the request's `request_id`, and a host **MUST** be able to
reassemble them. `GET_LIMITS.supports_fragmentation` MUST report `1` on any build
that serves a manifest larger than one `transport_frame_cap` frame; a build whose
manifest and personality map both fit in one frame MAY report `0`. (This is the one
place the otherwise-opt-in fragmentation of §9.2 is mandatory — the rest stays
opt-in.) The legacy chunked-READ form (`READ_MANIFEST_CHUNK(offset,len)`) is
**removed** in favor of the single normative FRAG mechanism, so there is exactly one
multi-frame path to test.

**Runtime-wired cross-check (replaces the build-time invariant).** The manifest
MUST reflect the handlers **actually wired at runtime**, which a build-time
generator cannot see: handlers are installed by optional
`remappr_control_set_*` calls (`control.c:69-114`) and a personality may leave a
handler NULL on a given board. The device therefore builds the manifest by
**querying the live handler table at the moment of the request** (handler pointer
non-NULL ⇒ verb advertised; NULL ⇒ verb omitted and its dispatch `ERR_CMD`s),
guaranteeing the manifest can never advertise a verb whose runtime handler is NULL.
A build-time-only manifest is explicitly forbidden because it would skew against
runtime-NULL handlers (the RUCP manifest-skew risk, now closed at runtime).

### 7.4 GET_LIMITS (COMMON 0x06, NEW) — closes the hardcoded-64 gap
```
u16 max_unsealed_chunk   blob bytes/chunk on the unsealed path = after the 4-byte
                         inner header, then floored to blob_align.
                         (64B transport, legacy: 64 - 4 = 60.)
u16 max_sealed_chunk     blob bytes/chunk on the directly-attached LEGACY 0xE1
                         sealed path = (inner-plaintext budget) - 4 inner header,
                         then floored to blob_align. This is the BLOB-BYTES figure,
                         NOT the inner-plaintext budget.
                         (64B transport: inner budget 43; 43 - 4 = 39;
                         floor to 16 -> 32. So 32, NOT 43.)
u16 transport_frame_cap  (64 on USB; the negotiated ATT payload on BLE)
u16 blob_align           (16 on STM32U5 quadword flash; backend-dependent)
u16 max_config_bytes
u8  max_outstanding_requests   (pipelining depth; bounds request_id space, <= 255)
u8  supports_fragmentation     (0/1)
u32 feature_bitmask            NEW (Phase 2) — optional behavior/timing features the
                              build honors (§7.4.1). Append-only. Pre-Phase-2
                              firmware omits it, so the payload is 12 bytes there and
                              16 bytes now; a host reads the reported `dlen` and
                              treats an absent word as 0 (no optional features).
```

The payload is therefore **16 bytes** on Phase-2 firmware (12 on older builds). A
host MUST size its read to the reported inner `dlen`, not a hardcoded 12/16.

#### 7.4.1 feature_bitmask (u32, LE)
Advertises the optional behavior/timing knobs a host may safely expose in its
config UI. A set bit means the device honors that field in a pushed config blob;
a clear bit (including the whole word being absent on old firmware) means it will
ignore it. Append-only — new bits are added at the next free position, never
renumbered.

| Bit | Name                  | Meaning |
|-----|-----------------------|---------|
| 0   | `HOLD_ON_RELEASE`     | BHF bit4 hold-trigger-on-release on tap-hold behaviors |
| 1   | `CAPS_WORD_IDLE`      | keymap `caps_word_idle_ms` idle auto-exit |
| 2   | `STICKY_RELEASE`      | sticky one-shot release-after default lifetime |
| 3   | `MACRO_DEFAULTS`      | macro default inter-step wait / tap-hold ms |
| 4   | `MATRIX_POLL`         | runtime matrix scan poll period (§20) |
| 5   | `LAYER_TAIL_V3`       | LAYER record `dlen>=24` timing tail decode |
| 6-11| (table bits)          | TBL_SLIDER, TBL_DISPLAY, TBL_POWER, TBL_SENSOR v2, TBL_MOUSE v3, unpair action |
| 12  | `KBD_EXT`             | keyboard usages 0x78..0xA7 reach the host (`REMAPPR_KBD_USAGE_MAX` = 0xA7); clear = a build that stops at 0x77. No build carries 0xA8..0xDD |
| 13  | `BEHAVIOR_FAMILIES`   | bits 14-20 are valid. Clear = firmware from before the behavior-family knobs, which has every family |
| 14  | `TAP_HOLD`            | tap-hold family built: mod-tap, layer-tap, auto-shift, layer-tap-toggle, tune-term, TBL_POSHOLD |
| 15  | `COMBOS`              | combos family built: TBL_COMBO |
| 16  | `MACROS`              | macros family built: macro, record / play macro, TBL_MACRO |
| 17  | `SEQUENCES`           | sequences family built: tap-dance, leader, TBL_LEADER |
| 18  | `UNICODE`             | Unicode family built: the Unicode behavior |
| 19  | `CONDITIONALS`        | conditional-layers family built: TBL_CONDITIONAL |
| 20  | `KEY_OVERRIDES`       | key-overrides family built: TBL_KEY_OVERRIDE |
| 21  | `CLUSTER_MODE`        | TBL_PERSONALITY `cluster_mode` byte (universal-device-model §5.4) |
| 22  | `CLUSTER_POWER`       | TBL_PERSONALITY `cluster_power` byte (§5.8) |
| 23  | `TBL_CLUSTER_V2`      | TBL_CLUSTER v2 with the side map (§5.3) |
| 24  | `MACRO_CALL`          | a TBL_MACRO step may CALL another macro (op 5, arg = macro index), nested up to `CONFIG_REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH` calls (default 4: A calling B is 1). Clear = a push with a call is refused (`ERR_REFERENCE`) |
| 25  | `ANY_PERSONALITY`     | a config may declare any node personality (keyboard, mouse, joystick) if the node can apply it, see below. Clear = it must declare the device's own |
| 26-31| reserved             | must be 0 |

With bit 25 set, the personality a config declares (TBL_PERSONALITY byte 0) is
a label, and VALIDATE and COMMIT hold a config by that label:

| Declared | On a node | On a dongle |
| --- | --- | --- |
| the device's own | taken; a table the image has no reader for does nothing | taken |
| another node's | taken when it fits (below), else refused | refused |
| none, or 0 | a keyboard takes it as its own; a mouse or joystick refuses it | refused |
| dongle | refused | its own |
| recovery, or a value the firmware does not know | refused | refused |

A config that declares another node's personality fits when its keymap, if it has
one, has as many positions as the node or a side map (TBL_CLUSTER v2) that covers
the node and the keymap (`ERR_BOUNDS`); when the image applies every table in it
(`ERR_CAPABILITY`, also for a table id the firmware does not know and for a
sensor resolution, an accel curve or a per-key colour map without the hardware);
and when it passes every check of the image's own configs, such as a keyboard's
need for a keymap. TBL_NAMES is always allowed. A stored config, and one a member
takes from its coordinator, skip the table rule: they load, and what they use that
is missing does nothing. All these refusals reach the host as `ERR_INVALID`.

With bit 13 set, a clear family bit means the keyboard was built without that
family (lib/behavior/Kconfig): its store gate refuses a config that uses one of
the family's behaviors (`ERR_CAPABILITY`) or carries the family's table with
entries (`ERR_REFERENCE`), so a host greys the family out instead of pushing it.

A pushed config's macro calls must name a macro of TBL_MACRO, form no cycle and
nest at most the image's depth; any of these failing is `ERR_REFERENCE`. A stored
config still loads, and the player skips a call it cannot make.

A dongle answering `GET_LIMITS` for its own identity reports `feature_bitmask = 0`
(it relays rather than running the behavior engine); a keyboard node reports the
bits its firmware supports.
**`max_unsealed_chunk` and `max_sealed_chunk` are both defined as the number of
*blob bytes* a single `WRITE_CONFIG_CHUNK` may carry — i.e. after subtracting the
4-byte inner request header AND after flooring to `blob_align`** so each chunk
lands on a flash-quadword boundary. They are explicitly **not** the inner-plaintext
budget (43 on the legacy sealed path): a host that sized to 43 would overrun the
sealed frame by 4 bytes (the inner header) and misalign flash. The reference value
on a 64-byte transport is therefore **32** sealed / **60** unsealed blob
bytes/chunk. The host **MUST** read `GET_LIMITS` and size `WRITE_CONFIG_CHUNK` to
these reported blob-byte maxima rather than assuming any constant. On BLE,
`transport_frame_cap` reflects the negotiated MTU minus the 3-byte ATT header, so
BLE can use larger frames than USB (and correspondingly larger advertised chunk
sizes).

### 7.5 SUBSCRIBE_EVENTS / UNSUBSCRIBE (COMMON 0x07/0x08, NEW)
Host subscribes to event classes (input telemetry, link state, diagnostics
deltas); the device emits EVENT frames as `0xE2` with `flags.EVENT` set and
`request_id` = the subscription id, replacing the ad-hoc `0xE0` tag with a
correlatable, namespaced event.

**No double-delivery.** The legacy `0xE0` event frame remains valid **only for
hosts that never sent a `0xE2` SUBSCRIBE_EVENTS**. A successful `0xE2`
SUBSCRIBE_EVENTS **MUST** put the device into `0xE2`-EVENT mode for that owner:
from then until the matching `UNSUBSCRIBE` (or session teardown), the device emits
each event **exactly once**, as a `0xE2` `flags.EVENT` frame, and **MUST suppress
the legacy `0xE0` form** for the subscribed classes — the two forms never co-exist
for one owner, so a host never sees duplicates. A device that has received no
`0xE2` SUBSCRIBE continues to emit the legacy `0xE0` frames as today (migration
path for v1 hosts). Telemetry is gated to the control owner on every transport (the
survey notes this is BLE-only today).

### 7.6 GET_CONFIG_METADATA (COMMON 0x17, NEW) — RMBC header introspection
Returns the **20-byte RMBC header only** (magic `0x43424D52`, version, sizes), never
the blob body, so a host can read overwrite-protection state and config_version
without `READ_CONFIG_CHUNK`. The request selects which slot it describes:
```
REQUEST arg: u8 which   (0 = ACTIVE slot, 1 = STAGED slot)
RESPONSE data: 20-byte RMBC header of the selected slot
```
- `which = 0` (ACTIVE): if `has_active == 0` (no committed config yet,
  `control.c:123`), the device returns **`ERR_STATE`** (not an all-zero header) —
  there is no active slot to describe. Otherwise it returns the active slot's RMBC
  header.
- `which = 1` (STAGED): returns the header of the in-progress staged blob. If no
  stage is open (no `WRITE_CONFIG_BEGIN` since the last commit/rollback), returns
  **`ERR_STATE`**.
- any other `which`: `ERR_ARG`.

This resolves the active-vs-staged ambiguity (the survey flagged that "20-byte RMBC
header only" never said *which* header) and pins the `has_active == 0` behavior to a
defined error rather than an ambiguous zero frame.

### 7.6.1 Guarded writes and protected data (COMMON 0x49-0x4D, behavior-editing plan v3 §5)

Flat COMMON verbs like the `0x10`-`0x15` pipeline (legacy framing or `0xE2`), built
with `CONFIG_REMAPPR_CONTROL_PRESERVE` (default y). Older firmware answers `ERR_CMD`:
the host keeps the legacy write and its refusal to save a redacted secret.
Statuses: `ERR_CONFLICT = 9` (active config is not the base), `ERR_PROTECTED = 10`
(the config would store a blanked secret).

```
0x49 GET_CONFIG_REVISION (open)  data: u8 v=1 | u8 flags | u32 config_version |
                                       u32 view_crc | u32 blob_len          (14 B)
     flags bit0 active, bit1 guarded writes, bit2 active holds a secret
0x4A BEGIN_GUARDED (sealed)      arg: u32 base_version | u32 base_view_crc (0,0 = none)
0x4B PRESERVE_ADD (sealed)       arg: u8 kind (1 private macro, 2 cluster key) | u8 0 |
                                      u16 source | u32 dst_off | u16 len
0x4C PRESERVE_MAP (sealed)       arg: u16 start | k x u16 new index (0xFFFF deleted)
0x4D GET_PRIVATE_CALLS (sealed)  arg: u16 macro index; data: u8 n | n x u16
```
- **Secrets** are the step bytes of every PRIVATE macro in a TBL_MACRO v2 and every
  TBL_CLUSTER_SEC payload. READ_CONFIG_CHUNK zeroes them; since CRC32 is linear in
  the secret bits, it also replaces the header CRC with `view_crc`, the CRC of the
  body as returned. A read-back blob is therefore self-consistent and names its
  revision as (config_version, crc32 of its body).
- **Guarded write:** BEGIN_GUARDED (refused `ERR_CONFLICT` unless the base is the
  active revision; otherwise BEGIN plus a session) → PRESERVE_ADD per carried secret
  and PRESERVE_MAP, all before the first chunk, entries ascending by `dst_off` →
  chunks → VALIDATE → COMMIT. `source` is the private macro's index in the active
  config's first TBL_MACRO (0 for the key); `len` must equal its byte length. The
  host writes zeros at each `[dst_off, dst_off+len)` and a header CRC over those
  zeros. The device copies each secret from the active blob into place while the
  chunks stream into the inactive slot (CALL targets renumbered through the map; a
  deleted target becomes `WAIT 0`, keeping the length), and fixes the header CRC
  before writing it (chunks shorter than the header are held until it is whole).
  Nothing is written twice and no second blob buffer exists.
- **COMMIT** of a guarded write checks the base is still active (`ERR_CONFLICT`)
  and that each carried secret sits exactly on a PRIVATE macro body / cluster key of
  the new blob (`ERR_INVALID`), then erases a refused stage.
- **Every write**, guarded or not, is refused `ERR_PROTECTED` when the staged blob
  holds an all-zero private macro body or cluster key: a redacted read-back replayed
  by a writer that cannot preserve it.
- **GET_PRIVATE_CALLS** returns only the distinct macro indices a private macro
  calls (no op, usage, delay or position), for a delete preview.

### 7.7 Discovery state machine (host side)
```
1. GET_DEVICE_INFO (legacy framing)         → proto_max, config_version
2. if proto_max < 2: use legacy flat protocol; stop.
3. GET_PERSONALITY_MAP (0xE2/UCH)           → role, personality, hw caps, ns/verb masks
4. GET_LIMITS                               → chunk sizes, pipelining depth
5. (optional) GET_MANIFEST                  → full verb table (cache key = (fw version, personality); §12 Q5 frozen — NOT config_version)
6. if role==DONGLE: DONGLE.LIST_NODES, then repeat 3-5 per node via target_node.
```

---

## 8. How the §19 sealed-envelope auth composes unchanged

The AEAD envelope is preserved **byte-for-byte** and remains the **outermost
security boundary**; the UCH composes by living *inside* the AEAD plaintext for
mutating verbs, so address + namespace are authenticated.

### 8.1 Unchanged crypto facts (normative, frozen in v1)
- Handshake: X25519 ephemeral-static ECDH; salt = `device_pub || host_pub`
  (2×32 B); `HKDF-SHA256(info = "remappr-ctrl-auth session v1", L = 16)` → 16-byte
  AES-128-CCM key. The info string is **frozen** in v1 (`control_auth.c:16`).
- Envelope: `[counter u32 LE] [ciphertext] [tag 16B]`,
  `REMAPPR_CTRL_AUTH_ENVELOPE_OVERHEAD = 20` (`control_auth.h:49-55`).
- CCM nonce = `[direction u8][counter LE32][zeros×8]` (13 B); `direction = 0`
  host→device, `1` device→host. AAD = counter (4 B LE). Tag length 16.
- Counter discipline: per-direction, starts at 0, strictly increasing; the **first**
  host→device frame is **pinned to counter 0** (counter-exhaustion DoS guard);
  device refuses to seal at `tx_counter == UINT32_MAX` (rekey required).
- Transport tags: `0xE1` sealed, `0xE0` event, `0xE2` universal (this spec).

### 8.2 Composition with the UCH
- **Reads / handshake** (COMMON reads, `GET_PERSONALITY_MAP/MANIFEST/LIMITS`,
  `AUTH_BEGIN/FINISH`): sent as plaintext UCH — `[0xE2][UCH][inner]`. These were
  already open in v1; nothing tightens.
- **Mutating verbs**: sealed UCH. Direct attach:
  `[0xE2][0xE1][ctr] AEAD(UCH || inner_req) [tag]`. Relay:
  `[0xE2][UCH_outer][0xE1][ctr] AEAD(UCH_inner || inner_req) [tag]` (§6.3).
  The receiver peels `0xE2`, sees `0xE1` (possibly after the outer UCH), runs
  `remappr_control_dispatch_sealed()` (`control.c:620`) **unchanged** to open the
  AEAD, then the glue splits off `UCH_inner`, validates namespace/target (and the
  outer/inner UCH match on the relay path), and routes the inner request through
  the same ungated dispatch the sealed path already uses. Because the UCH is in the
  ciphertext, a relay cannot redirect `target_node` or change `namespace` without
  breaking the 16-byte CCM tag.
- **The mutating-verb gate is unchanged** (`control.c:601`): a *plaintext* `0xE2`
  carrying a mutating inner verb is still refused `ERR_AUTH`; only the sealed
  `0xE2` path reaches config writes. The seal requirement per verb is the
  manifest's `requires_seal` flag (§7.3), which is the data-driven form of today's
  `cmd_open_plaintext` set. **For `arg[0]`-sub-opcode verbs (AUDIO §5.6) the gate
  evaluates the *sub-opcode's* `requires_seal` flag, decoded from `arg[0]` before
  the gate runs**: a verb may mix plaintext read sub-opcodes and seal-required write
  sub-opcodes. A sub-opcode-dispatched verb therefore MUST declare itself
  `requires_seal` at the verb level if *any* of its sub-opcodes mutate, OR the
  dispatch path MUST re-check the per-sub-opcode flag after decoding `arg[0]`; the
  reference firmware does the latter (fail-closed: an unknown sub-opcode is treated
  as seal-required and `ERR_CMD`).
- **Owner guard** (`remappr_ctrl_owner_guard_blocks`, `control_auth.c:159-166`) is
  unchanged; `request_id` does **not** replace it. The single global session
  remains per device; per-node sessions through the dongle are genuinely
  end-to-end (§6.4).
- **Bond policy** (TOFU/ENFORCE/DENY), presence-gated rebind, and the NVS bond
  store are unchanged glue — the UCH never sees them.

### 8.3 Cipher agility (v2 seam, reserved)
UCH versioning is **orthogonal** to crypto versioning. A future AEAD change
(AES-256-CCM, ChaCha20-Poly1305) goes through reserved COMMON `0x62/0x63`
(`BEGIN_V2/FINISH_V2`), whose `BEGIN_V2` response carries a CIPHERSUITE list. The
negotiated suite id **MUST** be bound into the HKDF info string (so a downgrade
attack changes the derived key and fails the MIC). v1 suite == today's exact
derivation, so existing bonds keep working.

---

## 9. Transport mapping table

One `[0xE2][UCH][inner]` byte string maps identically onto all three transports;
each transport differs only in carriage and fragmentation. Per the invariant, a
transport adapter is **only** framing + fragmentation; the dispatch core, UCH
parsing, auth, and the manifest are written once and pass the same native_sim test
suite with a loopback transport.

| transport | frame unit | size | byte-0 demux | chunking | reverse path |
|-----------|-----------|------|--------------|----------|--------------|
| **USB vendor-HID** (`control_usb.c`) | one 64-byte Output/Input report on vendor page 0xFF00 | fixed 64 | add `0xE2` to the existing switch (`control_usb.c:36-50`) | one frame/report; larger → protocol chunking via WRITE_CONFIG_CHUNK | same IN endpoint, response report |
| **BLE GATT** (`ble_control.c`) | one ATT write (H→D) / notify (D→H) on the control characteristic | negotiated MTU (≥67 for 64-B frames) | shared demux with USB | one frame/PDU; reported via `GET_LIMITS.transport_frame_cap` so host can use full MTU | notify |
| **2.4 GHz dongle relay** (`radio_proto.h:119`) | `0xE2` frame verbatim = `REMAPPR_RADIO_REPORT_CTRL` (0x05) payload (`0xE2` at payload byte 0, no extra header, §6.2); multi-hop → node-bus CONTROL payload, fresh 14-B header, `dst = target_node` | radio CTRL payload cap `REMAPPR_RADIO_CTRL_MAX = 64` (+ 16-B MIC outside the cap); node-bus CONTROL payload cap `REMAPPR_CTRL_MAX_PAYLOAD = 128` | dongle reads UCH (or outer UCH) for routing only; inner is opaque | CTRL uplink, matched by `(origin_transport, target_node, request_id)` |

### 9.1 Chunking math (per 64-byte frame; host reads exact numbers from GET_LIMITS)

The **inner-request budget** is the plaintext space for `cmd|seq|arg_len|arg`. The
**blob bytes/chunk** column is what `WRITE_CONFIG_CHUNK` can carry and is what
`GET_LIMITS` reports: it subtracts the 4-byte inner header AND then **floors to the
16-byte flash quadword** (`blob_align`), so every chunk lands on a flash boundary
(§7.4). The two numbers are different and a host MUST size to the *blob bytes/chunk*
figure, never the inner-request budget.

| mode | overhead | inner-request budget | blob bytes/chunk (−4 hdr, floor 16) |
|------|----------|----------------------|------------------|
| legacy unsealed (no `0xE2`) | 4 (inner hdr) | 60 | 56 (60−4, floor 16) |
| legacy sealed (`0xE1`, COMMON config writes) | 1+4+16 = 21 | 43 | **32** (43−4 = 39, floor 16) |
| **universal unsealed** (`0xE2` + UCH) | 1+8 = 9 | 55 | 48 (55−4 = 51, floor 16) |
| **universal sealed, direct** (`0xE2`+`0xE1`, UCH sealed) | 1+1+4+16 = 22 | 34 | 16 (34−4 = 30, floor 16) |
| **universal sealed, relay** (`0xE2`+UCH_outer+`0xE1`, UCH sealed) | 22 + 8 outer = 30 | 26 | 16 (26−4 = 22, floor 16) |

(Note: the prior revision's "39"/"51"/"30"/"22" blob figures were the pre-alignment
remainders; the normative, GET_LIMITS-reported figures floor to `blob_align`, hence
the right-hand column. The legacy-sealed blob figure is **32**, matching §7.4.)

**Throughput rule (decisive):** large config writes to the **directly-attached
device** SHOULD use the **legacy sealed `0xE1` path** (32 blob bytes/chunk), which
is unchanged from today, rather than the universal `0xE2` sealed path (16 bytes).
The UCH is only *needed* when `namespace != COMMON` or `target_node != 0`.
Config-to-a-specific-node-behind-the-dongle necessarily uses the universal relay
path (16 bytes/chunk after alignment) — slower, but correct, and the host auto-sizes
from `GET_LIMITS` so the constant is never hardcoded.

### 9.2 Demux/fragmentation
- Demux is always byte-0: `0x01-0x7F` legacy response, `0xE0` event, `0xE1` legacy
  sealed, `0xE2` universal. No ambiguity across the four classes.
- Fragmentation uses `UCH.flags.FRAG_FIRST` + `FRAG_MORE` with a shared
  `request_id`; the receiver reassembles per `request_id`. Each fragment also
  carries a **per-fragment sequence** in the UCH reserved bytes (§4.2): off 6
  `frag_index` (0-based), off 7 `frag_count` (total in the chain). A receiver
  checks the indices arrive contiguously; a hole means a fragment was lost in
  transit (e.g. a host hidraw drop), so the receiver discards the partial and
  re-requests rather than returning a silently truncated response. `frag_count`
  0 marks a legacy emitter with no sequence, for which the receiver falls back to
  the `FRAG_MORE` boundary alone. v1 has **no**
  fragmentation; a transport that cannot carry a needed *non-fragmentable* frame
  returns `ERR_ARG` (as `control.c:665` does today) rather than truncating.
  Fragmentation is a bounded feature advertised by
  `GET_LIMITS.supports_fragmentation`, with strict per-`request_id` reassembly caps
  and a timeout to bound the DoS surface.
- **It is opt-in for everything EXCEPT the two discovery verbs.** `GET_MANIFEST`
  and `GET_PERSONALITY_MAP` (§7.3) are **mandatory-fragmentable** on every transport
  that serves them, since they are required on every transport (including the
  64-byte relay frame) yet may exceed one frame. Any build whose manifest or
  personality map can exceed `transport_frame_cap` MUST set
  `supports_fragmentation = 1` and MUST emit those two verbs as FRAG chains. All
  other multi-frame verbs remain opt-in.
- **Normative reassembly bound (was Open Q2):** a receiver MUST accept at most
  **one in-flight FRAG chain per `(transport, target_node)`** at a time, with a
  reassembly buffer capped at `max_config_bytes` (the largest legitimate multi-frame
  payload) and a **2000 ms** inter-fragment timeout; a second `FRAG_FIRST` for the
  same key before completion, an over-cap chain, or a timeout discards the partial
  and returns `ERR_STATE`. This bounds the DoS surface deterministically. (See Open
  Question 2 for the residual tuning knob.)

---

## 10. Error model

Status codes are **unchanged** from `control.h:119-130` and apply identically to
legacy and universal frames (returned in the inner response `status` byte):

| code | name          | meaning / when                                         |
|------|---------------|--------------------------------------------------------|
| 0    | OK            | success                                                |
| 1    | ERR_CMD       | unknown/disabled verb, **unknown namespace**, unwired handler |
| 2    | ERR_ARG       | malformed args, insufficient response capacity, frame too large for transport |
| 3    | ERR_STATE     | wrong staging state (e.g. COMMIT before VALIDATE)      |
| 4    | ERR_STORAGE   | backend I/O failure (mapped from config_store)         |
| 5    | ERR_INVALID   | config failed validation / unknown effect              |
| 6    | ERR_VERSION   | stale config_version (monotonic guard)                 |
| 7    | ERR_ACTIVATE  | decode/activation callback failed                      |
| 8    | ERR_AUTH      | mutating verb without a valid sealed envelope; replay rejected; outer/inner UCH mismatch (§6.3) |

New relay-only condition (synthesized, mapped onto existing codes — **no new
status value**): a dropped/timed-out behind-dongle node yields an `ERR_STATE`
response synthesized by the dongle with the original `(target_node, request_id)`,
distinguished from a real device `ERR_STATE` by the synthetic frame's `target_node`
in the UCH and an optional diagnostics sub-code. (We deliberately do **not** add
`ERR_TIMEOUT` as a new wire code, to keep the status enum stable; the host
correlates by `(target_node, request_id)` + 1000 ms expiry.)

**Correlation discipline:** every response echoes the request's `request_id` (UCH)
and `seq` (inner), each verbatim and **independently**. The router **MUST NOT**
rewrite either field and **MUST NOT** assume `seq == request_id`; they are separate
host-owned values (§4.3). The router's pending table is keyed on
`(transport, target_node, request_id)` only — `seq` is never consulted for routing,
which is what prevents a legacy `seq == 0xFF` from aliasing a live correlation. A
host matches a reply by the same `(target_node, request_id)` tuple. `request_id ==
0xFF` is fire-and-forget: it is never entered into the pending table and the device
suppresses its RESP (§4.2).

**Error recovery guidance (host):**
- `ERR_STATE` on COMMIT → issue `ROLLBACK_CONFIG`, then `WRITE_CONFIG_BEGIN` again.
- `ERR_INVALID` → the staged blob failed §21 validation; rebuild and re-stage.
- `ERR_VERSION` → fetch `config_version` via `GET_DEVICE_INFO`/`GET_CONFIG_METADATA`
  and bump before re-pushing (overwrite-detection).
- `ERR_AUTH` → re-run `AUTH_BEGIN/FINISH`; if persistent, the bond is enforced and
  the host key is not the bonded identity.
- Interrupted multi-chunk write → `QUERY_STAGE_OFFSET` (COMMON 0x16) to resume from
  `stage_off` instead of restarting from 0.
- COMMIT must be **idempotent** under retry: the monotonic `config_version` guard
  (`config_store.c:162-167`) already makes a re-sent COMMIT a no-op if the version
  did not advance, so duplicate sealed COMMITs on a lossy radio leg are safe.

---

## 11. Backward compatibility & phased migration

Fully additive. v1 and v2 interoperate forever, gated entirely on `proto_max`.

### 11.1 Preserved byte-for-byte (zero churn)
- The 4-byte request / 6-byte response headers (`control.h:41-42`).
- All current opcodes (`0x01-0x61`) and the dispatch switch (`control.c:507-577`).
- The sealed AEAD envelope, counter discipline, nonce, HKDF (`control_auth.*`).
- The `0xE0/0xE1` tags and the existing byte-0 demux (`main.c:719`).
- The RMBC blob format and dual-slot store (`config_blob.h`, `config_store.c`) —
  universal CONFIG verbs stage the **exact same blob bytes**.
- The node-bus short-id addressing and radio CTRL framing.
- `GET_DEVICE_INFO`'s 16-byte layout; only the **value** of `proto_max` changes
  from 1 to 2 on universal-capable builds. `proto_min` stays **pinned at 1** (§7.1)
  so the always-legacy first call is the permanent bootstrap floor.
- The reference host tools (`control_cli.py`, `control_auth_cli.py`) keep working
  because they never emit `0xE2`.

### 11.2 What breaks
Nothing on the existing path. The only rule a v2 host must follow is "do not send
`0xE2` until you have seen `proto_max >= 2`" — which it learns on its first
existing call. A v1 device that receives `0xE2` default-denies (`ERR_CMD`), which
is safe.

### 11.3 Phased rollout

**Phase 1 — firmware universal core (additive, ship first).**
- Add the `0xE2` demux case to the USB/BLE transport glue
  (`control_usb.c:36-50`, `ble_control.c`).
- Add a thin `universal_router` that peels the UCH, validates
  `namespace`/`target_node == 0`, and calls the **existing**
  `dispatch_gated`/`dispatch_sealed` with the inner frame (mapping COMMON cmd →
  the unchanged switch).
- Add COMMON `0x04 GET_PERSONALITY_MAP`, `0x05 GET_MANIFEST`, `0x06 GET_LIMITS`,
  `0x16 QUERY_STAGE_OFFSET`, `0x17 GET_CONFIG_METADATA` — **only in the `0xE2`
  router path; do NOT add them to the flat switch** (`control.c:507-577`), so they
  `ERR_CMD` on the legacy path (§5.2).
- The router correlates and the manifest is built from the **runtime** handler
  table (handler pointer non-NULL ⇒ verb advertised, §7.3); no build-time manifest.
- Bump `REMAPPR_CONTROL_PROTO_MAX` 1 → 2 (`control.h:39`); **leave
  `REMAPPR_CONTROL_PROTO_MIN` at 1** (`control.h:38`) — pinned for all
  `proto_max >= 2` builds so the §7.1/§7.7 legacy bootstrap never breaks.
- Keyboard behavior is byte-identical; `tests/control` stays green because v1
  frames never hit the new path. Old hosts unaffected. **Directly-attached
  per-namespace verbs work after Phase 1 alone.**

**Phase 2 — dongle relay bridge (closes `dongle.c:232`).**

> **STATUS — Phase 2 PARTIALLY LANDED + verified on `native_sim` (2026-06-21).**
> Landed and tested: (1) the node-side §6.3 relay-sealed dispatch — the full
> 8-byte outer/inner UCH equality gate in `uni_dispatch_sealed`
> (`control.c`), with the per-byte mismatch test and a relay config-push test
> (`tests/control_auth_dispatch`, all green); (2) the entire dongle-side relay
> *logic* in `lib/dongle_hub/hub.c` + `lib/dongle_hub/include/remappr/dongle_hub.h` —
> `remappr_hub_tx_control` (real seal→open round-trip proven: the `0xE2` frame
> rides the CTRL payload verbatim and the paired node decrypts it), the
> pipe↔short-id table (`remappr_hub_set_short_id`/`_short_id_to_pipe`), the
> `(origin,target_node,request_id)` pending/timeout map
> (`remappr_hub_pending_add`/`_match_reply`/`_pending_expire`, with the
> reused-request_id-across-nodes collision test), the DONGLE-namespace encoder
> (`remappr_dongle_ns_list_nodes`/`_get_node_info`), and the pure
> `remappr_dongle_route_decide` (`tests/dongle_hub`, 14/14). Regression 257/257;
> builds clean: keyboard_node native_sim + **nrf54 signed**, dongle native_sim +
> **nrf52840dongle real board**.
>
> **Still PENDING (integration + HW):** (a) node radio-CTRL RX path
> (`link.c`/`radio_link.c` CTRL branch → `dispatch_universal` → uplink reply, the
> `CTRL_OWNER_RADIO` token, and plaintext-read `target_node→0` normalization for
> the relayed-read case); (b) the dongle app glue that physically closes
> `dongle.c:230-234` — needs a **host control transport on the dongle**
> (vendor-HID, board DT) plus `host_control_in` wiring `route_decide → tx_control
> → pending_add` and `ACT_CTRL_RX → match_reply → control_usb_send`, and
> `pending_expire → synthetic ERR_STATE`; (c) bond short_id **NVS persistence**
> (`bonds.c` 17→19 B; short_id is currently runtime-only via `set_short_id`);
> (d) the §9.2 FRAG reassembler; (e) the HW round-trip / multi-hop / concurrent-
> session / lossy-FRAG bench (HIL). The per-`(origin,target_node)` owner-token
> minting (§6.4) lives with the dongle app glue (b).
>
> **UPDATE 2026-10-12 — Phase 2 is complete.** (a) the node radio-CTRL path and
> the §9.2 FRAG chain landed in `2d3a89d` (Stage B, proven on hardware); (b) the
> dongle's vendor-HID host transport and relay glue in `49cb119`, now in
> `app/dongle/src/dongle_relay.c` (`f7ced0f`); (c) the dongle bond record
> carries `short_id` (and `device_id`, `node_role`) in NVS (`app/dongle/src/bonds.c`);
> the handshake also travels the relay (`9a63bd8`); (e) relayed reads, FRAG chains
> and the split-tier relay are proven on the bench
> ([../hil/2026-10-audit-verification.md](../hil/2026-10-audit-verification.md)).

- Implement `remappr_hub_tx_control(hub, pipe, frame, len)` downlink injection
  (rejecting `len > 64`, the `REMAPPR_RADIO_CTRL_MAX` cap; `0xE2` is byte 0 of the
  CTRL payload, no extra header — §6.2), the pipe↔short-id table (built at
  pairing), and the **`(origin_transport, target_node, request_id)`** pending/
  timeout map (target_node is in the key so concurrent per-node requests cannot
  collide on a reused request_id).
- Mint a **distinct owner token per `(origin_transport, target_node)`** and present
  it on every forwarded frame, so concurrent through-dongle handshakes to different
  nodes are not blocked by the owner guard (`control_auth.c:159-166`, §6.4).
- Wire `DONGLE.LIST_NODES` and the §6 relay path (cleartext outer UCH for sealed
  frames; multi-hop carries the `0xE2` frame verbatim as the node-bus CONTROL
  payload, §6.2).
- **Mandatory tests:** (a) the §6.3 full-8-byte outer/inner UCH equality check,
  with a per-byte mismatch-rejection case (flip each of `uch_version`, `namespace`,
  `flags`, `request_id`, `target_node` lo/hi, `reserved` lo/hi → expect `ERR_AUTH`);
  (b) the mandatory FRAG reassembly of `GET_MANIFEST`/`GET_PERSONALITY_MAP` over the
  64-byte relay frame (§9.2); (c) two concurrent through-dongle sessions to
  different nodes succeeding under the distinct owner tokens.
- Nodes need only the Phase-1 changes — they already dispatch `0xE2` locally.
- HW-gated: bench round-trip latency/jitter on the 2.4 GHz leg vs USB/BLE
  baselines before declaring done.

**Phase 3 — new personality namespaces (as personalities ship).**
- Land MOUSE (0x02), then JOYSTICK (0x03)/AUDIO (0x04) handlers, each wired exactly
  like today's optional handlers (`remappr_control_set_*`). No envelope change —
  only new opcodes in new namespaces. JOYSTICK/AUDIO stay **PROVISIONAL** (behind a
  future `proto_minor`) until first HW bring-up so their wire shapes can change.

**Host / TS-compiler track (parallel).**
- Extend the host tools additively: keep the legacy CLIs for pre-v2 firmware; add a
  `0xE2`/UCH-aware client that runs the §7.7 discovery state machine, reads
  `GET_LIMITS` to auto-size chunks (to the *blob bytes/chunk* figure, §7.4/§9.1),
  and addresses nodes by `target_node`. Freeze it as the new normative reference;
  deviations are tool bugs, not protocol changes.
- A new transport adapter MUST pass the existing `tests/control` + `tests/control_auth`
  suites on native_sim with a loopback transport.

### 11.4 Deprecation
No forced migration. The flat v1 verbs remain valid indefinitely on the
no-`0xE2` path. v2 hosts SHOULD address everything via namespaces; the legacy
flat path is **not** also mapped under COMMON (avoiding permanent ambiguity).

---

## 12. Frozen decisions & remaining open tuning

The defects and ambiguities the adversarial review raised are now **resolved
normatively in the body** and are no longer open: `request_id`/`seq` independence
and the `0xFF` non-aliasing (§4.2/§4.3/§10), the `0xE2`-only status of all new verbs
(§3/§5.2), the exact relay payload bytes for radio CTRL (cap 64, `0xE2` byte 0) and
node-bus CONTROL (cap 128) including multi-hop contents (§6.2/§9), the GET_LIMITS
sealed/unsealed chunk redefinition to blob-bytes after the 4-byte inner header and
16-byte flash alignment = 32 (§7.4/§9.1), mandatory fragmentation for the discovery
verbs with a normative reassembly bound (§7.3/§9.2), the per-`(origin_transport,
target_node)` owner token for concurrent through-dongle sessions (§6.4), the
full-8-byte outer/inner UCH equality scope with a mandatory per-byte test
(§6.3/§11.3), `proto_min` pinned to 1 for `proto_max >= 2` builds (§7.1/§11.1), the
runtime (not build-time) manifest cross-check of wired handlers (§7.3), the
`0xE2` SUBSCRIBE suppressing the legacy `0xE0` form (§7.5), GET_CONFIG_METADATA's
active/staged selection with `has_active == 0 → ERR_STATE` (§7.6), and the
manifest-representable AUDIO sub-opcode seal model (§5.6/§7.3/§8.2).

The three questions that bear on **Phase 1** are now **frozen as normative decisions**
(Q1, Q5, Q6 below). The three that bear only on **Phase 2/3** (Q2 fragmentation
timeout, Q3 audio sub-opcode numbers, Q4 relay retry policy) remain **HW-gated tuning
knobs** and are explicitly *not* benched yet — they are deferred to the milestone that
first exercises them. Each carries its recommended default to use until benched.

1. **`request_id` window depth — FROZEN for Phase 1 (NORMATIVE).** The id is 8-bit,
   so the absolute ceiling is 255 in-flight ids (0x00-0xFE) bounded by
   `GET_LIMITS.max_outstanding_requests`. **Decision (frozen): `request_id` depth =
   `max_outstanding_requests = 16` for Phase 1.** This is the value a Phase-1 build
   MUST advertise in the `GET_LIMITS.max_outstanding_requests` byte (§7.4); it is
   not a "recommended default" but the shipped constant. Enforcement: the value is
   emitted by the `GET_LIMITS` (COMMON 0x06) handler (§13 Appendix A, `h_limits`) and
   asserted by `tests/control:test_get_limits_common_0x06`. 16 is ample for a host
   driving several nodes behind one dongle; raising it is a Phase-2+ re-tune of one
   advertised byte, not a wire change. If >255 is ever needed, the reserved u16 at
   UCH off 6 plus a `uch_version` bump to 3 is the documented extension. The wire
   format itself is frozen; only the advertised depth is tunable, and for Phase 1 it
   is fixed at 16.
2. **Fragmentation reassembly timeout — Phase 2/3 HW-gated tuning (NOT benched).**
   §9.2 fixes the normative *structure* (one in-flight chain per
   `(transport, target_node)`, buffer cap `max_config_bytes`, 2000 ms inter-fragment
   timeout, `ERR_STATE` on violation), and Phase 1 does **not** implement
   fragmentation at all (Phase 1 rejects fragments — §13 Appendix A). The **2000 ms
   timeout value is a Phase-2 tuning knob and has NOT been benched.** *Recommended
   default until benched:* keep 2000 ms; revisit only after a fuzz/latency bench on
   the lossy 2.4 GHz leg. A fuzz test of the reassembler is required before any
   fragmented verb ships (Phase 2). This stays open because the leg it tunes does not
   exist until Phase 2.
3. **Audio sub-opcode *number assignments* — Phase 3 HW-gated tuning (NOT benched).**
   The *seal model* and manifest representation are frozen (§5.6/§7.3/§8.2: `arg[0]`
   sub-opcode, per-sub-opcode `requires_seal`, fail-closed on unknown). The exact
   sub-opcode *number assignments* per audio control group remain provisional and are
   **not** exercised by any current build. *Recommended default until benched:*
   freeze the sub-opcode numbers at first audio HW bring-up, keeping AUDIO behind the
   `proto_minor` provisional gate (§5.6) until then. Phase 3, no audio HW on the
   bench today.
4. **Relay timeout / retry policy — Phase 2 HW-gated tuning (NOT benched).** The
   relay leg is the `dongle.c:232` drop that Phase 2 closes; nothing on the bench
   exercises it yet. *Recommended default until benched:* 1000 ms host-side expiry,
   2 retries, dedup keyed on the §19 strictly-increasing session counter so a
   retried sealed COMMIT cannot double-apply (already mitigated by the monotonic
   `config_version` guard, §10). Bench the value/retry-count on the lossy 2.4 GHz leg
   before freezing (Phase 2).
5. **Manifest caching key — FROZEN (NORMATIVE).** **Decision (frozen): the manifest
   caching key is `(fw version, personality)`.** A host MUST treat a cached manifest
   as valid for exactly one `(fw version, personality)` pair and re-fetch on any
   change to either. Rationale (load-bearing): the manifest is built from the runtime
   handler table (§7.3), which is wired once at boot and does **not** change with
   `config_version`, so `config_version` is deliberately **excluded** from the key.
   Enforcement: this is a host-side (TS-compiler / reference-client) contract, not a
   firmware code path; it is normative for the §11 "Host / TS-compiler track" and is
   the freeze the §7.7 step-5 cache note refers to. `config_version` is re-added to
   the key **only** if a future build lets a committed config enable/disable a handler
   at runtime (it cannot today).
6. **Discovery confidentiality — FROZEN (NORMATIVE).** **Decision (frozen):
   `GET_MANIFEST` / `GET_PERSONALITY_MAP` / `GET_LIMITS` are plaintext / open;
   capabilities are NOT secrets.** They stay in the always-open plaintext read set
   (`cmd_open_plaintext`, `control.c:463-481`) and are served pre-auth on every
   transport (§7). Rationale: the capability surface is not sensitive, and every
   *mutating* verb remains auth-gated behind the sealed envelope (§8), so leaking the
   verb map to a USB/BLE peer grants no capability. Enforcement: the Phase-1 router
   (§13 Appendix A) serves these verbs on the plaintext path and does **not** add
   them to any seal gate. A deployment whose threat model requires capability hiding
   may gate them behind the session in a downstream build, but the default and the
   Phase-1 shipped behavior is open.

---

## 13. Appendix A — Phase 1 implementation map

This appendix makes **Phase 1 (§11.3)** buildable without re-discovery. Every number
below is a verified ABI constant from the current tree (no "see header"). Phase 1 is
**direct-attach only** (`target_node == 0`); the dongle relay (Phase 2) and new
personality namespaces (Phase 3) are out of scope here.

> **STATUS — Phase 1 LANDED and verified on `native_sim`** (`tests/control`
> 40/40, `tests/control_auth_dispatch` incl. the sealed-universal pipeline,
> regression 165/165 across the config + control suites; `keyboard_node` builds
> on `native_sim`). Two deliberate deviations from the sketch below, made during
> implementation and now normative:
>
> 1. **The sealed path reuses the AEAD *primitives*, not
>    `remappr_control_dispatch_sealed()`.** The sketch's
>    `dispatch_sealed(inner+1, …)` is wrong: a sealed universal frame's AEAD
>    plaintext is `UCH(8) || inner`, which the base dispatcher would misparse (the
>    UCH is not a `cmd|seq|arglen` header). The shipped `uni_dispatch_sealed()`
>    therefore calls `remappr_control_auth_open()` to decrypt, strips + validates
>    the authenticated UCH, routes the inner verb through the **raw** ungated
>    `remappr_control_dispatch()`, then re-seals `UCH(RESP) || inner-response` with
>    `remappr_control_auth_seal()`. The crypto (open/seal, counter, nonce, AAD,
>    tag) is byte-identical to the legacy sealed path — only the UCH framing moves
>    into the router — so the §19 contract is preserved.
> 2. **The §19 auth handshake (AUTH_BEGIN/FINISH) now travels on the universal
>    path too** (§6.5 handshake-over-relay; was legacy-path-only in Phase 1). It
>    rides as a **plaintext** inner COMMON verb `[0xE2][UCH][0x60/0x61 …]` — a
>    handshake establishes the seal and so can never be sealed. It is routed only
>    by `uni_route_plain` (a dedicated branch → `remappr_control_dispatch_gated`,
>    whose `cmd_open_plaintext` already admits the two verbs); it is deliberately
>    NOT added to `uni_legacy_pair`, which also feeds the *sealed* router
>    (`uni_route_sealed`) where a self-resetting handshake would be nonsensical, and
>    it remains absent from `man_ns_verbs` (discovered via `GET_CAPABILITIES`
>    CAP_AUTH, not advertised as a verb). The cross-transport owner guard no longer
>    keys on `req[0]` alone: `remappr_ctrl_frame_is_handshake()` (`control.c`)
>    **peeks the inner verb** when `req[0]==0xE2 && req[1]==uch_version`, so a
>    relayed BEGIN/FINISH claims/defends ownership exactly like the legacy path. The
>    two sealed universal forms (`[0xE2][0xE1]…`, `[0xE2][UCH][0xE1]…`) are not
>    handshakes and fall outside the peek. The legacy byte-0 path is byte-for-byte
>    unchanged.
>
> Also landed beyond the original anchors: the demux is centralized in the app's
> `control_dispatch_one()` (`app/keyboard_node/src/main.c`), which already feeds
> both the USB and BLE transports — so one `0xE2` case there wires both, and
> `control_usb.c`/`ble_control.c` (pure byte movers) needed no change.
> `GET_PERSONALITY_MAP` identity is sourced from new `struct remappr_device_info`
> fields (`role`/`personality`/`hw_caps`), populated in `control_setup()`.

### 13.1 Files to edit (current line anchors)

| file | anchor | Phase-1 edit |
|------|--------|--------------|
| `subsys/remappr/control/include/remappr/control.h` | `:38-39` (`REMAPPR_CONTROL_PROTO_MIN 1`, `REMAPPR_CONTROL_PROTO_MAX 1`) | bump `PROTO_MAX` 1→2; **leave `PROTO_MIN` at 1** (§7.1/§11.1) |
| `subsys/remappr/control/include/remappr/control.h` | `:45-95` (`enum remappr_control_cmd`) | add the COMMON `0x04-0x08`, `0x16`, `0x17` enumerators (§13.2) — **declarations only; NOT added to the flat switch** |
| `subsys/remappr/control/include/remappr/control.h` | `:303` (`REMAPPR_CONTROL_SEALED_TAG 0xE1U`) | add the new `REMAPPR_CONTROL_UNIVERSAL_TAG 0xE2U` macro and the UCH layout/flags macros + `struct remappr_uch` (§13.2) next to it |
| `subsys/remappr/control/control.c` | `:507-577` (flat dispatch switch) | **DO NOT add the new verbs here** — they must `ERR_CMD` via `:574` default on the legacy path (§5.2). Add the new `h_*` handlers above this (pattern: `h_device_info`/`h_commit`) |
| `subsys/remappr/control/control.c` | `:463-481` (`cmd_open_plaintext`) | **DO NOT add the new verbs here** — they are served in the router, not the flat gate (§13 Risk 4). Plaintext discovery is open by §12 Q6 |
| `subsys/remappr/control/control.c` | `:595-610` (`remappr_control_dispatch_gated`) | reused unchanged for plaintext universal inner frames |
| `subsys/remappr/control/control.c` | `:620-684` (`remappr_control_dispatch_sealed`) | reused unchanged for sealed universal inner frames |
| `subsys/remappr/control/control.c` | new function | add `remappr_control_dispatch_universal()` (the `universal_router`, §13.3) |
| `subsys/remappr/control_usb/control_usb.c` | `:163-175` (`remappr_control_usb_poll`), `:177-191` (`remappr_control_usb_send`) | route a byte-0 `0xE2` frame to the universal dispatcher |
| `app/keyboard_node/src/main.c` | `:719-746` (`control_dispatch_one`, byte-0 demux switch) | add a `0xE2` case **after** the existing `0xE1` case (§13 Risk 2); call `remappr_control_dispatch_universal()` |
| `subsys/remappr/ble/ble_control.c` | `:72-120` (`ctrl_write`), `:163-200` (`remappr_ble_control_poll`) | same `0xE2` demux on the BLE control characteristic |

Wired-handler setters that the manifest queries are unchanged and live at
`control.c:69-77` (profiles), `:79-84` (rgb), `:86-92` (layer_ops), `:95-101`
(diag_source), `:104-108` (auth), `:110-114` (auth_hooks).

### 13.2 New C symbols (byte-exact, no "see header")

Added next to `REMAPPR_CONTROL_SEALED_TAG` (`control.h:303`):

```c
/* Layer-0 transport demux tag for the universal (UCH-wrapped) frame (§4.1).
 * Joins 0xE0 (event) / 0xE1 (sealed) in the byte-0 demux family. */
#define REMAPPR_CONTROL_UNIVERSAL_TAG 0xE2U

/* UCH (§4.2): 8 bytes, little-endian. uch_version marks proto-v2. */
#define REMAPPR_UCH_VERSION       2U
#define REMAPPR_UCH_FLAG_RESP       0x01U /* bit0: 1=response, 0=request   */
#define REMAPPR_UCH_FLAG_EVENT      0x02U /* bit1: unsolicited subscription */
#define REMAPPR_UCH_FLAG_FRAG_MORE  0x04U /* bit2: more fragments follow    */
#define REMAPPR_UCH_FLAG_FRAG_FIRST 0x08U /* bit3: first fragment           */
/* bits4-7 reserved = 0 */

/* Byte-exact match for the §4.2 layout. sizeof == 8; offsets:
 *   off 0 uch_version (u8)   off 1 namespace (u8)   off 2 flags (u8)
 *   off 3 request_id (u8)    off 4 target_node (u16 LE)  off 6 reserved (u16 LE)
 * target_node/reserved are read/written LE via rd_u16/wr_u16 (§13 Risk 1);
 * do NOT dereference the u16 members directly on a BE host. */
struct remappr_uch {
	uint8_t  uch_version;
	uint8_t  namespace;
	uint8_t  flags;
	uint8_t  request_id;
	uint16_t target_node;
	uint16_t reserved;
} __attribute__((packed));
BUILD_ASSERT(sizeof(struct remappr_uch) == 8, "UCH must be 8 bytes (§4.2)");

/* §5.1 namespace registry (wire-frozen once shipped). */
enum remappr_control_namespace {
	REMAPPR_NS_COMMON   = 0x00,
	REMAPPR_NS_KEYBOARD = 0x01,
	REMAPPR_NS_MOUSE    = 0x02,
	REMAPPR_NS_JOYSTICK = 0x03,
	REMAPPR_NS_AUDIO    = 0x04,
	REMAPPR_NS_LIGHTING = 0x05,
	REMAPPR_NS_PROFILES = 0x06,
	REMAPPR_NS_DONGLE   = 0x07,
	REMAPPR_NS_RADIO    = 0x08,
	/* 0x09-0x7F reserved; 0x80-0xFF never valid (§5.1) */
};
```

New COMMON opcode enumerators, **appended** to `enum remappr_control_cmd`
(`control.h:45-95`) — declarations only; they are deliberately absent from the flat
switch (`control.c:507-577`) so the legacy path `ERR_CMD`s them (§5.2):

```c
enum remappr_control_cmd_common_new {
	REMAPPR_CMD_GET_PERSONALITY_MAP = 0x04, /* §7.2 */
	REMAPPR_CMD_GET_MANIFEST        = 0x05, /* §7.3 */
	REMAPPR_CMD_GET_LIMITS          = 0x06, /* §7.4 */
	REMAPPR_CMD_SUBSCRIBE_EVENTS    = 0x07, /* §7.5 */
	REMAPPR_CMD_UNSUBSCRIBE         = 0x08, /* §7.5 */
	REMAPPR_CMD_QUERY_STAGE_OFFSET  = 0x16, /* §7.6 / resume */
	REMAPPR_CMD_GET_CONFIG_METADATA = 0x17, /* §7.6 */
};
```

Router + manifest-builder signatures (in `control.c`, prototypes in `control.h`):

```c
/* The universal_router (§13.3). req points at the [0xE2][UCH..][inner] frame
 * INCLUDING the 0xE2 tag at req[0]. Returns the response length written to resp,
 * or 0 for "no reply" (e.g. fire-and-forget request_id == 0xFF, §4.2). */
size_t remappr_control_dispatch_universal(struct remappr_control *c,
					  const uint8_t *req, size_t req_len,
					  uint8_t *resp, size_t resp_cap);

/* Manifest builder fn type (§13.4): walks the live handler table and emits the
 * §7.3 TLV into out (capacity cap), setting *out_len. Returns 0 on success,
 * negative on overflow (host then re-fetches as a FRAG chain — Phase 2). */
typedef int (*remappr_manifest_builder_fn)(struct remappr_control *c,
					   uint8_t *out, size_t cap,
					   size_t *out_len);
```

ABI constants the handlers must emit (verified, byte-exact):

| constant | value | source |
|----------|-------|--------|
| `REMAPPR_CONTROL_PROTO_MIN` | 1 (pinned) | `control.h:38` |
| `REMAPPR_CONTROL_PROTO_MAX` | 2 (after bump) | `control.h:39` |
| `REMAPPR_CONTROL_REQ_HDR_LEN` | 4 | `control.h:41` |
| `REMAPPR_CONTROL_RESP_HDR_LEN` | 6 | `control.h:42` |
| `REMAPPR_CTRL_AUTH_TAG_LEN` | 16 | `control_auth.h:49` |
| `REMAPPR_CTRL_AUTH_CTR_LEN` | 4 | `control_auth.h:50` |
| `REMAPPR_CTRL_AUTH_ENVELOPE_OVERHEAD` | 20 | `control_auth.h:54-55` |
| `REMAPPR_RADIO_CTRL_MAX` | 64 | `radio_proto.h:135` (Phase 2 cap) |
| `REMAPPR_CTRL_MAX_PAYLOAD` | 128 | `node_proto.h:192` (Phase 2 cap) |
| `REMAPPR_CTRL_BROADCAST` | 0xFFFF | `node_proto.h:193` |
| role enum | NODE=0, DONGLE=1, RADIO_COPROCESSOR=2, BRIDGE=3, DEVKIT=4 | `role.h:51-55` |
| personality enum | UNKNOWN=0, KEYBOARD_NODE=1, MOUSE_NODE=2, RECOVERY=3 | `role.h:66-69` |
| cap bits | USB=0x1 … FLASH_STORAGE=0x10000 (17 bits, `1u<<0`..`1u<<16`) | `capabilities.h:36-52` |

`GET_LIMITS` (COMMON 0x06) Phase-1 values on a 64-byte transport (computed in §7.4/§9.1):
`max_unsealed_chunk = 48`, `max_sealed_chunk = 16` (universal-sealed direct row;
the *legacy* `0xE1` sealed path reports 32 — that path is unchanged),
`transport_frame_cap = 64`, `blob_align = 16`, `max_config_bytes` =
`remappr_config_store_capacity()`, **`max_outstanding_requests = 16` (§12 Q1 frozen)**,
`supports_fragmentation = 0` (Phase 1 has no FRAG; §13 Risk 7).

### 13.3 Router sketch (real C, peels UCH → existing dispatch)

`remappr_control_dispatch_universal()` peels the `0xE2` + UCH, enforces the Phase-1
direct-attach invariant (`target_node == 0`, `reserved == 0`), rejects unknown
namespaces (default-deny, §5.1), and routes the **inner** frame to the **existing**
`remappr_control_dispatch_sealed` (sealed) or to the new-verb handlers / legacy
`remappr_control_dispatch_gated` (plaintext). It never rewrites `seq`; it sets
`flags.RESP` and echoes `request_id`/`target_node` in the response UCH (§13 Risk 9).

```c
/* Universal router: peels UCH, validates, calls inner dispatch. Phase 1 direct-attach only. */
static size_t universal_router(struct remappr_control *c, const uint8_t *req_uchframed, size_t req_len, uint8_t *resp, size_t resp_cap) {
  if (req_len < (1 + sizeof(struct remappr_uch) + REMAPPR_CONTROL_REQ_HDR_LEN)) {
    return 0;  /* not enough for 0xE2 + UCH + inner header */
  }
  const struct remappr_uch *uch = (struct remappr_uch *)(req_uchframed + 1);

  /* Phase 1: direct-attach only (target_node == 0). Relay path is Phase 2. */
  if (uch->target_node != 0x0000 || uch->reserved != 0x0000) {
    /* Relay/broadcast: Phase 2 or fire-and-forget; return ERR_CMD. */
    return error_response(resp, resp_cap, REMAPPR_CTRL_ERR_CMD);
  }

  /* Unknown namespace: default-deny per forward-compat law (§5). */
  if (!is_namespace_served(c, uch->namespace)) {
    return error_response(resp, resp_cap, REMAPPR_CTRL_ERR_CMD);
  }

  /* Seal check: if outer tag is 0xE1, this frame is sealed. Dispatch via dispatch_sealed. */
  const uint8_t *inner_req = (const uint8_t *)(uch + 1);  /* skip UCH to inner frame */
  size_t inner_len = req_len - 1 - sizeof(struct remappr_uch);

  if (inner_len > 0 && inner_req[0] == REMAPPR_CONTROL_SEALED_TAG) {
    /* Sealed universal frame: dispatch_sealed opens AEAD, routes ungated inner. */
    return remappr_control_dispatch_sealed(c, inner_req + 1, inner_len - 1, resp, resp_cap);
  }

  /* Plaintext universal: route through dispatch_gated (gate + open verbs only). */
  /* NOTE: cmd_open_plaintext checks COMMON 0x01/0x02/0x03 only; NEW verbs 0x04-0x08/0x16/0x17 */
  /* are served here in the router, NOT in the flat switch. They are NOT in cmd_open_plaintext. */
  if (inner_len >= 1) {
    uint8_t inner_cmd = inner_req[0];
    switch (uch->namespace) {
    case REMAPPR_NS_COMMON:
      switch (inner_cmd) {
      case REMAPPR_CMD_GET_PERSONALITY_MAP:    return h_personality_map(c, inner_req, inner_len, resp, resp_cap);
      case REMAPPR_CMD_GET_MANIFEST:           return h_manifest(c, inner_req, inner_len, resp, resp_cap);
      case REMAPPR_CMD_GET_LIMITS:             return h_limits(c, inner_req, inner_len, resp, resp_cap);
      case REMAPPR_CMD_SUBSCRIBE_EVENTS:       return h_subscribe(c, inner_req, inner_len, resp, resp_cap);
      case REMAPPR_CMD_UNSUBSCRIBE:            return h_unsubscribe(c, inner_req, inner_len, resp, resp_cap);
      case REMAPPR_CMD_QUERY_STAGE_OFFSET:     return h_query_stage_offset(c, inner_req, inner_len, resp, resp_cap);
      case REMAPPR_CMD_GET_CONFIG_METADATA:    return h_config_metadata(c, inner_req, inner_len, resp, resp_cap);
      case REMAPPR_CMD_GET_DEVICE_INFO ... REMAPPR_CMD_GET_CAPABILITIES:
        /* Legacy COMMON verbs: route through dispatch_gated */
        return remappr_control_dispatch_gated(c, inner_req, inner_len, resp, resp_cap);
      default:
        return error_response(resp, resp_cap, REMAPPR_CTRL_ERR_CMD);
      }
    default:
      /* Personality-specific namespaces (KEYBOARD, MOUSE, etc.) phase in over Phase 3. */
      /* For now, return ERR_CMD. When a personality is wired, add its verbs here. */
      return error_response(resp, resp_cap, REMAPPR_CTRL_ERR_CMD);
    }
  }
  return error_response(resp, resp_cap, REMAPPR_CTRL_ERR_ARG);
}

/* Helper: build a plaintext error response preserving cmd/seq from inner frame. */
static size_t error_response(uint8_t *resp, size_t resp_cap, uint8_t status) {
  if (resp_cap < REMAPPR_CONTROL_RESP_HDR_LEN) return 0;
  resp[0] = 0;  /* cmd: error frame (no reply echo) */
  resp[1] = 0;  /* seq: error frame */
  resp[2] = status;
  resp[3] = 0;  /* _pad */
  resp[4] = 0;  /* data_len lo */
  resp[5] = 0;  /* data_len hi */
  return REMAPPR_CONTROL_RESP_HDR_LEN;
}
```

Notes binding the sketch to the real tree:
- `REMAPPR_CONTROL_SEALED_TAG` is `0xE1U` (`control.h:303`); the sketch's seal-check
  on `inner_req[0]` is the direct-attach sealed form `[0xE2][0xE1][ctr]AEAD(UCH||req)[tag]`
  (§6.3). The relay form (outer UCH) is rejected here by the `target_node != 0` guard.
- The public entry `remappr_control_dispatch_universal()` (§13.2) wraps
  `universal_router()` and, for a successful inner reply, **prepends the response UCH**
  (`uch_version=2`, `flags |= RESP`, `request_id`/`target_node` echoed) before the
  inner response bytes; on `request_id == 0xFF` it returns 0 (suppress, §4.2).
- `is_namespace_served(c, ns)` is the manifest predicate (§13.4): COMMON always
  served; personality namespaces served iff their handler pointer is non-NULL.

### 13.4 Manifest from the runtime handler table

The manifest (`GET_MANIFEST` 0x05) and the served-namespace predicate are built at
**request time** from the live `struct remappr_control` handler pointers — never from
a build-time constant (§7.3; §13 Risk 5). The mapping of `struct remappr_control`
member → namespace/verb is:

| `struct remappr_control` member | gates namespace / verb | wired by |
|---------------------------------|------------------------|----------|
| (always present) | COMMON 0x01 `GET_DEVICE_INFO`, 0x02 `GET_SCHEMA_VERSION`, 0x03 `GET_CAPABILITIES`, 0x04 `GET_PERSONALITY_MAP`, 0x05 `GET_MANIFEST`, 0x06 `GET_LIMITS` — always served | n/a |
| `c->store` (mandatory) | COMMON config 0x10-0x17 (`WRITE/VALIDATE/COMMIT/ROLLBACK/READ`, 0x16 `QUERY_STAGE_OFFSET`, 0x17 `GET_CONFIG_METADATA`) | constructor |
| `c->profiles` | PROFILES (0x06) 0x20-0x22 | `control.c:69-77` |
| `c->rgb` | LIGHTING (0x05) 0x30 `SET_RGB` | `control.c:79-84` |
| `c->layer_ops` | KEYBOARD (0x01) 0x40-0x41 | `control.c:86-92` |
| `c->diag` | COMMON 0x50 `GET_DIAGNOSTICS` (CONFIG_REMAPPR_DIAGNOSTICS) | `control.c:95-101` |
| `c->auth` | COMMON 0x60-0x61 auth handshake (CONFIG_REMAPPR_CONTROL_AUTH) | `control.c:104-108` |

`is_namespace_served(c, ns)` returns true for COMMON unconditionally; for LIGHTING iff
`c->rgb != NULL`; for KEYBOARD iff `c->layer_ops != NULL`; for PROFILES iff
`c->profiles != NULL`; everything else (MOUSE/JOYSTICK/AUDIO/DONGLE/RADIO) false in
Phase 1. The manifest builder walks each served namespace, and within it each opcode,
emitting the §7.3 NS_DESC TLV
(`[type u16=1][len u16][u8 namespace][u8 ns_version][u16 verb_count]` then per-verb
`[u8 verb][u8 flags(bit0 requires_seal, bit1 mutating, bit2 has_sub_opcode)][u16 min_arg]`),
followed by a LIMITS TLV so the manifest is self-contained. A handler pointer that is
NULL ⇒ the verb is omitted and its dispatch `ERR_CMD`s — so the manifest can never
advertise a verb whose runtime handler is NULL. If the encoded manifest exceeds
`transport_frame_cap`, it is streamed as a FRAG chain (Phase 2); Phase-1 builds whose
manifest fits one 64-byte frame report `supports_fragmentation = 0`.

### 13.5 Phase-1 test plan (new native_sim cases + green-suite proof)

All cases live in `tests/control/src/test_control.c` and run on native_sim against the
pure-C dispatcher via a loopback. The existing harness `req()` (`:112-126`) builds the
inner `cmd|seq|arg_len|arg` frame and calls `remappr_control_dispatch()`; add a sibling
helper `req_uch(namespace, request_id, cmd, arg, arg_len, resp, cap)` that prepends
`[0xE2][v2=0x02][namespace][flags=0][request_id][target_node=0x0000 LE][reserved=0x0000 LE]`
and calls `remappr_control_dispatch_universal()`. For sealed cases, wrap the inner with
the AEAD envelope `[0xE2][0xE1][ctr:4 LE]AEAD-CCM(UCH:8 || inner)[tag:16]` and reuse the
`tests/control_auth` crypto harness (mock keys, deterministic counter, §13 Risk 5).

New cases (file: `tests/control/src/test_control.c`):

| case | injects | assertion |
|------|---------|-----------|
| `test_uch_peel_and_namespace_routing` | `[0xE2][UCH v2 ns=0x00 fl=0 rid=0x17 tgt=0 rsv=0][0x01 seq=0x17 arg_len=0]` (GET_DEVICE_INFO) | `resp` UCH `flags.RESP` bit0==1, UCH `request_id`==0x17 echoed, inner `status`==OK, `proto_max` field == 2 |
| `test_unknown_namespace_returns_err_cmd` | `[0xE2][UCH ns=0x7F][0x01 …]` | inner `status` == `REMAPPR_CTRL_ERR_CMD` (1) — §5.1 forward-compat |
| `test_unknown_opcode_in_known_namespace_returns_err_cmd` | `[0xE2][UCH ns=0x00][0x99 …]` | `status` == ERR_CMD — default-deny §5.1 |
| `test_get_personality_map_common_0x04` | `[0xE2][UCH ns=0x00][0x04 …]` | `status`==OK; data `role`/`personality`/`proto_major==2`/`ns_count>=1`; first ns == 0x00 |
| `test_get_manifest_common_0x05` | `[0xE2][UCH ns=0x00][0x05 …]` | `status`==OK; TLV body `[type u16][len u16][value]` with ≥1 NS_DESC for COMMON (§7.3) |
| `test_get_limits_common_0x06` | `[0xE2][UCH ns=0x00][0x06 …]` | `transport_frame_cap`==64, `max_unsealed_chunk`>=48, `max_sealed_chunk`==16 (universal row), **`max_outstanding_requests`==16 (§12 Q1)**, `supports_fragmentation`==0 |
| `test_get_config_metadata_active_slot_no_config` | `[0xE2][UCH ns=0x00][0x17 arg={0x00}]`, no prior commit | `status` == `REMAPPR_CTRL_ERR_STATE` (3) — §7.6 `has_active==0` |
| `test_get_config_metadata_active_slot_with_config` | push config via legacy path, then `0x17 arg={0x00}` | `status`==OK; data = 20-byte RMBC header (magic `0x43424D52`) |
| `test_get_config_metadata_staged_slot_no_stage` | `0x17 arg={0x01}`, no open stage | `status` == ERR_STATE — §7.6 |
| `test_get_config_metadata_staged_slot_mid_write` | legacy `WRITE_CONFIG_BEGIN`, then `0x17 arg={0x01}` | `status`==OK; data = 20-byte header of in-progress blob |
| `test_query_stage_offset_common_0x16` | `[0xE2][UCH ns=0x00][0x16 …]` | data == u32 `stage_off`; AND legacy `[0x16 …]` → ERR_CMD (0xE2-only) |
| `test_proto_max_negotiation_via_legacy_device_info` | legacy (no-0xE2) `GET_DEVICE_INFO(0x01)` | `proto_max`==2, `proto_min`==1 (§7.1 bootstrap floor) |
| `test_new_verb_0x04_on_legacy_flat_path_returns_err_cmd` | legacy `[0x04 …]` | `status`==ERR_CMD via `control.c:574` default (§5.2) |
| `test_new_verb_0x05_on_legacy_flat_path_returns_err_cmd` | legacy `[0x05 …]` | `status`==ERR_CMD (§5.2) |
| `test_new_verb_0x06_on_legacy_flat_path_returns_err_cmd` | legacy `[0x06 …]` | `status`==ERR_CMD (§5.2) |
| `test_target_node_mismatch_on_direct_attach_is_invalid` | `[0xE2][UCH tgt=0x0001]` plaintext read | router rejects `target_node != 0`; `status` == ERR_CMD (per §13.3 guard) |
| `test_sealed_uch_direct_attach_config_write` | `[0xE2][0xE1][ctr:4 LE]AEAD-CCM(UCH:8 ns=0x00 || WRITE_CONFIG_CHUNK)[tag:16]`, tgt=0 | inner dispatch succeeds via `remappr_control_dispatch_sealed`; config stages/commits |

**Proof the existing suites stay green.** Every v1 test listed below drives
`remappr_control_dispatch()` (`control.c:484`) with a *no-`0xE2`* frame, so it never
enters the new router and its bytes are unchanged: `test_device_info` (`:144-160`),
`test_push_commit_activates` (`:162-180`), `test_read_back_matches` (`:182-205`),
`test_rollback_keeps_active` (`:207-221`), `test_stale_version_rejected` (`:223-230`),
`test_unknown_command` (`:232-240`), `test_short_frame_no_reply` (`:242-251`),
`test_profile_status_reports_slots` (`:272-292`), `test_profile_select_fires_action`
(`:294-307`), `test_profile_clear_fires_action` (`:309-323`),
`test_profile_commands_disabled_when_unwired` (`:342-352`),
`test_set_rgb_disabled_when_unwired` (`:373-382`), `test_set_rgb_forwards_state`
(`:384-398`), `test_capabilities_reflect_wired_handlers` (`:437-459`),
`test_set_base_layer_switches` (`:502-522`),
`test_layer_verbs_disabled_when_unwired` (`:539-553`). The only behavioral change a v1
frame can observe is `proto_max` flipping 1→2 in `GET_DEVICE_INFO`; if
`test_device_info` asserts `proto_max`, update that single expected value to 2 (it is
the documented negotiation bump, §7.1). `tests/control_auth` is unchanged because the
sealed inner dispatch (`control.c:620-684`) is reused verbatim.

### 13.6 Definition of done (Phase 1)

Phase 1 is **done** when ALL of the following hold:
1. `REMAPPR_CONTROL_PROTO_MAX == 2` and `REMAPPR_CONTROL_PROTO_MIN == 1` in
   `control.h:38-39`; `GET_DEVICE_INFO` reports `proto_max=2`, `proto_min=1`.
2. `REMAPPR_CONTROL_UNIVERSAL_TAG 0xE2U`, the UCH macros/flags, `struct remappr_uch`
   (`BUILD_ASSERT sizeof==8`), `enum remappr_control_namespace`, and the new COMMON
   enumerators (`0x04-0x08`, `0x16`, `0x17`) exist (§13.2).
3. `remappr_control_dispatch_universal()` is wired into the USB
   (`control_usb.c:163-191`), BLE (`ble_control.c:72-120`/`:163-200`), and
   keyboard_node (`main.c:719-746`) byte-0 demux, the `0xE2` case added **after** the
   `0xE1` case (§13 Risk 2).
4. Direct-attach plaintext and sealed `0xE2` frames route through the **existing**
   `remappr_control_dispatch_gated`/`_sealed` (`control.c:595-610`/`:620-684`) with no
   change to those functions; the new COMMON verbs are served **only** in the router
   and `ERR_CMD` on the legacy flat path (`control.c:507-577`, default `:574`).
5. `GET_PERSONALITY_MAP`, `GET_MANIFEST`, `GET_LIMITS`, `QUERY_STAGE_OFFSET`,
   `GET_CONFIG_METADATA` handlers exist; the manifest is built at request time from
   the live handler table (§13.4), never a build-time constant.
6. The router rejects `target_node != 0` and `reserved != 0` with `ERR_CMD`
   (direct-attach only); fragments are rejected (`supports_fragmentation == 0`).
7. `GET_LIMITS` advertises `max_outstanding_requests == 16` (§12 Q1 frozen) and the
   manifest/personality-map/limits verbs are served **plaintext/open** (§12 Q6 frozen);
   the manifest cache contract is `(fw version, personality)` (§12 Q5 frozen).
8. All 17 new `tests/control` cases (§13.5) pass on native_sim, **and** the existing
   `tests/control` + `tests/control_auth` suites stay green (only the `proto_max`
   expected value in `test_device_info` is updated to 2).

Out of scope for Phase 1 (do NOT implement here): the dongle relay / `remappr_hub_tx_control`
and the `(origin_transport, target_node, request_id)` pending map (Phase 2, §11.3); the
outer-UCH relay form and per-byte UCH-equality test (Phase 2, §6.3); fragment
reassembly (Phase 2, §9.2); MOUSE/JOYSTICK/AUDIO/DONGLE/RADIO namespace handlers
(Phase 3, §11.3).
