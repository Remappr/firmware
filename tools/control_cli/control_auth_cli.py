#!/usr/bin/env python3
"""Remappr §19 control-auth HOST (HIL bring-up).

Fills the gap control_cli.py leaves: the authenticated, sealed control path.
Mirrors the firmware (lib/control_auth, lib/crypto_core) byte-for-byte:
  - X25519 ephemeral-static ECDH, HKDF-SHA256 over salt=dev_pub||host_pub,
    info="remappr-ctrl-auth session v1" -> 16-byte AES-128-CCM session key
  - envelope = ctr_le32 | ciphertext | tag16 ; nonce = dir | ctr_le32 | 0*8 ;
    AAD = ctr_le32 ; dir 0 host->device, 1 device->host
  - sealed control frame on the wire = [SEALED_TAG=0xE1][envelope]

Also builds minimal RMBC blobs (incl. a TBL_MACRO v2 with a PRIVATE macro) so
the §17 read-back redaction can be proven end-to-end on real hardware.

Host identity key is persisted (so re-runs match the device's TOFU bond).
"""
import argparse
import glob
import os
import select
import struct
import sys
import zlib

from cryptography.hazmat.primitives.asymmetric.x25519 import (
    X25519PrivateKey, X25519PublicKey)
from cryptography.hazmat.primitives.kdf.hkdf import HKDF
from cryptography.hazmat.primitives.hashes import SHA256
from cryptography.hazmat.primitives.ciphers.aead import AESCCM

VID, PID = 0x1209, 0x0001
USAGE_PAGE = 0xFF00
REPORT = 64
SEALED_TAG = 0xE1
EVENT_TAG = 0xE0
RESP_HDR = 6

CMD_INFO, CMD_SCHEMA, CMD_CAPS = 0x01, 0x02, 0x03
CMD_READ = 0x15
CMD_WBEGIN, CMD_WCHUNK, CMD_VALIDATE, CMD_COMMIT = 0x10, 0x11, 0x12, 0x13
CMD_ABEGIN, CMD_AFINISH = 0x60, 0x61
ST_OK, ST_ERR_ARG, ST_ERR_AUTH = 0, 2, 8
ST_NAMES = {0: "OK", 1: "ERR_CMD", 2: "ERR_ARG", 3: "ERR_STATE", 4: "ERR_STORAGE",
            5: "ERR_INVALID", 6: "ERR_VERSION", 7: "ERR_ACTIVATE", 8: "ERR_AUTH"}

INFO_STR = b"remappr-ctrl-auth session v1"
PUB, TAG, CTR = 32, 16, 4
DIR_H2D, DIR_D2H = 0, 1
# Sealed request plaintext is padded so its ciphertext fills the fixed HID
# report (the device derives cipher length from the zero-padded report).
SEAL_PLAIN = REPORT - 1 - CTR - TAG  # 64 - SEALED_TAG - ctr - tag = 43

MAGIC = 0x43424D52
HDR = 20
TBL_LAYER, TBL_BINDING, TBL_BEHAVIOR, TBL_MACRO = 1, 3, 4, 6
BH_KEY = 2
MAC_TAP = 0
FLAG_PRIVATE = 1

KEYFILE = "/tmp/remappr_hil/host_id.key"


# ---- HID transport (raw /dev/hidraw — hidapi's libusb backend can't see the
#      0xFF00 usage page, so select by the report descriptor + VID:PID ourselves.
#      Match the FULL VID:PID, not VID alone: the node (PID 0x0001) and the dongle
#      (PID 0x0002) BOTH advertise VID 0x1209 + a 0xFF00 control interface, so a
#      VID-only match grabs whichever hidraw sorts first — talking §19 auth to the
#      dongle instead of the node. The uevent HID_ID is "BUS:VVVVVVVV:PPPPPPPP". --
def find_hidraw() -> str:
    want = f"{VID:08X}:{PID:08X}"  # e.g. 00001209:00000001
    for node in sorted(glob.glob("/sys/class/hidraw/hidraw*")):
        name = os.path.basename(node)
        try:
            uevent = open(node + "/device/uevent").read().upper()
            rd = open(node + "/device/report_descriptor", "rb").read()
        except OSError:
            continue
        if want in uevent and rd[:3] == b"\x06\x00\xff":  # this VID:PID, 0xFF00
            return "/dev/" + name
    sys.exit("error: no 0xFF00 hidraw node for VID:PID 0x%04x:0x%04x (perms? "
             "plugged in? CONFIG_REMAPPR_CONTROL_USB?)" % (VID, PID))


class Dev:
    def __init__(self):
        self.fd = os.open(find_hidraw(), os.O_RDWR)
        self.seq = 0

    def xfer(self, frame: bytes) -> bytes:
        assert len(frame) <= REPORT, f"frame {len(frame)} > {REPORT}"
        os.write(self.fd, b"\x00" + frame.ljust(REPORT, b"\x00"))  # report-id 0
        for _ in range(64):
            r, _, _ = select.select([self.fd], [], [], 2.0)
            if not r:
                sys.exit("error: timeout waiting for device reply")
            data = os.read(self.fd, REPORT)
            if not data:
                continue
            if data[0] == EVENT_TAG:        # skip interleaved input telemetry
                continue
            return data
        sys.exit("error: only event frames received")

    def req(self, cmd: int, arg: bytes = b"") -> tuple[int, bytes]:
        """Plaintext request -> (status, data)."""
        self.seq = (self.seq + 1) & 0xFF
        r = self.xfer(struct.pack("<BBH", cmd, self.seq, len(arg)) + arg)
        _c, _s, st, _p, dl = struct.unpack("<BBBBH", r[:RESP_HDR])
        return st, r[RESP_HDR:RESP_HDR + dl]


# ---- §19 session ---------------------------------------------------------
class Session:
    def __init__(self, dev: Dev):
        self.dev = dev
        if os.path.exists(KEYFILE):
            self.priv = X25519PrivateKey.from_private_bytes(open(KEYFILE, "rb").read())
        else:
            self.priv = X25519PrivateKey.generate()
            os.makedirs(os.path.dirname(KEYFILE), exist_ok=True)
            open(KEYFILE, "wb").write(self.priv.private_bytes_raw())
        self.host_pub = self.priv.public_key().public_bytes_raw()
        self.key = None
        self.tx = 0

    def handshake(self):
        st, data = self.dev.req(CMD_ABEGIN)
        if st != ST_OK or len(data) < PUB:
            sys.exit(f"BEGIN failed: {ST_NAMES.get(st, st)}")
        dev_pub = data[:PUB]
        shared = self.priv.exchange(X25519PublicKey.from_public_bytes(dev_pub))
        salt = dev_pub + self.host_pub
        self.key = HKDF(algorithm=SHA256(), length=16, salt=salt,
                        info=INFO_STR).derive(shared)
        st, _ = self.dev.req(CMD_AFINISH, self.host_pub)
        if st != ST_OK:
            sys.exit(f"FINISH failed: {ST_NAMES.get(st, st)} — a DIFFERENT host is "
                     "bonded. Power-cycle holding the safe-boot button (opens the "
                     "rebind window) or erase the settings partition.")
        self.tx = 0
        print(f"  handshake OK (session key established; host id "
              f"{self.host_pub[:4].hex()}..)")

    def _seal(self, plain: bytes) -> bytes:
        ctr = self.tx
        self.tx += 1
        nonce = bytes([DIR_H2D]) + struct.pack("<I", ctr) + b"\x00" * 8
        aad = struct.pack("<I", ctr)
        # HID reports are fixed REPORT bytes; the device derives the sealed
        # cipher length from the (zero-padded) report, so the ciphertext must
        # fill the report. Pad the PLAINTEXT to SEAL_PLAIN (= REPORT - SEALED_TAG
        # - ctr - tag); the inner frame's own length field ignores the padding.
        plain = plain.ljust(SEAL_PLAIN, b"\x00")
        ct = AESCCM(self.key, tag_length=TAG).encrypt(nonce, plain, aad)
        return aad + ct

    def _open(self, env: bytes, inner_len: int) -> bytes:
        ctr = struct.unpack("<I", env[:4])[0]
        nonce = bytes([DIR_D2H]) + struct.pack("<I", ctr) + b"\x00" * 8
        return AESCCM(self.key, tag_length=TAG).decrypt(
            nonce, env[4:4 + inner_len + TAG], env[:4])

    def verb(self, cmd: int, arg: bytes = b"", reply_data_len: int = 0):
        """Sealed mutating/read verb -> (status, data). reply_data_len is the
        expected inner reply DATA length (acks=0; READ=want)."""
        self.dev.seq = (self.dev.seq + 1) & 0xFF
        inner = struct.pack("<BBH", cmd, self.dev.seq, len(arg)) + arg
        r = self.dev.xfer(bytes([SEALED_TAG]) + self._seal(inner))
        if r[0] != SEALED_TAG:                       # un-sealable plaintext error
            return r[2], b""
        pt = self._open(r[1:], RESP_HDR + reply_data_len)
        _c, _s, st, _p, dl = struct.unpack("<BBBBH", pt[:RESP_HDR])
        return st, pt[RESP_HDR:RESP_HDR + dl]


# ---- RMBC blob builder ---------------------------------------------------
def _table(tid: int, ver: int, payload: bytes) -> bytes:
    return struct.pack("<HHI", tid, ver, len(payload)) + payload


def build_blob(config_version: int, with_private_macro: bool) -> bytes:
    layer = _table(TBL_LAYER, 1, struct.pack("<HHHH", 1, 1, 200, 0))
    beh = _table(TBL_BEHAVIOR, 1, struct.pack("<H", 1) +
                 struct.pack("<BBBBHHHHHH", BH_KEY, 0, 0, 0, 0x04, 0, 0, 0, 0, 0))
    binding = _table(TBL_BINDING, 1, struct.pack("<H", 0))
    body = layer + beh + binding
    if with_private_macro:
        m = struct.pack("<H", 2)                              # count = 2
        m += struct.pack("<HBB", 2, 0, 0)                     # macro0 public, 2 steps
        m += struct.pack("<BBH", MAC_TAP, 0, 0x04)
        m += struct.pack("<BBH", MAC_TAP, 0, 0x05)
        m += struct.pack("<HBB", 3, FLAG_PRIVATE, 0)          # macro1 PRIVATE, 3 steps
        m += struct.pack("<BBH", MAC_TAP, 0, 0x07)            # "secret" keystrokes
        m += struct.pack("<BBH", MAC_TAP, 0, 0x08)
        m += struct.pack("<BBH", MAC_TAP, 0, 0x09)
        body += _table(TBL_MACRO, 2, m)
    header = struct.pack("<IHHIII", MAGIC, 1, 1, config_version, len(body),
                         zlib.crc32(body) & 0xFFFFFFFF)
    return header + body


def parse_macros(blob: bytes):
    """Walk a blob, return list of (flags, [step_arg,...]) for each macro, or
    None if no v2 macro table. Mirrors the firmware decoder."""
    off = HDR
    body_end = HDR + struct.unpack("<I", blob[12:16])[0]
    while off + 8 <= body_end:
        tid, ver, ln = struct.unpack("<HHI", blob[off:off + 8])
        data = blob[off + 8:off + 8 + ln]
        off += 8 + ln
        if tid != TBL_MACRO:
            continue
        if ver < 2:
            return None
        count = struct.unpack("<H", data[:2])[0]
        p = 2
        macros = []
        for _ in range(count):
            ns = struct.unpack("<H", data[p:p + 2])[0]
            flags = data[p + 2]
            p += 4
            args = [struct.unpack("<H", data[p + k * 4 + 2:p + k * 4 + 4])[0]
                    for k in range(ns)]
            p += ns * 4
            macros.append((flags, args))
        return macros
    return None


# ---- high-level flows ----------------------------------------------------
def do_info(dev):
    st, d = dev.req(CMD_INFO)
    if st != ST_OK or len(d) < 16:
        sys.exit(f"info failed: {ST_NAMES.get(st, st)}")
    (pmin, pmax, schema, fmaj, fmin, fpat, hw, has, cfgv) = struct.unpack(
        "<HHHBBBHBI", d[:16])
    print(f"  proto {pmin}..{pmax}  schema {schema}  fw {fmaj}.{fmin}.{fpat}  "
          f"hw {hw}  active={'yes' if has else 'no'} cfgver={cfgv}")
    return cfgv


def do_diag(dev):
    """HIL probe: trigger CONTROL_AUTH_BEGIN and decode the diagnostic payload a
    DIAG firmware build packs onto the error path — the raw psa_status codes the
    crypto core otherwise swallows (init / generate_random / generate_key)."""
    st, d = dev.req(CMD_ABEGIN)
    name = ST_NAMES.get(st, st)
    if st == ST_OK and len(d) >= PUB:
        print(f"  CONTROL_AUTH_BEGIN -> OK  dev_pub={d[:8].hex()}..  "
              f"(crypto healthy — no fault to diagnose)")
        return 0
    if len(d) >= 12:
        di, dr, dk = struct.unpack("<iii", d[:12])
        print(f"  CONTROL_AUTH_BEGIN -> {name}")
        print(f"  psa_status: crypto_init={di}  generate_random={dr}  "
              f"generate_key={dk}  (1 = probe not reached)")
    else:
        print(f"  CONTROL_AUTH_BEGIN -> {name}; no DIAG payload "
              f"(non-diag build? d={d.hex()})")
    return 1


def do_gate(dev):
    """Plaintext mutating verb must be refused (ERR_AUTH) — the §19 gate."""
    st, _ = dev.req(CMD_WBEGIN)
    name = ST_NAMES.get(st, st)
    ok = (st == ST_ERR_AUTH)
    print(f"  plaintext WRITE_CONFIG_BEGIN -> {name}  "
          f"[{'PASS: gated' if ok else 'FAIL: expected ERR_AUTH'}]")
    return ok


def sealed_push(sess, blob):
    # §18 contract: chunks must be sized to the flash write-block so the
    # device's flash_area writes stay aligned (STM32U5 = 16-byte quadword).
    # Pad the blob to a 16-byte multiple; the blob's header length makes the
    # firmware ignore the trailing padding. chunk is a multiple of 16 too.
    blob = blob.ljust((len(blob) + 15) // 16 * 16, b"\x00")
    chunk = 32
    assert sess.verb(CMD_WBEGIN)[0] == ST_OK, "sealed WRITE_BEGIN"
    for o in range(0, len(blob), chunk):
        st, _ = sess.verb(CMD_WCHUNK, blob[o:o + chunk])
        assert st == ST_OK, f"sealed CHUNK @{o} -> {ST_NAMES.get(st, st)}"
    st, _ = sess.verb(CMD_VALIDATE)
    assert st == ST_OK, f"sealed VALIDATE -> {ST_NAMES.get(st, st)}"
    st, _ = sess.verb(CMD_COMMIT)
    assert st == ST_OK, f"sealed COMMIT -> {ST_NAMES.get(st, st)}"
    print(f"  sealed push OK ({len(blob)} B): BEGIN/CHUNK*/VALIDATE/COMMIT")


def sealed_read_all(sess, total):
    out = b""
    want = 32
    while len(out) < total:
        n = min(want, total - len(out))
        st, d = sess.verb(CMD_READ, struct.pack("<IH", len(out), n),
                          reply_data_len=n)
        assert st == ST_OK, f"sealed READ @{len(out)} -> {ST_NAMES.get(st, st)}"
        out += d
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["info", "diag", "gate", "push", "redact"])
    args = ap.parse_args()
    dev = Dev()

    if args.cmd == "info":
        do_info(dev)
    elif args.cmd == "diag":
        sys.exit(do_diag(dev))
    elif args.cmd == "gate":
        sys.exit(0 if do_gate(dev) else 1)
    elif args.cmd == "push":
        cfgv = do_info(dev)
        s = Session(dev)
        s.handshake()
        sealed_push(s, build_blob(cfgv + 1, with_private_macro=False))
        do_info(dev)
    elif args.cmd == "redact":
        cfgv = do_info(dev)
        s = Session(dev)
        s.handshake()
        blob = build_blob(cfgv + 1, with_private_macro=True)
        orig = parse_macros(blob)
        print(f"  pushed macros (plaintext source): {orig}")
        sealed_push(s, blob)
        back = sealed_read_all(s, len(blob))
        got = parse_macros(back)
        print(f"  read-back macros (over control):  {got}")
        # verify
        ok = True
        if got is None or len(got) != len(orig):
            ok = False
        else:
            for (of, oa), (gf, ga) in zip(orig, got):
                if of & FLAG_PRIVATE:
                    if any(ga):            # private steps must be zeroed
                        ok = False
                else:
                    if ga != oa:           # public steps must round-trip
                        ok = False
        # also: non-macro bytes must be identical
        same_prefix = back[:HDR] == blob[:HDR]
        print(f"  §17 redaction on HW: "
              f"[{'PASS' if ok else 'FAIL'}] "
              f"(private steps zeroed, public intact)")
        sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
