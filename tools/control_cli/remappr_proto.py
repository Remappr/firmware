# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Remappr control protocol: wire constants, names and reply parsers.

Shared by control_cli.py, the §19 auth tools and the blob builders. It needs
no HID library, so a builder that only wants a table (make_mouse_blob
--sensor) and the unit tests run without hidapi. The transport lives in
remappr_link.py. Every value mirrors a firmware header, named beside it.
"""

from __future__ import annotations

import struct


class ControlError(Exception):
    """A control round-trip failed: transport, framing or device status."""


class Timeout(ControlError):
    """No reply (or no next fragment) arrived in time. Retryable for an
    idempotent read; never for a mutation, which may already have run."""


class FragmentLost(Timeout):
    """A §9.2 FRAG chain arrived with a hole the per-fragment sequence (§4.2)
    exposed — a fragment was dropped in transit. Retryable like a timeout."""


class StatusError(ControlError):
    """The device answered with a non-OK status (``.status``)."""

    def __init__(self, message: str, status: int):
        super().__init__(message)
        self.status = status


class AuthError(ControlError):
    """A §19 sealed exchange failed: no session, a reply that does not
    authenticate, or a replayed reply."""


REMAPPR_VID = 0x1209
# No PID here: it is a per-board CONFIG_REMAPPR_USBD_PID. A tool finds its
# device by role and personality (GET_PERSONALITY_MAP), see remappr_link.
# Control interface usage page (wire_constants.h REMAPPR_WIRE_CTRL_USAGE_PAGE).
# Beta images still on the legacy 0xFF00 page are accepted until beta exit
# (docs/plans/usb-ids-plan.md Q5).
CONTROL_USAGE_PAGE = 0xFF52
CONTROL_USAGE = 0x52
CONTROL_USAGE_PAGE_LEGACY = 0xFF00
CONTROL_USAGE_PAGES = (CONTROL_USAGE_PAGE, CONTROL_USAGE_PAGE_LEGACY)

# Identity block (wire_constants.h REMAPPR_WIRE_ID_*): the control interface's
# Feature report. magic | proto major | proto minor | fields len | fields | crc16.
ID_MAGIC = b"RMPR"
ID_HDR_LEN = 7
ID_FIELD_NAMES = {0x01: "personality", 0x02: "flags", 0x03: "hw_caps", 0x04: "uid",
                  0x05: "cluster", 0x06: "fw_version", 0x07: "board",
                  0x08: "config_version", 0x09: "node"}
# A relaying device's node field: uid[8] | personality | state bits | u16 LE
# short_id. The first dongle images send it without the short_id (10 bytes).
ID_NODE_LEN = 12
ID_NODE_MIN_LEN = 10
ID_NODE_STATE_NAMES = {0: "online", 1: "secured", 2: "member"}
ID_FLAG_NAMES = {0: "auth-required", 1: "config-locked", 2: "bootloader",
                 3: "safe-mode", 4: "factory-config", 5: "link-busy",
                 6: "coordinator", 7: "relays", 8: "dev-usb-ids"}


def crc16_kermit(data: bytes) -> int:
    """CRC-16/CCITT (Kermit), = lib/crc remappr_crc16_ccitt."""
    crc = 0
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0x8408 if crc & 1 else crc >> 1
    return crc


def parse_identity(block: bytes) -> dict | None:
    """The identity block's fields by name ({"proto": (major, minor), ...}), or
    None when @p block is not a valid Remappr identity (wrong magic, short, bad
    CRC). Unknown field types are kept under their number."""
    if len(block) < ID_HDR_LEN + 2 or block[:4] != ID_MAGIC:
        return None
    end = ID_HDR_LEN + block[6]
    if end + 2 > len(block):
        return None
    if crc16_kermit(block[:end]) != int.from_bytes(block[end:end + 2], "little"):
        return None
    out: dict = {"proto": (block[4], block[5])}
    o = ID_HDR_LEN
    while o + 2 <= end:
        t, n = block[o], block[o + 1]
        if o + 2 + n > end:
            return None
        v = bytes(block[o + 2:o + 2 + n])
        name = ID_FIELD_NAMES.get(t, t)
        if name == "personality":
            out[name] = v[0] if v else 0
        elif name in ("flags", "hw_caps", "config_version", "cluster"):
            out[name] = int.from_bytes(v, "little")
        elif name == "node":  # repeated: one per node the device relays
            if n >= ID_NODE_MIN_LEN:
                node = {"uid": v[:8], "personality": v[8],
                        "state": {s for b, s in ID_NODE_STATE_NAMES.items() if v[9] >> b & 1}}
                if n >= ID_NODE_LEN:
                    node["short_id"] = int.from_bytes(v[10:12], "little")
                out.setdefault("nodes", []).append(node)
        else:
            out[name] = v
        o += 2 + n
    return out

REPORT_LEN = 64
REQ_HDR_LEN = 4
RESP_HDR_LEN = 6

# Commands (subsys/remappr/control/include/remappr/control.h).
CMD_GET_DEVICE_INFO = 0x01
CMD_GET_SCHEMA_VERSION = 0x02
CMD_GET_PERSONALITY_MAP = 0x04
CMD_GET_LIMITS = 0x06  # COMMON: chunk/frame limits + §7.4.1 feature bitmask
CMD_GET_LINK_LIMITS = 0x09  # COMMON §8 (N6): link-profile knob min/max ranges
# Firmware update plan, phase 1a (subsys/remappr/bootloader/include/remappr/bootloader.h).
CMD_FW_GET_INFO = 0x0A       # COMMON open read: arg u16 offset -> u16 total + records
CMD_GET_IDENTITY = 0x0C      # COMMON open read: the identity block (parse_identity)
CMD_ENTER_BOOTLOADER = 0x0B  # COMMON sealed: arg u8 route + b"DFU!"
# Guarded config writes + protected data (flat COMMON, behavior-editing plan v3 §5).
CMD_GET_CONFIG_REVISION = 0x49  # open: u8 v | u8 flags | u32 ver | u32 view_crc | u32 len
CMD_WRITE_CONFIG_BEGIN_GUARDED = 0x4A  # sealed: u32 base_version | u32 base_view_crc
CMD_PRESERVE_ADD = 0x4B  # sealed: u8 kind | u8 0 | u16 source | u32 dst_off | u16 len
CMD_PRESERVE_MAP = 0x4C  # sealed: u16 start | k x u16 new macro index (0xFFFF deleted)
CMD_GET_PRIVATE_CALLS = 0x4D  # sealed read: u16 macro -> u8 n | n x u16
CONFIG_REV_ACTIVE, CONFIG_REV_GUARDED, CONFIG_REV_PROTECTED = 0x01, 0x02, 0x04
FW_ENTER_GUARD = b"DFU!"
FW_INFO_CLASS, FW_INFO_UNIT_ID, FW_INFO_BOARD, FW_INFO_VERSION, FW_INFO_ROUTE = 1, 2, 3, 4, 5
FW_INFO_HW_HASH, FW_INFO_SOURCE = 6, 7
FW_INFO_SLOT, FW_INFO_UPDATE = 8, 9  # phase 2: slot state, TBL_UPDATE in force
FW_INFO_BOOT_SERIAL = 0x0A  # phase 3: u8 route index + the bootloader's USB serial
FW_INFO_HW_ID = 0x0B  # what an update's TLV 0xa1 must match (CONFIG_REMAPPR_HW_ID)
FW_CLASSES = {0: "sim", 1: "keyboard", 2: "mouse", 3: "joystick", 4: "dongle", 5: "coproc"}
FW_ROUTE_KINDS = {1: "usb-dfu", 2: "usb-dfuse", 3: "uf2", 4: "nordic-dfu",
                  5: "mcuboot-serial", 6: "wb32-dfu", 7: "remappr-slot"}
FW_MANUAL_ENTRY = {0: "-", 1: "button", 2: "reset-button", 3: "double-tap-reset",
                   4: "boot-pin-at-reset", 5: "key-at-plug"}
FW_ROUTE_F_SOFTWARE, FW_ROUTE_F_MANUAL, FW_ROUTE_F_USB_ID = 0x01, 0x02, 0x04
FW_ROUTE_F_CHECKED, FW_ROUTE_F_REVERTS = 0x08, 0x10
FW_SLOT_F_CONFIRMED, FW_SLOT_F_TEST, FW_SLOT_F_PENDING, FW_SLOT_F_SLOT1 = 0x01, 0x02, 0x04, 0x08
# Phase 2: the remappr-slot transfer (enum remappr_fw_op). BEGIN/APPLY/CONFIRM
# sealed; WRITE/STATUS/ABORT open.
CMD_FW_BEGIN, CMD_FW_WRITE, CMD_FW_STATUS = 0x19, 0x1A, 0x1B
CMD_FW_APPLY, CMD_FW_CONFIRM, CMD_FW_ABORT = 0x1C, 0x1D, 0x1E
FW_XFER_STATES = {0: "idle", 1: "receiving", 2: "complete", 3: "resumable"}
FW_APPLY_REASONS = {1: "incomplete", 2: "no MCUboot header", 3: "hash mismatch",
                    4: "other image class", 5: "other board", 6: "flash error"}
# TBL_UPDATE (27) v1: u8 set | u16 confirm_s | u8 checks | u8 route.
TBL_UPDATE = 27
UPDATE_SET_CONFIRM_S, UPDATE_SET_CHECKS, UPDATE_SET_ROUTE = 0x01, 0x02, 0x04
UPDATE_CHECK_USB, UPDATE_CHECK_APP = 0x01, 0x02

# enum remappr_link_profile_knob order (lib/config_blob/include/remappr/link_profile.h), for the
# GET_LINK_LIMITS pretty-print.
LINK_PROFILE_KNOBS = [
    "usart_baud", "t_elect_ms", "elect_heartbeat_ms", "elect_miss_limit",
    "candidacy_stable_ms", "demotion_delay_ms", "handover_min_interval_ms",
    "power_tier", "ble_host_mode",
]
CMD_UNPAIR_RADIO = 0x18  # COMMON: forget the bonded dongle, re-arm (owner-sealed)

# GET_LIMITS feature_bitmask (§7.4.1; subsys/remappr/control/include/remappr/control.h REMAPPR_FEAT_*).
LIMITS_FEATURE_BITS = (
    (1 << 0, "hold-trigger-on-release"),
    (1 << 1, "caps-word-idle"),
    (1 << 2, "sticky-release-after"),
    (1 << 3, "macro-defaults"),
    (1 << 4, "matrix-poll-period"),
    (1 << 5, "layer-tail-v3"),
    (1 << 6, "tbl-slider"),
    (1 << 7, "tbl-display"),
    (1 << 8, "tbl-power"),
    (1 << 9, "tbl-sensor-v2"),
    (1 << 10, "tbl-mouse-v3"),
    (1 << 11, "unpair-action"),
    (1 << 12, "kbd-ext"),  # keyboard usages 0x78..0xA7 reach the host
    # Behavior families: bit 13 says bits 14-20 are valid (a bit set = the
    # family is built in); firmware without bit 13 has every family.
    (1 << 13, "behavior-families"),
    (1 << 14, "tap-hold"),
    (1 << 15, "combos"),
    (1 << 16, "macros"),
    (1 << 17, "sequences"),
    (1 << 18, "unicode"),
    (1 << 19, "conditionals"),
    (1 << 20, "key-overrides"),
    # §5.4: the device applies TBL_PERSONALITY's cluster_mode byte.
    (1 << 21, "cluster-mode"),
    # §5.8: the device applies TBL_PERSONALITY's cluster_power byte.
    (1 << 22, "cluster-power"),
    # §5.3: TBL_CLUSTER v2 with the side map.
    (1 << 23, "tbl-cluster-v2"),
    # A TBL_MACRO step may CALL another macro (REMAPPR_MACRO_CALL).
    (1 << 24, "macro-call"),
    # A config may declare any node personality, if the node can apply it.
    (1 << 25, "any-personality"),
)
CMD_GET_DIAGNOSTICS = 0x50
CMD_GET_ERROR_COUNTERS = 0x51   # §20: version|flags|u32 mic|u16 chan|u16 resync
# GET_ERROR_COUNTERS relay tail (flags bit1): one u16 per outcome, in the
# include/remappr/relay_stats.h enum order.
ERR_F_RELAY_VALID = 0x02
RELAY_STAT_NAMES = (
    "rx ok", "rx not linked", "rx replay", "rx MIC fail", "rx malformed",
    "rx abuse trip", "rx event q full", "rx request q full",
    "tx reply q full", "tx stage fail", "tx staged", "tx ACKed", "tx retry",
    "tx gave up", "tx superseded", "tx link lost",
)
CMD_GET_RATE_LIMITS = 0x52      # §7.4: ver|mask|u16 usb_cap|u16 radio_cap|u16 current
CMD_SET_REPORT_RATE = 0x53      # §7.4: arg u16 desired_hz; reply u16 applied_hz
CMD_GET_CLUSTER_DIAG = 0x54     # §N4b-3: ver|local_role|flags|u16 term|peer_count|peers
                                # §N4c tail (POSITION_FWD coord): u32 no_node|u32 oob
CMD_GET_RELAY_TIMING = 0x55     # link speed S3: arg u8 leg|u8 flags(bit0 clear);
                                # ver|leg|u16 n|u32 min|u32 mean|u32 max|u16 hist[12]
RELAY_LEG_NAMES = {             # subsys/remappr/relay_timing/include/remappr/relay_timing.h, wire-frozen ids
    1: "dongle: request in -> downlink ACKed",
    2: "node radio: decrypted -> SPI out",
    3: "node: request in -> reply handed back",
    4: "node radio: reply in -> uplink ACKed",
    5: "dongle: uplink in -> host read",
}
CMD_SUBSCRIBE_EVENTS = 0x07     # RUCP §7.5: arg u32 class mask; reply active mask
CMD_UNSUBSCRIBE = 0x08          # RUCP §7.5: arg u32 class mask (absent = all)

# Diagnostics frame (§20, lib/diagnostics/include/remappr/diagnostics.h): v1 = 49 B, v2 = 56 B
# (adds ext_flags/link_state/battery/uptime). Decoder accepts both.
DIAG_LINK_NAMES = {0: "unknown", 1: "down", 2: "up"}
DIAG_POOL_NAMES = ["cells", "combos", "subs", "macros", "conditionals",
                   "key_overrides", "leaders"]
CMD_WRITE_CONFIG_BEGIN = 0x10
CMD_WRITE_CONFIG_CHUNK = 0x11
CMD_VALIDATE_CONFIG = 0x12
CMD_COMMIT_CONFIG = 0x13
CMD_ROLLBACK_CONFIG = 0x14     # back to the config before the last COMMIT
CMD_READ_CONFIG_CHUNK = 0x15   # arg: u32 offset | u16 want -> blob bytes (redacted)

# Universal (RUCP) framing: [0xE2][UCH:8][inner]. UCH = version|ns|flags|
# request_id|target_node(u16 LE)|reserved(u16). See docs/universal-request-
# response-protocol.md §4.2 + subsys/remappr/control/include/remappr/control.h.
UNIVERSAL_TAG = 0xE2
SEALED_TAG = 0xE1
UCH_LEN = 8
UCH_VERSION = 2
UCH_FLAG_RESP = 0x01
UCH_FLAG_EVENT = 0x02        # bit1: unsolicited subscription event (§7.5)
UCH_FLAG_FRAG_MORE = 0x04   # bit2: more fragments follow for this request_id
UCH_FLAG_FRAG_FIRST = 0x08  # bit3: first fragment of a multi-frame reply
UCH_REQUEST_ID_NONE = 0xFF

# §9.2 reassembly bound: cap one in-flight chain's reassembled inner response and
# bound the inter-fragment wait, so a stuck/hostile chain cannot grow unboundedly.
FRAG_REASSEMBLY_CAP = 4096
FRAG_INTER_TIMEOUT_MS = 2000

# A relayed read (target > 0) can hit the transient §10 ERR_STATE (3) when the
# 2.4 GHz link flaps mid round-trip. Retry the read a few times (the link
# re-links in ~0.5 s) so a multi-chunk read (layout/config) doesn't abort on one
# dropped hop. Reads are idempotent; mutations must not opt in. Mirrors the TS
# client's RELAY_READ_RETRIES (src/remappr/rpc.ts).
STATUS_ERR_STATE = 3
RELAY_READ_RETRIES = 4
RELAY_RETRY_BACKOFF_S = 0.1
# A valid relayed node reply lands in ~100 ms; don't wait the dongle's full 1 s
# §10 ERR_STATE on a dropped packet — fast-fail the read at 500 ms and retry. The
# late reply/ERR_STATE for the abandoned request_id is filtered out by rid, so a
# fresh attempt is safe. (Mirrors the TS client's RELAY_READ_TIMEOUT_MS.)
RELAY_READ_TIMEOUT_MS = 500

# Namespaces (RUCP §5.1).
NS_COMMON = 0x00
NS_KEYBOARD = 0x01
NS_MOUSE = 0x02
NS_JOYSTICK = 0x03
NS_LIGHTING = 0x05
NS_DONGLE = 0x07
NS_INPUT = 0x09  # personality-neutral input verbs (input-layout plan §2)
NS_SENSOR = 0x0A  # sensor settings of any sensor class (sensor-settings plan §3)
NS_HOST = 0x0B  # values the host pushes for the screens (display part design §4)
HOST_GET_KEYS, HOST_SET_VALUE, HOST_CLEAR = 0x01, 0x02, 0x03
# Cluster identity and members (universal device model §7.1), ns_version 1.
NS_CLUSTER = 0x0C
(CLUSTER_GET_INFO, CLUSTER_GET_MEMBERS, CLUSTER_SET_ID, CLUSTER_SET_SIDE,
 CLUSTER_SPLIT) = 0x01, 0x02, 0x03, 0x04, 0x05
CLUSTER_RELAY = 0x07
# §11.1: one member's capture -> arrival histogram (u16 short_id, u8 flags).
CLUSTER_GET_LATENCY = 0x08
CLUSTER_LATENCY_FLAG_CLEAR = 0x01
# §8.4: pair the ESB peer halves (sealed, u8 seconds, 0 = end).
CLUSTER_PEER_PAIR = 0x09
# F7-Q7: a member was removed; the coordinator makes a new device cluster key
# (sealed, no args; only an image whose key is made by the device offers it).
CLUSTER_REKEY = 0x0A
CLUSTER_FORGET = 0x0B
CLUSTER_FORGET_PEER = 0xFFFF
CLUSTER_SELF = 0  # SET_SIDE / SPLIT short_id: this node
# §7.4: what nesting a frame in CLUSTER.RELAY costs (tag + UCH + request
# header; + response header back). The client takes it off the member's chunk.
CLUSTER_RELAY_REQ_OVERHEAD = 13
CLUSTER_RELAY_RESP_OVERHEAD = 15
CLUSTER_MEMBER_LEN = 23
CLUSTER_ID_SOURCES = {0: "none", 1: "minted", 2: "build", 3: "app"}
CLUSTER_SIDE_SOURCES = {0: "none", 1: "inferred", 2: "stored", 3: "strap"}
CLUSTER_LINKS = {0: "self", 1: "node-bus", 2: "esb-peer", 3: "ble-peer"}
CLUSTER_EVENT_NAMES = {0x01: "member-joined", 0x02: "member-left",
                       0x03: "coordinator-changed", 0x04: "config-refused"}
CLUSTER_EVENT_CONFIG_REFUSED = 0x04
# §5.5: why a member kept its own config (CONFIG_REFUSED reason byte).
CLUSTER_REFUSE_NAMES = {0x01: "another device", 0x02: "a table it cannot apply",
                        0x03: "too big", 0x04: "another firmware major",
                        0x05: "not stored"}
HOST_INT, HOST_TEXT, HOST_TIME = 0, 1, 2
HOST_KEYS = {"time": 0x01, "cpu": 0x02, "ram": 0x03, "media-title": 0x04,
             "media-artist": 0x05, "volume": 0x06, "notification": 0x07,
             **{f"user{i}": 0x10 + i for i in range(16)}}
HOST_DATA_MAX = 20

# DONGLE-namespace verbs (RUCP §5.9).
DONGLE_LIST_NODES = 0x01
DONGLE_GET_NODE_INFO = 0x02
DONGLE_OPEN_PAIR_WINDOW = 0x03  # arg[0]: 1 open (default) / 0 close
DONGLE_FORGET_NODE = 0x04       # arg: u16 short_id — unbond a node
DONGLE_CLEAR_ALL_BONDS = 0x05   # no arg — wipe the whole bond table
DONGLE_GET_MASTER = 0x06        # no arg — node record of the topology master (§5)
DONGLE_SET_NKRO = 0x07          # arg[0]: 1 NKRO / 0 boot 6KRO; no arg = query
DONGLE_GET_LINK_STATS = 0x08    # no arg — §16 hop map + live PER window
DONGLE_GET_PIPE_TABLE = 0x09    # no arg — raw pipe table (every pipe 1..7)
DONGLE_ENTER_BOOTLOADER = 0x0A  # arg "DFU!" — reboot into the board's bootloader
DONGLE_ENTER_BOOTLOADER_ARG = b"DFU!"
DONGLE_CHANGE_CHANNELS = 0x0B   # arg u8 mode (0 bad, 1 list + u8 n + channels)

# One DONGLE LIST_NODES / GET_NODE_INFO / GET_MASTER record (§5.9). v3: +node_role.
NODE_REC_LEN = 15

# MOUSE-namespace verbs (RUCP §5.4) — namespace-scoped opcodes (0xE2-only).
MOUSE_GET_MOTION_CONFIG = 0x01  # -> ver|rsvd|u16 min|max|step|dpi|u8 accel|scroll
MOUSE_SET_DPI = 0x02            # arg: u16 dpi LE (sealed/mutating)
MOUSE_SET_ACCEL_PROFILE = 0x03  # arg: u8 profile (sealed/mutating)
MOUSE_SET_SCROLL_MODE = 0x04    # arg: u8 mode (sealed/mutating)

# JOYSTICK-namespace verbs (input-layout plan §4) — 0xE2-only, provisional
# (manifest ns_version 0). "axis" in an argument is the analog input index.
JOY_GET_AXIS_STATE = 0x01   # -> ver|n|n x {i16 raw, i16 value}|u32 buttons|u8 hat
JOY_SET_AXIS_MAP = 0x02     # arg: u8 axis|u8 out_axis|u8 flags (sealed, live)
JOY_SET_DEADZONE = 0x03     # arg: u8 axis|u8 inner|u8 outer (sealed, live)
JOY_CALIBRATE = 0x04        # arg: u8 axis (0xFF = all)|u8 step (sealed);
                            # FINISH -> ver|n|n x {u8 inner, u8 outer} (0xFF none)
JOY_GET_AXIS_CONFIG = 0x05  # -> ver|hat_ways|n|n x 11-B axis config|n x {fuzz, cal_flags}
JOY_CAL_STEPS = {"begin": 0, "centre": 1, "finish": 2, "cancel": 3, "reset": 4,
                 "undo": 5}
JOY_FLAG_INVERT = 0x01
JOY_FLAG_RADIAL = 0x02
JOY_CAL_FLAG_UNDO = 0x01
JOY_CAL_ALL = 0xFF
JOY_AXIS_NAMES = ("X", "Y", "Z", "Rx", "Ry", "Rz")
JOY_AXIS_IDS = {"x": 0, "y": 1, "z": 2, "rx": 3, "ry": 4, "rz": 5, "off": 0xFF}
JOY_CURVE_NAMES = ("linear", "aggressive", "relaxed", "precise")
JOY_HAT_NAMES = ("up", "up-right", "right", "down-right", "down", "down-left",
                 "left", "up-left", "centred")

# PART-namespace verbs (0x0A, was SENSOR; docs/protocols/part-wire-v1.md) — 0xE2-only,
# frozen at ns_version 1. Every verb names the part by index and, where it
# matters, the channel. A device at ns_version 0 (GET_SENSORS reply version 1)
# takes SET / RUN without the channel byte.
SENSOR_GET_SENSORS = 0x01           # arg: u8 first -> ver|total|n|n x part rec
SENSOR_GET_SETTING = 0x02           # arg: u8 part|u8 position[|u8 ch] -> descriptor + value
SENSOR_SET_SETTING = 0x03           # arg: u8 part|u8 id|u8 ch|i32 value -> i32 applied (live)
SENSOR_GET_PROCEDURE = 0x04         # arg: u8 part|u8 position
SENSOR_RUN_PROCEDURE = 0x05         # arg: u8 part|u8 id|u8 step|u8 ch -> status
SENSOR_GET_PROCEDURE_STATUS = 0x06  # arg: u8 part|u8 id[|u8 ch] -> status
SENSOR_GET_METRICS = 0x07           # arg: u8 part[|u8 ch] -> ver|n|n x {u8 id, i32 v, i32 max}
SENSOR_GET_IO = 0x08                # arg: u8 part[|u8 first]
SENSOR_GET_PROCEDURE_RESULT = 0x09  # arg: u8 part|u8 id|u8 ch -> ver|n|n x {u8 id, i32 v}
SENSOR_CH_ALL = 0xFF
SENSOR_CLASS_NAMES = {1: "pointer", 2: "touch", 3: "imu", 4: "analog", 5: "matrix",
                      6: "encoder", 7: "buttons", 8: "led-strip", 9: "led",
                      10: "haptic", 11: "display", 12: "slider", 13: "battery"}
SENSOR_TYPE_NAMES = {1: "bool", 2: "int", 3: "enum"}
SENSOR_UNIT_NAMES = {0: "", 1: " ms", 2: " us", 3: " deg", 4: " cpi", 5: " %"}
SENSOR_FLAG_ADVANCED, SENSOR_FLAG_NEEDS_PROC, SENSOR_FLAG_PERSONALITY = 1, 2, 4
SENSOR_FLAG_PER_CHANNEL = 8
SENSOR_STEPS = {"begin": 0, "next": 1, "cancel": 2, "reset": 3, "undo": 4}
SENSOR_STATE_NAMES = ("idle", "running", "done", "failed")
# Registry names (include/dt-bindings/remappr/sensor.h): labels only, never a
# list of what a sensor supports — the device says that.
SENSOR_SETTING_IDS = {
    "resolution": 0x01, "read-period": 0x02, "lift-cutoff": 0x10,
    "angle-snap": 0x11, "angle-tune": 0x12, "performance-mode": 0x13,
    "stay-awake": 0x14, "motion-sync": 0x15, "run-downshift-ms": 0x20,
    "rest1-period-ms": 0x21, "rest1-downshift-ms": 0x22, "rest2-period-ms": 0x23,
    "rest2-downshift-ms": 0x24, "rest3-period-ms": 0x25, "scan-period-ms": 0x30,
    "debounce-press-ms": 0x31, "debounce-release-ms": 0x32, "axis-invert": 0x40,
    "axis-radial": 0x41, "axis-curve": 0x42, "deadzone-inner": 0x43, "deadzone-outer": 0x44,
    "deadband": 0x45,
    "sleep-scan-ms": 0x33, "eager-press": 0x34, "sleep-mode": 0x50, "sleep-dim-pct": 0x51,
    "battery-low-pct": 0x60, "battery-report-ms": 0x61, "battery-show": 0x62,
    "brightness": 0x70, "invert": 0x71, "rotation": 0x72,
}
SENSOR_SETTING_NAMES = {v: k for k, v in SENSOR_SETTING_IDS.items()}
SENSOR_PROC_IDS = {"lift-calibration": 0x01, "axis-calibration": 0x02}
SENSOR_METRIC_NAMES = {1: "surface quality", 2: "lifted", 3: "shutter", 4: "brightness",
                       0x10: "raw", 0x11: "cal min", 0x12: "cal centre", 0x13: "cal max",
                       0x14: "fuzz", 0x20: "battery level", 0x21: "battery mV",
                       0x22: "charging"}

# INPUT-namespace verbs (input-layout plan §2) — 0xE2-only.
INPUT_GET_INPUT_LAYOUT = 0x01   # arg: u16 start -> 7-B header + 20-B entries
INPUT_LAYOUT_HDR_LEN = 7        # u8 version | u8 form | u16 total | u16 start | u8 count
INPUT_LAYOUT_ENTRY_LEN = 20
INPUT_POSITION_NONE = 0xFFFF
# Wire enums (lib/input_layout/include/remappr/input_layout.h); index = value, append-only.
INPUT_CLASS_NAMES = ("key", "button", "encoder", "wheel", "sensor", "stick",
                     "trigger", "hat", "axis", "slider", "display")
INPUT_SHAPE_NAMES = ("auto", "key", "round", "pill", "stick", "dpad", "hat",
                     "trigger", "trigger-side", "wheel", "ring", "knob",
                     "sensor", "mouse-left", "mouse-right", "screen")
INPUT_FORM_NAMES = ("from personality", "keyboard", "macropad", "mouse",
                    "gamepad", "flightstick")

# KEYBOARD-namespace verbs (RUCP §5.3).
KBD_GET_KEYMAP_BOUNDS = 0x42
KBD_GET_KEY_LAYOUT = 0x43
KBD_GET_UNICODE_MODE = 0x44     # §5.2-E: -> u8 mode | u8 supported bitmask
KBD_SET_UNICODE_MODE = 0x45     # §5.2-E: arg u8 mode (sealed/mutating, persisted)
KBD_GET_BEHAVIORS = 0x46        # arg u8 start -> paged behavior list (behavior_info.h)
KBD_GET_TABLE_LIMITS = 0x47     # arg u16 start -> paged table limits (table_limits.h)
KBD_GET_OP_SUPPORT = 0x48       # arg u16 start -> paged operation support (table_limits.h)

# GET_TABLE_LIMITS / GET_OP_SUPPORT share one paged frame (lib/config_blob/include/
# remappr/table_limits.h): u8 version | u16 total | u16 start | u16 count, then
# count records, each u8 length (bytes after it) + body. Index = id for the names.
TLIM_RESOURCE_NAMES = ("primary", "children", "per-item", "depth", "rec-slots",
                       "rec-length", "layer-stack", "format-version")
TLIM_UNIT_NAMES = ("count", "bytes", "depth")
TLIM_KIND_NAMES = ("pool", "per-item", "constraint")
OP_DOMAIN_PERIPHERAL = 1
OP_FLAG_AVAILABLE = 1
# enum remappr_peripheral_kind (behavior_table.h); index = op id.
PERIPHERAL_KIND_NAMES = ("encoder", "dipswitch", "haptic", "audio", "joystick", "midi",
                         "steno", "sequencer", "wpm", "rawhid")
# Config table ids that carry limits (lib/config_blob/include/remappr/config_blob.h
# plus the table_limits.h additions); 0 is the global scope.
TLIM_TABLE_NAMES = {0: "global", 3: "binding", 4: "behavior", 5: "combo", 6: "macro",
                    12: "subs", 13: "conditional", 14: "key-override", 15: "leader",
                    18: "poshold", 20: "encoder", 32: "slider", 33: "alt-repeat",
                    34: "definition-directory"}


def decode_paged(data: bytes, body_min: int, fmt: str) -> tuple[int, int, int, list[tuple]]:
    """Decode one GET_TABLE_LIMITS / GET_OP_SUPPORT page into (total, start,
    count, records). `fmt` unpacks the first `body_min` body bytes; a longer
    (newer) record is skipped by its length. Raises ValueError on a page that is
    short, truncated, of an unknown version, or whose records are too short."""
    if len(data) < 7:
        raise ValueError(f"page too short ({len(data)} B)")
    version, total, start, count = struct.unpack_from("<BHHH", data)
    if version != 1:
        raise ValueError(f"unknown page version {version}")
    off, recs = 7, []
    for _ in range(count):
        if off >= len(data) or off + 1 + data[off] > len(data):
            raise ValueError("page truncated")
        n = data[off]
        if n < body_min:
            raise ValueError(f"record too short ({n} B)")
        recs.append(struct.unpack_from(fmt, data, off + 1))
        off += 1 + n
    if off != len(data):
        raise ValueError("trailing bytes after the last record")
    return total, start, count, recs


def decode_table_limits(data: bytes):
    """-> (total, start, count, [(table, resource, unit, kind, max)])."""
    return decode_paged(data, 8, "<BBBBI")


def decode_op_support(data: bytes):
    """-> (total, start, count, [(domain, op, flags, missing, arg_min, arg_max)])."""
    return decode_paged(data, 8, "<BBBBHH")

# GET_BEHAVIORS entry flags and the host outputs a behavior may need, by bit
# (lib/behavior/include/remappr/behavior_info.h, REMAPPR_BEHAVIOR_OUT_*).
BEHAVIOR_FLAG_NAMES = ("built", "used", "output-missing")
BEHAVIOR_OUTPUT_NAMES = ("keyboard", "consumer", "pointer", "lighting", "sysctrl")

# Host input methods a &unicode codepoint can be typed with (§5.2-E;
# enum remappr_unicode_mode in lib/behavior/include/remappr/behavior.h). Index = mode value,
# and bit i of the GET reply's `supported` mask = mode i.
UNICODE_MODE_NAMES = ("off", "linux", "macos", "windows", "wincompose")

# LIGHTING-namespace output-feedback verbs (RUCP §5.7, sealed/mutating —
# served plaintext while the node's §19 auth is dev-disabled).
LIGHT_HAPTIC_PULSE = 0x33       # arg: effect, intensity, u16 duration_ms LE
LIGHT_SET_DISPLAY = 0x34        # arg: DISPLAY_DATA body (slot, flags, len, text)

# Device role (enum remappr_role, include/remappr/role.h) — reported by
# GET_PERSONALITY_MAP byte 0. A dongle (role 1) self-identifies here.
# enum remappr_personality (role.h) — LIST_NODES / GET_NODE_INFO carry it.
PERSONALITY_NAMES = {0: "unknown", 1: "keyboard", 2: "mouse", 3: "recovery",
                     4: "dongle", 5: "joystick"}
# enum remappr_radio_device_type (radio_proto.h) — GET_PIPE_TABLE carries it.
RADIO_DEVICE_TYPE_NAMES = {0: "none", 1: "keyboard", 2: "mouse",
                           3: "config-tool", 4: "joystick"}
PERSONALITY_KEYBOARD, PERSONALITY_MOUSE, PERSONALITY_JOYSTICK = 1, 2, 5
ROLE_NODE, ROLE_DONGLE = 0, 1
ROLE_NAMES = {0: "node", 1: "dongle", 2: "radio-coprocessor", 3: "bridge",
              4: "devkit"}

# Hardware capability bits (enum remappr_capability,
# lib/capabilities/include/remappr/capabilities.h) — GET_PERSONALITY_MAP's
# trailing u32 hw_caps.
HW_CAP_NAMES = {
    0: "usb", 1: "usb-hid", 2: "radio-2g4", 3: "ble", 4: "buttons",
    5: "matrix", 6: "encoders", 7: "sliders", 8: "touch", 9: "pointer",
    10: "imu", 11: "rgb", 12: "leds", 13: "display", 14: "haptic",
    15: "battery", 16: "flash-storage", 17: "analog-axes", 18: "power-off",
    24: "hid-gamepad",
}


def hw_caps_of(personality_map: bytes) -> int | None:
    """The u32 hw_caps after the namespace records, or None if absent."""
    if len(personality_map) < 4:
        return None
    off = 4 + 3 * personality_map[3]
    if len(personality_map) < off + 4:
        return None
    return struct.unpack_from("<I", personality_map, off)[0]


# Functions (include/remappr/function.h, docs/plans/universal-device-model.md §2.3):
# the host interfaces an image built. GET_PERSONALITY_MAP's u32 tail after
# hw_caps (§3.4); absent on firmware from before it.
FUNCTION_NAMES = {0: "keyboard", 1: "consumer", 2: "system-control",
                  3: "pointer", 4: "gamepad"}


def function_bits_of(personality_map: bytes) -> int | None:
    """The u32 function_bits after hw_caps, or None if absent."""
    if len(personality_map) < 4:
        return None
    off = 4 + 3 * personality_map[3] + 4
    if len(personality_map) < off + 4:
        return None
    return struct.unpack_from("<I", personality_map, off)[0]


def cluster_identity_of(personality_map: bytes) -> tuple[int, bytes] | None:
    """(cluster_id, uid) after function_bits (§3.4), or None if absent.

    cluster_id 0 = not in a cluster; an empty uid = the chip has no id.
    """
    if len(personality_map) < 4:
        return None
    off = 4 + 3 * personality_map[3] + 4 + 4
    if len(personality_map) < off + 9:
        return None
    (cluster_id,) = struct.unpack_from("<Q", personality_map, off)
    uid_len = personality_map[off + 8]
    uid = bytes(personality_map[off + 9:off + 9 + uid_len])
    if len(uid) != uid_len:
        return None
    return cluster_id, uid


def side_name(side: int) -> str:
    return {0: "left", 1: "right", 0xFF: "unknown"}.get(side, f"member {side}")


SIDE_SOURCES = {0: "none", 1: "inferred", 2: "stored", 3: "strap"}


def decode_cluster_info(d: bytes) -> dict:
    """GET_CLUSTER_INFO (17 B, 18 B from D7): u64 id, u8 id_source, u8 mode,
    u8 fwd_mode, u16 coordinator, u8 member_count, u8 my_short_id, u8 my_side,
    u8 flags, then u8 my_side_source (None from older firmware)."""
    (cid, src, mode, fwd, coord, count, me, side,
     flags) = struct.unpack_from("<QBBBHBBBB", d)
    return {"id": cid, "id_source": src, "mode": mode, "fwd_mode": fwd,
            "coordinator": coord, "member_count": count, "my_short_id": me,
            "my_side": side, "locked": bool(flags & 1), "skew": bool(flags & 2),
            "side_conflict": bool(flags & 4), "ble_peer": bool(flags & 8),
            "my_side_source": d[17] if len(d) > 17 else None}


def decode_cluster_members(d: bytes) -> tuple[int, list[dict]]:
    """One GET_MEMBERS page: (total, records)."""
    total, count = d[0], d[1]
    out = []
    for i in range(count):
        o = 2 + i * CLUSTER_MEMBER_LEN
        (sid, uid, side, fns, link, role, soc, ma, mi, pa,
         base) = struct.unpack_from("<H8sBIBBBBBBH", d, o)
        out.append({"short_id": sid, "uid": uid, "side": side, "function_bits": fns,
                    "link": link, "role": role, "battery": soc,
                    "fw": (ma, mi, pa), "position_base": base})
    return total, out


def decode_cluster_latency(d: bytes) -> dict:
    """A GET_LATENCY reply: the member, its link and its buckets, each as
    (upper bound in µs or None for the open top bucket, count)."""
    ver, sid, link, n, first = struct.unpack_from("<BHBBB", d, 0)
    counts = struct.unpack_from(f"<{n}H", d, 6)
    bounds = [1 << (first + k) for k in range(n - 1)] + [None]
    return {"version": ver, "short_id": sid, "link": link,
            "buckets": list(zip(bounds, counts))}


def latency_percentile_us(buckets: list, pct: int) -> int | None:
    """The upper bound of the bucket holding the pct percentile, as the
    firmware computes it: 0 when empty, None in the open top bucket."""
    total = sum(c for _, c in buckets)
    if total == 0:
        return 0
    want, seen = -(-total * pct // 100), 0
    for bound, count in buckets:
        seen += count
        if seen >= want:
            return bound
    return None


def function_names(bits: int) -> str:
    names = [FUNCTION_NAMES.get(i, f"bit{i}") for i in range(32) if bits >> i & 1]
    return ", ".join(names) or "none"


def hw_cap_names(bits: int) -> str:
    names = [HW_CAP_NAMES.get(i, f"bit{i}") for i in range(32) if bits >> i & 1]
    return ", ".join(names) or "none"

# Unsolicited event frames share the IN endpoint; byte 0 distinguishes them from
# control responses (which lead with the echoed command id, 0x01..0x7F).
EVENT_TAG = 0xE0
EVENT_HDR_LEN = 4
EVT_INPUT = 0x01

# RUCP §7.5 events ride a UCH(EVENT) frame ([0xE2][UCH flag EVENT][event_id|seq|
# u16 len|payload]) rather than the 0xE0 stream. Event classes = the SUBSCRIBE mask.
EVT_CLASS_ROLE = 1 << 0     # cluster role transitions (§N4b-3)
EVT_CLASS_CLUSTER = 1 << 1  # NS_CLUSTER membership events (§7.1)
EVT_ROLE = 0x01             # event id: payload u8 role | u8 flags | u16 term LE

# enum remappr_input_kind (lib/node_proto/include/remappr/node_proto_msg.h), append-only.
INPUT_KIND_NAMES = {0x0: "key", 0x1: "encoder", 0x2: "pointer", 0x3: "consumer",
                    0x4: "sysctrl", 0x5: "slider", 0x6: "motion", 0x7: "scroll",
                    0x8: "axis"}

# REMAPPR_NODE_CAP_* (lib/node_proto/include/remappr/node_proto_msg.h): the node-bus HELLO caps
# word, append-only. Bit 18 (EVENT_STAMP) is reserved.
NODE_CAP_NAMES = {
    0: "display", 1: "rgb", 2: "battery", 3: "haptics", 4: "encoder",
    5: "pointer", 6: "role-status", 7: "input-refresh", 8: "position",
    9: "elect-mac", 10: "baud-switch", 11: "geometry", 12: "sliders",
    13: "motion", 14: "axes", 15: "cluster-id", 16: "side", 17: "rucp-relay",
    19: "power-level", 20: "side-status", 21: "fn-report",
}

STATUS_NAMES = {
    0: "OK",
    1: "ERR_CMD",
    2: "ERR_ARG",
    3: "ERR_STATE",
    4: "ERR_STORAGE",
    5: "ERR_INVALID",
    6: "ERR_VERSION",
    7: "ERR_ACTIVATE",
    8: "ERR_AUTH",
    9: "ERR_CONFLICT",
    10: "ERR_PROTECTED",
}


LIMITS_LEN = 12          # + u32 feature_bitmask on Phase-2+ firmware
LIMITS_CAPACITY_SATURATED = 0xFFFF


def parse_limits(data: bytes) -> dict:
    """GET_LIMITS (put_limits, §7.4): chunk maxima already floored to the
    flash write block, the frame cap, blob_align, max_config_bytes (saturated
    at 0xFFFF), max_outstanding, supports_frag and the feature bitmask."""
    if len(data) < LIMITS_LEN:
        raise ControlError(f"limits payload too short ({len(data)} B)")
    unsealed, sealed, frame_cap, align, max_cfg = struct.unpack_from("<HHHHH", data)
    return {"max_unsealed_chunk": unsealed, "max_sealed_chunk": sealed,
            "frame_cap": frame_cap, "blob_align": align, "max_config_bytes": max_cfg,
            "max_outstanding": data[10], "supports_frag": bool(data[11]),
            "features": struct.unpack_from("<I", data, 12)[0] if len(data) >= 16 else None}


DEVICE_INFO_LEN = 16


def parse_device_info(data: bytes) -> dict:
    """GET_DEVICE_INFO (h_device_info): u16 proto_min, u16 proto_max, u16
    schema, u8 fw major/minor/patch, u16 hw_rev, u8 has_active, u32
    cfg_version. No padding: the firmware version is bytes 6..8."""
    if len(data) < DEVICE_INFO_LEN:
        raise ControlError(f"device-info payload too short ({len(data)} B)")
    (pmin, pmax, schema, fmaj, fmin, fpat, hw, has, cfgv) = struct.unpack(
        "<HHHBBBHBI", data[:DEVICE_INFO_LEN])
    return {"proto_min": pmin, "proto_max": pmax, "schema": schema,
            "fw": f"{fmaj}.{fmin}.{fpat}", "hw_rev": hw, "has_active": bool(has),
            "cfg_version": cfgv}


def decode_node_record(rec: bytes) -> dict:
    """Decode one NODE_REC_LEN-byte DONGLE node record (RUCP §5.9)."""
    short_id, personality, pipe, flags, hop, rssi = struct.unpack(
        "<HBBBBb", rec[:7])
    return {
        "short_id": short_id,
        "personality": personality,
        "pipe": pipe,
        "online": bool(flags & 0x01),  # radio liveness (§15 failsafe), not session
        "bonded": bool(flags & 0x02),
        "secured": bool(flags & 0x04),  # crypto session up + online (controllable)
        "master": bool(flags & 0x08),  # holds a MAIN election bit (§5 topology master)
        "charging": bool(flags & 0x10),  # its last battery report said charging
        "hop_count": hop,
        "rssi": rssi,
        "device_id_tail": rec[7:13].hex(),
        "battery": rec[13],  # 0..100, 0xFF = unknown
        "node_role": rec[14],  # §5 election-role low byte, 0 = unknown (v2/legacy node)
    }


def parse_joy_state(data: bytes) -> dict:
    """JOYSTICK.GET_AXIS_STATE reply -> {inputs: [(raw, value)], buttons, hat}."""
    if len(data) < 2 or data[0] != 1:
        raise ControlError("unknown axis-state reply")
    n = data[1]
    if len(data) < 2 + 4 * n + 5:
        raise ControlError(f"axis-state payload too short ({len(data)} B)")
    inputs = [struct.unpack_from("<hh", data, 2 + 4 * i) for i in range(n)]
    buttons, hat = struct.unpack_from("<IB", data, 2 + 4 * n)
    return {"inputs": inputs, "buttons": buttons, "hat": hat}


def parse_joy_config(data: bytes) -> dict:
    """JOYSTICK.GET_AXIS_CONFIG reply -> {hat_ways, axes: [dict]}."""
    if len(data) < 3 or data[0] != 1:
        raise ControlError("unknown axis-config reply")
    n = data[2]
    if len(data) < 3 + 11 * n:
        raise ControlError(f"axis-config payload too short ({len(data)} B)")
    keys = ("out", "flags", "curve", "inner", "outer", "min", "centre", "max")
    axes = [dict(zip(keys, struct.unpack_from("<BBBBBhhh", data, 3 + 11 * i)))
            for i in range(n)]
    # Firmware with the noise filter appends n x {u8 fuzz, u8 cal_flags}.
    tail = 3 + 11 * n
    if len(data) >= tail + 2 * n:
        for i, a in enumerate(axes):
            a["fuzz"], a["cal_flags"] = data[tail + 2 * i], data[tail + 2 * i + 1]
    return {"hat_ways": data[1], "axes": axes}


JOY_SUGGEST_NONE = 0xFF


def parse_joy_suggest(data: bytes) -> list:
    """CALIBRATE FINISH reply -> [(inner_pct, outer_pct)] per input, None where
    nothing was measured. An empty reply (older firmware) -> []."""
    if not data:
        return []
    if len(data) < 2 or data[0] != 1:
        raise ControlError("unknown calibrate reply")
    n = data[1]
    if len(data) < 2 + 2 * n:
        raise ControlError(f"calibrate payload too short ({len(data)} B)")
    pct = lambda v: None if v == JOY_SUGGEST_NONE else v
    return [(pct(data[2 + 2 * i]), pct(data[3 + 2 * i])) for i in range(n)]


def sensor_name(raw: bytes, off: int) -> tuple[str, int]:
    n = raw[off]
    return raw[off + 1:off + 1 + n].decode("ascii", "replace"), off + 1 + n


def parse_sensors(data: bytes) -> tuple[int, list[dict]]:
    """GET_PARTS: (total, the records of this page). Reply version 1 (ns 0) or
    2 (channels and an IO count)."""
    if len(data) < 3 or data[0] not in (1, 2):
        raise ControlError(f"bad GET_SENSORS reply ({data.hex()})")
    v2 = data[0] == 2
    c = 1 if v2 else 0
    recs, off = [], 3
    for _ in range(data[2]):
        name, nxt = sensor_name(data, off + 7 + 2 * c)
        recs.append({"index": data[off], "class": data[off + 1],
                     "model": struct.unpack_from("<H", data, off + 2)[0],
                     "channels": max(1, data[off + 4]) if v2 else 1,
                     "settings": data[off + 4 + c], "procedures": data[off + 5 + c],
                     "metrics": data[off + 6 + c], "io": data[off + 8] if v2 else 0,
                     "name": name, "ns1": v2})
        off = nxt
    return data[1], recs


def parse_setting(data: bytes) -> dict:
    """GET_SETTING: the descriptor and the value (reply version 1, or 2 with
    the channel after the unit)."""
    if len(data) < 14 or data[0] not in (1, 2):
        raise ControlError(f"bad GET_SETTING reply ({data.hex()})")
    c = 1 if data[0] == 2 else 0
    s = {"id": data[1], "type": data[2], "flags": data[3], "unit": data[4],
         "ch": data[5] if c else 0}
    s["value"], s["default"] = struct.unpack_from("<ii", data, 5 + c)
    off = 13 + c
    if s["type"] == 2:
        s["min"], s["max"], s["step"] = struct.unpack_from("<iii", data, off)
        off += 12
    elif s["type"] == 3:
        n = data[off]
        s["options"] = list(data[off + 1:off + 1 + n])
        s["gated"], s["procedure"] = data[off + 1 + n], data[off + 2 + n]
        off += 3 + n
    s["name"], _ = sensor_name(data, off)
    return s


def parse_sensor_status(data: bytes) -> dict:
    if len(data) < 8 or data[0] != 1:
        raise ControlError(f"bad procedure status ({data.hex()})")
    progress, total = struct.unpack_from("<HH", data, 3)
    # u8 flags (bit0 HAS_RESULT) follows on newer firmware; None when absent.
    stored = bool(data[8] & 0x01) if len(data) > 8 else None
    return {"state": data[1], "phase": data[2], "progress": progress,
            "total": total, "result": data[7], "stored": stored}


def enum_name(names: tuple, value: int) -> str:
    return names[value] if value < len(names) else str(value)


def parse_input_layout_page(data: bytes) -> tuple:
    """Decode one GET_INPUT_LAYOUT reply page (input-layout plan §2):
    (version, form, total, start, entries). Each entry is a dict with class,
    shape, input_id, position, x, y, w, h (1/100 key-unit), rot (signed 1/100
    deg), rotx, roty. Raises ControlError on a short or truncated page."""
    if len(data) < INPUT_LAYOUT_HDR_LEN:
        raise ControlError(f"input layout page too short ({len(data)} B)")
    version, form, total, start, count = struct.unpack(
        "<BBHHB", data[:INPUT_LAYOUT_HDR_LEN])
    body = data[INPUT_LAYOUT_HDR_LEN:]
    if len(body) < count * INPUT_LAYOUT_ENTRY_LEN:
        raise ControlError(
            f"input layout page truncated: {len(body)} B for {count} entries")
    entries = []
    for i in range(count):
        off = i * INPUT_LAYOUT_ENTRY_LEN
        (cls, shape, input_id, position, x, y, w, h, rot, rotx,
         roty) = struct.unpack("<BBHHHHHHhHH",
                               body[off:off + INPUT_LAYOUT_ENTRY_LEN])
        entries.append({"class": cls, "shape": shape, "input_id": input_id,
                        "position": position, "x": x, "y": y, "w": w, "h": h,
                        "rot": rot, "rotx": rotx, "roty": roty})
    return version, form, total, start, entries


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


# ---- verbs the CLI covers since the 2026-11 later audit (L2.5) ----------------
# subsys/remappr/control/include/remappr/control.h; COMMON unless noted.
CMD_GET_CAPABILITIES = 0x03     # data: u32 enum remappr_control_cap bitmask
CMD_GET_MANIFEST = 0x05         # data: TLVs (NS_DESC per namespace, LIMITS)
CMD_QUERY_STAGE_OFFSET = 0x16   # data: u32 bytes staged so far (resume)
CMD_GET_CONFIG_METADATA = 0x17  # arg: u8 0 active / 1 staged -> 20-B RMBC header
KBD_SET_BASE_LAYER = 0x40       # KEYBOARD, arg: u8 layer (sealed, mutating)
KBD_GET_LAYER_STATE = 0x41      # KEYBOARD, data: u8 base | u8 active | u8 count
LIGHT_SET_RGB = 0x30            # LIGHTING, arg: effect, hue, sat, val, speed
NS_PROFILES = 0x06
PROFILE_GET_STATUS = 0x20       # PROFILES, data: u8 count | u8 active | count x flags
PROFILE_SELECT = 0x21           # PROFILES, arg: u8 slot (sealed, mutating)
PROFILE_CLEAR = 0x22            # PROFILES, arg: u8 slot (sealed, mutating)

# enum remappr_control_cap (GET_CAPABILITIES), append-only.
CAPABILITY_NAMES = {
    0: "config", 1: "profiles", 2: "rgb", 3: "layers", 4: "diagnostics", 5: "auth",
    6: "keymap", 7: "pairing", 8: "haptic", 9: "display", 10: "err-counters",
    11: "mouse", 12: "cluster-diag", 14: "unicode", 15: "joystick", 16: "part",
}

# enum remappr_control_namespace (§5.1).
NS_NAMES = {0x00: "common", 0x01: "keyboard", 0x02: "mouse", 0x03: "joystick",
            0x04: "audio", 0x05: "lighting", 0x06: "profiles", 0x07: "dongle",
            0x08: "radio", 0x09: "input", 0x0A: "part", 0x0B: "host"}

# GET_MANIFEST (§7.3): TLV {u16 type, u16 len, value}.
TLV_NS_DESC = 1   # u8 ns | u8 ns_version | u16 verb_count | verbs x {u8 verb, u8 flags, u16 min_arg}
TLV_LIMITS = 2    # the 16-byte GET_LIMITS payload
VFLAG_SEAL = 0x01
VFLAG_MUT = 0x02

RMBC_MAGIC = 0x43424D52  # "RMBC"
RMBC_HEADER_LEN = 20

# PART GET_IO (docs/protocols/part-wire-v1.md): u8 ver | u8 total | u8 n | n x 8-B entry.
PART_IO_HDR_LEN = 3
PART_IO_ENTRY_LEN = 8
PART_IO_OUTPUT = 0x80
PART_IO_F_WAKE = 0x80
PART_IO_KIND_NAMES = {0x01: "key", 0x02: "abs", 0x03: "rel", 0x04: "switch",
                      0x81: "pixels", 0x82: "level", 0x83: "pulse", 0x84: "display"}


def bit_names(bits: int, names: dict) -> str:
    return ", ".join(names.get(i, f"bit{i}") for i in range(32) if bits >> i & 1) or "none"


def parse_manifest(data: bytes) -> dict:
    """GET_MANIFEST -> {"namespaces": [{ns, version, verbs: [(verb, flags,
    min_arg)]}], "limits": dict | None}. Unknown TLV types are skipped."""
    out = {"namespaces": [], "limits": None}
    off = 0
    while off + 4 <= len(data):
        typ, ln = struct.unpack_from("<HH", data, off)
        val = data[off + 4:off + 4 + ln]
        off += 4 + ln
        if len(val) < ln:
            raise ControlError(f"manifest TLV {typ} truncated ({len(val)} of {ln} B)")
        if typ == TLV_LIMITS:
            out["limits"] = parse_limits(val)
        elif typ == TLV_NS_DESC:
            out["namespaces"].append(_parse_ns_desc(val))
    return out


def _parse_ns_desc(val: bytes) -> dict:
    if len(val) < 4:
        raise ControlError(f"manifest NS_DESC too short ({len(val)} B)")
    ns, version, count = struct.unpack_from("<BBH", val)
    if len(val) < 4 + 4 * count:
        raise ControlError(f"manifest NS_DESC for ns 0x{ns:02x}: {count} verbs, "
                           f"{len(val)} B")
    verbs = [struct.unpack_from("<BBH", val, 4 + 4 * i) for i in range(count)]
    return {"ns": ns, "version": version, "verbs": verbs}


def parse_rmbc_header(data: bytes) -> dict:
    """The 20-byte RMBC header: magic, schema, min_reader, config_version,
    body_len, crc32 (lib/config_blob/include/remappr/config_blob.h)."""
    if len(data) < RMBC_HEADER_LEN:
        raise ControlError(f"config header too short ({len(data)} B)")
    magic, schema, min_reader, cfg, body_len, crc = struct.unpack_from("<IHHIII", data)
    return {"magic_ok": magic == RMBC_MAGIC, "schema": schema, "min_reader": min_reader,
            "config_version": cfg, "body_len": body_len, "crc32": crc}


def parse_layer_state(data: bytes) -> dict:
    if len(data) < 3:
        raise ControlError(f"layer-state payload too short ({len(data)} B)")
    return {"base": data[0], "active": data[1], "count": data[2]}


def parse_profile_status(data: bytes) -> dict:
    """GET_PROFILE_STATUS: slots with bit0 bonded, bit1 connected."""
    if len(data) < 2 or len(data) < 2 + data[0]:
        raise ControlError(f"profile-status payload too short ({len(data)} B)")
    return {"active": data[1],
            "slots": [{"bonded": bool(f & 1), "connected": bool(f & 2)}
                      for f in data[2:2 + data[0]]]}


def parse_part_io_page(data: bytes) -> tuple[int, list[dict]]:
    """GET_IO -> (total, this page's entries {kind, first_ch, count, flags, a, b})."""
    if len(data) < PART_IO_HDR_LEN or data[0] != 1:
        raise ControlError(f"bad GET_IO reply ({data.hex()})")
    total, n = data[1], data[2]
    if len(data) < PART_IO_HDR_LEN + n * PART_IO_ENTRY_LEN:
        raise ControlError(f"GET_IO page truncated: {len(data)} B for {n} entries")
    keys = ("kind", "first_ch", "count", "flags", "a", "b")
    return total, [dict(zip(keys, struct.unpack_from(
        "<BBBBHH", data, PART_IO_HDR_LEN + i * PART_IO_ENTRY_LEN))) for i in range(n)]
