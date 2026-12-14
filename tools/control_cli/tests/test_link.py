# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""remappr_link: framing, stale frames, FRAG reassembly, retries, §19 auth."""

from __future__ import annotations

import os
import stat
import struct

import pytest
from conftest import ERR_ARG, ERR_AUTH, ERR_STATE, OK, resp_hdr, uch

import remappr_link as rl
from remappr_proto import (
    EVENT_TAG,
    NS_COMMON,
    NS_DONGLE,
    UCH_FLAG_RESP,
    UNIVERSAL_TAG,
    AuthError,
    FragmentLost,
    StatusError,
    Timeout,
)

NS_TEST, CMD_ECHO, CMD_MUT = 0x0A, 0x07, 0x03


@pytest.fixture(autouse=True)
def no_sleep(monkeypatch):
    monkeypatch.setattr(rl.time, "sleep", lambda _s: None)


def echo(arg, _target):
    return OK, arg


# ---- legacy -----------------------------------------------------------------

def test_legacy_skips_events_and_stale_replies(node, link):
    """L2.12: a late reply to an earlier (timed-out) request is skipped."""
    node.handlers[(None, 0x01)] = lambda a, t: (OK, b"info")
    node.inject = [bytes([EVENT_TAG, 1, 0, 0]), resp_hdr(0x01, 0x77, OK, b"old")]
    assert link.request(0x01) == (OK, b"info")


def test_legacy_timeout_is_timeout(node, link):
    node.drop = 1
    with pytest.raises(Timeout):
        link.request(0x01)


# ---- universal --------------------------------------------------------------

def test_universal_matches_request_id(node, link):
    node.handlers[(NS_TEST, CMD_ECHO)] = echo
    stale = bytes([UNIVERSAL_TAG]) + uch(NS_TEST, UCH_FLAG_RESP, 0x55) + resp_hdr(CMD_ECHO, 0, OK, b"x")
    node.inject = [stale]
    assert link.universal_ok(NS_TEST, CMD_ECHO, 0, b"hi") == b"hi"


def test_frag_chain_reassembled(node, link):
    big = bytes(range(200))
    node.handlers[(NS_DONGLE, 0x01)] = lambda a, t: (OK, big)
    assert link.universal_ok(NS_DONGLE, 0x01) == big


def test_frag_gap_detected(node, link):
    node.handlers[(NS_DONGLE, 0x01)] = lambda a, t: (OK, bytes(200))
    orig = node._frames

    def drop_middle(*a):
        frames = orig(*a)
        return frames[:2] + frames[3:]
    node._frames = drop_middle
    with pytest.raises(FragmentLost):
        link.universal_ok(NS_DONGLE, 0x01)


def test_relayed_read_retries_err_state(node, link):
    calls = []

    def flaky(arg, target):
        calls.append(target)
        return (ERR_STATE, b"") if len(calls) < 3 else (OK, b"ok")
    node.handlers[(NS_TEST, CMD_ECHO)] = flaky
    assert link.read(NS_TEST, CMD_ECHO, 5) == b"ok"
    assert calls == [5, 5, 5]


def test_relayed_read_retries_timeout(node, link):
    node.handlers[(NS_TEST, CMD_ECHO)] = echo
    node.drop = 2
    assert link.read(NS_TEST, CMD_ECHO, 5, b"z") == b"z"


def test_mutation_never_retried(node, link):
    """L2.11: a mutation is sent once, even relayed."""
    calls = []
    node.handlers[(NS_TEST, CMD_MUT)] = lambda a, t: (calls.append(t), (ERR_STATE, b""))[1]
    with pytest.raises(StatusError) as e:
        link.mutate(NS_TEST, CMD_MUT, 5)
    assert e.value.status == ERR_STATE and calls == [5]
    node.drop = 1
    with pytest.raises(Timeout):
        link.mutate(NS_TEST, CMD_MUT, 5)
    assert len(node.requests) == 2


# ---- host key ---------------------------------------------------------------

def test_key_created_private(host_key, tmp_path):
    """L2.1: the identity lives under XDG_CONFIG_HOME with mode 0600 / 0700."""
    path = tmp_path / "cfg" / "remappr" / "host_id.key"
    assert len(host_key) == 32 and path.read_bytes() == host_key
    assert stat.S_IMODE(path.stat().st_mode) == 0o600
    assert stat.S_IMODE(path.parent.stat().st_mode) == 0o700
    assert rl.load_host_key() == host_key


def test_key_readable_by_others_refused(tmp_path):
    path = tmp_path / "k"
    path.write_bytes(bytes(32))
    os.chmod(path, 0o644)
    with pytest.raises(AuthError, match="chmod 600"):
        rl.load_host_key(str(path))


def test_legacy_tmp_key_not_used(tmp_path, monkeypatch, capsys):
    legacy = tmp_path / "old.key"
    legacy.write_bytes(b"\x01" * 32)
    monkeypatch.setattr(rl, "LEGACY_KEY_PATH", str(legacy))
    key = rl.load_host_key(str(tmp_path / "new" / "host_id.key"))
    assert key != b"\x01" * 32
    assert "not using the old key" in capsys.readouterr().err


# ---- §19 sessions -----------------------------------------------------------

def sealed_node(node):
    node.handlers[(NS_COMMON, 0x10)] = lambda a, t: (OK, b"")          # WRITE_BEGIN
    node.handlers[(NS_COMMON, 0x15)] = lambda a, t: (OK, bytes(range(20)))
    node.handlers[(NS_COMMON, 0x11)] = lambda a, t: (ERR_ARG, b"")     # short error
    node.handlers[(None, 0x10)] = lambda a, t: (OK, b"")
    node.handlers[(None, 0x15)] = lambda a, t: (OK, b"abc")
    node.mutating = {(NS_COMMON, 0x10), (None, 0x10)}
    node.auth = True


def test_direct_sealed_roundtrip(node, link, host_key):
    sealed_node(node)
    with pytest.raises(StatusError) as e:
        link.mutate(NS_COMMON, 0x10)
    assert e.value.status == ERR_AUTH
    link.handshake(rl.Session(host_key))
    assert link.mutate(NS_COMMON, 0x10) == b""
    assert link.sealed_ok(NS_COMMON, 0x15) == bytes(range(20))
    assert node.sealed_requests[0][:2] == (NS_COMMON, 0x10)


def test_short_sealed_error_keeps_status(node, link, host_key):
    """L2.4: a short sealed ERR_ARG decrypts at its real length."""
    sealed_node(node)
    link.handshake(rl.Session(host_key))
    st, data, completed = link.sealed_universal(NS_COMMON, 0x11, 0, bytes(16))
    assert (st, data, completed) == (ERR_ARG, b"", True)


def test_relay_sealed_roundtrip(node, link, host_key):
    sealed_node(node)
    link.handshake(rl.Session(host_key), target=3)
    assert link.mutate(NS_COMMON, 0x10, 3) == b""
    assert link.read(NS_COMMON, 0x15, 3) == bytes(range(20))  # reads stay plaintext


def test_legacy_sealed_roundtrip(node, link, host_key):
    sealed_node(node)
    link.handshake_legacy(rl.Session(host_key))
    assert link.sealed_legacy(0x10) == (OK, b"")
    assert link.sealed_legacy(0x15) == (OK, b"abc")


def test_replayed_reply_rejected(node, link, host_key):
    """L2.4: the device-to-host counter must rise."""
    sealed_node(node)
    link.handshake(rl.Session(host_key))
    link.mutate(NS_COMMON, 0x10)   # the reply consumed device counter 0
    node.tx = 0                    # the next reply re-uses counter 0
    with pytest.raises(AuthError, match="replayed"):
        link.mutate(NS_COMMON, 0x10)


def test_wrong_key_reply_does_not_authenticate(node, link, host_key):
    sealed_node(node)
    link.handshake(rl.Session(host_key))
    real_seal = node.seal

    def other_key_seal(plain):
        node.key, saved = bytes(16), node.key  # the reply is sealed with another key
        try:
            return real_seal(plain)
        finally:
            node.key = saved
    node.seal = other_key_seal
    with pytest.raises(AuthError, match="does not authenticate"):
        link.mutate(NS_COMMON, 0x10)


def test_lost_finish_reply_reruns_the_pair(node, link, host_key):
    """The node commits FINISH but its reply is lost: a bare FINISH retry
    would only earn ERR_STATE (no pending key), so the pair re-runs and the
    node takes the fresh BEGIN as a rekey."""
    sealed_node(node)
    node.lose_reply = {rl.CMD_CONTROL_AUTH_FINISH}
    link.handshake(rl.Session(host_key), target=3, retries=3)
    cmds = [f[1 + rl.UCH_LEN] for f in node.requests]
    assert cmds == [rl.CMD_CONTROL_AUTH_BEGIN, rl.CMD_CONTROL_AUTH_FINISH] * 2
    assert link.mutate(NS_COMMON, 0x10, 3) == b""


def test_handshake_err_state_reruns_the_pair(node, link, host_key):
    sealed_node(node)
    real_begin, calls = node._begin, []
    node._begin = lambda: (calls.append(1), (ERR_STATE, b"") if len(calls) == 1
                           else real_begin())[1]
    link.handshake(rl.Session(host_key), target=3, retries=3)
    assert len(calls) == 2 and link.mutate(NS_COMMON, 0x10, 3) == b""


def test_handshake_auth_refusal_not_retried(node, link, host_key):
    node.bonded = b"\x55" * 32
    with pytest.raises(AuthError, match="bonded to another host key"):
        link.handshake(rl.Session(host_key), target=3, retries=5)
    assert len(node.requests) == 2


def test_finish_refused_when_bonded_to_another_host(node, link, host_key):
    node.bonded = b"\x55" * 32
    with pytest.raises(AuthError, match="bonded to another host key"):
        link.handshake(rl.Session(host_key))


def test_bare_err_auth_on_direct_sealed(node, link, host_key):
    sealed_node(node)
    link.handshake(rl.Session(host_key))
    node.key = None  # the device lost its session (rebooted)
    st, _, completed = link.sealed_universal(NS_COMMON, 0x10)
    assert (st, completed) == (ERR_AUTH, False)


def test_seal_pads_to_fill_the_report(node, link, host_key):
    sealed_node(node)
    link.handshake(rl.Session(host_key))
    link.mutate(NS_COMMON, 0x10)
    frame = node.requests[-1]
    assert frame[:2] == bytes([UNIVERSAL_TAG, 0xE1])
    ctr = struct.unpack_from("<I", frame, 2)[0]
    assert ctr == 0 and len(frame) == 64
