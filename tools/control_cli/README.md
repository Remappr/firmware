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
python3 control_cli.py push cfg.blob   # WRITE_BEGIN -> CHUNK* -> VALIDATE -> COMMIT
python3 control_cli.py --pid 0x0001 info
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
