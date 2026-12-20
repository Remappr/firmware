# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""The verbs control_cli covers since the later audit (L2.5)."""

from __future__ import annotations

import functools
import pathlib
import re
import struct
import zlib

import control_cli as cc
import pytest
from conftest import ERR_CMD, OK
from remappr_proto import (
    INPUT_KIND_NAMES,
    LIMITS_FEATURE_BITS,
    NODE_CAP_NAMES,
    NS_COMMON,
    NS_KEYBOARD,
    NS_LIGHTING,
    NS_PROFILES,
    NS_SENSOR,
)


def rmbc(body: bytes, version=7) -> bytes:
    return struct.pack("<IHHIII", 0x43424D52, 1, 1, version, len(body),
                       zlib.crc32(body)) + body


def test_feature_bits_mirror_control_h():
    """GET_LIMITS names every REMAPPR_FEAT_* bit subsys/remappr/control/include/remappr/control.h defines."""
    hdr = (pathlib.Path(__file__).resolve().parents[3] / "subsys" / "remappr" / "control" /
           "include" / "remappr" / "control.h")
    fw = {1 << int(n) for n in
          re.findall(r"#define REMAPPR_FEAT_\w+\s+\(1U << (\d+)\)", hdr.read_text())}
    names = dict(LIMITS_FEATURE_BITS)
    assert set(names) == fw
    assert len(set(names.values())) == len(names)
    # Bit 13 validates the behavior families in bits 14-20.
    assert [names[1 << b] for b in range(13, 21)] == [
        "behavior-families", "tap-hold", "combos", "macros", "sequences",
        "unicode", "conditionals", "key-overrides"]


def test_node_bus_names_mirror_node_proto_msg_h():
    """Every input kind and node cap bit the wire header defines is named."""
    hdr = (pathlib.Path(__file__).resolve().parents[3] / "lib" / "node_proto" / "include" /
           "remappr" / "node_proto_msg.h").read_text()
    kinds = {int(v, 16) for v in re.findall(r"REMAPPR_INPUT_\w+\s+= (0x[0-9A-F]),", hdr)}
    caps = {int(b) for b in re.findall(r"REMAPPR_NODE_CAP_\w+ += 1u << (\d+),", hdr)}
    assert set(INPUT_KIND_NAMES) == kinds
    assert set(NODE_CAP_NAMES) == caps
    assert (NODE_CAP_NAMES[13], NODE_CAP_NAMES[14]) == ("motion", "axes")


def test_every_subcommand_has_a_handler():
    sub = next(a for a in cc.build_parser()._actions if a.dest == "cmd")
    assert set(sub.choices) - {"update-dongle", "update", "recover"} == set(cc.COMMANDS)


def test_global_key_does_not_clash_with_host_set_key():
    a = cc.build_parser().parse_args(["--seal", "--key", "/k", "host-set", "time", "int", "5"])
    assert (a.key_file, a.key) == ("/k", "time")


def test_caps(node, link, capsys):
    node.handlers[(NS_COMMON, 0x03)] = lambda a, t: (OK, struct.pack("<I", 0b101101))
    cc.cmd_caps(link)
    assert "config, rgb, layers, auth" in capsys.readouterr().out


def test_manifest(node, link, capsys):
    ns_desc = bytes([0x01, 1]) + struct.pack("<H", 2) + bytes([0x40, 3, 1, 0, 0x41, 0, 0, 0])
    lim = struct.pack("<HHHHHBBI", 48, 16, 64, 16, 4096, 1, 1, 0)
    body = (struct.pack("<HH", 1, len(ns_desc)) + ns_desc +
            struct.pack("<HH", 9, 2) + b"zz" +                  # unknown TLV skipped
            struct.pack("<HH", 2, len(lim)) + lim)
    node.handlers[(NS_COMMON, 0x05)] = lambda a, t: (OK, body)
    cc.cmd_manifest(link)
    out = capsys.readouterr().out
    assert "keyboard (ns 0x01) v1: 2 verb(s)" in out
    assert "0x40  min arg  1 B  seal mut" in out and "config <= 4096 B" in out


def test_config_meta_and_pull(node, link, tmp_path, capsys):
    blob = rmbc(bytes(range(100)))
    node.handlers[(NS_COMMON, 0x17)] = lambda a, t: (OK, blob[:20]) if a == b"\x00" else (ERR_CMD, b"")
    node.handlers[(NS_COMMON, 0x06)] = lambda a, t: (OK, struct.pack("<HHHHHBBI", 48, 16, 64, 16, 4096, 1, 1, 0))
    reads = []

    def read(a, _t):
        off, n = struct.unpack("<IH", a)
        reads.append(n)
        return OK, blob[off:off + n]
    node.handlers[(NS_COMMON, 0x15)] = read
    cc.cmd_config_meta(link, staged=False)
    assert "version 7, 100 B body" in capsys.readouterr().out
    out = tmp_path / "pulled.rmbc"
    cc.cmd_pull(link, str(out), short_id=2)
    assert out.read_bytes() == blob and reads == [48, 48, 24]
    assert "crc differs" not in capsys.readouterr().out


def test_pull_reports_redaction(node, link, tmp_path, capsys):
    blob = rmbc(b"\x07" * 30)
    node.handlers[(NS_COMMON, 0x17)] = lambda a, t: (OK, blob[:20])
    node.handlers[(NS_COMMON, 0x15)] = lambda a, t: (OK, (blob[:20] + bytes(30))[
        struct.unpack("<IH", a)[0]:sum(struct.unpack("<IH", a))])
    cc.cmd_pull(link, str(tmp_path / "p"))
    assert "redacted" in capsys.readouterr().out


def test_stage_offset_and_rollback(node, link, capsys):
    node.handlers[(NS_COMMON, 0x16)] = lambda a, t: (OK, struct.pack("<I", 96))
    node.handlers[(NS_COMMON, 0x14)] = lambda a, t: (OK, b"")
    cc.cmd_stage_offset(link)
    cc.cmd_rollback(link)
    out = capsys.readouterr().out
    assert "96 B" in out and "rolled back" in out


def test_layers(node, link, capsys):
    got = []
    node.handlers[(NS_KEYBOARD, 0x41)] = lambda a, t: (OK, bytes([1, 2, 4]))
    node.handlers[(NS_KEYBOARD, 0x40)] = lambda a, t: (got.append(a), (OK, b""))[1]
    cc.cmd_layer_state(link)
    cc.cmd_set_layer(link, 3)
    assert "base layer 1, active layer 2, 4 layer(s)" in capsys.readouterr().out
    assert got == [b"\x03"]


def test_rgb_arg(node, link):
    got = []
    node.handlers[(NS_LIGHTING, 0x30)] = lambda a, t: (got.append(a), (OK, b""))[1]
    cc.cmd_rgb(link, 2, 10, 20, 30, 4)
    assert got == [bytes([2, 10, 20, 30, 4])]


def test_profiles(node, link, capsys):
    got = []
    node.handlers[(NS_PROFILES, 0x20)] = lambda a, t: (OK, bytes([3, 1, 1, 3, 0]))
    node.handlers[(NS_PROFILES, 0x21)] = lambda a, t: (got.append(("sel", a)), (OK, b""))[1]
    node.handlers[(NS_PROFILES, 0x22)] = lambda a, t: (got.append(("clr", a)), (OK, b""))[1]
    cc.cmd_profiles(link)
    cc.cmd_profile_op(link, cc.PROFILE_SELECT, 2)
    cc.cmd_profile_op(link, cc.PROFILE_CLEAR, 0)
    out = capsys.readouterr().out
    assert "slot 1 * bonded, connected" in out and "slot 2   empty" in out
    assert got == [("sel", b"\x02"), ("clr", b"\x00")]


def test_behaviors_paged(node, link, capsys):
    from remappr_proto import KBD_GET_BEHAVIORS
    entries = [bytes([2, 0b011, 0, 3]) + b"key", bytes([7, 0b101, 0b100, 5]) + b"mouse",
               bytes([12, 0b010, 0, 0])]

    def page(a, _t):
        first = a[0]
        chunk = entries[first:first + 2]
        return OK, struct.pack("<BBBH", len(entries), first, len(chunk), 4) + b"".join(chunk)
    node.handlers[(NS_KEYBOARD, KBD_GET_BEHAVIORS)] = page
    cc.cmd_behaviors(link)
    out = capsys.readouterr().out
    assert "3 behaviors, 4 keys do nothing" in out
    assert "key" in out and "built, used" in out
    assert "needs pointer" in out
    assert " 12  ?" in out


def _limit_rec(table, res, unit, kind, mx, extra=b""):
    return bytes([8 + len(extra)]) + struct.pack("<BBBBI", table, res, unit, kind, mx) + extra


def test_limits_paged_skips_longer_records(node, link, capsys):
    from remappr_proto import KBD_GET_TABLE_LIMITS
    recs = [_limit_rec(6, 0, 0, 0, 32), _limit_rec(6, 3, 2, 2, 0, b"\xaa\xbb"),
            _limit_rec(34, 7, 0, 2, 1)]

    def page(a, _t):
        first = struct.unpack("<H", a)[0]
        chunk = recs[first:first + 2]
        return OK, struct.pack("<BHHH", 1, len(recs), first, len(chunk)) + b"".join(chunk)
    node.handlers[(NS_KEYBOARD, KBD_GET_TABLE_LIMITS)] = page
    cc.cmd_table_limits(link)
    out = capsys.readouterr().out
    assert "3 limits" in out and "macro" in out and "definition-directory" in out
    assert "depth" in out and "format-version" in out


def test_limits_rejects_a_stalled_or_truncated_page(node, link):
    from remappr_proto import KBD_GET_TABLE_LIMITS
    stalled = struct.pack("<BHHH", 1, 2, 0, 0)
    node.handlers[(NS_KEYBOARD, KBD_GET_TABLE_LIMITS)] = lambda a, _t: (OK, stalled)
    with pytest.raises(cc.ControlError, match="no progress"):
        cc.cmd_table_limits(link)
    cut = struct.pack("<BHHH", 1, 1, 0, 1) + _limit_rec(6, 0, 0, 0, 32)[:-1]
    node.handlers[(NS_KEYBOARD, KBD_GET_TABLE_LIMITS)] = lambda a, _t: (OK, cut)
    with pytest.raises(cc.ControlError, match="truncated"):
        cc.cmd_table_limits(link)


def test_ops_lists_peripheral_kinds(node, link, capsys):
    from remappr_proto import KBD_GET_OP_SUPPORT
    recs = [bytes([8]) + struct.pack("<BBBBHH", 1, 2, 1, 0, 0, 65535),
            bytes([8]) + struct.pack("<BBBBHH", 1, 4, 0, 1, 0, 65535)]
    body = struct.pack("<BHHH", 1, 2, 0, 2) + b"".join(recs)
    node.handlers[(NS_KEYBOARD, KBD_GET_OP_SUPPORT)] = lambda a, _t: (OK, body)
    cc.cmd_ops(link)
    out = capsys.readouterr().out
    assert "peripheral haptic" in out and "available" in out
    assert "peripheral joystick" in out and "missing 0x01" in out


def test_part_io_paged(node, link, capsys):
    entries = [struct.pack("<BBBBHH", 0x02, i, 1, 0x80, 8, 30) for i in range(7)]

    def io(a, _t):
        first = a[1]
        page = entries[first:first + 5]
        return OK, bytes([1, len(entries), len(page)]) + b"".join(page)
    node.handlers[(NS_SENSOR, 0x08)] = io
    cc.cmd_part_io(link, 0)
    out = capsys.readouterr().out
    assert "7 io entries" in out and out.count("abs") == 7 and "wake" in out


# ---- CLUSTER namespace (universal device model §7.1) -------------------------

def test_cluster_info(node, link, capsys):
    from remappr_proto import NS_CLUSTER
    info = struct.pack("<QBBBHBBBB", 0x1122334455667788, 3, 0, 1, 0, 2, 0, 1, 1)
    node.handlers[(NS_CLUSTER, 0x01)] = lambda a, t: (OK, info)
    cc.cmd_cluster_info(link)
    out = capsys.readouterr().out
    assert "0x1122334455667788 (app, locked)" in out
    assert "coordinated" in out and "physical" in out
    assert "short-id 0, side right" in out


def test_cluster_members_pages(node, link, capsys):
    from remappr_proto import NS_CLUSTER

    def rec(sid, side):
        return struct.pack("<H8sBIBBBBBBH", sid, bytes([sid]) * 8, side, 0x0F, 1, 4,
                           0xFF, 1, 2, 3, 0xFFFF)

    recs = [rec(0, 0), rec(5, 1), rec(6, 0xFF)]
    starts = []

    def page(arg, target):
        start = arg[0]
        starts.append(start)
        chunk = recs[start:start + 2]
        return OK, bytes([len(recs), len(chunk)]) + b"".join(chunk)

    node.handlers[(NS_CLUSTER, 0x02)] = page
    cc.cmd_cluster_members(link)
    out = capsys.readouterr().out
    assert starts == [0, 2], "pages until start + count == total"
    assert "uid 0505050505050505  side right" in out
    assert "side unknown" in out and "battery ?" in out and "fw 1.2.3" in out


def _record_arg(got, cmd, args, _timeout):
    got[cmd] = args
    return OK, b""


def test_cluster_identity_verbs_send_bytes(node, link, capsys):
    from remappr_proto import NS_CLUSTER
    got = {}
    for cmd in (0x03, 0x04, 0x05):
        node.handlers[(NS_CLUSTER, cmd)] = functools.partial(_record_arg, got, cmd)
    cc.cmd_cluster_set_id(link, 0x0102030405060708)
    cc.cmd_cluster_set_side(link, "right")
    cc.cmd_cluster_split(link)
    assert got[0x03] == bytes([8, 7, 6, 5, 4, 3, 2, 1])
    assert got[0x04] == bytes([0, 0, 1]), "short_id 0 = this node, side right"
    assert got[0x05] == bytes([0, 0])
    cc.cmd_cluster_set_side(link, "clear")
    assert got[0x04] == bytes([0, 0, 0xFF])
    node.handlers[(NS_CLUSTER, 0x09)] = lambda a, t: (got.__setitem__(0x09, a), (OK, b""))[1]
    cc.cmd_cluster_peer_pair(link, 30)
    assert got[0x09] == bytes([30]), "PEER_PAIR carries u8 seconds"
    node.handlers[(NS_CLUSTER, 0x0A)] = lambda a, t: (got.__setitem__(0x0A, a), (OK, b""))[1]
    cc.cmd_cluster_rekey(link)
    assert got[0x0A] == b"", "REKEY takes no args"
    node.handlers[(NS_CLUSTER, 0x0B)] = lambda a, t: (got.__setitem__(0x0B, a), (OK, b""))[1]
    cc.cmd_cluster_forget(link, 0x21)
    assert got[0x0B] == bytes([0x21, 0x00]), "FORGET carries u16 short-id LE"
    cc.cmd_cluster_forget(link, 0xFFFF)
    assert got[0x0B] == bytes([0xFF, 0xFF]), "0xFFFF = the peer link's member"


def test_via_member_nests_and_unwraps(node, link, capsys):
    """§7.3: the member's frame rides as the CLUSTER.RELAY arg; its reply comes
    back as the RELAY reply's data and is unwrapped (a fragmented member reply
    arrives as several RELAY replies)."""
    from remappr_proto import NS_CLUSTER, UCH_VERSION, UNIVERSAL_TAG
    info = struct.pack("<QBBBHBBBB", 0x55, 1, 0, 0, 0, 2, 2, 1, 0)
    seen = {}

    def relay(arg, target):
        assert arg[0] == UNIVERSAL_TAG
        _v, ns, _f, rid, tgt, _r = struct.unpack_from("<BBBBHH", arg, 1)
        seen.update(ns=ns, tgt=tgt, cmd=arg[9], target=target)
        reply = (bytes([UNIVERSAL_TAG]) + struct.pack("<BBBBHH", UCH_VERSION, ns, 0x01,
                                                      rid, 0, 0) +
                 struct.pack("<BBBBH", arg[9], arg[10], OK, 0, len(info)) + info)
        return OK, reply

    node.handlers[(NS_CLUSTER, 0x07)] = relay
    link.via_member = 2
    cc.cmd_cluster_info(link)
    assert seen == {"ns": NS_CLUSTER, "tgt": 2, "cmd": 0x01, "target": 0}, \
        "the inner frame names the member; the outer goes to the attached node"
    assert "0x0000000000000055 (minted)" in capsys.readouterr().out


def test_via_member_relay_refusal(node, link):
    import pytest
    from remappr_proto import NS_CLUSTER
    node.handlers[(NS_CLUSTER, 0x07)] = lambda a, t: (0x06, b"")  # ERR_STATE: timed out
    link.via_member = 2
    with pytest.raises(cc.ControlError):
        cc.cmd_cluster_info(link)


def test_fw_info_pages_and_enter_bootloader(node, link, capsys):
    # Firmware update plan, phase 1a: the record list comes in pages of 10 B here.
    recs = (bytes([1, 1, 1]) + bytes([3, 4]) + b"u5a5" + bytes([4, 4, 0, 0, 1, 0]) +
            bytes([5, 8, 0, 2, 0x07, 4]) + struct.pack("<HH", 0x0483, 0xDF11) + bytes([0x7E, 1, 9]) +
            bytes([6, 32]) + bytes(range(32)) + bytes([7, 5]) + b"local")

    def page(a, _t):
        off = struct.unpack("<H", a)[0]
        return OK, struct.pack("<H", len(recs)) + recs[off:off + 10]
    node.handlers[(NS_COMMON, 0x0A)] = page
    cc.cmd_fw_info(link)
    out = capsys.readouterr().out
    assert "image class : keyboard" in out and "board       : u5a5" in out
    assert "version     : main 0.1.0" in out
    assert "route 0     : usb-dfuse 0483:df11, software entry; by hand: boot-pin-at-reset" in out
    assert "record 0x7e  : 09" in out
    assert f"hw hash     : {bytes(range(32)).hex()}" in out and "source      : local" in out

    got = []
    node.handlers[(NS_COMMON, 0x0B)] = lambda a, t: (got.append(a), (OK, b""))[1]
    cc.cmd_enter_bootloader(link, 0)
    assert got == [b"\x00DFU!"]


def test_identity_prints_the_parsed_block(node, link, capsys):
    from remappr_proto import CMD_GET_IDENTITY, NS_COMMON, crc16_kermit
    body = (b"RMPR" + bytes((2, 0, 9)) + bytes((0x01, 1, 2))   # mouse
            + bytes((0x02, 1, 0x10)) + bytes((0x03, 1, 0x01)))  # factory-config, usb
    block = body + crc16_kermit(body).to_bytes(2, "little")
    node.handlers[(NS_COMMON, CMD_GET_IDENTITY)] = lambda a, _t: (OK, block)
    cc.cmd_identity(link)
    out = capsys.readouterr().out
    assert "protocol           : 2.0" in out and "mouse" in out
    assert "factory-config" in out and "usb" in out


def test_identity_rejects_a_bad_block(node, link):
    from remappr_proto import CMD_GET_IDENTITY, NS_COMMON
    node.handlers[(NS_COMMON, CMD_GET_IDENTITY)] = lambda a, _t: (OK, b"RMPR\x02\x00\x00\x00\x00")
    with pytest.raises(cc.ControlError, match="identity"):
        cc.cmd_identity(link)
