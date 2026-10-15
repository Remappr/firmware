#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build a joystick config blob (RMBC): TBL_PERSONALITY (joystick) + TBL_JOYSTICK.

Button actions (TBL_ACTION_BINDING) are added with --button-action. Only the
settings you pass are set; the rest keep the joystick's defaults (input i on
axis i, linear, no deadzone, 8-way hat; button at position p reports button
p + 1, a d-pad direction moves the hat). Calibration is the unit's own and is
never in a config: use `control_cli.py joy-cal`. Push the result with
`control_cli.py --pid 0x0004 push <blob>`. The layout mirrors
include/remappr/config_blob.h (TBL_JOYSTICK, TBL_ACTION_BINDING) and
include/remappr/action.h (GAMEPAD_*).

  make_joystick_blob.py j.rmbc --version 1 --hat-ways 4
  make_joystick_blob.py j.rmbc --version 2 --axis 0:x:aggressive:8:5 \
      --axis 1:y:linear:8:5:invert,radial
  make_joystick_blob.py j.rmbc --version 3 --button-action 4:button=10 \
      --button-action 0:hat=0 --button-action 1:axis=z@32767
"""

from __future__ import annotations

import argparse

from make_cluster_blob import TBL_PERSONALITY, BlobBuilder

TBL_JOYSTICK = 28
TBL_ACTION_BINDING = 17
PERSONALITY_JOYSTICK = 5
INPUTS_MAX = 6
POSITIONS = 40  # JOYSTICK_POSITIONS_MAX (app/joystick)

AXES = {"x": 0, "y": 1, "z": 2, "rx": 3, "ry": 4, "rz": 5, "off": 0xFF}
CURVES = {"linear": 0, "aggressive": 1, "relaxed": 2, "precise": 3}
FLAG_INVERT = 1 << 0
FLAG_RADIAL = 1 << 1  # with its partner input (input ^ 1): one round stick
FLAGS = {"invert": FLAG_INVERT, "radial": FLAG_RADIAL}

# Gamepad action kinds (include/remappr/action.h).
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
        return int(pos), ACT_GAMEPAD_AXIS, AXES[axis.lower()], int(value) & 0xFFFF
    raise SystemExit(f"--button-action {text!r}: want POS:button=N|hat=DIR|"
                     "axis=AXIS@VALUE")


# pattern-check: skip bench table emitter, same idiom as make_mouse_blob
def joystick_table(b: BlobBuilder, a: argparse.Namespace) -> None:
    axes = [parse_axis(t) for t in a.axis or []]
    if not axes and a.hat_ways is None:
        return
    if len({e[0] for e in axes}) != len(axes):
        raise SystemExit("--axis lists an input twice")
    b.table_begin(TBL_JOYSTICK, 1)
    b.u8(a.hat_ways or 0)
    b.u8(len(axes))
    for inp, out, flags, curve, inner, outer in axes:
        for v in (inp, out, flags, curve, inner, outer):
            b.u8(v)
        b.u16(0)  # reserved
    b.table_end()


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
    ap.add_argument("--axis", action="append",
                    help="INPUT:OUT:CURVE:INNER:OUTER[:invert,radial] (repeatable)")
    ap.add_argument("--button-action", action="append",
                    help="POS:button=N|hat=DIR|axis=AXIS@VALUE (repeatable)")
    a = ap.parse_args()

    b = BlobBuilder()
    if a.personality >= 0:
        b.table_begin(TBL_PERSONALITY, 1)
        b.u8(a.personality)
        b.table_end()
    joystick_table(b, a)
    action_table(b, a)
    blob = b.finalize(config_ver=a.version)
    with open(a.out, "wb") as f:
        f.write(blob)
    print(f"{a.out}: {len(blob)} B, config_version {a.version}")


if __name__ == "__main__":
    main()
