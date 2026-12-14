# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""relay_auth_cli and control_auth_cli on the shared link."""

from __future__ import annotations

import struct

import pytest
from conftest import OK

import control_auth_cli as cac
import relay_auth_cli as rac
from remappr_proto import NODE_REC_LEN, NS_COMMON, NS_DONGLE, Timeout


def device_info(fw=(3, 4, 5), cfg=9) -> bytes:
    return struct.pack("<HHHBBBHBI", 1, 2, 7, *fw, 1, 1, cfg)


def node_record(short_id: int) -> bytes:
    return struct.pack("<HBBBBb", short_id, 1, short_id, 0x03, 0, -40) + bytes(6) + b"\x50\x00"


def test_relay_version_is_bytes_6_to_8(node, link, capsys):
    """L2.3: fw major/minor/patch sit after the u16 schema."""
    node.handlers[(NS_COMMON, 0x01)] = lambda a, t: (OK, device_info())
    rac.baseline(link, 1)
    assert "fw 3.4.5" in capsys.readouterr().out


def test_relay_list_reassembles_more_than_three_nodes(node, link, capsys):
    """L2.2: LIST_NODES for 5 nodes is a FRAG chain; nothing is left over to
    pollute the next read."""
    recs = b"".join(node_record(i) for i in range(1, 6))
    assert len(recs) == 5 * NODE_REC_LEN
    node.handlers[(NS_DONGLE, 0x01)] = lambda a, t: (OK, recs)
    node.handlers[(NS_COMMON, 0x01)] = lambda a, t: (OK, device_info())
    rac.cmd_list(link, b"", 0)
    out = capsys.readouterr().out
    assert out.count("short_id") == 5 and "0x0005" in out
    assert node.out == []
    rac.baseline(link, 1)


def test_relay_prove_seals_over_relay(node, link, host_key):
    node.handlers[(NS_COMMON, 0x01)] = lambda a, t: (OK, device_info())
    node.handlers[(NS_COMMON, 0x10)] = lambda a, t: (OK, b"")
    with pytest.raises(SystemExit) as e:
        rac.cmd_prove(link, host_key, 2)
    assert e.value.code == 0
    assert node.sealed_requests == [(NS_COMMON, 0x10, b"")]


def test_relay_prove_survives_a_silent_drop(node, link, host_key, monkeypatch, capsys):
    """A sealed request that earns no frame at all is one failed attempt,
    not the end of `prove`."""
    node.handlers[(NS_COMMON, 0x01)] = lambda a, t: (OK, device_info())
    node.handlers[(NS_COMMON, 0x10)] = lambda a, t: (OK, b"")
    real, calls = link.sealed_universal, []

    def flaky(*a):
        calls.append(a)
        if len(calls) == 1:
            raise Timeout("no sealed reply (timeout)")
        return real(*a)
    monkeypatch.setattr(link, "sealed_universal", flaky)
    with pytest.raises(SystemExit) as e:
        rac.cmd_prove(link, host_key, 2)
    assert e.value.code == 0 and len(calls) == 2
    assert "attempt 1 -> timeout" in capsys.readouterr().out


def test_redaction_check_needs_header_and_flags(node):
    """L2.15: flags and header bytes are compared, not just step args."""
    blob = cac.build_blob(4, with_private_macro=True)
    back = cac.redact_private_macros(blob)
    assert cac.redaction_ok(blob, back)
    assert cac.parse_macros(back) == [(0, [4, 5]), (1, [0, 0, 0])]
    assert not cac.redaction_ok(blob, blob)                  # not redacted
    flipped = bytearray(back)
    off, _ = cac._macro_table(blob)
    flipped[off + 2 + 2] ^= 0x01                              # public macro flag
    assert not cac.redaction_ok(blob, bytes(flipped))
    hdr = bytearray(back)
    hdr[8] ^= 0x01                                            # config_version
    assert not cac.redaction_ok(blob, bytes(hdr))


def test_sealed_push_and_read_back(node, link, host_key):
    stored = bytearray()
    node.handlers[(None, 0x10)] = lambda a, t: (stored.clear(), (OK, b""))[1]
    node.handlers[(None, 0x11)] = lambda a, t: (stored.extend(a), (OK, b""))[1]
    node.handlers[(None, 0x12)] = lambda a, t: (OK, b"")
    node.handlers[(None, 0x13)] = lambda a, t: (OK, b"")

    def read(a, t):
        off, n = struct.unpack("<IH", a)
        return OK, cac.redact_private_macros(bytes(stored))[off:off + n]
    node.handlers[(None, 0x15)] = read
    cac.handshake(link, host_key)
    blob = cac.build_blob(2, with_private_macro=True)
    cac.sealed_push(link, blob)
    back = cac.sealed_read_all(link, len(blob))
    assert cac.redaction_ok(blob, back)
