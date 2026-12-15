#!/usr/bin/env python3
"""Remappr §19 control-auth HOST (HIL bring-up).

Drives the authenticated, sealed control path over the legacy frames
([0xE1][envelope]) of a USB-attached node. The session and its crypto are the
shared remappr_link.py, byte for byte the firmware's (lib/control_auth,
lib/crypto_core):
  - X25519 ephemeral-static ECDH, HKDF-SHA256 over salt=dev_pub||host_pub,
    info="remappr-ctrl-auth session v1" -> 16-byte AES-128-CCM session key
  - envelope = ctr_le32 | ciphertext | tag16 ; nonce = dir | ctr_le32 | 0*8 ;
    AAD = ctr_le32 ; dir 0 host->device, 1 device->host

Also builds minimal RMBC blobs (incl. a TBL_MACRO v2 with a PRIVATE macro) so
the §17 read-back redaction can be proven end-to-end on real hardware.

The host identity key is persisted (--key, default
$XDG_CONFIG_HOME/remappr/host_id.key, mode 0600) so re-runs match the device's
TOFU bond.
"""
import argparse
import struct
import sys

from make_cluster_blob import BH_KEY, HEADER_LEN, TABLE_HDR_LEN, BlobBuilder
from remappr_link import (
    AUTH_PUB_LEN,
    CMD_CONTROL_AUTH_BEGIN,
    WANT_NODE,
    Link,
    Session,
    load_host_key,
    open_link,
    status_name,
)
from remappr_proto import (
    CMD_COMMIT_CONFIG,
    CMD_GET_DEVICE_INFO,
    CMD_READ_CONFIG_CHUNK,
    CMD_VALIDATE_CONFIG,
    CMD_WRITE_CONFIG_BEGIN,
    CMD_WRITE_CONFIG_CHUNK,
    REMAPPR_VID,
    ControlError,
    parse_device_info,
)

ST_OK, ST_ERR_AUTH = 0, 8

TBL_LAYER, TBL_BINDING, TBL_BEHAVIOR, TBL_MACRO = 1, 3, 4, 6
MAC_TAP = 0
MACRO_FLAG_PRIVATE = 1
MACRO_STEP_LEN = 4

# §18: chunks are sized to the flash write-block (16 B on an STM32 U5). A
# sealed legacy request carries 43 B of plaintext: 4 B header + 32 B chunk.
SEALED_CHUNK = 32
READ_CHUNK = 32


# ---- RMBC blob ---------------------------------------------------------------
def build_blob(config_version: int, with_private_macro: bool) -> bytes:
    b = BlobBuilder()
    b.layer(1, 1)
    b.behaviors([(BH_KEY, 0, 0, 0x04, 0, 0, 0, 0)])  # one key behaviour: A
    b.bindings([0])
    if with_private_macro:
        b.table_begin(TBL_MACRO, 2)
        b.u16(2)                                         # count
        for flags, steps in ((0, (0x04, 0x05)),                  # public
                             (MACRO_FLAG_PRIVATE, (0x07, 0x08, 0x09))):  # "secret"
            b.u16(len(steps))
            b.u8(flags)
            b.u8(0)
            for usage in steps:
                b.u8(MAC_TAP)
                b.u8(0)
                b.u16(usage)
        b.table_end()
    return b.finalize(config_ver=config_version)


def _macro_table(blob: bytes):
    """(payload offset, payload) of the v2 TBL_MACRO, or None."""
    off = HEADER_LEN
    body_end = HEADER_LEN + struct.unpack_from("<I", blob, 12)[0]
    while off + TABLE_HDR_LEN <= body_end:
        tid, ver, ln = struct.unpack_from("<HHI", blob, off)
        off += TABLE_HDR_LEN
        if tid == TBL_MACRO and ver >= 2:
            return off, blob[off:off + ln]
        off += ln
    return None


def parse_macros(blob: bytes):
    """[(flags, [step_arg, ...]), ...] of the v2 macro table, or None.
    Mirrors the firmware decoder."""
    found = _macro_table(blob)
    if found is None:
        return None
    _, data = found
    count, p, macros = struct.unpack_from("<H", data)[0], 2, []
    for _ in range(count):
        ns, flags = struct.unpack_from("<HB", data, p)
        p += 4
        macros.append((flags, [struct.unpack_from("<H", data, p + k * 4 + 2)[0]
                               for k in range(ns)]))
        p += ns * MACRO_STEP_LEN
    return macros


def redact_private_macros(blob: bytes) -> bytes:
    """@p blob as a READ_CONFIG_CHUNK read-back returns it: every PRIVATE
    macro's step bytes zeroed, all else unchanged (lib/config_blob
    remappr_config_redact_private_macros)."""
    found = _macro_table(blob)
    if found is None:
        return blob
    base, data = found
    out = bytearray(blob)
    count, p = struct.unpack_from("<H", data)[0], 2
    for _ in range(count):
        ns, flags = struct.unpack_from("<HB", data, p)
        p += 4
        if flags & MACRO_FLAG_PRIVATE:
            out[base + p:base + p + ns * MACRO_STEP_LEN] = bytes(ns * MACRO_STEP_LEN)
        p += ns * MACRO_STEP_LEN
    return bytes(out)


# ---- high-level flows ----------------------------------------------------
def do_info(link: Link) -> int:
    st, d = link.request(CMD_GET_DEVICE_INFO)
    if st != ST_OK:
        sys.exit(f"info failed: {status_name(st)}")
    i = parse_device_info(d)
    print(f"  proto {i['proto_min']}..{i['proto_max']}  schema {i['schema']}  "
          f"fw {i['fw']}  hw {i['hw_rev']}  active={'yes' if i['has_active'] else 'no'} "
          f"cfgver={i['cfg_version']}")
    return i["cfg_version"]


def do_diag(link: Link) -> int:
    """HIL probe: trigger CONTROL_AUTH_BEGIN and decode the diagnostic payload a
    DIAG firmware build packs onto the error path — the raw psa_status codes the
    crypto core otherwise swallows (init / generate_random / generate_key)."""
    st, d = link.request(CMD_CONTROL_AUTH_BEGIN)
    name = status_name(st)
    if st == ST_OK and len(d) >= AUTH_PUB_LEN:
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


def do_gate(link: Link) -> bool:
    """Plaintext mutating verb must be refused (ERR_AUTH) — the §19 gate."""
    st, _ = link.request(CMD_WRITE_CONFIG_BEGIN)
    ok = st == ST_ERR_AUTH
    print(f"  plaintext WRITE_CONFIG_BEGIN -> {status_name(st)}  "
          f"[{'PASS: gated' if ok else 'FAIL: expected ERR_AUTH'}]")
    return ok


def sealed_ok(link: Link, cmd: int, arg: bytes = b"") -> bytes:
    st, data = link.sealed_legacy(cmd, arg)
    if st != ST_OK:
        raise ControlError(f"sealed cmd 0x{cmd:02x} -> {status_name(st)}")
    return data


def sealed_push(link: Link, blob: bytes) -> None:
    # Pad to the write-block multiple; the header length makes the firmware
    # ignore the trailing padding.
    blob = blob.ljust((len(blob) + 15) // 16 * 16, b"\x00")
    sealed_ok(link, CMD_WRITE_CONFIG_BEGIN)
    for o in range(0, len(blob), SEALED_CHUNK):
        sealed_ok(link, CMD_WRITE_CONFIG_CHUNK, blob[o:o + SEALED_CHUNK])
    sealed_ok(link, CMD_VALIDATE_CONFIG)
    sealed_ok(link, CMD_COMMIT_CONFIG)
    print(f"  sealed push OK ({len(blob)} B): BEGIN/CHUNK*/VALIDATE/COMMIT")


def sealed_read_all(link: Link, total: int) -> bytes:
    out = b""
    while len(out) < total:
        n = min(READ_CHUNK, total - len(out))
        d = sealed_ok(link, CMD_READ_CONFIG_CHUNK, struct.pack("<IH", len(out), n))
        if not d:
            raise ControlError(f"sealed READ @{len(out)} returned no data")
        out += d
    return out


def redaction_ok(blob: bytes, back: bytes) -> bool:
    """The read-back must equal the pushed blob with exactly the private
    macro steps zeroed: header, macro flags, public steps and every other
    table byte unchanged."""
    return back == redact_private_macros(blob) and parse_macros(back) is not None


def handshake(link: Link, key: bytes) -> None:
    s = Session(key)
    link.handshake_legacy(s)
    print(f"  handshake OK (session key established; host id {s.host_pub[:4].hex()}..)")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["info", "diag", "gate", "push", "redact"])
    ap.add_argument("--key", help="host identity key file (default "
                                  "$XDG_CONFIG_HOME/remappr/host_id.key, mode 0600)")
    ap.add_argument("--pid", type=lambda x: int(x, 0), default=None,
                    help="the node's USB PID (default: find it by its role)")
    ap.add_argument("--hidraw", help="force a /dev/hidrawN control interface")
    args = ap.parse_args()
    try:
        with open_link(WANT_NODE, REMAPPR_VID, args.pid, args.hidraw) as link:
            run(link, args)
    except (ControlError, OSError) as e:
        sys.exit(f"error: {e}")


def run(link: Link, args) -> None:
    if args.cmd == "info":
        do_info(link)
        return
    if args.cmd == "diag":
        sys.exit(do_diag(link))
    if args.cmd == "gate":
        sys.exit(0 if do_gate(link) else 1)
    cfgv = do_info(link)
    handshake(link, load_host_key(args.key))
    if args.cmd == "push":
        sealed_push(link, build_blob(cfgv + 1, with_private_macro=False))
        do_info(link)
        return
    blob = build_blob(cfgv + 1, with_private_macro=True)
    print(f"  pushed macros (plaintext source): {parse_macros(blob)}")
    sealed_push(link, blob)
    back = sealed_read_all(link, len(blob))
    print(f"  read-back macros (over control):  {parse_macros(back)}")
    ok = redaction_ok(blob, back)
    print(f"  §17 redaction on HW: [{'PASS' if ok else 'FAIL'}] "
          f"(private steps zeroed, header + flags + public steps intact)")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
