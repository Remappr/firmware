# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""control_cli commands against the fake device."""

from __future__ import annotations

import struct

import pytest
from conftest import ERR_CMD, ERR_STATE, OK

import control_cli as cc
import remappr_link as rl
from remappr_proto import (
    NS_COMMON,
    NS_DONGLE,
    NS_LIGHTING,
    NS_SENSOR,
    ControlError,
    StatusError,
)


@pytest.fixture(autouse=True)
def no_sleep(monkeypatch):
    monkeypatch.setattr(rl.time, "sleep", lambda _s: None)
    monkeypatch.setattr(cc.time, "sleep", lambda _s: None)


def limits(cap=4096, align=16, unsealed=48, sealed=16) -> bytes:
    return struct.pack("<HHHHHBBI", unsealed, sealed, 64, align, cap, 1, 1, 0)


class Store:
    """WRITE_CONFIG_* handlers that keep what was written."""

    def __init__(self, node, ns=NS_COMMON):
        self.chunks: list[bytes] = []
        self.verbs: list[int] = []
        for cmd in (0x10, 0x11, 0x12, 0x13):
            node.handlers[(ns, cmd)] = self._verb(cmd)
        node.mutating |= {(ns, c) for c in (0x10, 0x11, 0x12, 0x13)}

    def _verb(self, cmd):
        def fn(arg, _t):
            self.verbs.append(cmd)
            if cmd == 0x11:
                self.chunks.append(arg)
            return OK, b""
        return fn


def blob_file(tmp_path, n):
    p = tmp_path / "b.rmbc"
    p.write_bytes(bytes(range(256)) * (n // 256) + bytes(n % 256))
    return str(p)


# ---- L2.6 -------------------------------------------------------------------

def test_input_kinds_named(capsys):
    for kind, name in ((3, "consumer"), (4, "sysctrl"), (5, "slider"), (6, "motion"),
                       (7, "scroll"), (8, "axis")):
        cc.print_event(bytes([0xE0, 0x01, 6, 0, kind << 4, 0, 1, 0, 0, 0]))
        assert name in capsys.readouterr().out


def test_deadband_by_name():
    assert cc._sensor_setting_id("deadband") == 0x45


# ---- L2.9 -------------------------------------------------------------------

def test_push_uses_limits(node, link, tmp_path):
    node.handlers[(NS_COMMON, 0x01)] = lambda a, t: (OK, bytes(16))
    node.handlers[(NS_COMMON, 0x06)] = lambda a, t: (OK, limits(align=32, unsealed=48))
    store = Store(node)
    cc.cmd_push(link, blob_file(tmp_path, 100), short_id=0)
    assert [len(c) for c in store.chunks] == [32, 32, 32, 32]  # padded to 128
    assert store.verbs[0] == 0x10 and store.verbs[-2:] == [0x12, 0x13]


def test_push_refuses_oversize_before_begin(node, link, tmp_path):
    node.handlers[(NS_COMMON, 0x01)] = lambda a, t: (OK, bytes(16))
    node.handlers[(NS_COMMON, 0x06)] = lambda a, t: (OK, limits(cap=96))
    store = Store(node)
    with pytest.raises(ControlError, match="at most 96 B"):
        cc.cmd_push(link, blob_file(tmp_path, 100), short_id=0)
    assert store.verbs == []


def test_push_without_limits_falls_back(node, link, tmp_path, capsys):
    node.handlers[(None, 0x01)] = lambda a, t: (OK, bytes(16))  # legacy device
    store = Store(node, ns=None)
    cc.cmd_push(link, blob_file(tmp_path, 70), short_id=0)
    assert [len(c) for c in store.chunks] == [48, 32]
    assert "no GET_LIMITS" in capsys.readouterr().out


def test_sealed_push_relayed(node, link, tmp_path, host_key):
    node.handlers[(NS_COMMON, 0x06)] = lambda a, t: (OK, limits(sealed=16))
    store = Store(node)
    node.auth = True
    cc.seal_session(link, None, 3)
    cc.cmd_push(link, blob_file(tmp_path, 40), short_id=3)
    assert [len(c) for c in store.chunks] == [16, 16, 16]
    assert {ns for ns, _c, _a in node.sealed_requests} == {NS_COMMON}


# ---- L2.10 ------------------------------------------------------------------

def parts_page(channels=2) -> bytes:
    name = b"stick"
    rec = bytes([0, 4]) + struct.pack("<H", 0x0042) + bytes([channels, 1, 1, 0, 0])
    return bytes([2, 1, 1]) + rec + bytes([len(name)]) + name


def setting(ch: int) -> bytes:
    return (bytes([2, 0x45, 2, 8, 0, ch]) + struct.pack("<ii", 3 + ch, 0) +
            struct.pack("<iii", 0, 255, 1) + bytes([2]) + b"db")


def test_sensor_get_channel(node, link, capsys):
    got = []
    node.handlers[(NS_SENSOR, 0x01)] = lambda a, t: (OK, parts_page())
    node.handlers[(NS_SENSOR, 0x02)] = lambda a, t: (got.append(a), (OK, setting(a[2])))[1]
    cc.cmd_sensor_get(link, 0, "deadband", ch=1)
    assert got == [bytes([0, 0, 1])]
    assert "4" in capsys.readouterr().out


def test_sensor_cal_watch_keeps_channel(node, link):
    polls = []

    def status(a, _t):
        polls.append(a)
        state = 1 if len(polls) < 3 else 2
        return OK, bytes([1, state, 0]) + struct.pack("<HH", 0, 0) + bytes([0, 0])
    node.handlers[(NS_SENSOR, 0x06)] = status
    cc.cmd_sensor_cal(link, 0, "status", 2, watch=5.0, ch=1)
    assert polls and all(p == bytes([0, 2, 1]) for p in polls)


# ---- L2.11 ------------------------------------------------------------------

def test_haptic_relayed_fires_once(node, link):
    calls = []
    node.handlers[(NS_LIGHTING, 0x33)] = lambda a, t: (calls.append(t), (ERR_STATE, b""))[1]
    with pytest.raises(StatusError):
        cc.cmd_haptic(link, 1, 255, 0, short_id=4)
    assert calls == [4]


def test_display_relayed_not_retried_on_timeout(node, link):
    node.handlers[(NS_LIGHTING, 0x34)] = lambda a, t: (OK, b"")
    node.drop = 1
    with pytest.raises(rl.Timeout):
        cc.cmd_display(link, 0, "hi", False, False, short_id=4)
    assert len(node.requests) == 1


# ---- L2.13 ------------------------------------------------------------------

def test_get_master_none(node, link, capsys):
    node.handlers[(NS_DONGLE, 0x06)] = lambda a, t: (ERR_STATE, b"")
    cc.cmd_get_master(link)
    assert "no master node" in capsys.readouterr().out


def test_get_master_other_error_raises(node, link):
    node.handlers[(NS_DONGLE, 0x06)] = lambda a, t: (ERR_CMD, b"")
    with pytest.raises(StatusError):
        cc.cmd_get_master(link)


def test_personality_map_function_bits_tail():
    from remappr_proto import function_bits_of, function_names, hw_caps_of

    head = bytes([0, 1, 2, 1, 0x00, 0xFF, 0xFF])  # role, personality, v2, 1 ns
    caps = (0x0002).to_bytes(4, "little")
    old = head + caps  # firmware from before the tail
    new = old + (0x07).to_bytes(4, "little")  # keyboard, consumer, system-control

    assert hw_caps_of(new) == hw_caps_of(old) == 0x0002
    assert function_bits_of(old) is None
    assert function_bits_of(new) == 0x07
    assert function_bits_of(head) is None
    assert function_names(0x18) == "pointer, gamepad"
    assert function_names(0) == "none"


def test_personality_map_cluster_identity_tail():
    from remappr_proto import cluster_identity_of, function_bits_of

    head = bytes([0, 1, 2, 1, 0x00, 0xFF, 0xFF])
    fns = head + (0x0002).to_bytes(4, "little") + (0x07).to_bytes(4, "little")
    uid = bytes(range(0xA0, 0xA8))
    new = fns + (0x1122334455667788).to_bytes(8, "little") + bytes([8]) + uid

    assert cluster_identity_of(fns) is None  # firmware from before the tail
    assert function_bits_of(new) == 0x07
    assert cluster_identity_of(new) == (0x1122334455667788, uid)
    no_chip_id = fns + bytes(8) + bytes([0])
    assert cluster_identity_of(no_chip_id) == (0, b"")
    assert cluster_identity_of(new[:-1]) is None  # a short uid
