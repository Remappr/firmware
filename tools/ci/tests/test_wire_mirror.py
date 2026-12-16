# pattern-check: skip pytest cases over the wire-mirror check, no production logic
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""The wire-mirror check passes on the tree and fails on every kind of drift.

Run: python3 -m pytest tools/ci/tests
"""

import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import wire_mirror as wm  # noqa: E402


def read(path):
    with open(path) as f:
        return f.read()


HEADER = read(wm.HEADER)
PY = {n: read(os.path.join(wm.PY_DIR, n + ".py")) for n in ("remappr_proto", "remappr_link")}

TS_PROTOCOL = """
export const SEALED_TAG = 0xe1 // sealed reply / envelope
export const UNIVERSAL_TAG = 0xe2 // universal (UCH-wrapped) frame
export const Cmd = {
    CONTROL_AUTH_BEGIN: 0x60,
    CONTROL_AUTH_FINISH: 0x61,
} as const
export const UCH_VERSION = 2
export const UCH_LEN = 8
export const UCH_REQ_FIRE_AND_FORGET = 0xff
export const UchFlag = {
    RESP: 1 << 0,
    EVENT: 1 << 1,
    FRAG_MORE: 1 << 2,
    FRAG_FIRST: 1 << 3,
} as const
export const USB_USAGE_PAGE = 0xff52
export const USB_USAGE = 0x52
"""

TS_IDENTITY = """
export const IDENTITY_MAGIC = [0x52, 0x4d, 0x50, 0x52] as const // "RMPR"
const HDR_LEN = 7
const CRC_LEN = 2
const NODE_LEN = 12
export const NodeState = {
    ONLINE: 0,
    SECURED: 1,
    MEMBER: 2,
} as const
export const IdentityFlag = {
    AUTH_REQUIRED: 0,
    CONFIG_LOCKED: 1,
    BOOTLOADER: 2,
    SAFE_MODE: 3,
    FACTORY_CONFIG: 4,
    LINK_BUSY: 5,
    COORDINATOR: 6,
    RELAYS: 7,
    DEV_USB_IDS: 8,
} as const
const FIELDS: ReadonlyMap<number, Setter> = new Map<number, Setter>([
    [0x01, (id, v) => (id.personality = v[0] ?? 0)],
    [0x02, (id, v) => (id.flags = le(v))],
    [0x03, (id, v) => (id.hwCaps = le(v))],
    [0x04, (id, v) => (id.uid = v)],
    [0x05, (id, v) => (id.clusterId = le(v))],
    [
        0x06,
        (id, v) => (id.fwVersion = [v[0] ?? 0, v[1] ?? 0, v[2] ?? 0, v[3] ?? 0]),
    ],
    [0x07, (id, v) => (id.board = v)],
    [0x08, (id, v) => (id.configVersion = Number(le(v.subarray(0, 4))))],
    [0x09, (id, v) => (id.nodes ??= []).push(...nodeOf(v))],
])
"""

TS = {"protocol": TS_PROTOCOL, "identity": TS_IDENTITY}


def test_tree_python_matches_header():
    assert wm.check(HEADER, PY, None) == []


def test_typescript_fixture_matches_header():
    assert wm.check(HEADER, PY, TS) == []


def test_python_drift_is_reported():
    py = dict(PY, remappr_proto=PY["remappr_proto"].replace(
        "CONTROL_USAGE = 0x52", "CONTROL_USAGE = 0x53"))
    problems = wm.check(HEADER, py, None)
    assert len(problems) == 1 and "CTRL_USAGE" in problems[0] and "0x53" in problems[0]


def test_typescript_drift_is_reported():
    ts = dict(TS, identity=TS_IDENTITY.replace("[0x07, (id, v) => (id.board",
                                               "[0x09, (id, v) => (id.board"))
    problems = wm.check(HEADER, PY, ts)
    assert len(problems) == 1 and "ID_BOARD" in problems[0] and "0x9" in problems[0]


def test_missing_copy_is_reported():
    ts = dict(TS, protocol=TS_PROTOCOL.replace("    FRAG_FIRST: 1 << 3,\n", ""))
    assert any("UCH_FLAG_FRAG_FIRST" in p and "missing" in p for p in wm.check(HEADER, PY, ts))


def test_new_header_value_must_be_mapped():
    header = HEADER.replace("#endif /* REMAPPR_WIRE_CONSTANTS_H_ */",
                            "#define REMAPPR_WIRE_NEW_THING 0x42U\n#endif")
    assert wm.check(header, PY, None) == [
        "REMAPPR_WIRE_NEW_THING: not in MIRRORS (say where hosts keep it, or None)"]


def test_header_alias_resolves():
    assert wm.header_values(HEADER)["PROTO_MAJOR"] == wm.header_values(HEADER)["UCH_VERSION"]
