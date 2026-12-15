# control_cli — Remappr control protocol host tools

Host-side tools for the wired control transport (architecture plan §18/§29).
They talk to a Remappr device over its **vendor-defined HID interface** (usage
page `0xFF00`), the same driverless channel the Remappr app uses: hidraw on
Linux, hidapi elsewhere, WebHID in the app. `control_cli.py` is the reference
client: every firmware control verb has a command here, and the TypeScript
client mirrors it.

| File | What it is |
| --- | --- |
| `control_cli.py` | The CLI: discovery, config push / pull, every namespace's verbs. |
| `remappr_proto.py` | Wire constants, names and reply parsers. Needs no HID library. |
| `remappr_link.py` | The one transport: device discovery, legacy and universal (0xE2) round-trips, FRAG reassembly, the §19 auth session. |
| `control_auth_cli.py` | §19 bring-up over the legacy sealed path: gate, sealed push, private-macro redaction proof. |
| `relay_auth_cli.py` | §19 handshake and sealed verbs through the dongle relay (§6.3). |
| `make_*_blob.py` | Bench builders for single tables (dongle, mouse, joystick, radio, cluster). |
| `tests/` | pytest suite against a fake device; no hardware needed. |

## Requirements

- Python 3.10 or newer.
- Linux reads `/dev/hidraw*` directly. On other systems: `pip install hidapi`.
- `pip install cryptography` for `--seal`, `control_auth_cli.py` and
  `relay_auth_cli.py`. Plaintext commands do not need it.
- `pip install pytest` to run the tests.

The firmware must be built with `CONFIG_REMAPPR_CONTROL_USB=y`. On Linux,
hidraw access may need a udev rule. For the dev VID `0x1209`:

```
# /etc/udev/rules.d/99-remappr.rules
SUBSYSTEM=="hidraw", ATTRS{idVendor}=="1209", MODE="0660", TAG+="uaccess"
```

A board with its own VID needs the same line with its VID.

## Which device a command talks to

VID and PID belong to the board maker, so the tools never rely on them. A
device is found by reading only: its control interface carries the Remappr
usage pair `0xFF52:0x52` and answers the identity Feature report ("RMPR",
CRC-checked) — nothing is written to an interface before that. Beta images on
the legacy usage page `0xFF00` are found on VID `0x1209` only. `--vid` narrows
the scan to one vendor id.

With no `--pid` or `--hidraw`, every Remappr control interface is then asked
for its role and personality (`GET_PERSONALITY_MAP`):

- dongle verbs (`list-nodes`, `pair-window`, `link-stats`, ...) and any
  command with a nonzero `--short-id` go to the **dongle**, which relays the
  frame to that node;
- keyboard, mouse and joystick verbs go to the device with that personality;
- everything else (config, PART, HOST, diagnostics) goes to the one attached
  node, or to a lone dongle.

If none or several match, the error lists what was found; pick one with
`--pid 0x....` or `--hidraw /dev/hidrawN`.

## Control auth (§19)

A device built with control auth on (the release profile) refuses plaintext
mutations with `ERR_AUTH`. Add `--seal`: the CLI opens a session with the
device (or, with `--short-id`, with that node through the dongle) and seals
every mutation. Reads stay plaintext.

```sh
python3 control_cli.py --seal push cfg.rmbc
python3 control_cli.py --seal set-dpi 1600 --short-id 2
```

The host identity is a persistent X25519 key, by default
`$XDG_CONFIG_HOME/remappr/host_id.key` (`~/.config/remappr/host_id.key`). It
is created with mode `0600` in a `0700` directory, and a key file that other
users can read is refused. The device bonds to the first key that completes a
handshake (TOFU), so keep the file; `--key PATH` picks another. The old
`/tmp/remappr_hil/host_id.key` is not used: it was world-readable and lost on
every reboot. A device bonded to it needs a rebind (the safe-boot rebind
window, or a settings erase), or pass that file with `--key` after
`chmod 600`.

Sealed replies are opened at their real length and must carry a rising
device counter; a reply that does not authenticate, or a replayed one, is an
error.

## Usage

```sh
python3 control_cli.py info                 # GET_DEVICE_INFO (+ role, personality, hardware)
python3 control_cli.py caps                 # GET_CAPABILITIES: verb families served
python3 control_cli.py manifest             # GET_MANIFEST: namespaces, verbs, limits
python3 control_cli.py limits               # GET_LIMITS: chunk sizes, alignment, capacity
python3 control_cli.py monitor              # live input events (Ctrl-C to stop)

python3 control_cli.py push cfg.rmbc        # WRITE_BEGIN -> CHUNK* -> VALIDATE -> COMMIT
python3 control_cli.py pull current.rmbc    # READ_CONFIG_CHUNK the active config
python3 control_cli.py config-meta          # the active config's header (--staged)
python3 control_cli.py stage-offset         # bytes staged by an open write
python3 control_cli.py rollback             # back to the config before the last commit

python3 control_cli.py get-layout           # KEYBOARD.GET_KEY_LAYOUT
python3 control_cli.py get-bounds           # KEYBOARD.GET_KEYMAP_BOUNDS
python3 control_cli.py layer-state          # KEYBOARD.GET_LAYER_STATE
python3 control_cli.py set-layer 1          # KEYBOARD.SET_BASE_LAYER (live)
python3 control_cli.py get-inputs           # INPUT.GET_INPUT_LAYOUT (any device)
python3 control_cli.py rgb 1 128 255 200 3  # LIGHTING.SET_RGB effect hue sat val speed
python3 control_cli.py profiles             # PROFILES: BLE host slots (profile-select / -clear N)

python3 control_cli.py joy-state            # JOYSTICK.GET_AXIS_STATE
python3 control_cli.py joy-cal all begin    # CALIBRATE: begin, centre, finish, cancel, reset, undo
python3 control_cli.py joy-map 0 x --invert # SET_AXIS_MAP, live until the next COMMIT

python3 control_cli.py sensors              # PART: every part, setting, procedure, reading
python3 control_cli.py sensor-get 0 lift-cutoff [--ch N]
python3 control_cli.py sensor-set 0 deadband 3 --ch 1
python3 control_cli.py sensor-cal 0 begin   # procedures: begin, next, cancel, reset, undo, status, result
python3 control_cli.py sensor-cal 0 status --watch 10 --ch 1
python3 control_cli.py part-io 0            # PART.GET_IO: what a part emits / accepts

python3 control_cli.py list-nodes           # DONGLE.LIST_NODES
python3 control_cli.py get-layout --short-id 0x0007   # relayed via the dongle
```

`push` reads `GET_LIMITS` first: the blob is padded to `blob_align`, sent in
the device's chunk size for the framing, and refused before
`WRITE_CONFIG_BEGIN` when it is larger than `max_config_bytes`. It uses
legacy frames on a node that takes them and universal (0xE2) frames on a
device that only takes those, such as the dongle, or when relayed or sealed.

Mutations are sent once and never retried, even relayed: a lost reply does
not mean the verb did not run. Reads to a node behind the dongle retry the
dongle's transient `ERR_STATE`, a timeout and a lost fragment.

`pull` writes the active config as the device returns it: private macro
steps and the cluster PSK read back as zeros, so the CRC of such a blob
differs from its header, which `pull` reports.

`get-layout` prints one row per position, sizes in key units (top-left x/y):

```
  2 positions:
    pos  keycode       x       y       w       h      rot   pivot
      0  0x0004    0.00u   0.00u   1.00u   1.00u    0.00deg (0.00,0.00)
      1  0x0005    1.00u   0.00u   1.00u   1.00u    0.00deg (0.00,0.00)
```

`info` on a node with no stored config:

```
  proto range   : 1..2
  schema version: 1
  firmware      : 0.1.0
  hw revision   : 1
  active config : no (version 0)
  role          : node
  personality   : keyboard
  hardware      : usb, usb-hid, matrix, flash-storage (0x00010023)
```

## Config blobs

A product config is compiled from the device's JSON by the client compiler
(`remapprClientFirmware`, used by the app); the firmware decodes it.

The `make_*_blob.py` builders write a few tables for bench work. Each one
refuses a value outside the range the firmware's decoder accepts, before
anything is written.

```sh
python3 make_dongle_blob.py dongle.rmbc --version 2 --nkro on \
	--pair-window-ms 60000 --failsafe-ms 150 --roster-live-ms 2500
python3 control_cli.py push dongle.rmbc

python3 make_mouse_blob.py mouse.rmbc --version 2 --cpi 1600 --invert-y \
	--scroll-div 2 --button-map 1,0,2,3,4,5,6,off --sensor 0:lift-cutoff:20
python3 control_cli.py push --short-id 2 mouse.rmbc   # relayed via the dongle

python3 make_joystick_blob.py j.rmbc --version 3 --hat-ways 4 --axes-part 0 \
	--axis 0:x:aggressive:8:5 --axis 1:y:linear:8:5:invert \
	--button-action 4:button=10
python3 control_cli.py push j.rmbc

python3 make_radio_blob.py radio.rmbc --base current.rmbc --version 32 \
	--keepalive-ms 30 --beacon-loss-ms 900 --input-repeats 4 --auto-pair on
```

- `make_mouse_blob.py --sensor PART:SETTING:VALUE[:CH]` writes `TBL_PART`
  (was `TBL_SENSOR`), version 2 when a channel other than 0 is named.
- `make_joystick_blob.py` writes `TBL_JOYSTICK` v2 (input to report axis)
  and puts each axis's shaping in `TBL_PART` on the AXES part. Its index is
  a board fact: read it with `control_cli.py sensors` and pass
  `--axes-part`. `--table-version 1` writes the old table with the shaping
  inside. Calibration is never in a config; use `joy-cal`.
- `make_radio_blob.py` keeps a keyboard's keymap by copying the tables of
  `--base` (pull it with `control_cli.py pull`).

## Protocol

Every frame rides one 64-byte HID report (report ID 0, zero-padded). Little
endian, see `subsys/remappr/control/include/remappr/control.h`:

```
legacy request   : u8 cmd | u8 seq | u16 arg_len | arg
legacy response  : u8 cmd | u8 seq | u8 status | u8 pad | u16 data_len | data
universal        : 0xE2 | UCH (8 B) | inner legacy-shaped request / response
UCH              : u8 version (2) | u8 namespace | u8 flags | u8 request_id
                   | u16 target_node | u16 reserved (FRAG index | count)
sealed, legacy   : 0xE1 | u32 ctr | AES-128-CCM(inner) | tag16
sealed, direct   : 0xE2 | 0xE1 | u32 ctr | AES-128-CCM(UCH | inner) | tag16
sealed, relayed  : 0xE2 | UCH | 0xE1 | u32 ctr | AES-128-CCM(UCH | inner) | tag16
```

A universal reply longer than one frame is a §9.2 FRAG chain (`FRAG_FIRST`,
`FRAG_MORE`, per-fragment index and count in the reserved word); the link
reassembles it per request id and reports a dropped fragment. Replies to an
earlier request (another request id, or another cmd/seq on the legacy path)
are skipped.

Unsolicited events share the IN endpoint: `0xE0 | u8 event_id | u16 len |
payload` (INPUT carries a 6-byte `node_proto` INPUT_EVENT record), and
universal frames with the UCH `EVENT` flag (cluster role changes after
`watch-role`'s `SUBSCRIBE_EVENTS`).

## Tests

```sh
cd tools/control_cli
python3 -m pytest tests
```

The suite runs against `tests/conftest.py`'s fake device, which answers like
the firmware: handler map, FRAG chains, the §19 device side with the same
crypto. When a C compiler is present, the builder tests also decode their
blobs with the firmware's own `lib/config_blob`.
