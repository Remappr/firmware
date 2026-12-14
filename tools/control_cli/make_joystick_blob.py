#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Build a joystick config blob (RMBC): TBL_PERSONALITY (joystick) + TBL_JOYSTICK.

Button actions (TBL_ACTION_BINDING) are added with --button-action. Only the
settings you pass are set; the rest keep the joystick's defaults (input i on
axis i, linear, no deadzone, 8-way hat; button at position p reports button
p + 1, a d-pad direction moves the hat). Calibration is the unit's own and is
never in a config: use `control_cli.py joy-cal`. Push the result with
`control_cli.py push <blob>`. The layout mirrors lib/config_blob/include/remappr/config_blob.h
(TBL_JOYSTICK, TBL_PART, TBL_ACTION_BINDING) and lib/action/include/remappr/action.h
(GAMEPAD_*).

TBL_JOYSTICK is written at version 2 by default: it says which report axis
each input drives, and the shaping (invert, radial, curve, deadzones) goes to
the AXES part in TBL_PART, one channel per input (docs/protocols/part-wire-v1.md §4).
The AXES part's index is a fact of the board: read it with
`control_cli.py sensors` and pass it as --axes-part. --table-version 1 writes
the old table with the shaping inside, which firmware reads for one release.

  make_joystick_blob.py j.rmbc --version 1 --hat-ways 4
  make_joystick_blob.py j.rmbc --version 2 --axes-part 0 \
      --axis 0:x:aggressive:8:5 --axis 1:y:linear:8:5:invert,radial
  make_joystick_blob.py j.rmbc --version 3 --button-action 4:button=10 \
      --button-action 0:hat=0 --button-action 1:axis=z@32767
"""

from __future__ import annotations

import argparse

from make_cluster_blob import TBL_PERSONALITY, BlobBuilder
from remappr_proto import SENSOR_SETTING_IDS

TBL_JOYSTICK = 28
TBL_ACTION_BINDING = 17
PERSONALITY_JOYSTICK = 5
INPUTS_MAX = 6
POSITIONS = 40  # JOYSTICK_POSITIONS_MAX (app/remappr/src/node/joystick)

AXES = {"x": 0, "y": 1, "z": 2, "rx": 3, "ry": 4, "rz": 5, "off": 0xFF}
CURVES = {"linear": 0, "aggressive": 1, "relaxed": 2, "precise": 3}
FLAG_INVERT = 1 << 0
FLAG_RADIAL = 1 << 1  # with its partner input (input ^ 1): one round stick
FLAGS = {"invert": FLAG_INVERT, "radial": FLAG_RADIAL}
AXIS_VALUE_MIN, AXIS_VALUE_MAX = -0x8000, 0x7FFF  # a GAMEPAD_AXIS action's i16

# Gamepad action kinds (lib/action/include/remappr/action.h).
ACT_GAMEPAD_BUTTON = 16
ACT_GAMEPAD_HAT = 17
ACT_GAMEPAD_AXIS = 18


def parse_axis(text: str) -> tuple:
    """'INPUT:OUT:CURVE:INNER:OUTER[:FLAG,FLAG]' -> (input, out, flags, curve,
    inner, outer); FLAG is invert or radial."""
    parts = text.split(":")
    if len(parts) not in (5, 6) or parts[1] not in AXES or parts[2] not in CURVES:
        raise SystemExit(f"--axis {text!r}: want INPUT:{'|'.join(AXES)}:"
                         f"{'|'.join(CURVES)}:INNER:OUTER[:invert,radial]")
    inp, inner, outer = int(parts[0]), int(parts[3]), int(parts[4])
    if not 0 <= inp < INPUTS_MAX or inner + outer >= 100:
        raise SystemExit(f"--axis {text!r}: input 0..5, inner + outer < 100")
    names = parts[5].split(",") if parts[5:] else []
    if any(n not in FLAGS for n in names):
        raise SystemExit(f"--axis {text!r}: flags are {','.join(FLAGS)}")
    flags = sum(FLAGS[n] for n in set(names))
    return inp, AXES[parts[1]], flags, CURVES[parts[2]], inner, outer


def parse_action(text: str) -> tuple:
    """'POS:button=N' / 'POS:hat=DIR' / 'POS:axis=AXIS@VALUE' -> (pos, kind,
    code, arg0)"""
    pos, _, what = text.partition(":")
    kind, _, val = what.partition("=")
    if kind == "button":
        return int(pos), ACT_GAMEPAD_BUTTON, int(val), 0
    if kind == "hat":
        return int(pos), ACT_GAMEPAD_HAT, int(val), 0
    if kind == "axis" and "@" in val:
        axis, _, value = val.partition("@")
        v = int(value, 0)
        if axis.lower() not in AXES or not AXIS_VALUE_MIN <= v <= AXIS_VALUE_MAX:
            raise SystemExit(f"--button-action {text!r}: axis {'|'.join(AXES)}, value "
                             f"{AXIS_VALUE_MIN}..{AXIS_VALUE_MAX}")
        return int(pos), ACT_GAMEPAD_AXIS, AXES[axis.lower()], v & 0xFFFF
    raise SystemExit(f"--button-action {text!r}: want POS:button=N|hat=DIR|"
                     "axis=AXIS@VALUE")


def parse_axes(a: argparse.Namespace) -> list:
    axes = [parse_axis(t) for t in a.axis or []]
    if len({e[0] for e in axes}) != len(axes):
        raise SystemExit("--axis lists an input twice")
    return axes


# pattern-check: skip bench table emitter, same idiom as make_mouse_blob
def joystick_table(b: BlobBuilder, a: argparse.Namespace, axes: list) -> None:
    """TBL_JOYSTICK: v2 = {input, out_axis} per entry; v1 also carries the
    shaping (flags, curve, inner, outer, u16 reserved)."""
    if not axes and a.hat_ways is None:
        return
    b.table_begin(TBL_JOYSTICK, a.table_version)
    b.u8(a.hat_ways or 0)
    b.u8(len(axes))
    for inp, out, flags, curve, inner, outer in axes:
        b.u8(inp)
        b.u8(out)
        if a.table_version == 1:
            for v in (flags, curve, inner, outer):
                b.u8(v)
            b.u16(0)  # reserved
    b.table_end()


SHAPING = ("axis-invert", "axis-radial", "axis-curve", "deadzone-inner", "deadzone-outer")


def shaping_entries(a: argparse.Namespace, axes: list) -> list:
    """With TBL_JOYSTICK v2, each --axis's shaping as TBL_PART entries of the
    AXES part, channel = input."""
    if a.table_version == 1 or not axes:
        return []
    if a.axes_part is None:
        raise SystemExit("--axis with TBL_JOYSTICK v2 needs --axes-part PART (the AXES "
                         "part's index: `control_cli.py sensors`)")
    ids = [SENSOR_SETTING_IDS[name] for name in SHAPING]
    out = []
    for inp, _out, flags, curve, inner, outer in axes:
        values = (int(bool(flags & FLAG_INVERT)), int(bool(flags & FLAG_RADIAL)),
                  curve, inner, outer)
        out += [(a.axes_part, sid, inp, v) for sid, v in zip(ids, values)]
    return out


def action_table(b: BlobBuilder, a: argparse.Namespace) -> None:
    """TBL_ACTION_BINDING: one gamepad action per position (a button's place
    among the gpio-keys children)."""
    actions = [parse_action(t) for t in a.button_action or []]
    if not actions:
        return
    b.table_begin(TBL_ACTION_BINDING, 1)
    b.u16(len(actions))
    b.u16(POSITIONS)  # num_positions
    for pos, kind, code, arg0 in actions:
        b.u16(pos)
        b.u8(kind)
        b.u8(0)  # reserved
        b.u16(code)
        b.u16(arg0)
        b.u16(0)
    b.table_end()


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("out")
    ap.add_argument("--version", type=int, required=True,
                    help="config_version (must be above the stored one)")
    ap.add_argument("--personality", type=int, default=PERSONALITY_JOYSTICK,
                    help="declared personality (default 5 = joystick; -1 = omit)")
    ap.add_argument("--hat-ways", type=int, choices=(4, 8))
    ap.add_argument("--table-version", type=int, choices=(1, 2), default=2,
                    help="TBL_JOYSTICK version (default 2: shaping in TBL_PART)")
    ap.add_argument("--axes-part", type=int,
                    help="index of the AXES part (control_cli.py sensors); "
                         "needed for --axis with table version 2")
    ap.add_argument("--axis", action="append",
                    help="INPUT:OUT:CURVE:INNER:OUTER[:invert,radial] (repeatable)")
    ap.add_argument("--button-action", action="append",
                    help="POS:button=N|hat=DIR|axis=AXIS@VALUE (repeatable)")
    a = ap.parse_args()

    axes = parse_axes(a)
    try:
        b = BlobBuilder()
        if a.personality >= 0:
            b.table_begin(TBL_PERSONALITY, 1)
            b.u8(a.personality)
            b.table_end()
        joystick_table(b, a, axes)
        b.part(shaping_entries(a, axes))
        action_table(b, a)
        blob = b.finalize(config_ver=a.version)
    except ValueError as e:  # a value the table cannot hold
        raise SystemExit(f"{a.out}: {e}") from e
    with open(a.out, "wb") as f:
        f.write(blob)
    print(f"{a.out}: {len(blob)} B, config_version {a.version}")


if __name__ == "__main__":
    main()
