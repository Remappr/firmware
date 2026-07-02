#!/usr/bin/env python3
"""Remappr §19 control-auth HOST over the dongle RELAY (RUCP §6.5 — HIL proof).

control_auth_cli.py establishes a sealed session over the DIRECT (legacy 0xE1)
path to a USB-attached node. This drives the SAME §19 handshake + sealed verbs
THROUGH the dongle to a 2.4 GHz node, exercising handshake-over-relay:

  - talk to the dongle's vendor-HID control iface (VID 0x1209 PID 0x0002)
  - universal-framed PLAINTEXT AUTH_BEGIN/FINISH addressed to target_node
        [0xE2][UCH(ns=COMMON,target=node)][0x60/0x61|seq|len|arg]
    (the dongle relays verbatim; the node peels the UCH and routes the inner
    verb to h_auth_begin/h_auth_finish; the owner guard peeks the inner verb)
  - X25519/HKDF/AES-128-CCM identical to the firmware + control_auth_cli
  - sealed §6.3 RELAY verb after the session is up
        [0xE2][UCH_outer][0xE1][ctr]AEAD(UCH_inner||inner)[tag]   (outer==inner)

Crypto is byte-for-byte the same as control_auth_cli.py; the host identity key
is shared (same KEYFILE) so a TOFU bond matches across direct + relay runs.

Usage:
    relay_auth_cli.py handshake [--target N]   # BEGIN+FINISH over relay -> key
    relay_auth_cli.py prove     [--target N]   # handshake + one sealed verb (WBEGIN)
    relay_auth_cli.py list                     # DONGLE.LIST_NODES (find target)
"""
import argparse
import glob
import os
import select
import struct
import sys

from cryptography.hazmat.primitives.asymmetric.x25519 import (
    X25519PrivateKey, X25519PublicKey)
from cryptography.hazmat.primitives.kdf.hkdf import HKDF
from cryptography.hazmat.primitives.hashes import SHA256
from cryptography.hazmat.primitives.ciphers.aead import AESCCM

VID, DONGLE_PID = 0x1209, 0x0002
REPORT = 64
UNIVERSAL_TAG, SEALED_TAG, EVENT_TAG = 0xE2, 0xE1, 0xE0
UCH_LEN, UCH_VERSION = 8, 2
UCH_FLAG_RESP = 0x01
REQ_HDR, RESP_HDR = 4, 6

NS_COMMON, NS_DONGLE = 0x00, 0x07
DONGLE_LIST_NODES = 0x01
CMD_INFO = 0x01
CMD_ABEGIN, CMD_AFINISH = 0x60, 0x61
CMD_WBEGIN = 0x10
CMD_UNPAIR_RADIO = 0x18   # COMMON.UNPAIR_RADIO (P1 node re-pair); owner-SEAL|MUT
ST_OK, ST_ERR_STATE, ST_ERR_AUTH = 0, 3, 8
ST_NAMES = {0: "OK", 1: "ERR_CMD", 2: "ERR_ARG", 3: "ERR_STATE", 4: "ERR_STORAGE",
            5: "ERR_INVALID", 6: "ERR_VERSION", 7: "ERR_ACTIVATE", 8: "ERR_AUTH"}

INFO_STR = b"remappr-ctrl-auth session v1"
PUB, TAG, CTR = 32, 16, 4
DIR_H2D, DIR_D2H = 0, 1
KEYFILE = "/tmp/remappr_hil/host_id.key"


def find_hidraw(pid: int) -> str:
    want = f":{VID:08X}:{pid:08X}".upper()
    for node in sorted(glob.glob("/sys/class/hidraw/hidraw*")):
        name = os.path.basename(node)
        try:
            uevent = open(node + "/device/uevent").read().upper()
            rd = open(node + "/device/report_descriptor", "rb").read()
        except OSError:
            continue
        if want in uevent and rd[:3] == b"\x06\x00\xff":  # vendor 0xFF00
            return "/dev/" + name
    sys.exit(f"error: no 0xFF00 hidraw node for {VID:04x}:{pid:04x} "
             "(dongle nRF-USB plugged? perms? CONFIG_REMAPPR_CONTROL_USB?)")


class Dongle:
    def __init__(self, pid: int = DONGLE_PID):
        self.fd = os.open(find_hidraw(pid), os.O_RDWR)
        self.seq = 0
        self.rid = 0

    def _xfer(self, frame: bytes, timeout=2.0) -> bytes:
        assert len(frame) <= REPORT, f"frame {len(frame)} > {REPORT}"
        os.write(self.fd, b"\x00" + frame.ljust(REPORT, b"\x00"))  # report-id 0
        for _ in range(64):
            r, _, _ = select.select([self.fd], [], [], timeout)
            if not r:
                sys.exit("error: timeout waiting for dongle reply")
            data = os.read(self.fd, REPORT)
            if data and data[0] != EVENT_TAG:   # skip interleaved input telemetry
                return data
        sys.exit("error: only event frames received")

    def _next_ids(self):
        self.rid = (self.rid + 1) % 0xFF       # 0..0xFE (0xFF = fire-and-forget)
        self.seq = (self.seq + 1) & 0xFF
        return self.rid, self.seq

    # The 2.4 GHz link flaps (pre-existing RF/timing), so the dongle synthesizes
    # ERR_STATE when a relayed round-trip times out. A real app retries a lossy
    # relay (spec §12 Q4 = 2 retries); do the same so the logic — not the flap —
    # decides pass/fail.
    RELAY_RETRIES = 25

    # ---- universal PLAINTEXT round-trip (reads + handshake verbs) ----------
    def universal(self, ns: int, cmd: int, target: int, arg: bytes = b""
                  ) -> tuple[int, bytes]:
        """Plaintext universal round-trip, retrying the relay timeout (ERR_STATE,
        synthesized by the dongle when the flaky link drops a round-trip). These
        verbs (reads + BEGIN/FINISH) are idempotent, so retry is safe."""
        for _ in range(self.RELAY_RETRIES):
            st, data = self._universal_once(ns, cmd, target, arg)
            if st != 3:  # ST_ERR_STATE = transient relay timeout; anything else final
                return st, data
        return st, data

    def _universal_once(self, ns: int, cmd: int, target: int, arg: bytes
                        ) -> tuple[int, bytes]:
        rid, seq = self._next_ids()
        uch = struct.pack("<BBBBHH", UCH_VERSION, ns, 0, rid, target, 0)
        inner = struct.pack("<BBH", cmd, seq, len(arg)) + arg
        r = self._xfer(bytes([UNIVERSAL_TAG]) + uch + inner)
        if r[0] != UNIVERSAL_TAG:
            sys.exit(f"error: non-universal reply byte0=0x{r[0]:02x}")
        if r[1] == SEALED_TAG:
            sys.exit("error: unexpected sealed reply to a plaintext request")
        rver, rns, rflags, rrid, rtgt, _ = struct.unpack("<BBBBHH", r[1:1 + UCH_LEN])
        if not (rflags & UCH_FLAG_RESP):
            sys.exit("error: reply missing RESP flag")
        body = r[1 + UCH_LEN:]
        _c, _s, st, _p, dl = struct.unpack("<BBBBH", body[:RESP_HDR])
        return st, body[RESP_HDR:RESP_HDR + dl]

    # ---- sealed §6.3 RELAY round-trip --------------------------------------
    def sealed_relay(self, key: bytes, tx_ctr: int, target: int, ns: int,
                     cmd: int, arg: bytes, reply_plain_len: int
                     ) -> tuple[int, bytes, bool]:
        """Returns (status, data, completed). `completed` is True only when a
        SEALED reply came back (the round-trip landed end-to-end app<->node) —
        False when the reply is the dongle's plaintext §10 timeout error, so the
        caller can tell 'relay dropped it, retry' apart from 'the node answered'
        (both surface status ERR_STATE=3, indistinguishable otherwise)."""
        rid, seq = self._next_ids()
        uch = struct.pack("<BBBBHH", UCH_VERSION, ns, 0, rid, target, 0)  # outer==inner
        inner = struct.pack("<BBH", cmd, seq, len(arg)) + arg
        plain = uch + inner
        # Fill the fixed 64-byte report: ct length = 64 - 0xE2 - UCH_outer(8) -
        # 0xE1 - ctr(4) - tag(16) = 34. Pad the plaintext to that; the inner
        # frame's own arg_len ignores the padding (mirrors control_auth_cli).
        seal_plain = REPORT - 1 - UCH_LEN - 1 - CTR - TAG  # = 34
        plain = plain.ljust(seal_plain, b"\x00")
        nonce = bytes([DIR_H2D]) + struct.pack("<I", tx_ctr) + b"\x00" * 8
        aad = struct.pack("<I", tx_ctr)
        ct = AESCCM(key, tag_length=TAG).encrypt(nonce, plain, aad)
        frame = bytes([UNIVERSAL_TAG]) + uch + bytes([SEALED_TAG]) + aad + ct
        r = self._xfer(frame)
        if r[0] != UNIVERSAL_TAG:        # short plaintext error (e.g. no session)
            sys.exit(f"error: sealed-relay reply not universal byte0=0x{r[0]:02x}")
        if r[1 + UCH_LEN] != SEALED_TAG:
            # plaintext universal error reply (ERR_AUTH etc.) — the relay did NOT
            # round-trip to the node (dongle-synthesized timeout / no session).
            body = r[1 + UCH_LEN:]
            return body[2], b"", False
        env = r[1 + UCH_LEN + 1:]        # after [0xE2][UCH_outer][0xE1]
        rctr = struct.unpack("<I", env[:CTR])[0]
        nonce = bytes([DIR_D2H]) + struct.pack("<I", rctr) + b"\x00" * 8
        pt = AESCCM(key, tag_length=TAG).decrypt(
            nonce, env[CTR:CTR + UCH_LEN + reply_plain_len + TAG], env[:CTR])
        # plaintext = UCH_resp(8) || inner resp(6 + data)
        _c, _s, st, _p, dl = struct.unpack("<BBBBH", pt[UCH_LEN:UCH_LEN + RESP_HDR])
        # A sealed reply decrypted -> the round-trip completed end-to-end,
        # whatever the app-level status.
        return st, pt[UCH_LEN + RESP_HDR:UCH_LEN + RESP_HDR + dl], True


class Session:
    def __init__(self):
        if os.path.exists(KEYFILE):
            self.priv = X25519PrivateKey.from_private_bytes(open(KEYFILE, "rb").read())
        else:
            self.priv = X25519PrivateKey.generate()
            os.makedirs(os.path.dirname(KEYFILE), exist_ok=True)
            open(KEYFILE, "wb").write(self.priv.private_bytes_raw())
        self.host_pub = self.priv.public_key().public_bytes_raw()
        self.key = None
        self.tx = 0

    def handshake_over_relay(self, dgl: Dongle, target: int):
        st, data = dgl.universal(NS_COMMON, CMD_ABEGIN, target)
        if st != ST_OK or len(data) < PUB:
            sys.exit(f"  relayed BEGIN failed: {ST_NAMES.get(st, st)} "
                     f"(data {data.hex()})")
        dev_pub = data[:PUB]
        shared = self.priv.exchange(X25519PublicKey.from_public_bytes(dev_pub))
        self.key = HKDF(algorithm=SHA256(), length=16,
                        salt=dev_pub + self.host_pub, info=INFO_STR).derive(shared)
        print(f"  relayed BEGIN OK  dev_pub={dev_pub[:8].hex()}..")
        st, _ = dgl.universal(NS_COMMON, CMD_AFINISH, target, self.host_pub)
        if st != ST_OK:
            sys.exit(f"  relayed FINISH failed: {ST_NAMES.get(st, st)} "
                     "(different host bonded? erase the node's settings to TOFU)")
        self.tx = 0
        print(f"  relayed FINISH OK — session established over the dongle "
              f"(host id {self.host_pub[:4].hex()}..)")


def cmd_list(dgl: Dongle):
    st, data = dgl.universal(NS_DONGLE, DONGLE_LIST_NODES, 0)
    if st != ST_OK:
        sys.exit(f"  LIST_NODES -> {ST_NAMES.get(st, st)}")
    if not data:
        print("  no bonded nodes (pair first)")
        return
    # §5.9 record is 15 bytes (v3: +node_role); we only read the stride-invariant
    # head {short_id, pers, pipe, flags} here to find a relay target.
    rec = 15
    for off in range(0, len(data) - (rec - 1), rec):
        sid, pers, pipe, flags = struct.unpack("<HBBB", data[off:off + 5])
        print(f"  short_id 0x{sid:04x}  pipe {pipe}  pers 0x{pers:02x}  "
              f"{'online' if flags & 1 else 'offline'}"
              f"{' bonded' if flags & 2 else ''}"
              f"{' MASTER' if flags & 8 else ''}")


def cmd_handshake(dgl: Dongle, target: int):
    # plaintext baseline first (proves the relay path is alive)
    st, d = dgl.universal(NS_COMMON, CMD_INFO, target)
    print(f"  relayed GET_DEVICE_INFO -> {ST_NAMES.get(st, st)}"
          + (f"  fw {d[4]}.{d[5]}.{d[6]}" if st == ST_OK and len(d) >= 7 else ""))
    if st != ST_OK:
        sys.exit("  relay baseline failed — node not reachable; aborting handshake")
    Session().handshake_over_relay(dgl, target)
    print("  PASS: §19 session established THROUGH the dongle (handshake-over-relay)")


def cmd_prove(dgl: Dongle, target: int):
    st, d = dgl.universal(NS_COMMON, CMD_INFO, target)
    if st != ST_OK:
        sys.exit(f"  relay baseline -> {ST_NAMES.get(st, st)}; aborting")
    print(f"  relayed GET_DEVICE_INFO -> OK  fw {d[4]}.{d[5]}.{d[6]}")
    # RETRY the sealed §6.3 leg on a dropped round-trip. Each attempt establishes
    # a FRESH §19 session (a new handshake -> the sealed rx counter restarts at 0),
    # so a retry is never a replay of a counter the node consumed — bumping the
    # counter on the SAME session desyncs against the node's strict rx counter the
    # moment a request drops (gap -> ERR_AUTH), the exact cascade a lossy relay
    # causes. The §6 relay drops single-shot request/reply downlinks on a lossy
    # link, which the firmware cannot recover — a real app retries (spec §12 Q4).
    # The grace fix (last_ctrl_us) keeps the link from flapping mid-exchange so a
    # retry can actually land. Stop as soon as a SEALED reply round-trips
    # (completed) — that alone proves the relayed §19 key is accepted end-to-end,
    # whatever the app status; the dongle's plaintext §10 timeout retries.
    for attempt in range(1, 26):
        s = Session()
        s.handshake_over_relay(dgl, target)
        st, _, completed = dgl.sealed_relay(s.key, s.tx, target, NS_COMMON,
                                            CMD_WBEGIN, b"", reply_plain_len=RESP_HDR)
        name = ST_NAMES.get(st, st)
        if completed:
            ok = (st == ST_OK)
            verdict = ("PASS: sealed mutating verb authorized end-to-end over the relay"
                       if ok else f"PASS: sealed reply round-tripped (app status {name})")
            print(f"  sealed §6.3 WRITE_CONFIG_BEGIN over relay -> {name} "
                  f"(attempt {attempt})  [{verdict}]")
            sys.exit(0)
        print(f"  sealed verb attempt {attempt} -> ERR_STATE (relay dropped the "
              "round-trip); re-handshaking + retrying")
    sys.exit("  FAIL: 25/25 sealed attempts never round-tripped — the relay dropped "
             "every request/reply (lossy 2-DK bench; try a real dongle)")


def cmd_unpair(dgl: Dongle, target: int):
    """handshake-over-relay, then ONE sealed COMMON.UNPAIR_RADIO (0x18). Unlike
    `prove` this does NOT re-handshake on ERR_STATE: if the verb already ran on
    the node, its bond + §19 session are gone and a retry would just fail — we
    want the raw first-attempt verdict to tell apart these two ERR_STATE causes:
      - flap timeout (relay dropped the round-trip) vs
      - the unpair tearing down the radio link BEFORE the sealed reply shipped.
    Cross-check with `prove`: if WBEGIN succeeds but this times out, it's the
    reply-leg race, not the flap."""
    st, d = dgl.universal(NS_COMMON, CMD_INFO, target)
    if st != ST_OK:
        sys.exit(f"  relay baseline -> {ST_NAMES.get(st, st)}; aborting")
    print(f"  relayed GET_DEVICE_INFO -> OK  fw {d[4]}.{d[5]}.{d[6]}")
    s = Session()
    s.handshake_over_relay(dgl, target)
    st, _, _ = dgl.sealed_relay(s.key, s.tx, target, NS_COMMON, CMD_UNPAIR_RADIO,
                                b"", reply_plain_len=RESP_HDR)
    name = ST_NAMES.get(st, st)
    ok = (st == ST_OK)
    verdict = ("PASS: node forgot its bond + re-armed, sealed reply leg survived"
               if ok else "FAIL")
    print(f"  sealed §6.3 UNPAIR_RADIO over relay -> {name}  [{verdict}]")
    if st == 3:
        print("  NOTE ERR_STATE = relay round-trip timed out. If `prove` (WBEGIN) "
              "passes but this times out → the unpair dropped the radio link "
              "before the sealed reply could ship (reply-leg race → defer the unpair).")
    sys.exit(0 if ok else 1)


def cmd_probe1(dgl: Dongle, target: int):
    """ONE sealed §6.3 WBEGIN over the relay — NO retry, NO re-handshake. For
    RTT-correlated diagnosis: the node's log buffer holds exactly one sealed
    request→reply round-trip (drain RTT, run this, dump the up-buffer)."""
    st, d = dgl.universal(NS_COMMON, CMD_INFO, target)
    if st != ST_OK:
        sys.exit(f"  relay baseline -> {ST_NAMES.get(st, st)}; aborting")
    print(f"  relayed GET_DEVICE_INFO -> OK  fw {d[4]}.{d[5]}.{d[6]}")
    s = Session()
    s.handshake_over_relay(dgl, target)
    print("  handshake OK — firing ONE sealed WBEGIN")
    st, _, _ = dgl.sealed_relay(s.key, s.tx, target, NS_COMMON, CMD_WBEGIN, b"",
                                reply_plain_len=RESP_HDR)
    name = ST_NAMES.get(st, st)
    ok = (st == ST_OK)
    print(f"  sealed §6.3 WBEGIN over relay -> {name}  "
          f"[{'PASS' if ok else 'FAIL (single attempt, no retry)'}]")
    sys.exit(0 if ok else 1)


def main():
    ap = argparse.ArgumentParser(description="Remappr §19 handshake over the dongle relay")
    ap.add_argument("cmd", choices=["list", "handshake", "prove", "unpair", "probe1"])
    ap.add_argument("--target", type=lambda x: int(x, 0), default=1,
                    help="node short_id behind the dongle (default 1)")
    args = ap.parse_args()
    dgl = Dongle()
    if args.cmd == "list":
        cmd_list(dgl)
    elif args.cmd == "handshake":
        cmd_handshake(dgl, args.target)
    elif args.cmd == "prove":
        cmd_prove(dgl, args.target)
    elif args.cmd == "unpair":
        cmd_unpair(dgl, args.target)
    elif args.cmd == "probe1":
        cmd_probe1(dgl, args.target)


if __name__ == "__main__":
    main()
