#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Build a dongle config blob (RMBC): TBL_PERSONALITY (dongle) + TBL_DONGLE.

Only the settings you pass are set; the rest keep the dongle's image defaults.
Push the result with `control_cli.py push <blob>` (the dongle takes it over its
own control interface, target 0). The layout mirrors lib/config_blob/include/remappr/config_blob.h
(TBL_DONGLE v1) and tests/config_blob/src/blob_builder.h bb_dongle().

  make_dongle_blob.py out.rmbc --version 2 --pair-window-ms 60000 --failsafe-ms 150
  make_dongle_blob.py kbd.rmbc --version 3 --personality 1   # a wrong-device blob
"""

from __future__ import annotations

import argparse

from make_cluster_blob import TBL_PERSONALITY, BlobBuilder, int_in

TBL_DONGLE = 25
PERSONALITY_DONGLE = 4

# TBL_DONGLE `set` bits (REMAPPR_DONGLE_SET_*).
SET_NKRO = 1 << 0
SET_PAIR_WINDOW = 1 << 1
SET_PAIR_DONE_REPLAY = 1 << 2
SET_FAILSAFE = 1 << 3
SET_ROSTER_LIVE = 1 << 4
SET_HID_SUBMIT = 1 << 5
FLAG_NKRO = 0x01


def dongle_table(b: BlobBuilder, a: argparse.Namespace) -> None:
    fields = [  # (value or None, set bit)
        (a.nkro, SET_NKRO),
        (a.pair_window_ms, SET_PAIR_WINDOW),
        (a.pair_done_replay_ms, SET_PAIR_DONE_REPLAY),
        (a.failsafe_ms, SET_FAILSAFE),
        (a.roster_live_ms, SET_ROSTER_LIVE),
        (a.hid_submit_ms, SET_HID_SUBMIT),
    ]
    set_bits = 0
    for value, bit in fields:
        if value is not None:
            set_bits |= bit

    b.table_begin(TBL_DONGLE, 1)
    b.u16(set_bits)
    b.u8(FLAG_NKRO if a.nkro == "on" else 0)
    b.u8(a.hid_submit_ms or 0)
    b.u32(a.pair_window_ms or 0)
    b.u16(a.pair_done_replay_ms or 0)
    b.u16(a.failsafe_ms or 0)
    b.u16(a.roster_live_ms or 0)
    b.u16(0)  # reserved
    b.table_end()


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("out")
    ap.add_argument("--version", type=int, required=True,
                    help="config_version (must be above the stored one)")
    ap.add_argument("--personality", type=int, default=PERSONALITY_DONGLE,
                    help="declared personality (default 4 = dongle; -1 = omit "
                         "the table, to test the wrong-device refusal)")
    ap.add_argument("--nkro", choices=("on", "off"))
    # The ranges the firmware's TBL_DONGLE decoder accepts (REMAPPR_DONGLE_*_MS).
    ap.add_argument("--pair-window-ms", type=int_in(5000, 600000))
    ap.add_argument("--pair-done-replay-ms", type=int_in(0, 30000))
    ap.add_argument("--failsafe-ms", type=int_in(50, 2000))
    ap.add_argument("--roster-live-ms", type=int_in(100, 60000))
    ap.add_argument("--hid-submit-ms", type=int_in(0, 50))
    a = ap.parse_args()

    try:
        b = BlobBuilder()
        if a.personality >= 0:
            b.table_begin(TBL_PERSONALITY, 1)
            b.u8(a.personality)
            b.table_end()
        dongle_table(b, a)
        blob = b.finalize(config_ver=a.version)
    except ValueError as e:  # a value the table cannot hold
        raise SystemExit(f"{a.out}: {e}") from e
    with open(a.out, "wb") as f:
        f.write(blob)
    print(f"{a.out}: {len(blob)} B, config_version {a.version}")


if __name__ == "__main__":
    main()
