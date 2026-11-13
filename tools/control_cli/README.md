# control_cli — Remappr control protocol host CLI

Host-side bring-up tool for the wired control transport (architecture plan
§18/§29). Talks to a `keyboard_node` over its **vendor-defined HID interface**
(usage page `0xFF00`) — the same driverless channel the Remappr app uses, so no
kernel driver or libusb is needed (hidraw / WebHID on the app side).

This is the M12 milestone-1 verification tool: prove `GET_DEVICE_INFO` round-trips
over USB, then drive the config push/commit path.

## Requirements

```sh
pip install hidapi
```

The firmware must be built with `CONFIG_REMAPPR_CONTROL_USB=y` — enabled on the
product boards (`nucleo_u5a5zj_q` / STM32U5A5, `nrf54lm20dk`). The `nrf52840dk`
bench target does not carry the config partitions and is not enabled yet.

On Linux, hidraw access to a `0x1209` device may need a udev rule:

```
# /etc/udev/rules.d/99-remappr.rules
SUBSYSTEM=="hidraw", ATTRS{idVendor}=="1209", MODE="0666"
```

…or run with `sudo`.

## Usage

```sh
python3 control_cli.py info            # GET_DEVICE_INFO (proto, schema, fw, config)
python3 control_cli.py schema          # GET_SCHEMA_VERSION
python3 control_cli.py monitor         # stream live input events (Ctrl-C to stop)
python3 control_cli.py push cfg.blob   # WRITE_BEGIN -> CHUNK* -> VALIDATE -> COMMIT
python3 control_cli.py get-layout      # KEYBOARD.GET_KEY_LAYOUT (physical board layout)
python3 control_cli.py get-layout --short-id 0x0007   # relayed via the dongle
python3 control_cli.py get-inputs      # INPUT.GET_INPUT_LAYOUT (every input of any device)
python3 control_cli.py --pid 0x0001 info
python3 control_cli.py joy-state       # JOYSTICK.GET_AXIS_STATE (PID 0x0004 by default)
python3 control_cli.py joy-config      # JOYSTICK.GET_AXIS_CONFIG
python3 control_cli.py joy-cal all begin   # CALIBRATE: begin, centre, finish, cancel, reset
python3 control_cli.py joy-map 0 x --invert   # SET_AXIS_MAP, live until the next COMMIT
python3 control_cli.py joy-deadzone 0 8 5     # SET_DEADZONE, live until the next COMMIT
python3 control_cli.py sensors         # SENSOR: every sensor, setting, procedure, reading (PID 0x0003)
python3 control_cli.py sensor-get 0 lift-cutoff     # one setting, by registry name or id
python3 control_cli.py sensor-set 0 angle-tune -5   # SET_SETTING, live until the next COMMIT
python3 control_cli.py sensor-cal 0 begin           # lift calibration: begin, next, cancel, reset, status
python3 control_cli.py sensor-cal 0 status --watch 10
python3 control_cli.py sensor-metrics 0             # live readings (surface quality, lifted, ...)
python3 make_mouse_blob.py cfg.bin --version 15 --sensor 0:lift-cutoff:20   # TBL_SENSOR
```

`push` sends the config verbs as plain frames to a node and as universal
(0xE2) frames to a device that only takes those, such as the dongle. To build a
dongle config without the app:

```sh
python3 make_dongle_blob.py dongle.rmbc --version 2 --nkro on \
	--pair-window-ms 60000 --failsafe-ms 150 --roster-live-ms 2500
python3 control_cli.py --pid 0x0002 push dongle.rmbc
```

`make_mouse_blob.py` builds a mouse config (`TBL_PERSONALITY` mouse +
`TBL_MOUSE`, version 2 only when a v2 field is given, plus optional
`TBL_RADIO`):

```sh
python3 make_mouse_blob.py mouse.rmbc --version 2 --cpi 1600 --invert-y \
	--scroll-div 2 --button-map 1,0,2,3,4,5,6,off --radio-keepalive-ms 60
python3 control_cli.py --pid 0x0003 push mouse.rmbc
python3 control_cli.py push --short-id 2 mouse.rmbc   # relayed via the dongle
```

`--short-id` sends the same frames to a node behind the dongle (see
`list-nodes`); the dongle relays each one unchanged.

`make_radio_blob.py` adds a node's radio link settings (`TBL_RADIO`) to a
config. A keyboard needs its keymap in the same blob, so pass the current
config as `--base`; only the settings you name are set:

```sh
python3 make_radio_blob.py radio.rmbc --base current.rmbc --version 32 \
	--keepalive-ms 30 --beacon-loss-ms 900 --input-repeats 4 --auto-pair on
python3 control_cli.py push radio.rmbc
```

`get-layout` fetches the per-key physical layout (input code + centre x/y in
key-units + rotation) so a host can render the board:

```
  10 positions:
    pos  input_code        x        y      rot
      0  0x0010      0.00u    0.00u    0.00deg
      1  0x0011      1.00u    0.00u    0.00deg
      ...
```

`monitor` prints physical key activity as it happens — type on the node and:

```
  input  key     id=4    down src=0 seq=1 t=12345
  input  key     id=4    up   src=0 seq=2 t=12361
```

`info` output on a freshly flashed node (no stored config) looks like:

```
  proto range   : 1..1
  schema version: 1
  firmware      : 0.1.0
  active config : no (version 0)
```

## Protocol

Little-endian frames (see `include/remappr/control.h`):

```
request  : u8 cmd | u8 seq | u16 arg_len | arg[arg_len]
response : u8 cmd | u8 seq | u8 status | u8 _pad | u16 data_len | data[]
```

Each frame rides one 64-byte HID report (host pads/zero-fills). Config blobs are
chunked by the protocol's `WRITE_CONFIG_CHUNK`, so larger-than-report payloads
ride many reports. The blob itself is the binary TLV container produced by
`tools/config_compiler` (the app encodes JSON → blob; the firmware decodes it).

### Event stream (node → host)

The node also pushes unsolicited **event frames** on the same IN endpoint — the
live telemetry the app shows while a node is open. Byte 0 demuxes the two: a
control response leads with the echoed command id (`0x01..0x7F`); an event frame
leads with the tag `0xE0`:

```
event : u8 0xE0 | u8 event_id | u16 len | payload[len]
```

`event_id = 0x01` (INPUT) carries a 6-byte `node_proto` INPUT_EVENT record —
the same wire format the 2.4 GHz dongle relay will forward, so the host decodes
one layout on every transport. `request()` skips event frames while awaiting a
response, so events never corrupt a command round-trip.

`make_joystick_blob.py` builds a joystick config (`TBL_PERSONALITY` joystick +
`TBL_JOYSTICK`, plus optional `TBL_ACTION_BINDING` gamepad actions).
Calibration is never in a config; use `joy-cal`:

```sh
python3 make_joystick_blob.py j.rmbc --version 1 --hat-ways 4 \
	--axis 0:x:aggressive:8:5 --axis 1:y:linear:8:5:invert \
	--button-action 4:button=10
python3 control_cli.py --pid 0x0004 push j.rmbc
```
