#!/usr/bin/env python3
"""Remappr control protocol host CLI (vendor HID transport, architecture §18/§29).

Talks to a keyboard_node over its vendor-defined HID interface (usage page
0xFF52, legacy 0xFF00) — the driverless control channel the Remappr app uses. This is the M12
milestone-1 bring-up tool: prove GET_DEVICE_INFO round-trips, then exercise the
config push/commit path.

Frame layout (little-endian), see subsys/remappr/control/include/remappr/control.h:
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
import os
import struct
import sys
import time
import zlib

import fw_update
from remappr_link import (  # noqa: F401 — bench scripts use cc.find_control_hidraw
    SEAL_PLAIN_DIRECT,
    SEAL_PLAIN_RELAY,
    STATUS_ERR_AUTH,
    WANT_DONGLE,
    WANT_NODE,
    Link,
    Session,
    Want,
    find_control_hidraw,
    list_control_interfaces,
    load_host_key,
    open_interface,
    open_link,
)
from remappr_proto import (
    BEHAVIOR_FLAG_NAMES,
    BEHAVIOR_OUTPUT_NAMES,
    CAPABILITY_NAMES,
    CLUSTER_EVENT_CONFIG_REFUSED,
    CLUSTER_EVENT_NAMES,
    CLUSTER_FORGET,
    CLUSTER_FORGET_PEER,
    CLUSTER_GET_INFO,
    CLUSTER_GET_LATENCY,
    CLUSTER_GET_MEMBERS,
    CLUSTER_ID_SOURCES,
    CLUSTER_LATENCY_FLAG_CLEAR,
    CLUSTER_LINKS,
    CLUSTER_PEER_PAIR,
    CLUSTER_REFUSE_NAMES,
    CLUSTER_REKEY,
    CLUSTER_SELF,
    CLUSTER_SET_ID,
    CLUSTER_SET_SIDE,
    CLUSTER_SPLIT,
    CMD_COMMIT_CONFIG,
    CMD_ENTER_BOOTLOADER,
    CMD_FW_GET_INFO,
    CMD_GET_CAPABILITIES,
    CMD_GET_CLUSTER_DIAG,
    CMD_GET_CONFIG_METADATA,
    CMD_GET_CONFIG_REVISION,
    CMD_GET_DEVICE_INFO,
    CMD_GET_DIAGNOSTICS,
    CMD_GET_ERROR_COUNTERS,
    CMD_GET_IDENTITY,
    CMD_GET_LIMITS,
    CMD_GET_LINK_LIMITS,
    CMD_GET_MANIFEST,
    CMD_GET_PERSONALITY_MAP,
    CMD_GET_RATE_LIMITS,
    CMD_GET_RELAY_TIMING,
    CMD_GET_SCHEMA_VERSION,
    CMD_QUERY_STAGE_OFFSET,
    CMD_READ_CONFIG_CHUNK,
    CMD_ROLLBACK_CONFIG,
    CMD_SET_REPORT_RATE,
    CMD_SUBSCRIBE_EVENTS,
    CMD_UNPAIR_RADIO,
    CMD_UNSUBSCRIBE,
    CMD_VALIDATE_CONFIG,
    CMD_WRITE_CONFIG_BEGIN,
    CMD_WRITE_CONFIG_CHUNK,
    CONFIG_REV_PROTECTED,
    DIAG_LINK_NAMES,
    DIAG_POOL_NAMES,
    DONGLE_CHANGE_CHANNELS,
    DONGLE_CLEAR_ALL_BONDS,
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
    EVT_CLASS_CLUSTER,
    EVT_CLASS_ROLE,
    EVT_INPUT,
    EVT_ROLE,
    FW_CLASSES,
    FW_ENTER_GUARD,
    FW_INFO_BOARD,
    FW_INFO_BOOT_SERIAL,
    FW_INFO_CLASS,
    FW_INFO_HW_HASH,
    FW_INFO_HW_ID,
    FW_INFO_ROUTE,
    FW_INFO_SLOT,
    FW_INFO_SOURCE,
    FW_INFO_UNIT_ID,
    FW_INFO_UPDATE,
    FW_INFO_VERSION,
    FW_MANUAL_ENTRY,
    FW_ROUTE_F_MANUAL,
    FW_ROUTE_F_SOFTWARE,
    FW_ROUTE_F_USB_ID,
    FW_ROUTE_KINDS,
    FW_SLOT_F_CONFIRMED,
    FW_SLOT_F_PENDING,
    FW_SLOT_F_SLOT1,
    FW_SLOT_F_TEST,
    FW_XFER_STATES,
    HOST_CLEAR,
    HOST_DATA_MAX,
    HOST_GET_KEYS,
    HOST_INT,
    HOST_KEYS,
    HOST_SET_VALUE,
    HOST_TEXT,
    HOST_TIME,
    HW_CAP_NAMES,
    ID_FLAG_NAMES,
    INPUT_CLASS_NAMES,
    INPUT_FORM_NAMES,
    INPUT_GET_INPUT_LAYOUT,
    INPUT_KIND_NAMES,
    INPUT_POSITION_NONE,
    INPUT_SHAPE_NAMES,
    JOY_AXIS_IDS,
    JOY_AXIS_NAMES,
    JOY_CAL_ALL,
    JOY_CAL_FLAG_UNDO,
    JOY_CAL_STEPS,
    JOY_CALIBRATE,
    JOY_CURVE_NAMES,
    JOY_FLAG_INVERT,
    JOY_FLAG_RADIAL,
    JOY_GET_AXIS_CONFIG,
    JOY_GET_AXIS_STATE,
    JOY_HAT_NAMES,
    JOY_SET_AXIS_MAP,
    JOY_SET_DEADZONE,
    KBD_GET_BEHAVIORS,
    KBD_GET_KEY_LAYOUT,
    KBD_GET_KEYMAP_BOUNDS,
    KBD_GET_LAYER_STATE,
    KBD_GET_OP_SUPPORT,
    KBD_GET_TABLE_LIMITS,
    KBD_GET_UNICODE_MODE,
    KBD_SET_BASE_LAYER,
    KBD_SET_UNICODE_MODE,
    LIGHT_HAPTIC_PULSE,
    LIGHT_SET_DISPLAY,
    LIGHT_SET_RGB,
    LIMITS_CAPACITY_SATURATED,
    LIMITS_FEATURE_BITS,
    LINK_PROFILE_KNOBS,
    MOUSE_GET_MOTION_CONFIG,
    MOUSE_SET_ACCEL_PROFILE,
    MOUSE_SET_DPI,
    MOUSE_SET_SCROLL_MODE,
    NODE_REC_LEN,
    NS_CLUSTER,
    NS_COMMON,
    NS_DONGLE,
    NS_HOST,
    NS_INPUT,
    NS_JOYSTICK,
    NS_KEYBOARD,
    NS_LIGHTING,
    NS_MOUSE,
    NS_NAMES,
    NS_PROFILES,
    NS_SENSOR,
    OP_DOMAIN_PERIPHERAL,
    OP_FLAG_AVAILABLE,
    PART_IO_F_WAKE,
    PART_IO_KIND_NAMES,
    PART_IO_OUTPUT,
    PERIPHERAL_KIND_NAMES,
    PERSONALITY_JOYSTICK,
    PERSONALITY_KEYBOARD,
    PERSONALITY_MOUSE,
    PERSONALITY_NAMES,
    PROFILE_CLEAR,
    PROFILE_GET_STATUS,
    PROFILE_SELECT,
    RADIO_DEVICE_TYPE_NAMES,
    RELAY_LEG_NAMES,
    RELAY_READ_RETRIES,
    RELAY_STAT_NAMES,
    REMAPPR_VID,  # noqa: F401 — bench scripts use cc.REMAPPR_VID
    REPORT_LEN,
    REQ_HDR_LEN,
    RMBC_HEADER_LEN,
    ROLE_NAMES,
    SENSOR_CH_ALL,
    SENSOR_CLASS_NAMES,
    SENSOR_FLAG_ADVANCED,
    SENSOR_FLAG_PER_CHANNEL,
    SENSOR_FLAG_PERSONALITY,
    SENSOR_GET_IO,
    SENSOR_GET_METRICS,
    SENSOR_GET_PROCEDURE,
    SENSOR_GET_PROCEDURE_RESULT,
    SENSOR_GET_PROCEDURE_STATUS,
    SENSOR_GET_SENSORS,
    SENSOR_GET_SETTING,
    SENSOR_METRIC_NAMES,
    SENSOR_PROC_IDS,
    SENSOR_RUN_PROCEDURE,
    SENSOR_SET_SETTING,
    SENSOR_SETTING_IDS,
    SENSOR_SETTING_NAMES,
    SENSOR_STATE_NAMES,
    SENSOR_STEPS,
    SENSOR_TYPE_NAMES,
    SENSOR_UNIT_NAMES,
    SIDE_SOURCES,
    STATUS_ERR_STATE,
    TLIM_KIND_NAMES,
    TLIM_RESOURCE_NAMES,
    TLIM_TABLE_NAMES,
    TLIM_UNIT_NAMES,
    UCH_FLAG_EVENT,
    UCH_LEN,
    UNICODE_MODE_NAMES,
    UNIVERSAL_TAG,
    UPDATE_CHECK_APP,
    UPDATE_CHECK_USB,
    VFLAG_MUT,
    VFLAG_SEAL,
    ControlError,
    FragmentLost,
    StatusError,
    bit_names,
    cluster_identity_of,
    decode_cluster_info,
    decode_cluster_latency,
    decode_cluster_members,
    decode_input_event,
    decode_node_record,
    decode_op_support,
    decode_table_limits,
    enum_name,
    function_bits_of,
    function_names,
    hw_cap_names,
    hw_caps_of,
    latency_percentile_us,
    parse_identity,
    parse_input_layout_page,
    parse_joy_config,
    parse_joy_state,
    parse_joy_suggest,
    parse_layer_state,
    parse_limits,
    parse_manifest,
    parse_part_io_page,
    parse_profile_status,
    parse_rmbc_header,
    parse_sensor_status,
    parse_sensors,
    parse_setting,
    sensor_name,
    side_name,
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
    # Guarded writes (behavior-editing plan v3 §5); ERR_CMD on older firmware.
    try:
        rev = ctrl.expect_ok(CMD_GET_CONFIG_REVISION)
    except ControlError:
        rev = b""
    if len(rev) >= 14:
        flags, _ver, view_crc = rev[1], *struct.unpack("<II", rev[2:10])
        print(f"  revision      : view crc 0x{view_crc:08x}, guarded writes, "
              f"{'protected data' if flags & CONFIG_REV_PROTECTED else 'no protected data'}")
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
        fns = function_bits_of(pm)
        if fns is not None:
            print(f"  functions     : {function_names(fns)} (0x{fns:08x})")
        ident = cluster_identity_of(pm)
        if ident is not None:
            cid, uid = ident
            print(f"  cluster       : "
                  f"{f'0x{cid:016x}' if cid else 'none'}")
            print(f"  uid           : {uid.hex() if uid else 'unknown'}")


def cmd_schema(ctrl: Control) -> None:
    data = ctrl.expect_ok(CMD_GET_SCHEMA_VERSION)
    (schema,) = struct.unpack("<H", data[:2])
    print(f"  schema version: {schema}")


def cmd_identity(ctrl: Control, short_id: int = 0) -> None:
    # COMMON GET_IDENTITY: the identity block the USB control interface also
    # answers as its Feature report. Works over USB, BLE and relayed.
    ident = parse_identity(ctrl.read(NS_COMMON, CMD_GET_IDENTITY, short_id))
    if ident is None:
        raise ControlError("GET_IDENTITY: not a valid identity block")
    major, minor = ident.pop("proto")
    print(f"  protocol           : {major}.{minor}")
    pers = ident.pop("personality", None)
    if pers is not None:
        print(f"  personality        : {PERSONALITY_NAMES.get(pers, pers)}")
    flags = ident.pop("flags", 0)
    names = [n for b, n in sorted(ID_FLAG_NAMES.items()) if flags >> b & 1]
    print(f"  flags              : {', '.join(names) if names else '(none)'}")
    caps = ident.pop("hw_caps", 0)
    cap_names = [n for b, n in sorted(HW_CAP_NAMES.items()) if caps >> b & 1]
    print(f"  hw_caps            : {', '.join(cap_names) if cap_names else '(none)'}")
    for node in ident.pop("nodes", []):
        state = ", ".join(sorted(node["state"])) or "offline"
        sid = f" short_id 0x{node['short_id']:04x}" if "short_id" in node else ""
        print(f"  node               : {node['uid'].hex()} "
              f"{PERSONALITY_NAMES.get(node['personality'], node['personality'])} ({state}){sid}")
    for key, val in ident.items():
        shown = val.hex() if isinstance(val, bytes) else (hex(val) if isinstance(val, int) else val)
        print(f"  {key!s:<19}: {shown}")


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


def read_fw_info(ctrl: Control, short_id: int = 0) -> list[tuple[int, bytes]]:
    """COMMON.FW_GET_INFO, every page -> [(type, value)] (firmware update plan,
    phase 1a). Unknown record types are kept: a reader skips what it does not know."""
    blob, total = b"", None
    while total is None or len(blob) < total:
        data = ctrl.universal_ok(NS_COMMON, CMD_FW_GET_INFO, short_id,
                                 struct.pack("<H", len(blob)), retries=2)
        if len(data) < 2:
            raise ControlError("fw-info page too short")
        total = struct.unpack_from("<H", data)[0]
        if len(data) == 2 and len(blob) < total:
            raise ControlError("fw-info page carried nothing")
        blob += data[2:]
    recs, o = [], 0
    while o + 2 <= len(blob):
        t, n = blob[o], blob[o + 1]
        recs.append((t, blob[o + 2:o + 2 + n]))
        o += 2 + n
    return recs


def cmd_fw_info(ctrl: Control, short_id: int = 0) -> None:
    for t, v in read_fw_info(ctrl, short_id):
        if t == FW_INFO_CLASS:
            print(f"  image class : {FW_CLASSES.get(v[0], v[0])}")
        elif t == FW_INFO_UNIT_ID:
            print(f"  unit id     : {v.hex()}")
        elif t == FW_INFO_BOARD:
            print(f"  board       : {v.decode(errors='replace')}")
        elif t == FW_INFO_HW_ID:
            print(f"  hw id       : {v.decode(errors='replace')}")
        elif t == FW_INFO_VERSION:
            which = {0: "main", 1: "coproc"}.get(v[0], f"image {v[0]}")
            print(f"  version     : {which} {v[1]}.{v[2]}.{v[3]}")
        elif t == FW_INFO_ROUTE:
            idx, kind, flags, manual, vid, pid = struct.unpack("<BBBBHH", v[:8])
            usb = f" {vid:04x}:{pid:04x}" if flags & FW_ROUTE_F_USB_ID else ""
            soft = "software entry" if flags & FW_ROUTE_F_SOFTWARE else "no software entry"
            hand = (f"; by hand: {FW_MANUAL_ENTRY.get(manual, manual)}"
                    if flags & FW_ROUTE_F_MANUAL else "")
            print(f"  route {idx}     : {FW_ROUTE_KINDS.get(kind, kind)}{usb}, {soft}{hand}")
        elif t == FW_INFO_HW_HASH:
            print(f"  hw hash     : {v.hex()}")
        elif t == FW_INFO_SOURCE:
            print(f"  source      : {v.decode(errors='replace')}")
        elif t == FW_INFO_SLOT:
            s0, s1 = struct.unpack("<BBH", v[1:5]), struct.unpack("<BBH", v[5:9])
            flags, cap = v[9], struct.unpack("<I", v[10:14])[0]
            state = [n for b, n in ((FW_SLOT_F_CONFIRMED, "confirmed"), (FW_SLOT_F_TEST, "TEST"),
                                    (FW_SLOT_F_PENDING, "swap pending")) if flags & b]
            other = "{}.{}.{}".format(*s1) if flags & FW_SLOT_F_SLOT1 else "empty"
            print(f"  slots       : running {'.'.join(map(str, s0))} ({', '.join(state) or '-'}),"
                  f" slot 1 {other}, max {cap} B")
        elif t == FW_INFO_BOOT_SERIAL:
            print(f"  route {v[0]} usb  : bootloader serial {v[1:].decode(errors='replace')}")
        elif t == FW_INFO_UPDATE:
            cs, checks, route, dflt = struct.unpack("<HBBB", v[:5])
            names = [n for b, n in ((UPDATE_CHECK_USB, "usb"), (UPDATE_CHECK_APP, "app"))
                     if checks & b]
            r = "first software" if route == 0xFF else str(route)
            print(f"  update      : confirm within {cs} s on {'+'.join(names) or 'boot'},"
                  f" bootloader key -> route {r} (defaults mask 0x{dflt:02x})")
        else:
            print(f"  record 0x{t:02x}  : {v.hex()}")


def _update_opener(args: argparse.Namespace, want: Want):
    """Open the unit afresh: it reboots in between, and comes back as another
    hidraw (and the dongle as another USB device)."""
    def open_ctrl(unit: str | None = None) -> Control:
        ctrl = open_link(want, args.vid, args.pid, None) if unit is None or args.pid is not None \
            else _open_unit(args.vid, unit)
        if args.seal:
            seal_session(ctrl, args.key_file, 0)
        return ctrl
    return open_ctrl


def _open_unit(vid: int | None, unit: str) -> Control:
    """The control interface whose FW_GET_INFO unit id is @p unit, whatever
    its kind: `recover` may be bringing back a dongle while a node is attached."""
    for ci in list_control_interfaces(vid):
        try:
            ctrl = Link(backend=open_interface(ci))
        except OSError:
            continue
        try:
            if fw_update.read_info(ctrl)["unit"] == unit:
                return ctrl
        except (ControlError, OSError):
            pass
        ctrl.close()
    raise ControlError("not among the attached units")


def cmd_update(args: argparse.Namespace, want: Want = WANT_NODE) -> None:
    """The update flow (fw_update.py): prepare and cache, then the route's
    backend (remappr-slot: write, apply, confirm; a bootloader route: enter,
    find it by serial, write), then check the version and the config."""
    open_ctrl = _update_opener(args, want)
    ctrl = open_link(want, args.vid, args.pid, args.hidraw)
    if args.seal:
        seal_session(ctrl, args.key_file, 0)
    try:
        info = fw_update.read_info(ctrl)
        state = fw_update.pending(info["unit"])
        if args.resume:
            if state is None:
                raise ControlError(f"no cached update for unit {info['unit']}")
            d = os.path.join(fw_update.cache_root(), info["unit"])
            print(f"  resuming the update to {state.get('version')} ({state['phase']})")
        else:
            if args.image:
                image, meta = fw_update.raw_image(args.image, info, args.route)
            elif args.previous or args.package:
                pkg = fw_update.previous_package(info["unit"]) if args.previous else args.package
                image, meta = fw_update.load_package(pkg, info, args.keys, args.route)
            else:
                raise ControlError("give a package, --previous, --image or --resume")
            d, state = fw_update.prepare(ctrl, image, meta, info)
            was = info.get("slot", {}).get("running") or info["versions"].get(0)
            new = (fw_update.image_version(image) if state["route"] == "remappr-slot"
                   else meta.get("version") or "?")
            print(f"  unit {info['unit']}: {was} -> {new}, {len(image)} B over {state['route']}")
    finally:
        ctrl.close()
    fw_update.install(open_ctrl, d, state)
    print("  update done")


def cmd_recover(args: argparse.Namespace) -> None:
    """A bootloader on USB (entered by hand, or left by a cut update): match it
    to a unit by its serial and install, or list what is there."""
    fw_update.recover(_update_opener(args, WANT_NODE), args.package, args.serial, args.keys)
    print("  recover done")


def cmd_update_status(ctrl: Control) -> None:
    dev, cached = fw_update.status(ctrl)
    if "state" in dev:  # no FW_STATUS on a unit without the remappr-slot route
        print(f"  device: {FW_XFER_STATES.get(dev['state'], dev['state'])}, "
              f"{dev['received']}/{dev['size']} B (id {dev['id']})")
    else:
        print("  device: no in-app slot (bootloader routes only)")
    slot = dev["info"].get("slot")
    if slot:
        print(f"  running {slot['running']}, flags 0x{slot['flags']:02x}, max {slot['max']} B")
    print(f"  cached update: {cached['phase']} to {cached.get('version')}" if cached
          else "  cached update: none")


def cmd_enter_bootloader(ctrl: Control, route: int, short_id: int = 0) -> None:
    """COMMON.ENTER_BOOTLOADER(route) — mutating + owner-sealed like UNPAIR_RADIO;
    the device replies, then reboots into that route's bootloader."""
    ctrl.mutate(NS_COMMON, CMD_ENTER_BOOTLOADER, short_id, bytes([route]) + FW_ENTER_GUARD)
    where = f"node 0x{short_id:04x}" if short_id else "attached device"
    print(f"  {where}: rebooting into route {route}")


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
        show = lambda v: "-" if v is None else f"{v}%"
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


def cmd_cluster_info(ctrl: Control, short_id: int = 0) -> None:
    """CLUSTER.GET_CLUSTER_INFO."""
    i = decode_cluster_info(ctrl.read(NS_CLUSTER, CLUSTER_GET_INFO, short_id))
    cid = f"0x{i['id']:016x}" if i["id"] else "none"
    print(f"  cluster id    : {cid} ({CLUSTER_ID_SOURCES.get(i['id_source'], i['id_source'])}"
          f"{', locked' if i['locked'] else ''})")
    print(f"  mode          : {'coordinated' if i['mode'] == 0 else 'alone'}"
          f"{' (version skew)' if i['skew'] else ''}")
    print(f"  forwarding    : {'physical (mode A)' if i['fwd_mode'] else 'resolved (mode B)'}")
    if i["ble_peer"]:
        print("  peer link     : BLE (adds at least 7.5 ms, not for gaming)")
    print(f"  coordinator   : {i['coordinator']}")
    print(f"  members       : {i['member_count']}")
    src = i["my_side_source"]
    print(f"  this node     : short-id {i['my_short_id']}, side {side_name(i['my_side'])}"
          f"{f' ({SIDE_SOURCES.get(src, src)})' if src is not None else ''}"
          f"{' CONFLICT: runs the complement of its claimed side' if i['side_conflict'] else ''}")


def cmd_cluster_members(ctrl: Control, short_id: int = 0) -> None:
    """CLUSTER.GET_MEMBERS, every page."""
    start, total = 0, 1
    while start < total:
        total, recs = decode_cluster_members(
            ctrl.read(NS_CLUSTER, CLUSTER_GET_MEMBERS, short_id, bytes([start])))
        if not recs:
            break
        for m in recs:
            soc = "?" if m["battery"] == 0xFF else f"{m['battery']}%"
            base = "?" if m["position_base"] == 0xFFFF else m["position_base"]
            print(f"  {m['short_id']:>5}  uid {m['uid'].hex()}  side {side_name(m['side']):<7} "
                  f"{CLUSTER_LINKS.get(m['link'], m['link']):<8} fw {'.'.join(map(str, m['fw']))}  "
                  f"battery {soc}  base {base}  fns {function_names(m['function_bits'])}")
        start += len(recs)


def cmd_cluster_latency(ctrl: Control, member: int, clear: bool, short_id: int = 0) -> None:
    """CLUSTER.GET_LATENCY: one member's capture -> arrival histogram (§11.1)."""
    flags = CLUSTER_LATENCY_FLAG_CLEAR if clear else 0
    r = decode_cluster_latency(
        ctrl.read(NS_CLUSTER, CLUSTER_GET_LATENCY, short_id, struct.pack("<HB", member, flags)))
    total = sum(c for _, c in r["buckets"])
    print(f"  member {r['short_id']}  link {CLUSTER_LINKS.get(r['link'], r['link'])}  "
          f"{total} sample(s){'  (cleared)' if clear else ''}")
    for bound, count in r["buckets"]:
        label = f"< {bound} us" if bound is not None else "above"
        print(f"    {label:>12}  {count}")

    def us(v: int | None) -> str:
        return "above the top bucket" if v is None else f"< {v} us"

    if total:
        print(f"  p50 {us(latency_percentile_us(r['buckets'], 50))}, "
              f"p99 {us(latency_percentile_us(r['buckets'], 99))}")


def cmd_cluster_set_id(ctrl: Control, cluster_id: int, short_id: int = 0) -> None:
    """CLUSTER.SET_CLUSTER_ID (sealed): 0 clears it."""
    ctrl.mutate(NS_CLUSTER, CLUSTER_SET_ID, short_id, struct.pack("<Q", cluster_id))
    print(f"  cluster id <- {f'0x{cluster_id:016x}' if cluster_id else 'cleared'}")


def cmd_cluster_set_side(ctrl: Control, side: str, short_id: int = 0) -> None:
    """CLUSTER.SET_SIDE (sealed) on the attached node: left, right, a member
    index, or clear."""
    v = {"left": 0, "right": 1, "clear": 0xFF}.get(side)
    v = int(side, 0) if v is None else v
    ctrl.mutate(NS_CLUSTER, CLUSTER_SET_SIDE, short_id, struct.pack("<HB", CLUSTER_SELF, v))
    print(f"  side <- {side_name(v)}")


def cmd_cluster_split(ctrl: Control, short_id: int = 0) -> None:
    """CLUSTER.SPLIT (sealed): the attached node leaves and mints its own id.
    Refused (ERR_STATE) while it is wired to its cluster."""
    ctrl.mutate(NS_CLUSTER, CLUSTER_SPLIT, short_id, struct.pack("<H", CLUSTER_SELF))
    print("  split: this node minted its own cluster id")


def cmd_cluster_peer_pair(ctrl: Control, seconds: int, short_id: int = 0) -> None:
    """CLUSTER.PEER_PAIR (sealed): pair the ESB peer halves for <seconds> (0 ends it)."""
    ctrl.mutate(NS_CLUSTER, CLUSTER_PEER_PAIR, short_id, bytes([seconds]))
    print(f"  peer pairing {'for ' + str(seconds) + ' s' if seconds else 'ended'}")


def cmd_cluster_rekey(ctrl: Control, short_id: int = 0) -> None:
    """CLUSTER.REKEY (sealed): a member was removed; the coordinator makes a new
    cluster key and sends it to the members left. ERR_STATE off the coordinator."""
    ctrl.mutate(NS_CLUSTER, CLUSTER_REKEY, short_id, b"")
    print("  cluster key renewed")


def cmd_cluster_forget(ctrl: Control, member: int, short_id: int = 0) -> None:
    """CLUSTER.FORGET (sealed): remove member `member` (0xFFFF = the peer link's
    member, linked or not). The coordinator tells it, drops its peer bond and
    re-keys. ERR_STATE: not the coordinator, or a wired / deeper member still
    online (unplug it first); ERR_ARG: no such member."""
    ctrl.mutate(NS_CLUSTER, CLUSTER_FORGET, short_id, struct.pack("<H", member))
    print(f"  member 0x{member:04x} forgotten")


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
def cmd_relay_timing(ctrl: Control, short_id: int = 0, clear: bool = False) -> None:
    """Relayed request leg timings (COMMON.GET_RELAY_TIMING, link speed S3): every
    leg this device counts, n/min/mean/max and the log2 bucket percentiles."""
    where = f" (node 0x{short_id:04x} via dongle)" if short_id else ""
    print(f"  relay timing{where}:")
    for leg, name in RELAY_LEG_NAMES.items():
        data = ctrl.read(NS_COMMON, CMD_GET_RELAY_TIMING, short_id,
                         struct.pack("<BB", leg, 1 if clear else 0))
        if len(data) < 40 or data[0] != 1:
            raise ControlError(f"relay-timing reply malformed ({len(data)} B)")
        n, lo, mean, hi = struct.unpack("<HIII", data[2:16])
        if n == 0:
            continue
        hist = struct.unpack("<12H", data[16:40])
        print(f"    leg {leg} {name}: n={n} min={lo / 1000:.2f} mean={mean / 1000:.2f}"
              f" max={hi / 1000:.2f} ms  p50<={_hist_pct_ms(hist, 50)}"
              f" p90<={_hist_pct_ms(hist, 90)} p99<={_hist_pct_ms(hist, 99)} ms")


def _hist_pct_ms(hist: tuple, pct: int) -> str:
    """Upper bound (ms) of the log2 bucket holding @p pct (bucket k < 2^(7+k) us)."""
    need, run = sum(hist) * pct / 100.0, 0
    for k, c in enumerate(hist):
        run += c
        if run >= need:
            return "inf" if k == len(hist) - 1 else f"{(1 << (7 + k)) / 1000:g}"
    return "inf"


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


def _bit_names(value: int, names: tuple[str, ...]) -> str:
    return ", ".join(n for i, n in enumerate(names) if value & (1 << i)) or "-"


def cmd_behaviors(ctrl: Control, short_id: int = 0) -> None:
    """List the behaviors the device builds and those its active keymap uses but
    the device lacks (KEYBOARD GET_BEHAVIORS). Paged: re-issue with
    start += count until all `total` entries are read."""
    start, total, inert, rows = 0, 0, 0, []
    while True:
        data = ctrl.read(NS_KEYBOARD, KBD_GET_BEHAVIORS, short_id, bytes([start]))
        if len(data) < 5:
            raise ControlError(f"behavior page too short ({len(data)} B)")
        total, first, count, inert = struct.unpack("<BBBH", data[:5])
        off = 5
        for _ in range(count):
            if off + 4 > len(data) or off + 4 + data[off + 3] > len(data):
                raise ControlError("behavior page truncated")
            bid, flags, missing, nlen = data[off:off + 4]
            rows.append((bid, flags, missing, data[off + 4:off + 4 + nlen].decode()))
            off += 4 + nlen
        start = first + count
        if count == 0 or start >= total:
            break
    print(f"  {total} behaviors, {inert} keys do nothing:")
    for bid, flags, missing, name in rows:
        need = f"  needs {_bit_names(missing, BEHAVIOR_OUTPUT_NAMES)}" if missing else ""
        print(f"    {bid:>3}  {name or '?':<12} {_bit_names(flags, BEHAVIOR_FLAG_NAMES)}{need}")


def _read_paged(ctrl: Control, verb: int, decode, short_id: int) -> list[tuple]:
    """Read every page of a u16-cursor paged KEYBOARD verb. A page must start where
    asked and move forward, and the total must not change, else ControlError."""
    start, total, recs = 0, None, []
    while True:
        data = ctrl.read(NS_KEYBOARD, verb, short_id, struct.pack("<H", start))
        try:
            t, first, count, page = decode(data)
        except ValueError as e:
            raise ControlError(str(e)) from e
        if first != start or (total is not None and t != total):
            raise ControlError("page does not continue the listing")
        total = t
        recs += page
        start += count
        if start >= total:
            return recs
        if count == 0:
            raise ControlError("page made no progress")


def cmd_table_limits(ctrl: Control, short_id: int = 0) -> None:
    """The limits of every config table (KEYBOARD GET_TABLE_LIMITS)."""
    recs = _read_paged(ctrl, KBD_GET_TABLE_LIMITS, decode_table_limits, short_id)
    print(f"  {len(recs)} limits:")
    for table, res, unit, kind, mx in recs:
        name = TLIM_TABLE_NAMES.get(table, f"table {table}")
        rname = TLIM_RESOURCE_NAMES[res] if res < len(TLIM_RESOURCE_NAMES) else f"res {res}"
        uname = TLIM_UNIT_NAMES[unit] if unit < len(TLIM_UNIT_NAMES) else f"unit {unit}"
        kname = TLIM_KIND_NAMES[kind] if kind < len(TLIM_KIND_NAMES) else f"kind {kind}"
        print(f"    {name:<22} {rname:<15} {mx:>6} {uname:<6} {kname}")


def cmd_ops(ctrl: Control, short_id: int = 0) -> None:
    """Which concrete operations the device runs (KEYBOARD GET_OP_SUPPORT)."""
    recs = _read_paged(ctrl, KBD_GET_OP_SUPPORT, decode_op_support, short_id)
    print(f"  {len(recs)} operations:")
    for domain, op, flags, missing, amin, amax in recs:
        if domain == OP_DOMAIN_PERIPHERAL and op < len(PERIPHERAL_KIND_NAMES):
            name = f"peripheral {PERIPHERAL_KIND_NAMES[op]}"
        else:
            name = f"domain {domain} op {op}"
        state = "available" if flags & OP_FLAG_AVAILABLE else f"missing 0x{missing:02x}"
        print(f"    {name:<24} {state:<14} arg {amin}..{amax}")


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
    if ns == NS_CLUSTER and event_id == CLUSTER_EVENT_CONFIG_REFUSED and len(payload) >= 12:
        sid = payload[0] | (payload[1] << 8)
        ver, crc = struct.unpack_from("<II", payload, 3)
        why = CLUSTER_REFUSE_NAMES.get(payload[11], f"reason {payload[11]}")
        print(f"  cluster config-refused short-id {sid}: kept its own config, not "
              f"v{ver} crc 0x{crc:08x} ({why})  seq={seq}")
    elif ns == NS_CLUSTER and event_id in CLUSTER_EVENT_NAMES and len(payload) >= 3:
        sid, n = payload[0] | (payload[1] << 8), payload[2]
        uid = payload[3:3 + n].hex() or "?"
        print(f"  cluster {CLUSTER_EVENT_NAMES[event_id]} short-id {sid} uid {uid}  seq={seq}")
    elif event_id == EVT_ROLE and len(payload) >= 4:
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
    """Subscribe to cluster role-transition and membership events (RUCP
    SUBSCRIBE_EVENTS, §7.5) and stream them until Ctrl-C, then unsubscribe."""
    data = ctrl.universal_ok(NS_COMMON, CMD_SUBSCRIBE_EVENTS, 0,
                             struct.pack("<I", EVT_CLASS_ROLE | EVT_CLASS_CLUSTER))
    active = struct.unpack("<I", data[:4])[0] if len(data) >= 4 else 0
    if not (active & EVT_CLASS_ROLE):
        print(f"  warning: device did not accept the ROLE class "
              f"(active mask 0x{active:08x})")
    if not (active & EVT_CLASS_CLUSTER):
        print("  (no cluster membership events: the device has no CLUSTER namespace)")
    print("  watching cluster role and membership (Ctrl-C to stop)...")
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
                              struct.pack("<I", EVT_CLASS_ROLE | EVT_CLASS_CLUSTER))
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


# ---- verbs added by the 2026-11 later audit (L2.5) ---------------------------

def _where(short_id: int) -> str:
    return f" (node 0x{short_id:04x} via dongle)" if short_id else ""


def cmd_caps(ctrl: Control, short_id: int = 0) -> None:
    """COMMON.GET_CAPABILITIES — the optional verb families this node serves."""
    data = ctrl.read(NS_COMMON, CMD_GET_CAPABILITIES, short_id)
    if len(data) < 4:
        raise ControlError(f"capabilities payload too short ({len(data)} B)")
    caps = struct.unpack_from("<I", data)[0]
    print(f"  capabilities{_where(short_id)}: {bit_names(caps, CAPABILITY_NAMES)} "
          f"(0x{caps:08x})")


def cmd_manifest(ctrl: Control, short_id: int = 0) -> None:
    """COMMON.GET_MANIFEST — every served namespace, its version and verbs
    (seal = sealed under auth, mut = mutating), then the limits."""
    man = parse_manifest(ctrl.read(NS_COMMON, CMD_GET_MANIFEST, short_id))
    for d in man["namespaces"]:
        name = NS_NAMES.get(d["ns"], f"0x{d['ns']:02x}")
        print(f"  {name} (ns 0x{d['ns']:02x}) v{d['version']}: {len(d['verbs'])} verb(s)")
        for verb, flags, min_arg in d["verbs"]:
            tags = [t for t, bit in (("seal", VFLAG_SEAL), ("mut", VFLAG_MUT)) if flags & bit]
            print(f"    0x{verb:02x}  min arg {min_arg:>2} B  {' '.join(tags)}")
    if man["limits"] is not None:
        lim = man["limits"]
        print(f"  limits: chunk {lim['max_unsealed_chunk']}/{lim['max_sealed_chunk']} B "
              f"(plain/sealed), align {lim['blob_align']} B, config <= "
              f"{lim['max_config_bytes']} B")


def _config_header(ctrl: Control, staged: bool, short_id: int) -> dict:
    return parse_rmbc_header(ctrl.read(NS_COMMON, CMD_GET_CONFIG_METADATA, short_id,
                                       bytes([1 if staged else 0])))


def cmd_config_meta(ctrl: Control, staged: bool, short_id: int = 0) -> None:
    """COMMON.GET_CONFIG_METADATA — the RMBC header of the active (or staged)
    config. ERR_STATE: no such config."""
    h = _config_header(ctrl, staged, short_id)
    print(f"  {'staged' if staged else 'active'} config{_where(short_id)}: "
          f"version {h['config_version']}, {h['body_len']} B body, crc32 "
          f"0x{h['crc32']:08x}, schema {h['schema']} (reader >= {h['min_reader']})"
          f"{'' if h['magic_ok'] else ', BAD MAGIC'}")


def cmd_stage_offset(ctrl: Control, short_id: int = 0) -> None:
    """COMMON.QUERY_STAGE_OFFSET — bytes staged by an open WRITE_CONFIG (for a
    resume). ERR_STATE: no write in progress."""
    data = ctrl.read(NS_COMMON, CMD_QUERY_STAGE_OFFSET, short_id)
    print(f"  staged so far: {struct.unpack_from('<I', data)[0]} B")


PULL_CHUNK_FALLBACK = 48


def cmd_pull(ctrl: Control, out_path: str, short_id: int = 0) -> None:
    """READ_CONFIG_CHUNK the whole active config into @p out_path. Private
    macro steps and the cluster PSK read back as zeros (§17 / §6 N5b), so
    the CRC then differs; that is reported, not an error."""
    h = _config_header(ctrl, False, short_id)
    total = RMBC_HEADER_LEN + h["body_len"]
    try:
        chunk = parse_limits(ctrl.read(NS_COMMON, CMD_GET_LIMITS, short_id))["max_unsealed_chunk"]
    except StatusError:
        chunk = PULL_CHUNK_FALLBACK
    blob = bytearray()
    while len(blob) < total:
        n = min(chunk, total - len(blob))
        part = ctrl.read(NS_COMMON, CMD_READ_CONFIG_CHUNK, short_id,
                         struct.pack("<IH", len(blob), n))
        if not part:
            raise ControlError(f"READ_CONFIG_CHUNK @{len(blob)} returned no data")
        blob += part
    with open(out_path, "wb") as f:
        f.write(blob)
    crc_ok = zlib.crc32(bytes(blob[RMBC_HEADER_LEN:])) & 0xFFFFFFFF == h["crc32"]
    print(f"  {out_path}: {len(blob)} B, config version {h['config_version']}"
          f"{'' if crc_ok else ' (crc differs: private macros / cluster PSK are redacted on read)'}")


def cmd_rollback(ctrl: Control, short_id: int = 0) -> None:
    """COMMON.ROLLBACK_CONFIG — back to the config before the last commit."""
    ctrl.mutate(NS_COMMON, CMD_ROLLBACK_CONFIG, short_id)
    print(f"  rolled back{_where(short_id)}")


def cmd_layer_state(ctrl: Control, short_id: int = 0) -> None:
    """KEYBOARD.GET_LAYER_STATE — base layer, effective active layer, count."""
    st = parse_layer_state(ctrl.read(NS_KEYBOARD, KBD_GET_LAYER_STATE, short_id))
    print(f"  base layer {st['base']}, active layer {st['active']}, "
          f"{st['count']} layer(s){_where(short_id)}")


def cmd_set_layer(ctrl: Control, layer: int, short_id: int = 0) -> None:
    """KEYBOARD.SET_BASE_LAYER — switch the base layer (live)."""
    ctrl.mutate(NS_KEYBOARD, KBD_SET_BASE_LAYER, short_id, bytes([layer]))
    print(f"  base layer -> {layer}")


def cmd_rgb(ctrl: Control, effect: int, hue: int, sat: int, val: int, speed: int,
            short_id: int = 0) -> None:
    """LIGHTING.SET_RGB — effect + colour; the firmware owns the epoch clock.
    ERR_INVALID: an effect the node does not know."""
    ctrl.mutate(NS_LIGHTING, LIGHT_SET_RGB, short_id, bytes([effect, hue, sat, val, speed]))
    print(f"  rgb effect {effect} hue {hue} sat {sat} val {val} speed {speed}")


def cmd_profiles(ctrl: Control, short_id: int = 0) -> None:
    """PROFILES.GET_PROFILE_STATUS — the BLE host slots."""
    st = parse_profile_status(ctrl.read(NS_PROFILES, PROFILE_GET_STATUS, short_id))
    print(f"  {len(st['slots'])} profile slot(s), active {st['active']}{_where(short_id)}")
    for i, slot in enumerate(st["slots"]):
        flags = [t for t in ("bonded", "connected") if slot[t]] or ["empty"]
        print(f"    slot {i}{' *' if i == st['active'] else '  '} {', '.join(flags)}")


def cmd_profile_op(ctrl: Control, verb: int, slot: int, short_id: int = 0) -> None:
    """PROFILES.SELECT_PROFILE / CLEAR_PROFILE one slot."""
    ctrl.mutate(NS_PROFILES, verb, short_id, bytes([slot]))
    print(f"  slot {slot} {'selected' if verb == PROFILE_SELECT else 'cleared'}")


def cmd_part_io(ctrl: Control, part: int, short_id: int = 0) -> None:
    """PART.GET_IO — what the part emits and accepts, paged by first entry."""
    entries, total = [], 1
    while len(entries) < total:
        total, page = parse_part_io_page(ctrl.read(NS_SENSOR, SENSOR_GET_IO, short_id,
                                                   bytes([part, len(entries)])))
        if not page:
            break
        entries += page
    print(f"  part {part}: {len(entries)} io entr{'y' if len(entries) == 1 else 'ies'}")
    for e in entries:
        kind = PART_IO_KIND_NAMES.get(e["kind"], f"0x{e['kind']:02x}")
        way = "out" if e["kind"] & PART_IO_OUTPUT else "in "
        wake = " wake" if not e["kind"] & PART_IO_OUTPUT and e["flags"] & PART_IO_F_WAKE else ""
        print(f"    {way} {kind:<8} ch {e['first_ch']}..{e['first_ch'] + e['count'] - 1}  "
              f"flags 0x{e['flags']:02x}{wake}  a {e['a']}  b {e['b']}")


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
    **dict.fromkeys(("get-layout", "get-bounds", "behaviors", "unicode-mode", "set-unicode",
                     "layer-state", "set-layer"), "keyboard"),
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
    p.add_argument("--vid", type=lambda x: int(x, 0), default=None,
                   help="only devices with this USB vendor id (default: any)")
    p.add_argument("--pid", type=lambda x: int(x, 0), default=None,
                   help="USB PID to open (default: find the device by its role "
                        "and personality)")
    p.add_argument("--hidraw", default=None,
                   help="force a /dev/hidrawN control interface (skip auto-detect)")
    p.add_argument("--via-member", type=lambda x: int(x, 0), default=None,
                   metavar="SHORT_ID",
                   help="reach this cluster member through the attached node's "
                        "CLUSTER.RELAY (universal verbs; a member with auth on "
                        "refuses plaintext writes)")
    p.add_argument("--seal", action="store_true",
                   help="open a §19 session first and seal the mutations (needed "
                        "when the device's control auth is on)")
    p.add_argument("--key", dest="key_file", default=None,
                   help="host identity key for --seal (default "
                        "$XDG_CONFIG_HOME/remappr/host_id.key, mode 0600)")
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info", help="GET_DEVICE_INFO")
    sub.add_parser("schema", help="GET_SCHEMA_VERSION")
    idp = sub.add_parser("identity", help="GET_IDENTITY (the identity block)")
    idp.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                     help="node short_id behind the dongle (0 = attached device)")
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
                        help="update the dongle through its Nordic bootloader "
                             "(= update --route nordic-dfu)")
    ud.add_argument("firmware",
                    help=".remappr-fw package, or (bench) a Nordic DFU .zip")
    ud.add_argument("--keys", default=None,
                    help="directory of the manifest and class keys (default keys/dev)")
    up = sub.add_parser("update",
                        help="update the attached unit: remappr-slot (FW verbs, confirms) "
                             "or a bootloader route; resumable, checks the config")
    up.add_argument("package", nargs="?",
                    help=".remappr-fw package (tools/fwpkg); omit with --resume/--previous")
    up.add_argument("--resume", action="store_true",
                    help="carry on with the unit's cached update")
    up.add_argument("--previous", action="store_true",
                    help="put back the package installed before the last good one (D11)")
    up.add_argument("--route", default=None,
                    help="force a route kind (remappr-slot, usb-dfu, usb-dfuse, nordic-dfu, uf2)")
    up.add_argument("--image", default=None,
                    help="bench: a raw file (signed image, DFU .zip, .uf2), no package checks")
    up.add_argument("--keys", default=None,
                    help="directory of the manifest and class keys (default keys/dev)")
    sub.add_parser("update-status",
                   help="the unit's FW_STATUS, slots and this host's cached update")
    rc = sub.add_parser("recover",
                        help="install into a bootloader on USB, matched to a unit by serial")
    rc.add_argument("--package", default=None,
                    help=".remappr-fw package (default: the unit's pending or last good)")
    rc.add_argument("--serial", default=None, help="which bootloader, if several")
    rc.add_argument("--keys", default=None,
                    help="directory of the manifest and class keys (default keys/dev)")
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
    ci = sub.add_parser("cluster-info", help="CLUSTER.GET_CLUSTER_INFO")
    cm = sub.add_parser("cluster-members", help="CLUSTER.GET_MEMBERS (every page)")
    clat = sub.add_parser("cluster-latency",
                          help="CLUSTER.GET_LATENCY <member short-id>: capture -> arrival histogram")
    clat.add_argument("member", type=lambda x: int(x, 0))
    clat.add_argument("--clear", action="store_true", help="zero the counts after the read")
    cid = sub.add_parser("cluster-set-id", help="CLUSTER.SET_CLUSTER_ID <id> (0 clears)")
    cid.add_argument("cluster_id", type=lambda x: int(x, 0))
    csd = sub.add_parser("cluster-set-side",
                         help="CLUSTER.SET_SIDE <left|right|clear|index> on this node")
    csd.add_argument("side")
    csp = sub.add_parser("cluster-split",
                         help="CLUSTER.SPLIT: this node leaves (unplug it from the cluster first)")
    cpp = sub.add_parser("cluster-peer-pair",
                         help="CLUSTER.PEER_PAIR <seconds>: pair the ESB peer halves (0 ends it)")
    cpp.add_argument("seconds", type=lambda x: int(x, 0), choices=range(256), metavar="seconds")
    crk = sub.add_parser("cluster-rekey",
                         help="CLUSTER.REKEY: a member was removed; make a new cluster key")
    cfg = sub.add_parser("cluster-forget",
                         help="CLUSTER.FORGET <member>: remove a peer member (0xFFFF = the peer)")
    cfg.add_argument("member", type=lambda x: int(x, 0),
                     help=f"member short-id, or 0x{CLUSTER_FORGET_PEER:04X} for the peer link")
    for sp in (hk, hs, hc, ci, cm, clat, cid, csd, csp, cpp, crk, cfg):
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
    gb = sub.add_parser("behaviors",
                        help="KEYBOARD.GET_BEHAVIORS (built and inert behaviors)")
    gb.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached node)")
    for name, text in (("table-limits", "KEYBOARD.GET_TABLE_LIMITS (limits of every config table)"),
                       ("op-support", "KEYBOARD.GET_OP_SUPPORT (concrete operations the device runs)")):
        gp = sub.add_parser(name, help=text)
        gp.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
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
    rt = sub.add_parser("relay-timing",
                        help="GET_RELAY_TIMING (link speed S3 relayed-request legs)")
    rt.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached node)")
    rt.add_argument("--clear", action="store_true", help="zero each leg after reading")
    cd = sub.add_parser("cluster-diag",
                        help="GET_CLUSTER_DIAG (§N4b-3 cluster role + peer status)")
    cd.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached node)")
    sub.add_parser("watch-role",
                   help="stream cluster role + membership events (SUBSCRIBE_EVENTS)")
    fi = sub.add_parser("fw-info",
                        help="COMMON.FW_GET_INFO (image class, versions, update routes)")
    fi.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached device)")
    eb = sub.add_parser("enter-bootloader",
                        help="COMMON.ENTER_BOOTLOADER: reboot into an update route")
    eb.add_argument("route", type=int, help="route index from fw-info")
    eb.add_argument("--short-id", type=lambda x: int(x, 0), default=0,
                    help="node short_id behind the dongle (0 = attached device)")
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
    # Verbs added by the 2026-11 later audit (L2.5).
    num = lambda x: int(x, 0)
    new = [sub.add_parser("caps", help="COMMON.GET_CAPABILITIES (verb families served)"),
           sub.add_parser("manifest", help="COMMON.GET_MANIFEST (namespaces, verbs, limits)")]
    cm = sub.add_parser("config-meta", help="COMMON.GET_CONFIG_METADATA (config header)")
    cm.add_argument("--staged", action="store_true", help="the staged config, not the active")
    pl = sub.add_parser("pull", help="READ_CONFIG_CHUNK the active config into a file")
    pl.add_argument("out", help="file to write the blob to")
    new += [cm, pl, sub.add_parser("stage-offset", help="COMMON.QUERY_STAGE_OFFSET"),
            sub.add_parser("rollback", help="COMMON.ROLLBACK_CONFIG (previous config)"),
            sub.add_parser("layer-state", help="KEYBOARD.GET_LAYER_STATE")]
    sl = sub.add_parser("set-layer", help="KEYBOARD.SET_BASE_LAYER <layer> (live)")
    sl.add_argument("layer", type=num)
    rg = sub.add_parser("rgb", help="LIGHTING.SET_RGB <effect> <hue> <sat> <val> <speed>")
    for name in ("effect", "hue", "sat", "val", "speed"):
        rg.add_argument(name, type=num)
    new += [sl, rg, sub.add_parser("profiles", help="PROFILES.GET_PROFILE_STATUS (BLE slots)")]
    for name, verb in (("profile-select", "SELECT_PROFILE"), ("profile-clear", "CLEAR_PROFILE")):
        sp = sub.add_parser(name, help=f"PROFILES.{verb} <slot>")
        sp.add_argument("slot", type=num)
        new.append(sp)
    pio = sub.add_parser("part-io", help="PART.GET_IO <part> (what a part emits/accepts)")
    pio.add_argument("sensor", type=int, metavar="part")
    new.append(pio)
    for sp in new:
        sp.add_argument("--short-id", type=num, default=0,
                        help="node short_id behind the dongle (0 = attached device)")
    return p


def _joy_map_arg(a: argparse.Namespace) -> bytes:
    flags = (JOY_FLAG_INVERT if a.invert else 0) | (JOY_FLAG_RADIAL if a.radial else 0)
    return bytes([a.input, JOY_AXIS_IDS[a.axis], flags])


# subcommand -> handler(ctrl, args).
COMMANDS = {
    "info": lambda c, a: cmd_info(c),
    "schema": lambda c, a: cmd_schema(c),
    "identity": lambda c, a: cmd_identity(c, a.short_id),
    "limits": lambda c, a: cmd_limits(c, a.short_id),
    "link-limits": lambda c, a: cmd_link_limits(c),
    "monitor": lambda c, a: cmd_monitor(c),
    "push": lambda c, a: cmd_push(c, a.blob, a.short_id),
    "list-nodes": lambda c, a: cmd_list_nodes(c),
    "get-master": lambda c, a: cmd_get_master(c),
    "node-info": lambda c, a: cmd_node_info(c, a.short_id),
    "pair-window": lambda c, a: cmd_pair_window(c, a.close),
    "forget": lambda c, a: cmd_forget(c, a.short_id),
    "clear-bonds": lambda c, a: cmd_clear_bonds(c),
    "nkro": lambda c, a: cmd_nkro(c, a.mode),
    "link-stats": lambda c, a: cmd_link_stats(c),
    "change-channels": lambda c, a: cmd_change_channels(c, a.channels),
    "pipe-table": lambda c, a: cmd_pipe_table(c),
    "relay-info": lambda c, a: cmd_relay_info(c, a.short_id),
    "mouse-config": lambda c, a: cmd_mouse_config(c, a.short_id),
    "set-dpi": lambda c, a: cmd_mouse_set(c, MOUSE_SET_DPI, struct.pack("<H", a.dpi),
                                          f"dpi {a.dpi}", a.short_id),
    "set-accel": lambda c, a: cmd_mouse_set(c, MOUSE_SET_ACCEL_PROFILE, bytes([a.profile]),
                                            f"accel profile {a.profile}", a.short_id),
    "set-scroll": lambda c, a: cmd_mouse_set(c, MOUSE_SET_SCROLL_MODE, bytes([a.mode]),
                                             f"scroll mode {a.mode}", a.short_id),
    "joy-state": lambda c, a: cmd_joy_state(c, a.short_id),
    "joy-config": lambda c, a: cmd_joy_config(c, a.short_id),
    "joy-map": lambda c, a: cmd_joy_set(c, JOY_SET_AXIS_MAP, _joy_map_arg(a),
                                        f"input {a.input} -> {a.axis} (live)", a.short_id),
    "joy-deadzone": lambda c, a: cmd_joy_set(
        c, JOY_SET_DEADZONE, bytes([a.input, a.inner, a.outer]),
        f"input {a.input} deadzone {a.inner}%/{a.outer}% (live)", a.short_id),
    "joy-cal": lambda c, a: cmd_joy_cal(
        c, JOY_CAL_ALL if a.input == "all" else int(a.input), a.step, a.short_id),
    "sensors": lambda c, a: cmd_sensors(c, a.short_id),
    "sensor-get": lambda c, a: cmd_sensor_get(c, a.sensor, a.setting, a.short_id, a.ch),
    "sensor-set": lambda c, a: cmd_sensor_set(c, a.sensor, a.setting, a.value, a.short_id,
                                              a.ch),
    "host-keys": lambda c, a: cmd_host_keys(c, a.short_id),
    "host-set": lambda c, a: cmd_host_set(c, a.key, a.kind, a.value, a.short_id),
    "host-clear": lambda c, a: cmd_host_clear(c, a.short_id),
    "cluster-info": lambda c, a: cmd_cluster_info(c, a.short_id),
    "cluster-members": lambda c, a: cmd_cluster_members(c, a.short_id),
    "cluster-latency": lambda c, a: cmd_cluster_latency(c, a.member, a.clear, a.short_id),
    "cluster-set-id": lambda c, a: cmd_cluster_set_id(c, a.cluster_id, a.short_id),
    "cluster-set-side": lambda c, a: cmd_cluster_set_side(c, a.side, a.short_id),
    "cluster-split": lambda c, a: cmd_cluster_split(c, a.short_id),
    "cluster-peer-pair": lambda c, a: cmd_cluster_peer_pair(c, a.seconds, a.short_id),
    "cluster-rekey": lambda c, a: cmd_cluster_rekey(c, a.short_id),
    "cluster-forget": lambda c, a: cmd_cluster_forget(c, a.member, a.short_id),
    "sensor-cal": lambda c, a: cmd_sensor_cal(c, a.sensor, a.step, a.proc, a.watch,
                                              a.short_id, a.ch),
    "sensor-metrics": lambda c, a: cmd_sensor_metrics(c, a.sensor, a.short_id, ch=a.ch),
    "haptic": lambda c, a: cmd_haptic(c, a.effect, a.intensity, a.duration, a.short_id),
    "display": lambda c, a: cmd_display(c, a.slot, a.text, a.clear, a.invert, a.short_id),
    "get-layout": lambda c, a: cmd_get_layout(c, a.short_id),
    "behaviors": lambda c, a: cmd_behaviors(c, a.short_id),
    "table-limits": lambda c, a: cmd_table_limits(c, a.short_id),
    "op-support": lambda c, a: cmd_ops(c, a.short_id),
    "get-inputs": lambda c, a: cmd_get_inputs(c, a.short_id),
    "get-bounds": lambda c, a: cmd_get_bounds(c, a.short_id),
    "unicode-mode": lambda c, a: cmd_unicode_mode(c, a.short_id),
    "set-unicode": lambda c, a: cmd_set_unicode(c, a.mode, a.short_id),
    "diag": lambda c, a: cmd_diag(c, a.short_id),
    "err-counters": lambda c, a: cmd_err_counters(c, a.short_id),
    "relay-timing": lambda c, a: cmd_relay_timing(c, a.short_id, a.clear),
    "cluster-diag": lambda c, a: cmd_cluster_diag(c, a.short_id),
    "watch-role": lambda c, a: cmd_watch_role(c),
    "unpair": lambda c, a: cmd_unpair(c, a.short_id),
    "fw-info": lambda c, a: cmd_fw_info(c, a.short_id),
    "update-status": lambda c, a: cmd_update_status(c),
    "enter-bootloader": lambda c, a: cmd_enter_bootloader(c, a.route, a.short_id),
    "rate-limits": lambda c, a: cmd_rate_limits(c, a.short_id),
    "set-rate": lambda c, a: cmd_set_rate(c, a.hz, a.short_id),
    # Verbs the CLI lacked until the 2026-11 later audit (L2.5).
    "caps": lambda c, a: cmd_caps(c, a.short_id),
    "manifest": lambda c, a: cmd_manifest(c, a.short_id),
    "config-meta": lambda c, a: cmd_config_meta(c, a.staged, a.short_id),
    "stage-offset": lambda c, a: cmd_stage_offset(c, a.short_id),
    "pull": lambda c, a: cmd_pull(c, a.out, a.short_id),
    "rollback": lambda c, a: cmd_rollback(c, a.short_id),
    "layer-state": lambda c, a: cmd_layer_state(c, a.short_id),
    "set-layer": lambda c, a: cmd_set_layer(c, a.layer, a.short_id),
    "rgb": lambda c, a: cmd_rgb(c, a.effect, a.hue, a.sat, a.val, a.speed, a.short_id),
    "profiles": lambda c, a: cmd_profiles(c, a.short_id),
    "profile-select": lambda c, a: cmd_profile_op(c, PROFILE_SELECT, a.slot, a.short_id),
    "profile-clear": lambda c, a: cmd_profile_op(c, PROFILE_CLEAR, a.slot, a.short_id),
    "part-io": lambda c, a: cmd_part_io(c, a.sensor, a.short_id),
}


def main() -> int:
    args = build_parser().parse_args()

    if args.cmd in ("update", "update-dongle", "recover"):
        # The unit leaves and comes back as another USB device: no one session.
        try:
            if args.cmd == "update-dongle":
                is_pkg = args.firmware.endswith(".remappr-fw")
                args.package, args.image = (args.firmware, None) if is_pkg else (None, args.firmware)
                args.resume, args.previous, args.route = False, False, "nordic-dfu"
                cmd_update(args, WANT_DONGLE)
            else:
                (cmd_recover if args.cmd == "recover" else cmd_update)(args)
        except (ControlError, OSError) as e:
            print(f"error: {e}", file=sys.stderr)
            return 1
        return 0

    try:
        with open_link(want_for(args), args.vid, args.pid, args.hidraw) as ctrl:
            ctrl.via_member = args.via_member
            if args.seal and args.cmd not in DONGLE_CMDS:
                seal_session(ctrl, args.key_file, getattr(args, "short_id", 0))
            COMMANDS[args.cmd](ctrl, args)
    except (ControlError, OSError) as e:
        print(f"error: {e}", file=sys.stderr)
        if isinstance(e, StatusError) and e.status == STATUS_ERR_AUTH and args.via_member:
            print("hint: this member's control auth is on; it takes writes only "
                  "sealed with its own session", file=sys.stderr)
        elif isinstance(e, StatusError) and e.status == STATUS_ERR_AUTH and not args.seal:
            print("hint: the device's control auth is on; rerun with --seal",
                  file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
