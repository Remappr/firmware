#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Add radio link settings (TBL_RADIO) to a config blob (RMBC).

A keyboard needs its keymap in the same blob, so pass the current config as
--base: its tables are copied (any old TBL_RADIO dropped) and the new one is
appended. Without --base the blob carries only TBL_PERSONALITY (if given) and
TBL_RADIO. Only the settings you pass are set; the rest keep the node's build
defaults. Push the result with `control_cli.py push <blob>`. The layout mirrors
include/remappr/radio_settings.h and tests/config_blob/src/blob_builder.h
bb_radio().

  make_radio_blob.py v32.rmbc --base v31.rmbc --version 32 --keepalive-ms 30
  make_radio_blob.py v33.rmbc --base v31.rmbc --version 33     # no TBL_RADIO
"""

from __future__ import annotations

import argparse
import struct

from make_cluster_blob import (HEADER_LEN, TABLE_HDR_LEN, TBL_PERSONALITY,
                               BlobBuilder, int_in, verify)

TBL_RADIO = 26

# TBL_RADIO `set` bits (REMAPPR_RADIO_SET_*).
SET_AUTO_PAIR = 1 << 0
SET_KEEPALIVE = 1 << 1
SET_INPUT_REPEATS = 1 << 2
SET_BEACON_LOSS = 1 << 3
SET_POLL = 1 << 4           # link speed plan S2: the 12-byte form's poll fields
SET_POLL_LINGER = 1 << 5
FLAG_AUTO_PAIR = 0x01


def base_tables(blob: bytes) -> list:
    """The base blob's tables in order, as (id, version, payload)."""
    verify(blob)
    body, off, out = blob[HEADER_LEN:], 0, []
    while off < len(body):
        tid, tver, plen = struct.unpack("<HHI", body[off:off + TABLE_HDR_LEN])
        off += TABLE_HDR_LEN
        out.append((tid, tver, body[off:off + plen]))
        off += plen
    return out


def radio_table(b: BlobBuilder, a: argparse.Namespace) -> None:
    fields = [  # (value or None, set bit)
        (a.auto_pair, SET_AUTO_PAIR),
        (a.keepalive_ms, SET_KEEPALIVE),
        (a.input_repeats, SET_INPUT_REPEATS),
        (a.beacon_loss_ms, SET_BEACON_LOSS),
        (getattr(a, "poll_ms", None), SET_POLL),  # make_mouse_blob has no poll args
        (getattr(a, "poll_linger_ms", None), SET_POLL_LINGER),
    ]
    set_bits = 0
    for value, bit in fields:
        if value is not None:
            set_bits |= bit
    if set_bits == 0:
        return  # nothing set: leave the table out, the node runs its defaults

    b.table_begin(TBL_RADIO, 1)
    b.u16(set_bits)
    b.u8(FLAG_AUTO_PAIR if a.auto_pair == "on" else 0)
    b.u8(a.input_repeats or 0)
    b.u16(a.keepalive_ms or 0)
    b.u16(a.beacon_loss_ms or 0)
    b.u16(getattr(a, "poll_ms", None) or 0)
    b.u16(getattr(a, "poll_linger_ms", None) or 0)
    b.table_end()


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("out")
    ap.add_argument("--version", type=int, required=True,
                    help="config_version (must be above the stored one)")
    ap.add_argument("--base", help="config blob whose tables are kept")
    ap.add_argument("--personality", type=int,
                    help="add TBL_PERSONALITY with this value (no --base only)")
    ap.add_argument("--auto-pair", choices=("on", "off"))
    # The ranges the firmware accepts (include/remappr/radio_settings.h).
    ap.add_argument("--keepalive-ms", type=int_in(20, 1000), help="20..1000")
    ap.add_argument("--input-repeats", type=int_in(1, 8), help="1..8")
    ap.add_argument("--beacon-loss-ms", type=int_in(200, 10000), help="200..10000")
    ap.add_argument("--poll-ms", type=int_in(0, 40),
                    help="0..40: uplink period while a relayed request is open (0 = off)")
    ap.add_argument("--poll-linger-ms", type=int_in(0, 5000),
                    help="0..5000: keep polling this long after the last reply")
    a = ap.parse_args()

    try:
        b = BlobBuilder()
        hdr = {"schema_ver": 1, "min_reader": 1}
        if a.base:
            with open(a.base, "rb") as f:
                base = f.read()
            info = verify(base)
            hdr = {"schema_ver": info["schema"], "min_reader": info["min_reader"]}
            for tid, tver, payload in base_tables(base):
                if tid == TBL_RADIO:
                    continue
                b.table_begin(tid, tver)
                b.buf += payload
                b.table_end()
        elif a.personality is not None:
            b.table_begin(TBL_PERSONALITY, 1)
            b.u8(a.personality)
            b.table_end()
        radio_table(b, a)
        blob = b.finalize(config_ver=a.version, **hdr)
        verify(blob)
    except ValueError as e:  # a value the table cannot hold
        raise SystemExit(f"{a.out}: {e}") from e
    with open(a.out, "wb") as f:
        f.write(blob)
    print(f"{a.out}: {len(blob)} B, config_version {a.version}")


if __name__ == "__main__":
    main()
