#!/usr/bin/env python3
"""Remappr control protocol host CLI (vendor HID transport, architecture §18/§29).

Talks to a keyboard_node over its vendor-defined HID interface (usage page
0xFF00) — the driverless control channel the Remappr app uses. This is the M12
milestone-1 bring-up tool: prove GET_DEVICE_INFO round-trips, then exercise the
config push/commit path.

Frame layout (little-endian), see include/remappr/control.h:
    request  : u8 cmd | u8 seq | u16 arg_len | arg[arg_len]
    response : u8 cmd | u8 seq | u8 status | u8 _pad | u16 data_len | data[]

Requires `hidapi` (pip install hidapi). On Linux, hidraw access to a 0x1209
device may need a udev rule or sudo.

Usage:
    python3 control_cli.py info                 # GET_DEVICE_INFO
    python3 control_cli.py schema               # GET_SCHEMA_VERSION
    python3 control_cli.py push <blob_file>     # write + validate + commit a blob
    python3 control_cli.py --pid 0x0001 info
"""

import argparse
import struct
import sys

try:
    import hid
except ImportError:
    sys.exit("error: hidapi not installed — `pip install hidapi`")

REMAPPR_VID = 0x1209
KEYBOARD_PID = 0x0001
CONTROL_USAGE_PAGE = 0xFF00

REPORT_LEN = 64
REQ_HDR_LEN = 4
RESP_HDR_LEN = 6

# Commands (include/remappr/control.h).
CMD_GET_DEVICE_INFO = 0x01
CMD_GET_SCHEMA_VERSION = 0x02
CMD_WRITE_CONFIG_BEGIN = 0x10
CMD_WRITE_CONFIG_CHUNK = 0x11
CMD_VALIDATE_CONFIG = 0x12
CMD_COMMIT_CONFIG = 0x13

# Unsolicited event frames share the IN endpoint; byte 0 distinguishes them from
# control responses (which lead with the echoed command id, 0x01..0x7F).
EVENT_TAG = 0xE0
EVENT_HDR_LEN = 4
EVT_INPUT = 0x01

INPUT_KIND_NAMES = {0x0: "key", 0x1: "encoder", 0x2: "pointer"}

STATUS_NAMES = {
    0: "OK",
    1: "ERR_CMD",
    2: "ERR_ARG",
    3: "ERR_STATE",
    4: "ERR_STORAGE",
    5: "ERR_INVALID",
    6: "ERR_VERSION",
    7: "ERR_ACTIVATE",
}


class ControlError(Exception):
    pass


def find_control_path(vid: int, pid: int) -> str:
    """Return the hidraw path of the vendor (0xFF00) control interface."""
    for d in hid.enumerate(vid, pid):
        if d.get("usage_page") == CONTROL_USAGE_PAGE:
            return d["path"]
    raise ControlError(
        f"no control interface (usage page 0x{CONTROL_USAGE_PAGE:04x}) on "
        f"{vid:04x}:{pid:04x} — is the node plugged in and running "
        "CONFIG_REMAPPR_CONTROL_USB?"
    )


class Control:
    def __init__(self, vid: int, pid: int):
        self._dev = hid.device()
        self._dev.open_path(find_control_path(vid, pid))
        self._seq = 0

    def close(self) -> None:
        self._dev.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def request(self, cmd: int, arg: bytes = b"") -> tuple[int, bytes]:
        """Send one command, return (status, data). Raises on transport error."""
        self._seq = (self._seq + 1) & 0xFF
        frame = struct.pack("<BBH", cmd, self._seq, len(arg)) + arg
        if len(frame) > REPORT_LEN:
            raise ControlError(f"frame {len(frame)} B exceeds report {REPORT_LEN} B")
        frame = frame.ljust(REPORT_LEN, b"\x00")

        # hidapi: prepend report ID 0 (the descriptor has no report ID).
        self._dev.write(b"\x00" + frame)

        # Unsolicited event frames may interleave; skip them until the response
        # to this request (matching cmd + seq) arrives.
        for _ in range(64):
            resp = self._dev.read(REPORT_LEN, timeout_ms=1000)
            if not resp:
                raise ControlError(f"no response to cmd 0x{cmd:02x} (timeout)")
            resp = bytes(resp)
            if resp[0] == EVENT_TAG:
                continue
            if len(resp) < RESP_HDR_LEN:
                raise ControlError(f"short response ({len(resp)} B)")

            r_cmd, r_seq, status, _pad, dlen = struct.unpack(
                "<BBBBH", resp[:RESP_HDR_LEN])
            if r_cmd != cmd or r_seq != self._seq:
                raise ControlError(
                    f"response mismatch: sent cmd 0x{cmd:02x} seq {self._seq}, "
                    f"got cmd 0x{r_cmd:02x} seq {r_seq}"
                )
            return status, resp[RESP_HDR_LEN:RESP_HDR_LEN + dlen]

        raise ControlError(f"only event frames received for cmd 0x{cmd:02x}")

    def read_report(self, timeout_ms: int = 1000) -> bytes:
        """Read one raw HID report (response or event), or b'' on timeout."""
        return bytes(self._dev.read(REPORT_LEN, timeout_ms=timeout_ms))

    def expect_ok(self, cmd: int, arg: bytes = b"") -> bytes:
        status, data = self.request(cmd, arg)
        if status != 0:
            raise ControlError(
                f"cmd 0x{cmd:02x} -> {STATUS_NAMES.get(status, status)}"
            )
        return data


def cmd_info(ctrl: Control) -> None:
    data = ctrl.expect_ok(CMD_GET_DEVICE_INFO)
    if len(data) < 16:
        raise ControlError(f"device-info payload too short ({len(data)} B)")
    # Layout (h_device_info): proto_min/max, schema (u16 x3), fw major/minor/
    # patch (u8 x3), hw_rev (u16), has_active (u8), cfg_version (u32). No pad.
    (proto_min, proto_max, schema, fw_major, fw_minor, fw_patch, hw_rev,
     has_active, cfg_ver) = struct.unpack("<HHHBBBHBI", data[:16])
    print(f"  proto range   : {proto_min}..{proto_max}")
    print(f"  schema version: {schema}")
    print(f"  firmware      : {fw_major}.{fw_minor}.{fw_patch}")
    print(f"  hw revision   : {hw_rev}")
    print(f"  active config : {'yes' if has_active else 'no'} (version {cfg_ver})")


def cmd_schema(ctrl: Control) -> None:
    data = ctrl.expect_ok(CMD_GET_SCHEMA_VERSION)
    (schema,) = struct.unpack("<H", data[:2])
    print(f"  schema version: {schema}")


def decode_input_event(rec: bytes) -> dict:
    """Decode a 6-byte node_proto INPUT_EVENT record (see lib/node_proto)."""
    if len(rec) < 6:
        raise ControlError(f"input event record too short ({len(rec)} B)")
    b0 = rec[0]
    return {
        "kind": b0 >> 4,
        "pressed": bool(b0 & 0x08),
        "seq": b0 & 0x07,
        "src": rec[1],
        "input_id": rec[2] | (rec[3] << 8),
        "timestamp": rec[4] | (rec[5] << 8),
    }


def print_event(report: bytes) -> None:
    """Pretty-print one event frame (tag | event_id | u16 len | payload)."""
    if len(report) < EVENT_HDR_LEN:
        return
    event_id, length = report[1], report[2] | (report[3] << 8)
    payload = report[EVENT_HDR_LEN:EVENT_HDR_LEN + length]
    if event_id == EVT_INPUT:
        ev = decode_input_event(payload)
        kind = INPUT_KIND_NAMES.get(ev["kind"], f"0x{ev['kind']:x}")
        edge = "down" if ev["pressed"] else "up  "
        print(f"  input  {kind:<7} id={ev['input_id']:<4} {edge} "
              f"src={ev['src']} seq={ev['seq']} t={ev['timestamp']}")
    else:
        print(f"  event  id=0x{event_id:02x} ({length} B): {payload.hex()}")


def cmd_monitor(ctrl: Control) -> None:
    print("  monitoring input events (Ctrl-C to stop)...")
    try:
        while True:
            report = ctrl.read_report(timeout_ms=1000)
            if report and report[0] == EVENT_TAG:
                print_event(report)
    except KeyboardInterrupt:
        print("\n  stopped")


def cmd_push(ctrl: Control, blob_path: str) -> None:
    with open(blob_path, "rb") as f:
        blob = f.read()
    print(f"  pushing {len(blob)} B from {blob_path}")
    ctrl.expect_ok(CMD_WRITE_CONFIG_BEGIN)

    # Each CHUNK arg rides one report: REPORT_LEN - REQ_HDR_LEN bytes max.
    chunk_max = REPORT_LEN - REQ_HDR_LEN
    for off in range(0, len(blob), chunk_max):
        ctrl.expect_ok(CMD_WRITE_CONFIG_CHUNK, blob[off:off + chunk_max])
    ctrl.expect_ok(CMD_VALIDATE_CONFIG)
    ctrl.expect_ok(CMD_COMMIT_CONFIG)
    print("  committed + activated")


def main() -> int:
    p = argparse.ArgumentParser(description="Remappr control protocol host CLI")
    p.add_argument("--vid", type=lambda x: int(x, 0), default=REMAPPR_VID)
    p.add_argument("--pid", type=lambda x: int(x, 0), default=KEYBOARD_PID)
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info", help="GET_DEVICE_INFO")
    sub.add_parser("schema", help="GET_SCHEMA_VERSION")
    sub.add_parser("monitor", help="stream live input events (Ctrl-C to stop)")
    push = sub.add_parser("push", help="write + validate + commit a config blob")
    push.add_argument("blob", help="path to a binary config blob")
    args = p.parse_args()

    try:
        with Control(args.vid, args.pid) as ctrl:
            if args.cmd == "info":
                cmd_info(ctrl)
            elif args.cmd == "schema":
                cmd_schema(ctrl)
            elif args.cmd == "monitor":
                cmd_monitor(ctrl)
            elif args.cmd == "push":
                cmd_push(ctrl, args.blob)
    except (ControlError, OSError) as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
