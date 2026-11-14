#!/usr/bin/env python3
"""Remappr control protocol host CLI (vendor HID transport, architecture §18/§29).

Talks to a keyboard_node over its vendor-defined HID interface (usage page
0xFF00) — the driverless control channel the Remappr app uses. This is the M12
milestone-1 bring-up tool: prove GET_DEVICE_INFO round-trips, then exercise the
config push/commit path.

Frame layout (little-endian), see include/remappr/control.h:
    request  : u8 cmd | u8 seq | u16 arg_len | arg[arg_len]
    response : u8 cmd | u8 seq | u8 status | u8 _pad | u16 data_len | data[]

On Linux it reads /dev/hidraw directly (access to a 0x1209 device may need a
udev rule); elsewhere it needs `hidapi` (pip install hidapi). Wire constants
and reply parsers live in remappr_proto.py, the transport and the §19 session
in remappr_link.py.

Usage:
    python3 control_cli.py info                 # GET_DEVICE_INFO
    python3 control_cli.py schema               # GET_SCHEMA_VERSION
    python3 control_cli.py push <blob_file>     # write + validate + commit a blob
    python3 control_cli.py --pid 0x0001 info
"""

import argparse
import json
import os
import struct
import subprocess
import sys
import tempfile
import time

from remappr_link import (  # noqa: F401 — bench scripts use cc.find_control_hidraw
    SEAL_PLAIN_DIRECT, SEAL_PLAIN_RELAY, STATUS_ERR_AUTH, WANT_DONGLE, WANT_NODE, Link,
    Session, Want, find_control_hidraw, load_host_key, open_link)
from remappr_proto import (
    LIMITS_CAPACITY_SATURATED,
    STATUS_ERR_STATE,
    CMD_COMMIT_CONFIG,
    CMD_GET_CLUSTER_DIAG,
    CMD_GET_DEVICE_INFO,
    CMD_GET_DIAGNOSTICS,
    CMD_GET_ERROR_COUNTERS,
    CMD_GET_LIMITS,
    CMD_GET_LINK_LIMITS,
    CMD_GET_PERSONALITY_MAP,
    CMD_GET_RATE_LIMITS,
    CMD_GET_SCHEMA_VERSION,
    CMD_SET_REPORT_RATE,
    CMD_SUBSCRIBE_EVENTS,
    CMD_UNPAIR_RADIO,
    CMD_UNSUBSCRIBE,
    CMD_VALIDATE_CONFIG,
    CMD_WRITE_CONFIG_BEGIN,
    CMD_WRITE_CONFIG_CHUNK,
    DIAG_LINK_NAMES,
    DIAG_POOL_NAMES,
    DONGLE_CHANGE_CHANNELS,
    DONGLE_CLEAR_ALL_BONDS,
    DONGLE_ENTER_BOOTLOADER,
    DONGLE_ENTER_BOOTLOADER_ARG,
    DONGLE_FORGET_NODE,
    DONGLE_GET_LINK_STATS,
    DONGLE_GET_MASTER,
    DONGLE_GET_NODE_INFO,
    DONGLE_GET_PIPE_TABLE,
    DONGLE_LIST_NODES,
    DONGLE_OPEN_PAIR_WINDOW,
    DONGLE_SET_NKRO,
    ERR_F_RELAY_VALID,
    EVENT_HDR_LEN,
    EVENT_TAG,
    EVT_CLASS_ROLE,
    EVT_INPUT,
    EVT_ROLE,
    HOST_CLEAR,
    HOST_DATA_MAX,
    HOST_GET_KEYS,
    HOST_INT,
    HOST_KEYS,
    HOST_SET_VALUE,
    HOST_TEXT,
    HOST_TIME,
    INPUT_CLASS_NAMES,
    INPUT_FORM_NAMES,
    INPUT_GET_INPUT_LAYOUT,
    INPUT_KIND_NAMES,
    INPUT_POSITION_NONE,
    INPUT_SHAPE_NAMES,
    JOY_AXIS_IDS,
    JOY_AXIS_NAMES,
    JOY_CALIBRATE,
    JOY_CAL_ALL,
    JOY_CAL_FLAG_UNDO,
    JOY_CAL_STEPS,
    JOY_CURVE_NAMES,
    JOY_FLAG_INVERT,
    JOY_FLAG_RADIAL,
    JOY_GET_AXIS_CONFIG,
    JOY_GET_AXIS_STATE,
    JOY_HAT_NAMES,
    JOY_SET_AXIS_MAP,
    JOY_SET_DEADZONE,
    KBD_GET_KEYMAP_BOUNDS,
    KBD_GET_KEY_LAYOUT,
    KBD_GET_UNICODE_MODE,
    KBD_SET_UNICODE_MODE,
    LIGHT_HAPTIC_PULSE,
    LIGHT_SET_DISPLAY,
    LIMITS_FEATURE_BITS,
    LINK_PROFILE_KNOBS,
    MOUSE_GET_MOTION_CONFIG,
    MOUSE_SET_ACCEL_PROFILE,
    MOUSE_SET_DPI,
    MOUSE_SET_SCROLL_MODE,
    NODE_REC_LEN,
    NS_COMMON,
    NS_DONGLE,
    NS_HOST,
    NS_INPUT,
    NS_JOYSTICK,
    NS_KEYBOARD,
    NS_LIGHTING,
    NS_MOUSE,
    NS_SENSOR,
    PERSONALITY_JOYSTICK,
    PERSONALITY_KEYBOARD,
    PERSONALITY_MOUSE,
    PERSONALITY_NAMES,
    RADIO_DEVICE_TYPE_NAMES,
    RELAY_READ_RETRIES,
    RELAY_STAT_NAMES,
    REMAPPR_VID,
    REPORT_LEN,
    REQ_HDR_LEN,
    ROLE_NAMES,
    SENSOR_CH_ALL,
    SENSOR_CLASS_NAMES,
    SENSOR_FLAG_ADVANCED,
    SENSOR_FLAG_PERSONALITY,
    SENSOR_FLAG_PER_CHANNEL,
    SENSOR_GET_METRICS,
    SENSOR_GET_PROCEDURE,
    SENSOR_GET_PROCEDURE_RESULT,
    SENSOR_GET_PROCEDURE_STATUS,
    SENSOR_GET_SENSORS,
    SENSOR_GET_SETTING,
    SENSOR_METRIC_NAMES,
    SENSOR_PROC_IDS,
    SENSOR_RUN_PROCEDURE,
    SENSOR_SETTING_IDS,
    SENSOR_SETTING_NAMES,
    SENSOR_SET_SETTING,
    SENSOR_STATE_NAMES,
    SENSOR_STEPS,
    SENSOR_TYPE_NAMES,
    SENSOR_UNIT_NAMES,
    UCH_FLAG_EVENT,
    UCH_LEN,
    UNICODE_MODE_NAMES,
    UNIVERSAL_TAG,
    ControlError,
    FragmentLost,
    decode_input_event,
    decode_node_record,
    enum_name,
    hw_cap_names,
    hw_caps_of,
    parse_input_layout_page,
    StatusError,
    parse_joy_config,
    parse_limits,
    parse_joy_state,
    parse_joy_suggest,
    parse_sensor_status,
    parse_sensors,
    parse_setting,
    sensor_name,
    UCH_VERSION as UCH_VERSION,
)

# The bench scripts and older callers open a device as control_cli.Control.
Control = Link


def cmd_info(ctrl: Control) -> None:
    # The v1 bootstrap is the legacy flat GET_DEVICE_INFO. A dongle has no
    # on-board legacy dispatcher (it drops non-0xE2 frames), so fall back to the
    # universal COMMON discovery verb addressed to the device itself (target 0,
    # §7.2) — the dongle then answers as a ROLE_DONGLE device.
    try:
        data = ctrl.expect_ok(CMD_GET_DEVICE_INFO)
    except ControlError:
        data = ctrl.universal_ok(NS_COMMON, CMD_GET_DEVICE_INFO, 0)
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
    # On a proto-v2 device, surface role/personality (§7.2) so a dongle is
    # recognizable from `info` alone. Optional — absent on older firmware.
    if proto_max >= 2:
        try:
            pm = ctrl.universal_ok(NS_COMMON, CMD_GET_PERSONALITY_MAP, 0)
        except ControlError:
            return
        if len(pm) >= 2:
            print(f"  role          : {ROLE_NAMES.get(pm[0], pm[0])}")
            print(f"  personality   : "
                  f"{PERSONALITY_NAMES.get(pm[1], pm[1])}")
        caps = hw_caps_of(pm)
        if caps is not None:
            print(f"  hardware      : {hw_cap_names(caps)} (0x{caps:08x})")


def cmd_schema(ctrl: Control) -> None:
    data = ctrl.expect_ok(CMD_GET_SCHEMA_VERSION)
    (schema,) = struct.unpack("<H", data[:2])
    print(f"  schema version: {schema}")


def cmd_limits(ctrl: Control, short_id: int = 0) -> None:
    # COMMON GET_LIMITS (§7.4). Works on a node, relayed, and on the dongle's own
    # identity (the dongle reports feature_bitmask 0).
    lim = parse_limits(ctrl.read(NS_COMMON, CMD_GET_LIMITS, short_id))
    print(f"  max_unsealed_chunk : {lim['max_unsealed_chunk']} B")
    print(f"  max_sealed_chunk   : {lim['max_sealed_chunk']} B")
    print(f"  transport_frame_cap: {lim['frame_cap']} B")
    print(f"  blob_align         : {lim['blob_align']} B")
    print(f"  max_config_bytes   : {lim['max_config_bytes']}")
    print(f"  max_outstanding    : {lim['max_outstanding']}")
    print(f"  supports_frag      : {'yes' if lim['supports_frag'] else 'no'}")
    # feature_bitmask is Phase-2+; a 12-byte payload (older firmware) means 0.
    features = lim["features"]
    if features is not None:
        names = [name for bit, name in LIMITS_FEATURE_BITS if features & bit]
        known = 0
        for bit, _ in LIMITS_FEATURE_BITS:
            known |= bit
        unknown = features & ~known
        summary = f"[{', '.join(names)}]" if names else "(none)"
        if unknown:
            summary += f" +unknown 0x{unknown:08x}"
        print(f"  feature_bitmask    : 0x{features:08x} {summary}")
    else:
        print("  feature_bitmask    : absent (pre-Phase-2 firmware)")


def cmd_link_limits(ctrl: Control) -> None:
    # COMMON GET_LINK_LIMITS (§8, N6): the firmware-owned link-profile knob
    # ranges, so a profile UI never offers an out-of-range value. Payload:
    # [u8 count] then count x { u32 min, u32 max } LE in knob-id order.
    data = ctrl.universal_ok(NS_COMMON, CMD_GET_LINK_LIMITS, 0)
    if len(data) < 1:
        raise ControlError("link-limits payload empty")
    count = data[0]
    need = 1 + count * 8
    if len(data) < need:
        raise ControlError(
            f"link-limits payload too short ({len(data)} B, need {need})")
    print(f"  link-profile knobs : {count}")
    for i in range(count):
        lo, hi = struct.unpack_from("<II", data, 1 + i * 8)
        name = LINK_PROFILE_KNOBS[i] if i < len(LINK_PROFILE_KNOBS) else f"knob{i}"
        print(f"  {name:<24}: {lo} .. {hi}")




def _print_node(n: dict) -> None:
    batt = "?" if n["battery"] == 0xFF else f"{n['battery']}%"
    if n["charging"]:
        batt += "+chg"
    # device_id_tail is all-zero for a legacy bond (pre-device-id node); a real id
    # that stays constant across an unpair -> re-pair confirms pipe reuse worked.
    dev_id = n["device_id_tail"]
    print(f"  short_id 0x{n['short_id']:04x}  pipe {n['pipe']}  "
          f"personality {PERSONALITY_NAMES.get(n['personality'], hex(n['personality']))}  "
          f"{'online' if n['online'] else 'offline'}"
          f"{' bonded' if n['bonded'] else ''}"
          f"{' secured' if n['secured'] else ''}"
          f"{' MASTER' if n['master'] else ''}  "
          f"hop={n['hop_count']} rssi={n['rssi']} batt={batt} "
          f"role=0x{n['node_role']:02x} dev_id={dev_id}")


def cmd_list_nodes(ctrl: Control) -> None:
    data = ctrl.universal_ok(NS_DONGLE, DONGLE_LIST_NODES)
    if not data:
        print("  no bonded nodes")
        return
    rec = NODE_REC_LEN
    for off in range(0, len(data) - rec + 1, rec):
        _print_node(decode_node_record(data[off:off + rec]))


def cmd_node_info(ctrl: Control, short_id: int) -> None:
    data = ctrl.universal_ok(NS_DONGLE, DONGLE_GET_NODE_INFO, 0,
                             struct.pack("<H", short_id))
    _print_node(decode_node_record(data[:NODE_REC_LEN]))


def cmd_get_master(ctrl: Control) -> None:
    """DONGLE.GET_MASTER — print the record of the topology master node (§5), or
    a notice when none is known (only v2/legacy nodes, which carry no role)."""
    try:
        data = ctrl.universal_ok(NS_DONGLE, DONGLE_GET_MASTER)
    except StatusError as e:
        # The dongle answers ERR_STATE when no bonded node reported a MAIN
        # election bit (none yet, or only v2/legacy nodes); never an empty reply.
        if e.status != STATUS_ERR_STATE:
            raise
        print("  no master node")
        return
    _print_node(decode_node_record(data[:NODE_REC_LEN]))


def cmd_pair_window(ctrl: Control, close: bool) -> None:
    """DONGLE.OPEN_PAIR_WINDOW — remotely open/close the §17 pairing window
    (button-equivalent over USB; ERR_STATE means all 7 pipes are bonded)."""
    arg = bytes([0 if close else 1])
    data = ctrl.universal_ok(NS_DONGLE, DONGLE_OPEN_PAIR_WINDOW, 0, arg)
    state = data[0] if data else (0 if close else 1)
    print(f"  pairing window: {'open' if state else 'closed'}")


def cmd_forget(ctrl: Control, short_id: int) -> None:
    """DONGLE.FORGET_NODE — unbond a node by short_id (clears the stale bond)."""
    ctrl.universal_ok(NS_DONGLE, DONGLE_FORGET_NODE, 0,
                      struct.pack("<H", short_id))
    print(f"  forgot node 0x{short_id:04x}")


def cmd_unpair(ctrl: Control, short_id: int = 0) -> None:
    """COMMON.UNPAIR_RADIO — tell a node to forget its bonded dongle and re-arm
    for a fresh pair (P1 node re-pair). The verb is mutating + owner-sealed, so
    this plaintext bring-up tool can only drive it on a no-auth node; an auth
    node answers ERR_AUTH (drive it from the app's sealed §19 session instead)."""
    ctrl.mutate(NS_COMMON, CMD_UNPAIR_RADIO, short_id)
    where = f"node 0x{short_id:04x}" if short_id else "attached node"
    print(f"  {where}: unpaired — bond forgotten, re-armed for a fresh pair")


def cmd_clear_bonds(ctrl: Control) -> None:
    """DONGLE.CLEAR_ALL_BONDS — wipe the whole bond table (pipes 1..7), in RAM and
    at rest. Recovers a dongle whose pipes are full of stale/incomplete bonds
    (esp. short_id-0 entries that FORGET_NODE cannot remove), so the pairing
    window can open again."""
    data = ctrl.universal_ok(NS_DONGLE, DONGLE_CLEAR_ALL_BONDS)
    cleared = data[0] if data else 0
    print(f"  cleared {cleared} bonded pipe(s) — bond table is now empty")


def cmd_nkro(ctrl: Control, mode: str | None) -> None:
    """DONGLE.SET_NKRO — route relayed keystrokes out the dongle's NKRO
    interface (on) or the BIOS-safe boot 6KRO interface (off, the default).
    No mode argument queries the current state. Persists across reboots."""
    arg = b"" if mode is None else bytes([1 if mode == "on" else 0])
    data = ctrl.universal_ok(NS_DONGLE, DONGLE_SET_NKRO, 0, arg)
    state = data[0] if data else 0
    print(f"  dongle keyboard routing: {'NKRO' if state else 'boot 6KRO'}")


# pattern-check: skip — flat cmd_* CLI handler (decode + print), same idiom as
# every other subcommand in this tool; no abstraction warranted.
def cmd_link_stats(ctrl: Control) -> None:
    """DONGLE.GET_LINK_STATS — the §16 hop map with its live per-channel PER
    window: header {version, map_count, map_gen, pool_count, window, fail_pct,
    flags} then one {channel, last_fail_pct, ok, fail} record per active map
    slot. The map changes only through change-channels; flags bit0 = such a
    change is still rolling out; last_fail_pct 0xFF = no full window yet."""
    data = ctrl.universal_ok(NS_DONGLE, DONGLE_GET_LINK_STATS)
    if len(data) < 8:
        raise ControlError(f"link-stats header too short ({len(data)} B)")
    version, count, gen, pool, window, fail_pct, flags = struct.unpack(
        "<BBBBHBB", data[:8])
    if version != 1:
        raise ControlError(f"unknown link-stats version {version}")
    if len(data) < 8 + count * 6:
        raise ControlError(
            f"link-stats truncated: {len(data)} B for {count} channels")
    rolling = ", change rolling out" if flags & 0x01 else ""
    print(f"  channel map: {count} active, generation {gen}, "
          f"{pool} pool candidate(s){rolling}")
    print(f"  PER window : {window} samples, bad at >{fail_pct}% fail")
    print("    slot  channel           ok    fail    now   last")
    for i in range(count):
        ch, last, ok, fail = struct.unpack("<BBHH", data[8 + i * 6:14 + i * 6])
        total = ok + fail
        pct = f"{100 * fail / total:5.1f}%" if total else "    —"
        verdict = "    —" if last == 0xFF else f"{last:>4}%"
        bad = "  BAD" if last != 0xFF and last > fail_pct else ""
        print(f"    {i:>4}  {ch:>4} ({2400 + ch} MHz)  {ok:>5}  {fail:>5}  {pct}  {verdict}{bad}")


# pattern-check: skip — flat cmd_* CLI handler (encode + print), same idiom as
# every other subcommand in this tool; no abstraction warranted.
def cmd_change_channels(ctrl: Control, channels: list[int]) -> None:
    """DONGLE.CHANGE_CHANNELS — no channels: replace the ones whose last PER
    window failed; else the explicit map (as many channels as the map holds,
    each a map or pool channel). Rolled out one slot every few hop cycles."""
    arg = bytes([0]) if not channels else bytes([1, len(channels), *channels])
    data = ctrl.universal_ok(NS_DONGLE, DONGLE_CHANGE_CHANNELS, 0, arg)
    if len(data) < 4 or data[0] != 1:
        raise ControlError(f"unexpected change-channels reply {data.hex()}")
    planned, gen, count = data[1], data[2], data[3]
    new_map = list(data[4:4 + count])
    if planned == 0:
        print(f"  nothing to change; map stays {new_map}")
        return
    print(f"  {planned} slot(s) changing, one at a time; map -> {new_map} "
          f"(generation {gen} when done)")


# pattern-check: skip — flat cmd_* CLI handler (decode + print), same idiom as
# every other subcommand in this tool; no abstraction warranted.
def cmd_pipe_table(ctrl: Control) -> None:
    """DONGLE.GET_PIPE_TABLE — the raw radio pipe table, every pipe 1..7
    bonded or not, plus the pair-window state: the diagnosis view behind
    list-nodes (incomplete bonds, stuck pairing reservations, §6.4 leases)."""
    data = ctrl.universal_ok(NS_DONGLE, DONGLE_GET_PIPE_TABLE)
    if len(data) < 4:
        raise ControlError(f"pipe-table header too short ({len(data)} B)")
    version, count, pair_window, pair_pipe = struct.unpack("<BBBB", data[:4])
    if version != 1:
        raise ControlError(f"unknown pipe-table version {version}")
    if len(data) < 4 + count * 8:
        raise ControlError(
            f"pipe-table truncated: {len(data)} B for {count} pipes")
    reserved = f", pipe {pair_pipe} reserved" if pair_pipe else ""
    print(f"  pair window: {'OPEN' if pair_window else 'closed'}{reserved}")
    print("    pipe  short_id  type         role  flags                       owner  hops")
    for i in range(count):
        pipe, flags, sid, dtype, role, owner, hops = struct.unpack(
            "<BBHBBBB", data[4 + i * 8:12 + i * 8])
        fl = ",".join(name for bit, name in (
            (0x01, "bonded"), (0x02, "session"), (0x04, "online"),
            (0x08, "id"), (0x10, "leased")) if flags & bit) or "-"
        own = {0: "USB", 1: "BLE"}.get(owner, "-" if owner == 0xFF else str(owner))
        tname = RADIO_DEVICE_TYPE_NAMES.get(dtype, str(dtype))
        print(f"    {pipe:>4}  0x{sid:04x}    {tname:<11}  {role:>4}  "
              f"{fl:<26}  {own:>5}  {hops:>4}")


# ---- update-dongle: DONGLE.ENTER_BOOTLOADER + the board's own USB DFU ----------
# The nRF52840 Dongle keeps Nordic's factory bootloader: nrfutil loads a package
# into it once the dongle has rebooted into it (no RESET press needed).

DFU_APPEAR_TIMEOUT_S = 15.0
DONGLE_RETURN_TIMEOUT_S = 20.0


def _nrfutil(*args: str) -> subprocess.CompletedProcess:
    try:
        return subprocess.run(["nrfutil", *args], capture_output=True,
                              text=True, check=False)
    except FileNotFoundError as e:
        raise ControlError("nrfutil not found on PATH") from e


def _dfu_package(firmware: str, workdir: str) -> str:
    """A DFU .zip for the Nordic bootloader: @p firmware itself, or one built
    from an application .hex (unsigned — the factory Open Bootloader takes it)."""
    if firmware.endswith(".zip"):
        return firmware
    pkg = os.path.join(workdir, "dongle_dfu.zip")
    r = _nrfutil("nrf5sdk-tools", "pkg", "generate", "--application", firmware,
                 "--application-version", "1", "--hw-version", "52",
                 "--sd-req", "0x00", pkg)
    if r.returncode != 0:
        raise ControlError(f"packaging {firmware} failed: {r.stderr.strip()}")
    return pkg


def _dfu_serials() -> list[str]:
    """Serial numbers of the devices sitting in a Nordic DFU bootloader."""
    r = _nrfutil("device", "list", "--json")
    serials = []
    for line in r.stdout.splitlines():
        msg = json.loads(line) if line.startswith("{") else {}
        result = (msg.get("data") or {}).get("data") or {}
        for dev in result.get("devices", []):
            if dev.get("traits", {}).get("nordicDfu"):
                serials.append(dev["serialNumber"])
    return serials


def _wait_dfu_serial(want: str | None) -> str:
    deadline = time.monotonic() + DFU_APPEAR_TIMEOUT_S
    while time.monotonic() < deadline:
        found = _dfu_serials()
        if want is not None and want in found:
            return want
        if want is None and len(found) == 1:
            return found[0]
        if want is None and len(found) > 1:
            raise ControlError(f"several devices in DFU ({', '.join(found)}): "
                               "pick one with --serial")
        time.sleep(0.5)
    raise ControlError("the dongle did not show up in its bootloader")


def _wait_dongle_back(vid: int) -> None:
    deadline = time.monotonic() + DONGLE_RETURN_TIMEOUT_S
    while time.monotonic() < deadline:
        try:
            with open_link(WANT_DONGLE, vid) as ctrl:
                cmd_info(ctrl)
                return
        except (ControlError, OSError):
            time.sleep(0.5)
    raise ControlError("the dongle did not come back after the update")


# pattern-check: skip — flat cmd_* CLI handler: one linear flow over the helpers
# above, same idiom as every other subcommand in this tool.
def cmd_update_dongle(vid: int, pid: int | None, hidraw: str | None,
                      firmware: str, serial: str | None) -> None:
    """Load @p firmware (.zip DFU package or application .hex) into the dongle:
    DONGLE.ENTER_BOOTLOADER, then nrfutil over the bootloader's USB DFU, then wait
    for the dongle to come back and print its device info."""
    with tempfile.TemporaryDirectory() as workdir:
        pkg = _dfu_package(firmware, workdir)
        with open_link(WANT_DONGLE, vid, pid, hidraw) as ctrl:
            ctrl.universal_ok(NS_DONGLE, DONGLE_ENTER_BOOTLOADER, 0,
                              DONGLE_ENTER_BOOTLOADER_ARG)
        print("  dongle rebooting into its bootloader")
        sn = _wait_dfu_serial(serial)
        print(f"  bootloader up ({sn}); loading {os.path.basename(pkg)}")
        r = _nrfutil("device", "program", "--firmware", pkg,
                     "--serial-number", sn, "--traits", "nordicDfu")
        if r.returncode != 0:
            raise ControlError(f"nrfutil program failed: {r.stderr.strip()}")
    _wait_dongle_back(vid)


# pattern-check: skip — flat cmd_* CLI handlers (encode + print), same idiom as
# every other subcommand in this tool; no abstraction warranted.
def cmd_haptic(ctrl: Control, effect: int, intensity: int, duration: int,
               short_id: int = 0) -> None:
    """LIGHTING.HAPTIC_PULSE — fire a haptic effect cluster-wide (§7/§18)."""
    arg = struct.pack("<BBH", effect, intensity, duration)
    ctrl.mutate(NS_LIGHTING, LIGHT_HAPTIC_PULSE, short_id, arg)
    print(f"  haptic effect {effect} fired "
          f"(intensity {intensity}, duration {duration} ms)")


def cmd_display(ctrl: Control, slot: int, text: str, clear: bool, invert: bool,
                short_id: int = 0) -> None:
    """LIGHTING.SET_DISPLAY — push one OLED slot cluster-wide (§7/§18)."""
    raw = text.encode()
    if len(raw) > 30:
        raise ControlError(f"text too long ({len(raw)} B, max 30)")
    flags = (1 if clear else 0) | (2 if invert else 0)
    arg = struct.pack("<BBB", slot, flags, len(raw)) + raw
    ctrl.mutate(NS_LIGHTING, LIGHT_SET_DISPLAY, short_id, arg)
    print(f"  display slot {slot} <- {text!r}"
          f"{' (clear)' if clear else ''}{' (invert)' if invert else ''}")


# pattern-check: skip — flat cmd_* CLI handlers, same idiom as every other
# subcommand in this tool; no abstraction warranted.
def cmd_mouse_config(ctrl: Control, short_id: int = 0) -> None:
    """MOUSE.GET_MOTION_CONFIG — the pointer device's DPI range + current
    DPI / acceleration profile / scroll mode (§5.4)."""
    data = ctrl.read(NS_MOUSE, MOUSE_GET_MOTION_CONFIG, short_id)
    if len(data) < 12:
        raise ControlError(f"motion-config payload too short ({len(data)} B)")
    version, _r, dmin, dmax, step, dpi, accel, scroll = struct.unpack(
        "<BBHHHHBB", data[:12])
    if version != 1:
        raise ControlError(f"unknown motion-config version {version}")
    print(f"  dpi          : {dpi} (range {dmin}..{dmax}, step {step})")
    print(f"  accel profile: {accel}")
    print(f"  scroll mode  : {scroll}")


def cmd_mouse_set(ctrl: Control, verb: int, arg: bytes, label: str,
                  short_id: int = 0) -> None:
    """One MOUSE setter (SET_DPI / SET_ACCEL_PROFILE / SET_SCROLL_MODE)."""
    ctrl.mutate(NS_MOUSE, verb, short_id, arg)
    print(f"  {label} set")










def cmd_joy_cal(ctrl: Control, which: int, step: str, short_id: int = 0) -> None:
    """JOYSTICK.CALIBRATE one step; FINISH prints the deadzones the capture
    suggests (input-layout plan §4). @p short_id: a joystick behind the dongle."""
    data = ctrl.mutate(NS_JOYSTICK, JOY_CALIBRATE, short_id,
                       bytes([which, JOY_CAL_STEPS[step]]))
    name = "all" if which == JOY_CAL_ALL else str(which)
    print(f"  calibrate {name}: {step}")
    for i, (inner, outer) in enumerate(parse_joy_suggest(data)):
        show = lambda v: "-" if v is None else f"{v}%"  # noqa: E731
        print(f"  input {i}: suggested deadzone inner {show(inner)}, "
              f"outer {show(outer)}")


def _joy_axis_name(out: int) -> str:
    return JOY_AXIS_NAMES[out] if out < len(JOY_AXIS_NAMES) else "off"


def cmd_joy_state(ctrl: Control, short_id: int = 0) -> None:
    """JOYSTICK.GET_AXIS_STATE — each analog input's raw count and the value
    it puts on its axis, the buttons and the hat."""
    st = parse_joy_state(ctrl.read(
        NS_JOYSTICK, JOY_GET_AXIS_STATE, short_id))
    for i, (raw, value) in enumerate(st["inputs"]):
        print(f"  input {i}: raw {raw:5d}  value {value:6d}")
    pressed = [str(b + 1) for b in range(32) if st["buttons"] >> b & 1]
    print(f"  buttons: {' '.join(pressed) or '-'}")
    print(f"  hat    : {enum_name(JOY_HAT_NAMES, st['hat'])}")


def cmd_joy_config(ctrl: Control, short_id: int = 0) -> None:
    """JOYSTICK.GET_AXIS_CONFIG — each analog input's axis, curve, deadzones
    and calibration."""
    cfg = parse_joy_config(ctrl.read(
        NS_JOYSTICK, JOY_GET_AXIS_CONFIG, short_id))
    print(f"  hat: {cfg['hat_ways']}-way")
    for i, a in enumerate(cfg["axes"]):
        inv = " inverted" if a["flags"] & JOY_FLAG_INVERT else ""
        radial = " radial" if a["flags"] & JOY_FLAG_RADIAL else ""
        noise = f", noise filter {a['fuzz']}" if "fuzz" in a else ""
        undo = " (undo available)" if a.get("cal_flags", 0) & JOY_CAL_FLAG_UNDO else ""
        print(f"  input {i}: -> {_joy_axis_name(a['out'])}{inv}{radial}, "
              f"{enum_name(JOY_CURVE_NAMES, a['curve'])}, deadzone "
              f"{a['inner']}%/{a['outer']}%, cal {a['min']}..{a['centre']}.."
              f"{a['max']}{noise}{undo}")










def _sensor_setting_id(name: str) -> int:
    return SENSOR_SETTING_IDS[name] if name in SENSOR_SETTING_IDS else int(name, 0)


def _sensor_settings(ctrl: Control, sensor: int, count: int, short_id: int,
                     ch: int = 0) -> list[dict]:
    arg = (lambda pos: bytes([sensor, pos, ch])) if ch else (lambda pos: bytes([sensor, pos]))
    return [parse_setting(ctrl.read(NS_SENSOR, SENSOR_GET_SETTING, short_id,
                                    arg(pos)))
            for pos in range(count)]


def _part_ns1(ctrl: Control, short_id: int) -> bool:
    """Does the device speak PART ns_version 1 (channel bytes)?"""
    _, recs = parse_sensors(ctrl.read(NS_SENSOR, SENSOR_GET_SENSORS, short_id,
                                      bytes([0])))
    return bool(recs) and recs[0]["ns1"]


def _show_setting(s: dict) -> str:
    label = SENSOR_SETTING_NAMES.get(s["id"], f"0x{s['id']:02x}")
    unit = SENSOR_UNIT_NAMES.get(s["unit"], "")
    tags = [t for t, bit in (("advanced", SENSOR_FLAG_ADVANCED),
                             ("personality", SENSOR_FLAG_PERSONALITY),
                             ("per channel", SENSOR_FLAG_PER_CHANNEL))
            if s["flags"] & bit]
    if s["type"] == 2:
        rng = f"{s['min']}..{s['max']} step {s['step']}{unit}"
    elif s["type"] == 3:
        rng = "options " + ", ".join(
            f"{o}{'*' if s['gated'] >> i & 1 else ''}" for i, o in enumerate(s["options"]))
    else:
        rng = "on/off"
    extra = f"  ({', '.join(tags)})" if tags else ""
    return (f"{label:<20} {s['value']:>9}{unit}  default {s['default']}  "
            f"{SENSOR_TYPE_NAMES.get(s['type'], s['type'])} {rng}  \"{s['name']}\"{extra}")


def cmd_sensors(ctrl: Control, short_id: int = 0) -> None:
    """SENSOR.GET_SENSORS, then each sensor's settings, procedures and metrics
    (* = an option that needs its procedure's result first)."""
    total, recs = 1, []
    while len(recs) < total:
        total, page = parse_sensors(ctrl.read(
            NS_SENSOR, SENSOR_GET_SENSORS, short_id, bytes([len(recs)])))
        if not page:
            break
        recs += page
    for r in recs:
        print(f"  part {r['index']}: {r['name']} ({SENSOR_CLASS_NAMES.get(r['class'], r['class'])}, "
              f"model 0x{r['model']:04x}, {r['channels']} channel(s))")
        for ch in range(r["channels"]):
            for s in _sensor_settings(ctrl, r["index"], r["settings"], short_id, ch):
                if ch == 0 or s["flags"] & SENSOR_FLAG_PER_CHANNEL:
                    print(f"    {'ch' + str(ch) + ' ' if r['channels'] > 1 else ''}"
                          f"{_show_setting(s)}")
        for pos in range(r["procedures"]):
            p = ctrl.read(NS_SENSOR, SENSOR_GET_PROCEDURE, short_id,
                          bytes([r["index"], pos]))
            name, _ = sensor_name(p, 4)
            print(f"    procedure 0x{p[1]:02x} \"{name}\": {p[2]} phase(s)"
                  f"{', keeps a result' if p[3] & 1 else ''}")
        if r["metrics"]:
            cmd_sensor_metrics(ctrl, r["index"], short_id, indent="    ")


def cmd_sensor_get(ctrl: Control, sensor: int, setting: str, short_id: int = 0,
                   ch: int = 0) -> None:
    """One setting by registry name or id (of channel @p ch)."""
    want = _sensor_setting_id(setting)
    _, recs = parse_sensors(ctrl.read(NS_SENSOR, SENSOR_GET_SENSORS, short_id,
                                      bytes([sensor])))
    if not recs or recs[0]["index"] != sensor:
        raise ControlError(f"no sensor {sensor}")
    for s in _sensor_settings(ctrl, sensor, recs[0]["settings"], short_id, ch):
        if s["id"] == want:
            print(f"  {_show_setting(s)}")
            return
    raise ControlError(f"sensor {sensor} has no setting {setting}")


def cmd_sensor_set(ctrl: Control, sensor: int, setting: str, value: int,
                   short_id: int = 0, ch: int = 0) -> None:
    """PART.SET_SETTING (live until the next COMMIT)."""
    sid = _sensor_setting_id(setting)
    arg = (struct.pack("<BBBi", sensor, sid, ch, value) if _part_ns1(ctrl, short_id)
           else struct.pack("<BBi", sensor, sid, value))
    data = ctrl.mutate(NS_SENSOR, SENSOR_SET_SETTING, short_id, arg)
    applied = struct.unpack_from("<i", data)[0]
    print(f"  {setting} = {applied} (live until the next commit)")


def _host_key(key: str) -> int:
    return HOST_KEYS[key] if key in HOST_KEYS else int(key, 0)


def cmd_host_keys(ctrl: Control, short_id: int = 0) -> None:
    """HOST.GET_HOST_KEYS: the keys the stored screens show."""
    data = ctrl.read(NS_HOST, HOST_GET_KEYS, short_id)
    names = {v: k for k, v in HOST_KEYS.items()}
    keys = list(data[2:2 + data[1]])
    print("  keys: " + (", ".join(names.get(k, hex(k)) for k in keys) or "none"))


def cmd_host_set(ctrl: Control, key: str, kind: str, value: str, short_id: int = 0) -> None:
    """HOST.SET_HOST_VALUE: a number, a text (sent in pieces) or the time
    ("now" = this computer's local time)."""
    k = _host_key(key)
    if kind == "text":
        raw = value.encode()[:64]
        for off in range(0, max(len(raw), 1), HOST_DATA_MAX):
            piece = raw[off:off + HOST_DATA_MAX]
            arg = struct.pack("<BBBB", k, HOST_TEXT, off, len(raw)) + piece
            ctrl.mutate(NS_HOST, HOST_SET_VALUE, short_id, arg)
    else:
        if kind == "time" and value == "now":
            import time as _t
            lt = _t.localtime()
            num = int(_t.time()) + lt.tm_gmtoff
        else:
            num = int(value, 0)
        t = HOST_TIME if kind == "time" else HOST_INT
        arg = struct.pack("<BBBBi" if t == HOST_INT else "<BBBBI", k, t, 0, 4, num)
        ctrl.mutate(NS_HOST, HOST_SET_VALUE, short_id, arg)
    print(f"  {key} <- {value!r} ({kind})")


def cmd_host_clear(ctrl: Control, short_id: int = 0) -> None:
    """HOST.CLEAR_HOST_VALUES."""
    ctrl.mutate(NS_HOST, HOST_CLEAR, short_id)
    print("  host values cleared")


def _show_status(st: dict) -> str:
    state = SENSOR_STATE_NAMES[st["state"]] if st["state"] < 4 else st["state"]
    count = f" {st['progress']}/{st['total']}" if st["total"] else ""
    phase = f" phase {st['phase']}" if st["phase"] else ""
    result = " (move over more surface, retry)" if st["state"] == 3 else ""
    stored = {True: ", result stored", False: ", no result stored"}.get(st["stored"], "")
    return f"{state}{phase}{count}{result}{stored}"


def cmd_sensor_cal(ctrl: Control, sensor: int, step: str, proc: int,
                   watch: float, short_id: int = 0, ch: int = 0) -> None:
    """PART.RUN_PROCEDURE one step, or (status) GET_PROCEDURE_STATUS, or (result)
    GET_PROCEDURE_RESULT; --watch polls the status until the procedure stops."""
    if step == "result":
        data = ctrl.read(NS_SENSOR, SENSOR_GET_PROCEDURE_RESULT, short_id,
                         bytes([sensor, proc, ch]))
        sugg = [struct.unpack_from("<Bi", data, 2 + 5 * i) for i in range(data[1])]
        print("  suggests: " + (", ".join(
            f"{SENSOR_SETTING_NAMES.get(i, hex(i))} {v}" for i, v in sugg) or "nothing"))
        return
    status_arg = bytes([sensor, proc, ch]) if ch else bytes([sensor, proc])
    if step == "status":
        data = ctrl.read(NS_SENSOR, SENSOR_GET_PROCEDURE_STATUS, short_id, status_arg)
    else:
        arg = (bytes([sensor, proc, SENSOR_STEPS[step], ch]) if _part_ns1(ctrl, short_id)
               else bytes([sensor, proc, SENSOR_STEPS[step]]))
        data = ctrl.mutate(NS_SENSOR, SENSOR_RUN_PROCEDURE, short_id, arg)
    st = parse_sensor_status(data)
    print(f"  {step}: {_show_status(st)}")
    end = time.monotonic() + watch
    while watch and st["state"] == 1 and time.monotonic() < end:
        time.sleep(0.25)
        st = parse_sensor_status(ctrl.read(
            NS_SENSOR, SENSOR_GET_PROCEDURE_STATUS, short_id, status_arg))
        print(f"  status: {_show_status(st)}")


def cmd_sensor_metrics(ctrl: Control, sensor: int, short_id: int = 0,
                       indent: str = "  ", ch: int = 0) -> None:
    """PART.GET_METRICS — the part's live readings (of channel @p ch)."""
    data = ctrl.read(NS_SENSOR, SENSOR_GET_METRICS, short_id,
                     bytes([sensor, ch]) if ch else bytes([sensor]))
    for i in range(data[1]):
        mid, value, mx = struct.unpack_from("<Bii", data, 2 + 9 * i)
        print(f"{indent}{SENSOR_METRIC_NAMES.get(mid, f'0x{mid:02x}'):<16} {value} / {mx}")


def cmd_joy_set(ctrl: Control, verb: int, arg: bytes, label: str,
                short_id: int = 0) -> None:
    """One JOYSTICK setter (SET_AXIS_MAP / SET_DEADZONE / CALIBRATE)."""
    ctrl.mutate(NS_JOYSTICK, verb, short_id, arg)
    print(f"  {label}")


def cmd_relay_info(ctrl: Control, short_id: int) -> None:
    """Relayed plaintext GET_DEVICE_INFO to a node behind the dongle (§6.2)."""
    data = ctrl.read(NS_COMMON, CMD_GET_DEVICE_INFO, short_id)
    if len(data) < 16:
        raise ControlError(f"device-info payload too short ({len(data)} B)")
    (proto_min, proto_max, schema, fw_major, fw_minor, fw_patch, hw_rev,
     has_active, cfg_ver) = struct.unpack("<HHHBBBHBI", data[:16])
    print(f"  node 0x{short_id:04x} (via dongle):")
    print(f"    proto range   : {proto_min}..{proto_max}")
    print(f"    schema version: {schema}")
    print(f"    firmware      : {fw_major}.{fw_minor}.{fw_patch}")
    print(f"    hw revision   : {hw_rev}")
    print(f"    active config : {'yes' if has_active else 'no'} (version {cfg_ver})")


def cmd_get_bounds(ctrl: Control, short_id: int = 0) -> None:
    """Fetch the keymap bounds (RUCP KEYBOARD GET_KEYMAP_BOUNDS, §5.4): the
    layer capacity the app may fill, how many layers the board defines, and the
    position count. short_id 0 = directly attached; >0 = via the dongle."""
    data = ctrl.read(NS_KEYBOARD, KBD_GET_KEYMAP_BOUNDS, short_id, b"")
    if len(data) < 4:
        raise ControlError(f"bounds reply too short ({len(data)} B)")
    max_layers, active_layers, num_positions = struct.unpack("<BBH", data[:4])
    where = f" (node 0x{short_id:04x} via dongle)" if short_id else ""
    print(f"  keymap bounds{where}:")
    print(f"    max layers    : {max_layers}")
    print(f"    active layers : {active_layers}")
    print(f"    positions     : {num_positions}")






def cmd_get_inputs(ctrl: Control, short_id: int = 0) -> None:
    """Fetch every input of the device (INPUT.GET_INPUT_LAYOUT, input-layout
    plan §2) and print one row per input. Paged like get-layout: re-issue with
    start += count until all `total` inputs are read. short_id 0 = directly
    attached; >0 = a node behind the dongle (relayed)."""
    start = 0
    total = 0
    form = 0
    entries = []
    while True:
        data = ctrl.read(NS_INPUT, INPUT_GET_INPUT_LAYOUT, short_id,
                         struct.pack("<H", start))
        _, form, total, page_start, page = parse_input_layout_page(data)
        entries.extend(page)
        start = page_start + len(page)
        if not page or start >= total:
            break

    where = f" (node 0x{short_id:04x} via dongle)" if short_id else ""
    print(f"  {total} inputs, form {enum_name(INPUT_FORM_NAMES, form)}{where}:")
    if not entries:
        return
    print("    class    shape         id      pos       x       y       w       h"
          "      rot   pivot")
    for e in entries:
        pos = ("-" if e["position"] == INPUT_POSITION_NONE
               else str(e["position"]))
        print(f"    {enum_name(INPUT_CLASS_NAMES, e['class']):<8} "
              f"{enum_name(INPUT_SHAPE_NAMES, e['shape']):<12} "
              f"0x{e['input_id']:04x} {pos:>5} "
              f"{e['x'] / 100:6.2f}u {e['y'] / 100:6.2f}u "
              f"{e['w'] / 100:6.2f}u {e['h'] / 100:6.2f}u "
              f"{e['rot'] / 100:7.2f}deg "
              f"({e['rotx'] / 100:.2f}, {e['roty'] / 100:.2f})")


def cmd_diag(ctrl: Control, short_id: int = 0) -> None:
    """Fetch a diagnostics snapshot (GET_DIAGNOSTICS, §20): role/personality,
    boot + reset state, config version, per-pool headroom, and (v2) link state,
    battery, and uptime. short_id 0 = directly attached; >0 = via the dongle."""
    data = ctrl.read(NS_COMMON, CMD_GET_DIAGNOSTICS, short_id)
    if len(data) < 49:
        raise ControlError(f"diagnostics frame too short ({len(data)} B)")
    version = data[0]
    (role, personality, flags) = struct.unpack("<BBB", data[1:4])
    (boot_attempts, reset_cause, config_version) = struct.unpack("<HII", data[4:14])
    module_count = data[14]
    (enabled_modules, stack_min_free) = struct.unpack("<IH", data[15:21])
    where = f" (node 0x{short_id:04x} via dongle)" if short_id else ""
    print(f"  diagnostics{where} (v{version}):")
    print(f"    role/pers     : {ROLE_NAMES.get(role, role)} / {personality}")
    print(f"    flags         : 0x{flags:02x}")
    print(f"    boot attempts : {boot_attempts}")
    print(f"    reset cause   : 0x{reset_cause:08x}")
    print(f"    config version: {config_version}")
    print(f"    modules       : {module_count} (enabled 0x{enabled_modules:08x})")
    print(f"    stack free    : {stack_min_free} B")
    for i, name in enumerate(DIAG_POOL_NAMES):
        used, cap = struct.unpack("<HH", data[21 + i * 4:25 + i * 4])
        print(f"    pool {name:<13}: {used}/{cap}")
    # v2 extension (ext_flags @49, link_state @50, battery @51, uptime @52..55).
    if version >= 2 and len(data) >= 56:
        ext = data[49]
        link, battery = data[50], data[51]
        uptime = struct.unpack("<I", data[52:56])[0]
        link_s = DIAG_LINK_NAMES.get(link, link) if ext & 0x01 else "n/a"
        batt_s = f"{battery}%" if ext & 0x02 else "n/a"
        up_s = f"{uptime} s" if ext & 0x04 else "n/a"
        print(f"    link state    : {link_s}")
        print(f"    battery       : {batt_s}")
        print(f"    uptime        : {up_s}")


# pattern-check: skip — flat cmd_* CLI handler (decode + print), same idiom as
# every other subcommand in this tool; no abstraction warranted.
def cmd_err_counters(ctrl: Control, short_id: int = 0) -> None:
    """Fetch the §20 error counters (GET_ERROR_COUNTERS): radio MIC failures,
    unACKed-uplink channel fails, and link resyncs, plus the relay outcome
    counters when the node sends them. Free-running since boot."""
    data = ctrl.read(NS_COMMON, CMD_GET_ERROR_COUNTERS, short_id)
    if len(data) < 10:
        raise ControlError(f"error-counters payload too short ({len(data)} B)")
    version, flags, mic, chan, resync = struct.unpack("<BBIHH", data[:10])
    if version != 1:
        raise ControlError(f"unknown error-counters version {version}")
    where = f" (node 0x{short_id:04x} via dongle)" if short_id else ""
    print(f"  error counters{where}:")
    if flags & 0x01:
        print(f"    radio MIC failures : {mic}")
        print(f"    tx channel fails   : {chan}")
        print(f"    link resyncs       : {resync}")
    else:
        print("    radio counters     : n/a (no readable radio on this build)")
    tail = data[10:10 + 2 * len(RELAY_STAT_NAMES)]
    if not flags & ERR_F_RELAY_VALID or len(tail) < 2 * len(RELAY_STAT_NAMES):
        print("    relay counters     : n/a")
        return
    print("    relay (dongle -> this node):")
    for name, value in zip(RELAY_STAT_NAMES,
                           struct.unpack(f"<{len(RELAY_STAT_NAMES)}H", tail)):
        print(f"      {name:<17}: {value}")


# pattern-check: skip flat cmd_* decode/print handler mirroring cmd_err_counters, no abstraction
def cmd_cluster_diag(ctrl: Control, short_id: int = 0) -> None:
    """Fetch cluster diagnostics (COMMON.GET_CLUSTER_DIAG, §N4b-3): this node's
    cluster role plus each node-bus peer's advertised role status (from the N4b-2
    HELLO caps + HEARTBEAT ROLE_STATUS tail)."""
    data = ctrl.read(NS_COMMON, CMD_GET_CLUSTER_DIAG, short_id)
    if len(data) < 6:
        raise ControlError(f"cluster-diag payload too short ({len(data)} B)")
    version, local_role, local_flags, local_term, peers = struct.unpack(
        "<BBBHB", data[:6])
    if version != 1:
        raise ControlError(f"unknown cluster-diag version {version}")
    where = f" (node 0x{short_id:04x} via dongle)" if short_id else ""
    extra = (f"  term={local_term}" if local_term else "") + \
            (f"  flags=0x{local_flags:02x}" if local_flags else "")
    print(f"  cluster diagnostics{where}:")
    print(f"    local role : {'coordinator' if local_role else 'follower'}{extra}")
    print(f"    peers      : {peers}")
    off = 6
    for i in range(peers):
        if off + 5 > len(data):
            break
        pflags, prole, pterm, phb = struct.unpack("<BBHB", data[off:off + 5])
        off += 5
        state = "ready" if pflags & 0x01 else "down "
        seen = "seen  " if pflags & 0x02 else "unseen"
        line = (f"    port {i}: {'coordinator' if prole else 'follower':<11} "
                f"{state} {seen}")
        line += f" term={pterm}" if pterm else ""
        line += f" hb=0x{phb:02x}" if phb else ""
        print(line)
    # §N4c: optional mode-A drop-counter tail (append-only, POSITION_FWD coordinator);
    # a §N4b-3 reply stops at peer_count and this is skipped.
    if off + 8 <= len(data):
        no_node, oob = struct.unpack("<II", data[off:off + 8])
        print(f"    mode-A drops: no_node={no_node} oob={oob}")


# pattern-check: skip protocol read/set handlers mirroring cmd_err_counters/cmd_mouse_set, no abstraction
def cmd_rate_limits(ctrl: Control, short_id: int = 0) -> None:
    """Fetch the report-rate limits (COMMON.GET_RATE_LIMITS, §7.4): the USB +
    2.4GHz radio ceilings, the offerable rates, and the current applied rate."""
    data = ctrl.read(NS_COMMON, CMD_GET_RATE_LIMITS, short_id)
    if len(data) < 8:
        raise ControlError(f"rate-limits payload too short ({len(data)} B)")
    version, mask, usb, radio, current = struct.unpack("<BBHHH", data[:8])
    if version != 1:
        raise ControlError(f"unknown rate-limits version {version}")
    steps = [125, 250, 500, 1000, 2000, 4000, 8000]
    supported = [s for i, s in enumerate(steps) if mask & (1 << i)]
    print(f"  supported    : {', '.join(f'{s}' for s in supported) or 'none'} Hz")
    print(f"  usb cap      : {usb} Hz" if usb else "  usb cap      : n/a")
    print(f"  radio cap    : {radio} Hz" if radio else "  radio cap    : n/a")
    print(f"  current      : {current} Hz")


def cmd_set_rate(ctrl: Control, hz: int, short_id: int = 0) -> None:
    """Set the report rate (COMMON.SET_REPORT_RATE, §7.4). The device clamps to
    the highest supported step within min(USB, radio) and echoes the applied
    rate; a rate below the lowest step is rejected (ERR_ARG)."""
    data = ctrl.mutate(NS_COMMON, CMD_SET_REPORT_RATE, short_id,
                       struct.pack("<H", hz))
    applied = struct.unpack("<H", data[:2])[0] if len(data) >= 2 else hz
    print(f"  report rate set: {applied} Hz (requested {hz})")


def cmd_unicode_mode(ctrl: Control, short_id: int = 0) -> None:
    """Read the host input method used to type &unicode codepoints
    (KEYBOARD.GET_UNICODE_MODE, §5.2-E): the selected mode plus the bitmask of
    the ones this node can type. Open read; ERR_CMD where no unicode ops are
    wired (a node without a keyboard engine)."""
    data = ctrl.read(NS_KEYBOARD, KBD_GET_UNICODE_MODE, short_id)
    if len(data) < 2:
        raise ControlError(f"unicode-mode payload too short ({len(data)} B)")
    mode, supported = data[0], data[1]
    name = (UNICODE_MODE_NAMES[mode] if mode < len(UNICODE_MODE_NAMES)
            else f"unknown({mode})")
    avail = [n for i, n in enumerate(UNICODE_MODE_NAMES) if supported & (1 << i)]
    print(f"  mode         : {name} ({mode})")
    print(f"  supported    : {', '.join(avail) or 'none'}")


def cmd_set_unicode(ctrl: Control, mode: str, short_id: int = 0) -> None:
    """Select the host input method (KEYBOARD.SET_UNICODE_MODE, §5.2-E). Sealed
    and mutating; the node persists the choice across reboots. A method the node
    cannot type is rejected (ERR_ARG) rather than guessed at."""
    value = (UNICODE_MODE_NAMES.index(mode) if mode in UNICODE_MODE_NAMES
             else int(mode, 0))
    ctrl.mutate(NS_KEYBOARD, KBD_SET_UNICODE_MODE, short_id,
                bytes([value]))
    name = (UNICODE_MODE_NAMES[value] if value < len(UNICODE_MODE_NAMES)
            else str(value))
    print(f"  unicode mode set: {name} ({value})")


def cmd_get_layout(ctrl: Control, short_id: int = 0) -> None:
    """Fetch the physical key layout (RUCP KEYBOARD GET_KEY_LAYOUT, §5.3) and
    print one row per position so the layout can be rendered. Chunked: re-issue
    with start += count until all `total` positions are read. short_id 0 = the
    directly-attached node; >0 = a node behind the dongle (relayed)."""
    start = 0
    total = 0
    positions = []
    while True:
        # A relayed multi-frame reply (§9.2 FRAG chain) can lose one middle
        # fragment on the split-tier path (a host hidraw drop). The per-fragment
        # sequence (§4.2) now makes _read_universal_reply DETECT that hole and
        # raise FragmentLost, instead of silently returning a body short by one
        # frame's worth. The read is idempotent, so re-issue the whole chunk; this
        # loop backs up universal_ok's own FragmentLost retries. The length check
        # below still guards a legacy device that sends no per-fragment seq.
        trunc_retries = RELAY_READ_RETRIES if short_id else 0
        for attempt in range(trunc_retries + 1):
            try:
                data = ctrl.read(NS_KEYBOARD, KBD_GET_KEY_LAYOUT, short_id,
                                 struct.pack("<H", start))
            except FragmentLost:
                if attempt == trunc_retries:
                    raise
                continue  # detected a dropped fragment — re-issue the chunk
            if len(data) < 5:
                raise ControlError(f"layout chunk too short ({len(data)} B)")
            total, chunk_start, count = struct.unpack("<HHB", data[:5])
            body = data[5:]
            if len(body) >= count * 16:
                break  # complete chunk
            if attempt == trunc_retries:
                raise ControlError(
                    f"layout chunk truncated: {len(body)} B for {count} entries")
            # a fragment was lost — re-issue the identical chunk request
        for i in range(count):
            # 16-B entry: keycode | x | y | w | h | rot | rotx | roty (LE u16),
            # x/y = top-left, all sizes 1/100 key-unit, rot 1/100 deg.
            code, x, y, w, h, rot, rotx, roty = struct.unpack(
                "<HHHHHHHH", body[i * 16:i * 16 + 16])
            positions.append((chunk_start + i, code, x, y, w, h, rot, rotx, roty))
        start = chunk_start + count
        if count == 0 or start >= total:
            break

    where = f" (node 0x{short_id:04x} via dongle)" if short_id else ""
    print(f"  {total} positions{where}:")
    if positions:
        print("    pos  keycode       x       y       w       h      rot   pivot")
        for pos, code, x, y, w, h, rot, rotx, roty in positions:
            print(f"    {pos:>3}  0x{code:04x}  {x / 100:6.2f}u {y / 100:6.2f}u "
                  f"{w / 100:6.2f}u {h / 100:6.2f}u {rot / 100:7.2f}deg "
                  f"({rotx / 100:.2f},{roty / 100:.2f})")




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


def print_uch_event(report: bytes) -> None:
    """Pretty-print a RUCP UCH(EVENT) frame: [0xE2][UCH flag EVENT][event_id|seq|
    u16 len|payload]."""
    if len(report) < 1 + UCH_LEN + EVENT_HDR_LEN:
        return
    ns, flags = report[2], report[3]
    if not (flags & UCH_FLAG_EVENT):
        return
    inner = report[1 + UCH_LEN:]
    event_id, seq = inner[0], inner[1]
    length = inner[2] | (inner[3] << 8)
    payload = inner[4:4 + length]
    if event_id == EVT_ROLE and len(payload) >= 4:
        role = "coordinator" if payload[0] else "follower"
        term = payload[2] | (payload[3] << 8)
        extra = (f" term={term}" if term else "") + \
                (f" flags=0x{payload[1]:02x}" if payload[1] else "")
        print(f"  role   -> {role}{extra}  seq={seq}")
    else:
        print(f"  event  id=0x{event_id:02x} ns=0x{ns:02x} "
              f"({length} B): {payload.hex()}")


def cmd_monitor(ctrl: Control) -> None:
    print("  monitoring events (Ctrl-C to stop)...")
    try:
        while True:
            report = ctrl.read_report(timeout_ms=1000)
            if not report:
                continue
            if report[0] == EVENT_TAG:
                print_event(report)
            elif report[0] == UNIVERSAL_TAG and (report[3] & UCH_FLAG_EVENT):
                print_uch_event(report)
    except KeyboardInterrupt:
        print("\n  stopped")


# pattern-check: skip flat cmd_* handler: subscribe then stream events, no abstraction
def cmd_watch_role(ctrl: Control) -> None:
    """Subscribe to cluster role-transition events (RUCP SUBSCRIBE_EVENTS, §7.5)
    and stream them until Ctrl-C, then unsubscribe."""
    data = ctrl.universal_ok(NS_COMMON, CMD_SUBSCRIBE_EVENTS, 0,
                             struct.pack("<I", EVT_CLASS_ROLE))
    active = struct.unpack("<I", data[:4])[0] if len(data) >= 4 else 0
    if not (active & EVT_CLASS_ROLE):
        print(f"  warning: device did not accept the ROLE class "
              f"(active mask 0x{active:08x})")
    print("  watching cluster role transitions (Ctrl-C to stop)...")
    try:
        while True:
            report = ctrl.read_report(timeout_ms=1000)
            if not report:
                continue
            if report[0] == UNIVERSAL_TAG and (report[3] & UCH_FLAG_EVENT):
                print_uch_event(report)
            elif report[0] == EVENT_TAG:
                print_event(report)
    except KeyboardInterrupt:
        print("\n  stopped")
    finally:
        try:
            ctrl.universal_ok(NS_COMMON, CMD_UNSUBSCRIBE, 0,
                              struct.pack("<I", EVT_CLASS_ROLE))
        except (ControlError, OSError):
            pass


# pattern-check: skip — chunk-alignment bug fix inside the existing push helper
def _uses_universal(ctrl: Control) -> bool:
    """True when the device takes only universal (0xE2) frames — a dongle drops
    legacy ones — so config verbs must ride the UCH (target 0, COMMON)."""
    try:
        ctrl.expect_ok(CMD_GET_DEVICE_INFO)
        return False
    except ControlError:
        ctrl.universal_ok(NS_COMMON, CMD_GET_DEVICE_INFO, 0)
        return True


# Room for a WRITE_CONFIG_CHUNK arg in one report, per framing.
PUSH_ROOM_LEGACY = REPORT_LEN - REQ_HDR_LEN                         # 60
PUSH_ROOM_UNIVERSAL = REPORT_LEN - 1 - UCH_LEN - REQ_HDR_LEN        # 51
PUSH_ROOM_SEALED = {False: SEAL_PLAIN_DIRECT - UCH_LEN - REQ_HDR_LEN,  # 30
                    True: SEAL_PLAIN_RELAY - UCH_LEN - REQ_HDR_LEN}    # 22, relayed
# A device older than GET_LIMITS: the largest flash write block shipped (U5).
PUSH_ALIGN_FALLBACK = 16


def push_limits(ctrl: Control, short_id: int, room: int, sealed: bool
                ) -> tuple[int, int, int | None]:
    """(blob_align, chunk, capacity) for a push, from GET_LIMITS: the chunk is
    the device's maximum for this framing, within @p room and aligned;
    capacity is None when unknown or saturated (>= 64 KiB)."""
    try:
        lim = parse_limits(ctrl.read(NS_COMMON, CMD_GET_LIMITS, short_id))
    except StatusError:
        print(f"  (no GET_LIMITS: {PUSH_ALIGN_FALLBACK}-byte alignment, "
              "capacity unchecked)")
        return PUSH_ALIGN_FALLBACK, room // 16 * 16, None
    align = lim["blob_align"] or PUSH_ALIGN_FALLBACK
    dev_max = lim["max_sealed_chunk" if sealed else "max_unsealed_chunk"] or room
    chunk = min(dev_max, room) // align * align
    if chunk == 0:
        raise ControlError(f"no chunk fits: room {room} B, align {align} B")
    cap = lim["max_config_bytes"]
    return align, chunk, None if cap == LIMITS_CAPACITY_SATURATED else cap


def cmd_push(ctrl: Control, blob_path: str, short_id: int = 0) -> None:
    """Write + validate + commit a config blob. short_id 0 = the attached
    device; >0 = a node behind the dongle (the dongle relays each 0xE2 frame
    verbatim, so the same chunking applies). Sealed with --seal."""
    with open(blob_path, "rb") as f:
        blob = f.read()
    where = f" to node 0x{short_id:04x} via dongle" if short_id else ""
    print(f"  pushing {len(blob)} B from {blob_path}{where}")

    sealed = ctrl.session is not None
    if sealed or short_id or _uses_universal(ctrl):
        def send(cmd: int, arg: bytes = b"") -> bytes:
            return ctrl.mutate(NS_COMMON, cmd, short_id, arg)
        room = PUSH_ROOM_SEALED[bool(short_id)] if sealed else PUSH_ROOM_UNIVERSAL
        print("  (sealed frames)" if sealed else "  (universal frames)")
    else:
        send = ctrl.expect_ok
        room = PUSH_ROOM_LEGACY

    # The store writes each CHUNK straight to flash, so chunks (and the total)
    # must be multiples of the device's write block (GET_LIMITS blob_align);
    # an unaligned chunk is rejected by the flash driver -> ERR_STORAGE.
    align, chunk, cap = push_limits(ctrl, short_id, room, sealed)
    if len(blob) % align:
        blob += b"\x00" * (align - len(blob) % align)
    if cap is not None and len(blob) > cap:
        raise ControlError(f"blob is {len(blob)} B, the device stores at most {cap} B")

    send(CMD_WRITE_CONFIG_BEGIN)
    for off in range(0, len(blob), chunk):
        send(CMD_WRITE_CONFIG_CHUNK, blob[off:off + chunk])
    send(CMD_VALIDATE_CONFIG)
    send(CMD_COMMIT_CONFIG)
    print("  committed + activated")


# Which device a command talks to when no --pid / --hidraw pins one. The PID is
# a per-board setting, so the device is found by its role and personality.
DONGLE_CMDS = {"list-nodes", "get-master", "node-info", "relay-info", "pair-window",
               "forget", "clear-bonds", "nkro", "link-stats", "pipe-table",
               "change-channels", "update-dongle"}
WANT_BY_FAMILY = {
    "keyboard": Want("keyboard", personality=PERSONALITY_KEYBOARD),
    "mouse": Want("mouse", personality=PERSONALITY_MOUSE),
    "joystick": Want("joystick", personality=PERSONALITY_JOYSTICK),
}
FAMILY_OF = {
    **dict.fromkeys(("get-layout", "get-bounds", "unicode-mode", "set-unicode"),
                    "keyboard"),
    **dict.fromkeys(("mouse-config", "set-dpi", "set-accel", "set-scroll"), "mouse"),
    **dict.fromkeys(("joy-state", "joy-config", "joy-map", "joy-deadzone", "joy-cal"),
                    "joystick"),
}


def seal_session(ctrl: Control, key_path: str | None, short_id: int) -> None:
    """§19 handshake with the node (direct, or relayed to @p short_id); the
    command's mutations are then sealed."""
    ctrl.handshake(Session(load_host_key(key_path)), short_id,
                   retries=RELAY_READ_RETRIES if short_id else 0)
    print("  §19 session open; mutations are sealed")


def want_for(args: argparse.Namespace) -> Want:
    """The dongle for its own verbs and for any command relayed to a node
    (a nonzero --short-id), else the personality the command belongs to, else
    any node (the PART, HOST, config and diagnostics verbs)."""
    if args.cmd in DONGLE_CMDS or getattr(args, "short_id", 0):
        return WANT_DONGLE
    return WANT_BY_FAMILY.get(FAMILY_OF.get(args.cmd), WANT_NODE)


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="Remappr control protocol host CLI")
    p.add_argument("--vid", type=lambda x: int(x, 0), default=REMAPPR_VID)
    p.add_argument("--pid", type=lambda x: int(x, 0), default=None,
                   help="USB PID to open (default: find the device by its role "
                        "and personality)")
    p.add_argument("--hidraw", default=None,
                   help="force a /dev/hidrawN control interface (skip auto-detect)")
    p.add_argument("--seal", action="store_true",
                   help="open a §19 session first and seal the mutations (needed "
                        "when the device's control auth is on)")
    p.add_argument("--key", default=None,
                   help="host identity key for --seal (default "
                        "$XDG_CONFIG_HOME/remappr/host_id.key, mode 0600)")
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info", help="GET_DEVICE_INFO")
    sub.add_parser("schema", help="GET_SCHEMA_VERSION")
    lm = sub.add_parser("limits", help="GET_LIMITS (chunk/frame limits + feature bitmask)")
    lm.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached device)")
    sub.add_parser("link-limits",
                   help="GET_LINK_LIMITS (§8 link-profile knob min/max ranges)")
    sub.add_parser("monitor", help="stream live input events (Ctrl-C to stop)")
    push = sub.add_parser("push", help="write + validate + commit a config blob")
    push.add_argument("blob", help="path to a binary config blob")
    push.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                      help="node short_id behind the dongle (0 = attached device)")
    # RUCP relay verbs (talk to the dongle's own control interface).
    sub.add_parser("list-nodes", help="DONGLE.LIST_NODES (nodes behind the dongle)")
    sub.add_parser("get-master", help="DONGLE.GET_MASTER (which node is the master)")
    ni = sub.add_parser("node-info", help="DONGLE.GET_NODE_INFO <short_id>")
    ni.add_argument("short_id", type=lambda x: int(x, 0))
    pw = sub.add_parser("pair-window",
                        help="DONGLE.OPEN_PAIR_WINDOW (remote pairing button)")
    pw.add_argument("--close", action="store_true",
                    help="close the window instead of opening it")
    fg = sub.add_parser("forget",
                        help="DONGLE.FORGET_NODE <short_id> (unbond a node)")
    fg.add_argument("short_id", type=lambda x: int(x, 0))
    nk = sub.add_parser("nkro",
                        help="DONGLE.SET_NKRO (keystroke routing: NKRO vs boot 6KRO)")
    nk.add_argument("mode", nargs="?", choices=("on", "off"), default=None,
                    help="on = NKRO interface, off = boot 6KRO (omit to query)")
    sub.add_parser("link-stats",
                   help="DONGLE.GET_LINK_STATS (hop map + per-channel PER)")
    cc = sub.add_parser("change-channels",
                        help="DONGLE.CHANGE_CHANNELS (move every node to new channels)")
    cc.add_argument("channels", nargs="*", type=int,
                    help="explicit map (map-count channels); omit to replace the bad ones")
    sub.add_parser("pipe-table",
                   help="DONGLE.GET_PIPE_TABLE (raw pipe table, all pipes)")
    sub.add_parser("clear-bonds",
                   help="DONGLE.CLEAR_ALL_BONDS (wipe all dongle bonds)")
    ud = sub.add_parser("update-dongle",
                        help="load firmware into the dongle via its bootloader "
                             "(DONGLE.ENTER_BOOTLOADER + nrfutil)")
    ud.add_argument("firmware",
                    help="DFU package (.zip) or application .hex (zephyr.hex)")
    ud.add_argument("--serial", default=None,
                    help="bootloader serial number, if several devices are in DFU")
    ri = sub.add_parser("relay-info",
                        help="relayed GET_DEVICE_INFO to a node <short_id>")
    ri.add_argument("short_id", type=lambda x: int(x, 0))
    hp = sub.add_parser("haptic",
                        help="LIGHTING.HAPTIC_PULSE (fire a haptic effect)")
    hp.add_argument("effect", type=lambda x: int(x, 0),
                    help="1 click, 2 double-click, 3 buzz, 4 ramp")
    hp.add_argument("intensity", nargs="?", type=lambda x: int(x, 0),
                    default=255, help="peak amplitude 0-255 (default 255)")
    hp.add_argument("duration", nargs="?", type=lambda x: int(x, 0),
                    default=0, help="ms for buzz/ramp (0 = effect default)")
    hp.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached node)")
    mc = sub.add_parser("mouse-config",
                        help="MOUSE.GET_MOTION_CONFIG (dpi range + current)")
    mc.add_argument("--short-id", type=lambda x: int(x, 0), default=0)
    sd = sub.add_parser("set-dpi", help="MOUSE.SET_DPI <dpi>")
    sd.add_argument("dpi", type=lambda x: int(x, 0))
    sd.add_argument("--short-id", type=lambda x: int(x, 0), default=0)
    sa = sub.add_parser("set-accel", help="MOUSE.SET_ACCEL_PROFILE <profile>")
    sa.add_argument("profile", type=lambda x: int(x, 0))
    sa.add_argument("--short-id", type=lambda x: int(x, 0), default=0)
    ss = sub.add_parser("set-scroll", help="MOUSE.SET_SCROLL_MODE <mode>")
    ss.add_argument("mode", type=lambda x: int(x, 0))
    ss.add_argument("--short-id", type=lambda x: int(x, 0), default=0)
    js = sub.add_parser("joy-state",
                        help="JOYSTICK.GET_AXIS_STATE (raw/value per input, buttons, hat)")
    jg = sub.add_parser("joy-config",
                        help="JOYSTICK.GET_AXIS_CONFIG (axis, curve, deadzones, calibration)")
    jm = sub.add_parser("joy-map",
                        help="JOYSTICK.SET_AXIS_MAP <input> <x|y|z|rx|ry|rz|off> (live)")
    jm.add_argument("input", type=int)
    jm.add_argument("axis", choices=tuple(JOY_AXIS_IDS))
    jm.add_argument("--invert", action="store_true")
    jm.add_argument("--radial", action="store_true",
                    help="deadzones on the stick's distance (set it on both "
                         "inputs of the stick)")
    jd = sub.add_parser("joy-deadzone",
                        help="JOYSTICK.SET_DEADZONE <input> <inner%%> <outer%%> (live)")
    jd.add_argument("input", type=int)
    jd.add_argument("inner", type=int)
    jd.add_argument("outer", type=int)
    jc = sub.add_parser("joy-cal",
                        help="JOYSTICK.CALIBRATE <input|all> "
                             "<begin|centre|finish|cancel|reset|undo>")
    jc.add_argument("input")
    jc.add_argument("step", choices=tuple(JOY_CAL_STEPS))
    sn = sub.add_parser("sensors",
                        help="SENSOR: every sensor, its settings, procedures, readings")
    sg = sub.add_parser("sensor-get", help="SENSOR.GET_SETTING <sensor> <name|id>")
    sg.add_argument("sensor", type=int)
    sg.add_argument("setting")
    ss = sub.add_parser("sensor-set",
                        help="SENSOR.SET_SETTING <sensor> <name|id> <value> (live)")
    ss.add_argument("sensor", type=int)
    ss.add_argument("setting")
    ss.add_argument("value", type=lambda x: int(x, 0))
    hk = sub.add_parser("host-keys", help="HOST.GET_HOST_KEYS (keys the screens show)")
    hs = sub.add_parser("host-set",
                        help="HOST.SET_HOST_VALUE <key> <int|text|time> <value> (time: now)")
    hs.add_argument("key", help="name (" + ", ".join(list(HOST_KEYS)[:7]) + ", user0..15) or id")
    hs.add_argument("kind", choices=("int", "text", "time"))
    hs.add_argument("value")
    hc = sub.add_parser("host-clear", help="HOST.CLEAR_HOST_VALUES")
    for sp in (hk, hs, hc):
        sp.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                        help="a node behind the dongle (default: the attached device)")
    sc = sub.add_parser("sensor-cal",
                        help="SENSOR procedure <sensor> <begin|next|cancel|reset|status>")
    sc.add_argument("sensor", type=int)
    sc.add_argument("step", choices=(*SENSOR_STEPS, "status", "result"))
    sc.add_argument("--proc", type=lambda x: SENSOR_PROC_IDS.get(x) or int(x, 0),
                    default=SENSOR_PROC_IDS["lift-calibration"],
                    help="procedure name or id (default lift-calibration)")
    sc.add_argument("--watch", type=float, default=0.0,
                    help="poll the status for up to this many seconds")
    sm = sub.add_parser("sensor-metrics", help="SENSOR.GET_METRICS <sensor>")
    sm.add_argument("sensor", type=int)
    for sp in (sn, sg, ss, sc, sm):
        sp.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                        help="a node paired to the dongle (relayed)")
    for sp in (sg, ss, sc, sm):
        sp.add_argument("--ch", type=lambda x: SENSOR_CH_ALL if x == "all" else int(x, 0),
                        default=0, help="channel of a part that carries several (all)")
    for jp in (js, jg, jm, jd, jc):
        jp.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                        help="a joystick paired to the dongle (relayed)")
    dp = sub.add_parser("display",
                        help="LIGHTING.SET_DISPLAY (push one OLED slot)")
    dp.add_argument("slot", type=lambda x: int(x, 0), help="slot/line 0-3")
    dp.add_argument("text", help="slot text (max 30 bytes)")
    dp.add_argument("--clear", action="store_true",
                    help="clear the whole screen first")
    dp.add_argument("--invert", action="store_true",
                    help="render this slot inverted")
    dp.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached node)")
    gl = sub.add_parser("get-layout",
                        help="KEYBOARD.GET_KEY_LAYOUT (physical board layout)")
    gl.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached node)")
    gi = sub.add_parser("get-inputs",
                        help="INPUT.GET_INPUT_LAYOUT (every input of any device)")
    gi.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached node)")
    um = sub.add_parser("unicode-mode",
                        help="KEYBOARD.GET_UNICODE_MODE (&unicode input method)")
    um.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached node)")
    su = sub.add_parser("set-unicode",
                        help="KEYBOARD.SET_UNICODE_MODE <mode> (persisted)")
    su.add_argument("mode",
                    help=f"one of {', '.join(UNICODE_MODE_NAMES)}, or a raw number")
    su.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached node)")
    gb = sub.add_parser("get-bounds",
                        help="KEYBOARD.GET_KEYMAP_BOUNDS (layer/position budget)")
    gb.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached node)")
    dg = sub.add_parser("diag",
                        help="GET_DIAGNOSTICS (role/link/battery/uptime/pools)")
    dg.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached node)")
    ec = sub.add_parser("err-counters",
                        help="GET_ERROR_COUNTERS (§20 radio error counters)")
    ec.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached node)")
    cd = sub.add_parser("cluster-diag",
                        help="GET_CLUSTER_DIAG (§N4b-3 cluster role + peer status)")
    cd.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached node)")
    sub.add_parser("watch-role",
                   help="SUBSCRIBE_EVENTS: stream cluster role transitions (Ctrl-C)")
    up = sub.add_parser("unpair",
                        help="COMMON.UNPAIR_RADIO (node forgets its dongle bond)")
    up.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached node)")
    rl = sub.add_parser("rate-limits",
                        help="COMMON.GET_RATE_LIMITS (report-rate caps + current)")
    rl.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached node)")
    sr = sub.add_parser("set-rate",
                        help="COMMON.SET_REPORT_RATE <hz> (clamped to a supported step)")
    sr.add_argument("hz", type=lambda x: int(x, 0), help="desired report rate (Hz)")
    sr.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached node)")
    return p


def main() -> int:
    args = build_parser().parse_args()

    if args.cmd == "update-dongle":
        # The dongle leaves and returns as another USB device: no one session.
        try:
            cmd_update_dongle(args.vid, args.pid, args.hidraw, args.firmware, args.serial)
        except (ControlError, OSError) as e:
            print(f"error: {e}", file=sys.stderr)
            return 1
        return 0

    try:
        with open_link(want_for(args), args.vid, args.pid, args.hidraw) as ctrl:
            if args.seal and args.cmd not in DONGLE_CMDS:
                seal_session(ctrl, args.key, getattr(args, "short_id", 0))
            if args.cmd == "info":
                cmd_info(ctrl)
            elif args.cmd == "schema":
                cmd_schema(ctrl)
            elif args.cmd == "limits":
                cmd_limits(ctrl, args.short_id)
            elif args.cmd == "link-limits":
                cmd_link_limits(ctrl)
            elif args.cmd == "monitor":
                cmd_monitor(ctrl)
            elif args.cmd == "push":
                cmd_push(ctrl, args.blob, args.short_id)
            elif args.cmd == "list-nodes":
                cmd_list_nodes(ctrl)
            elif args.cmd == "get-master":
                cmd_get_master(ctrl)
            elif args.cmd == "node-info":
                cmd_node_info(ctrl, args.short_id)
            elif args.cmd == "pair-window":
                cmd_pair_window(ctrl, args.close)
            elif args.cmd == "forget":
                cmd_forget(ctrl, args.short_id)
            elif args.cmd == "clear-bonds":
                cmd_clear_bonds(ctrl)
            elif args.cmd == "nkro":
                cmd_nkro(ctrl, args.mode)
            elif args.cmd == "link-stats":
                cmd_link_stats(ctrl)
            elif args.cmd == "change-channels":
                cmd_change_channels(ctrl, args.channels)
            elif args.cmd == "pipe-table":
                cmd_pipe_table(ctrl)
            elif args.cmd == "relay-info":
                cmd_relay_info(ctrl, args.short_id)
            elif args.cmd == "mouse-config":
                cmd_mouse_config(ctrl, args.short_id)
            elif args.cmd == "set-dpi":
                cmd_mouse_set(ctrl, MOUSE_SET_DPI,
                              struct.pack("<H", args.dpi),
                              f"dpi {args.dpi}", args.short_id)
            elif args.cmd == "set-accel":
                cmd_mouse_set(ctrl, MOUSE_SET_ACCEL_PROFILE,
                              bytes([args.profile]),
                              f"accel profile {args.profile}", args.short_id)
            elif args.cmd == "set-scroll":
                cmd_mouse_set(ctrl, MOUSE_SET_SCROLL_MODE,
                              bytes([args.mode]),
                              f"scroll mode {args.mode}", args.short_id)
            elif args.cmd == "joy-state":
                cmd_joy_state(ctrl, args.short_id)
            elif args.cmd == "joy-config":
                cmd_joy_config(ctrl, args.short_id)
            elif args.cmd == "joy-map":
                cmd_joy_set(ctrl, JOY_SET_AXIS_MAP,
                            bytes([args.input, JOY_AXIS_IDS[args.axis],
                                   (JOY_FLAG_INVERT if args.invert else 0) |
                                   (JOY_FLAG_RADIAL if args.radial else 0)]),
                            f"input {args.input} -> {args.axis} (live)",
                            args.short_id)
            elif args.cmd == "joy-deadzone":
                cmd_joy_set(ctrl, JOY_SET_DEADZONE,
                            bytes([args.input, args.inner, args.outer]),
                            f"input {args.input} deadzone {args.inner}%/"
                            f"{args.outer}% (live)", args.short_id)
            elif args.cmd == "joy-cal":
                which = JOY_CAL_ALL if args.input == "all" else int(args.input)
                cmd_joy_cal(ctrl, which, args.step, args.short_id)
            elif args.cmd == "sensors":
                cmd_sensors(ctrl, args.short_id)
            elif args.cmd == "sensor-get":
                cmd_sensor_get(ctrl, args.sensor, args.setting, args.short_id, args.ch)
            elif args.cmd == "sensor-set":
                cmd_sensor_set(ctrl, args.sensor, args.setting, args.value, args.short_id,
                               args.ch)
            elif args.cmd == "host-keys":
                cmd_host_keys(ctrl, args.short_id)
            elif args.cmd == "host-set":
                cmd_host_set(ctrl, args.key, args.kind, args.value, args.short_id)
            elif args.cmd == "host-clear":
                cmd_host_clear(ctrl, args.short_id)
            elif args.cmd == "sensor-cal":
                cmd_sensor_cal(ctrl, args.sensor, args.step, args.proc, args.watch,
                               args.short_id, args.ch)
            elif args.cmd == "sensor-metrics":
                cmd_sensor_metrics(ctrl, args.sensor, args.short_id, ch=args.ch)
            elif args.cmd == "haptic":
                cmd_haptic(ctrl, args.effect, args.intensity, args.duration,
                           args.short_id)
            elif args.cmd == "display":
                cmd_display(ctrl, args.slot, args.text, args.clear,
                            args.invert, args.short_id)
            elif args.cmd == "get-layout":
                cmd_get_layout(ctrl, args.short_id)
            elif args.cmd == "get-inputs":
                cmd_get_inputs(ctrl, args.short_id)
            elif args.cmd == "get-bounds":
                cmd_get_bounds(ctrl, args.short_id)
            elif args.cmd == "unicode-mode":
                cmd_unicode_mode(ctrl, args.short_id)
            elif args.cmd == "set-unicode":
                cmd_set_unicode(ctrl, args.mode, args.short_id)
            elif args.cmd == "diag":
                cmd_diag(ctrl, args.short_id)
            elif args.cmd == "err-counters":
                cmd_err_counters(ctrl, args.short_id)
            elif args.cmd == "cluster-diag":
                cmd_cluster_diag(ctrl, args.short_id)
            elif args.cmd == "watch-role":
                cmd_watch_role(ctrl)
            elif args.cmd == "unpair":
                cmd_unpair(ctrl, args.short_id)
            elif args.cmd == "rate-limits":
                cmd_rate_limits(ctrl, args.short_id)
            elif args.cmd == "set-rate":
                cmd_set_rate(ctrl, args.hz, args.short_id)
    except (ControlError, OSError) as e:
        print(f"error: {e}", file=sys.stderr)
        if isinstance(e, StatusError) and e.status == STATUS_ERR_AUTH and not args.seal:
            print("hint: the device's control auth is on; rerun with --seal",
                  file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
