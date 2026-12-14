# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Fixtures for the host-tool tests: a fake control interface that answers
like the firmware (subsys/remappr/control/control.c), no hardware needed.

FakeNode serves legacy and universal frames from a handler map, splits a long
universal reply into a §9.2 FRAG chain, and runs the §19 device side (TOFU
bond, strict rx counter, sealed replies at their real length) with the same
crypto as lib/control_auth.
"""

from __future__ import annotations

import os
import struct
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from cryptography.hazmat.primitives.asymmetric.x25519 import (  # noqa: E402
    X25519PrivateKey, X25519PublicKey)
from cryptography.hazmat.primitives.ciphers.aead import AESCCM  # noqa: E402
from cryptography.hazmat.primitives.hashes import SHA256  # noqa: E402
from cryptography.hazmat.primitives.kdf.hkdf import HKDF  # noqa: E402

import remappr_link as rl  # noqa: E402
from remappr_proto import (  # noqa: E402
    NS_COMMON,
    REPORT_LEN,
    SEALED_TAG,
    UCH_FLAG_FRAG_FIRST,
    UCH_FLAG_FRAG_MORE,
    UCH_FLAG_RESP,
    UCH_LEN,
    UNIVERSAL_TAG,
)

OK, ERR_CMD, ERR_ARG, ERR_STATE, ERR_AUTH = 0, 1, 2, 3, 8
MAX_FRAME_DATA = REPORT_LEN - 1 - UCH_LEN  # post-UCH bytes per universal frame


def resp_hdr(cmd: int, seq: int, status: int, data: bytes = b"") -> bytes:
    return struct.pack("<BBBBH", cmd, seq, status, 0, len(data)) + data


def uch(ns: int, flags: int, rid: int, target: int = 0, rsvd: int = 0) -> bytes:
    return struct.pack("<BBBBHH", 2, ns, flags, rid, target, rsvd)


def _request_cmd(frame: bytes) -> int | None:
    """The cmd of a plaintext request (legacy or universal), else None."""
    if frame[0] == SEALED_TAG:
        return None
    if frame[0] != UNIVERSAL_TAG:
        return frame[0]
    if frame[1] == SEALED_TAG or frame[1 + UCH_LEN] == SEALED_TAG:
        return None
    return frame[1 + UCH_LEN]


class FakeNode:
    """A device behind one control interface. `handlers[(ns, cmd)]` is
    `fn(arg, target) -> (status, data)`; legacy frames use ns None. Tests poke
    `inject` (frames sent before the reply) and `drop` (requests answered with
    nothing) directly. A reply longer than one frame goes out as a FRAG chain
    of full frames, as the firmware sends it."""

    def __init__(self):
        self.handlers: dict = {}
        self.inject: list[bytes] = []
        self.drop = 0
        self.lose_reply: set = set()  # cmds run, but their reply is lost (once each)
        self.out: list[bytes] = []
        self.requests: list[bytes] = []
        self.sealed_requests: list[tuple] = []
        self.auth = False          # True: plaintext mutations get ERR_AUTH
        self.bonded: bytes | None = None
        self._dev_priv = None
        self.key: bytes | None = None
        self.rx_last = -1
        self.tx = 0
        self.mutating: set = set()
        self.closed = False

    # -- hidapi device surface --
    def write(self, data: bytes) -> int:
        assert data[0] == 0 and len(data) == 1 + REPORT_LEN, "report id 0 + 64 B"
        frame = bytes(data[1:])
        self.requests.append(frame)
        if self.drop:
            self.drop -= 1
            return len(data)
        self.out += self.inject
        self.inject = []
        reply = self._dispatch(frame)
        cmd = _request_cmd(frame)
        if cmd in self.lose_reply:
            self.lose_reply.discard(cmd)
            return len(data)
        self.out += reply
        return len(data)

    def read(self, size: int, timeout_ms: int = 1000) -> bytes:
        if not self.out:
            return b""
        return self.out.pop(0).ljust(REPORT_LEN, b"\x00")[:size]

    def close(self) -> None:
        self.closed = True

    # -- dispatch --
    def _call(self, ns, cmd, arg, target, sealed):
        if not sealed and self.auth and (ns, cmd) in self.mutating:
            return ERR_AUTH, b""
        fn = self.handlers.get((ns, cmd))
        if fn is None:
            return ERR_CMD, b""
        return fn(arg, target)

    def _dispatch(self, frame: bytes) -> list[bytes]:
        if frame[0] == SEALED_TAG:
            return self._legacy_sealed(frame[1:])
        if frame[0] != UNIVERSAL_TAG:
            cmd, seq, alen = struct.unpack_from("<BBH", frame)
            st, data = self._auth_verb(cmd, frame[4:4 + alen])
            if st is None:
                st, data = self._call(None, cmd, frame[4:4 + alen], 0, False)
            return [resp_hdr(cmd, seq, st, data)]
        if frame[1] == SEALED_TAG:
            return self._direct_sealed(frame[2:])
        _v, ns, _f, rid, target, _r = struct.unpack_from("<BBBBHH", frame, 1)
        body = frame[1 + UCH_LEN:]
        if body[0] == SEALED_TAG:
            return self._relay_sealed(frame[1:1 + UCH_LEN], body[1:])
        cmd, seq, alen = struct.unpack_from("<BBH", body)
        arg = body[4:4 + alen]
        st, data = self._auth_verb(cmd, arg) if ns == NS_COMMON else (None, b"")
        if st is None:
            st, data = self._call(ns, cmd, arg, target, False)
        return self._frames(ns, rid, target, resp_hdr(cmd, seq, st, data))

    def _frames(self, ns, rid, target, inner: bytes) -> list[bytes]:
        n = MAX_FRAME_DATA
        if len(inner) <= MAX_FRAME_DATA:
            return [bytes([UNIVERSAL_TAG]) + uch(ns, UCH_FLAG_RESP, rid, target) + inner]
        parts = [inner[i:i + n] for i in range(0, len(inner), n)]
        frames = []
        for i, p in enumerate(parts):
            flags = UCH_FLAG_RESP
            flags |= UCH_FLAG_FRAG_FIRST if i == 0 else 0
            flags |= UCH_FLAG_FRAG_MORE if i < len(parts) - 1 else 0
            rsvd = i | (len(parts) << 8)
            frames.append(bytes([UNIVERSAL_TAG]) + uch(ns, flags, rid, target, rsvd) + p)
        return frames

    # -- §19 device side --
    def _auth_verb(self, cmd: int, arg: bytes):
        if cmd == rl.CMD_CONTROL_AUTH_BEGIN:
            return self._begin()
        if cmd == rl.CMD_CONTROL_AUTH_FINISH:
            return self._finish(arg)
        return None, b""

    def _begin(self):
        self._dev_priv = X25519PrivateKey.generate()
        return OK, self._dev_priv.public_key().public_bytes_raw()

    def _finish(self, host_pub: bytes):
        if self._dev_priv is None:
            return ERR_STATE, b""
        if self.bonded is not None and self.bonded != host_pub:
            return ERR_AUTH, b""
        self.bonded = host_pub
        priv, self._dev_priv = self._dev_priv, None  # FINISH consumes the pending key
        dev_pub = priv.public_key().public_bytes_raw()
        shared = priv.exchange(X25519PublicKey.from_public_bytes(host_pub))
        self.key = HKDF(algorithm=SHA256(), length=16, salt=dev_pub + host_pub,
                        info=rl.AUTH_INFO).derive(shared)
        self.rx_last, self.tx = -1, 0
        return OK, b""

    def _open(self, env: bytes):
        """The device takes the cipher length from the whole (padded) report."""
        if self.key is None:
            return None
        ctr = struct.unpack_from("<I", env)[0]
        if ctr <= self.rx_last:
            return None
        nonce = bytes([0]) + env[:4] + bytes(8)
        try:
            plain = AESCCM(self.key, tag_length=16).decrypt(nonce, env[4:], env[:4])
        except Exception:  # noqa: BLE001 — a forged frame earns no reply
            return None
        self.rx_last = ctr
        return plain

    def seal(self, plain: bytes) -> bytes:
        ctr = self.tx
        self.tx += 1
        nonce = bytes([1]) + struct.pack("<I", ctr) + bytes(8)
        return struct.pack("<I", ctr) + AESCCM(self.key, tag_length=16).encrypt(
            nonce, plain, struct.pack("<I", ctr))

    def _legacy_sealed(self, env: bytes) -> list[bytes]:
        plain = self._open(env)
        if plain is None:
            return [resp_hdr(0, 0, ERR_AUTH)]
        cmd, seq, alen = struct.unpack_from("<BBH", plain)
        self.sealed_requests.append((None, cmd, plain[4:4 + alen]))
        st, data = self._call(None, cmd, plain[4:4 + alen], 0, True)
        return [bytes([SEALED_TAG]) + self.seal(resp_hdr(cmd, seq, st, data))]

    def _sealed_inner(self, plain: bytes) -> bytes:
        _v, ns, _f, rid, target, _r = struct.unpack_from("<BBBBHH", plain)
        cmd, seq, alen = struct.unpack_from("<BBH", plain, UCH_LEN)
        arg = plain[UCH_LEN + 4:UCH_LEN + 4 + alen]
        self.sealed_requests.append((ns, cmd, arg))
        st, data = self._call(ns, cmd, arg, target, True)
        return uch(ns, UCH_FLAG_RESP, rid, target) + resp_hdr(cmd, seq, st, data)

    def _direct_sealed(self, env: bytes) -> list[bytes]:
        plain = self._open(env)
        if plain is None:
            return [resp_hdr(0, 0, ERR_AUTH)]
        return [bytes([UNIVERSAL_TAG, SEALED_TAG]) + self.seal(self._sealed_inner(plain))]

    def _relay_sealed(self, outer: bytes, env: bytes) -> list[bytes]:
        plain = self._open(env)
        rid = outer[3]
        if plain is None or plain[:UCH_LEN] != outer:
            return [bytes([UNIVERSAL_TAG]) + uch(outer[1], UCH_FLAG_RESP, rid,
                                                 outer[4] | outer[5] << 8) +
                    resp_hdr(0, 0, ERR_AUTH)]
        out = self._sealed_inner(plain)
        return [bytes([UNIVERSAL_TAG]) + out[:UCH_LEN] + bytes([SEALED_TAG]) + self.seal(out)]


@pytest.fixture
def node():
    return FakeNode()


@pytest.fixture
def link(node):
    return rl.Link(backend=node)


@pytest.fixture
def host_key(tmp_path, monkeypatch):
    """A fresh host identity under a private XDG_CONFIG_HOME."""
    monkeypatch.setenv("XDG_CONFIG_HOME", str(tmp_path / "cfg"))
    return rl.load_host_key()
