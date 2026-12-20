#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Build a mouse config blob (RMBC): TBL_PERSONALITY (mouse) + TBL_MOUSE.

Part settings (TBL_PART, was TBL_SENSOR) are added with
--sensor PART:SETTING:VALUE[:CH]; the table is written at version 2 when an
entry names a channel other than 0, else 1.

Optional radio settings (TBL_RADIO) are added with the --radio-* options, and
button actions (TBL_ACTION_BINDING) with --button-action. Only the settings you
pass are set; the rest keep the mouse's defaults. TBL_MOUSE is written at the
lowest version its fields need: 1, 2 for a v2 field (flags, scroll divisor,
button map), 3 for DPI stages. Push the result with `control_cli.py push
<blob>` over the mouse's own control interface, or through the dongle relay.
The layout mirrors lib/config_blob/include/remappr/config_blob.h (TBL_MOUSE,
TBL_ACTION_BINDING), lib/action/include/remappr/action.h (DEVICE) and radio_settings.h
(TBL_RADIO).

  make_mouse_blob.py m.rmbc --version 2 --cpi 1600 --invert-y --scroll-div 2
  make_mouse_blob.py m.rmbc --version 3 --button-map 1,0,2,3,4,5,6,7
  make_mouse_blob.py m.rmbc --version 4 --accel 0:100,8:150,16:200
  make_mouse_blob.py m.rmbc --version 5 --radio-keepalive-ms 60
  make_mouse_blob.py m.rmbc --version 6 --dpi-stages 400,800,1600 --dpi-stage 1 \
      --button-action 3:cycle --button-action 4:sniper=400
"""

from __future__ import annotations

import argparse

from make_cluster_blob import TBL_PERSONALITY, BlobBuilder, int_in
from make_radio_blob import radio_table
from remappr_proto import SENSOR_SETTING_IDS

TBL_MOUSE = 8
TBL_ACTION_BINDING = 17
PERSONALITY_MOUSE = 2
BUTTONS = 8
DPI_STAGES_MAX = 5

# Action kind DEVICE and its codes (lib/action/include/remappr/action.h).
ACT_DEVICE = 7
DEVICE_ACTIONS = {"cycle": 1, "up": 2, "down": 3, "set": 4, "sniper": 5}

FLAG_INVERT_X = 1 << 0
FLAG_INVERT_Y = 1 << 1
FLAG_INVERT_WHEEL = 1 << 2
FLAG_INVERT_HWHEEL = 1 << 3
FLAG_SWAP_XY = 1 << 4
BUTTON_OFF = 0xFF


def parse_accel(text: str | None) -> list:
    """'speed:mult,...' -> [(speed_in, mult_x100), ...]"""
    if not text:
        return []
    return [tuple(int(v) for v in p.split(":")) for p in text.split(",")]


def parse_map(text: str | None) -> list | None:
    """'1,0,2,...' (8 entries, 'off' drops a button) -> [int, ...]"""
    if not text:
        return None
    out = [BUTTON_OFF if v == "off" else int(v) for v in text.split(",")]
    if len(out) != 8 or any(v != BUTTON_OFF and not 0 <= v < BUTTONS for v in out):
        raise SystemExit("--button-map needs 8 entries, each 0..7 or off")
    return out


def parse_stages(text: str | None) -> list:
    """'400,800,1600' (1..5 DPI values) -> [int, ...]"""
    if not text:
        return []
    out = [int(v) for v in text.split(",")]
    if not 1 <= len(out) <= DPI_STAGES_MAX or 0 in out:
        raise SystemExit(f"--dpi-stages needs 1..{DPI_STAGES_MAX} non-zero DPIs")
    return out


def parse_action(text: str) -> tuple:
    """'3:cycle' / '4:sniper=400' -> (button, code, dpi)"""
    button, _, what = text.partition(":")
    name, _, dpi = what.partition("=")
    if name not in DEVICE_ACTIONS or not 0 <= int(button) < BUTTONS:
        raise SystemExit(f"--button-action {text!r}: want BUTTON:"
                         f"{'|'.join(DEVICE_ACTIONS)}[=DPI]")
    return int(button), DEVICE_ACTIONS[name], int(dpi or 0)


# pattern-check: skip bench table emitter, same idiom as make_dongle_blob
def mouse_table(b: BlobBuilder, a: argparse.Namespace) -> None:
    flags = ((FLAG_INVERT_X if a.invert_x else 0) |
             (FLAG_INVERT_Y if a.invert_y else 0) |
             (FLAG_INVERT_WHEEL if a.invert_wheel else 0) |
             (FLAG_INVERT_HWHEEL if a.invert_hwheel else 0) |
             (FLAG_SWAP_XY if a.swap_xy else 0))
    accel = parse_accel(a.accel)
    bmap = parse_map(a.button_map)
    stages = parse_stages(a.dpi_stages)
    v4 = a.report_rate is not None
    v3 = v4 or bool(stages)
    v2 = v3 or flags != 0 or a.scroll_div is not None or bmap is not None
    if stages and not 0 <= a.dpi_stage < len(stages):
        raise SystemExit(f"--dpi-stage {a.dpi_stage}: want 0..{len(stages) - 1}")
    cpi = stages[a.dpi_stage] if stages else (a.cpi or 0)

    b.table_begin(TBL_MOUSE, 4 if v4 else 3 if v3 else 2 if v2 else 1)
    b.u16(cpi)
    b.u16(0)  # auto_layer_timeout_ms (keyboard pointer only)
    b.u8(len(accel))
    b.u8(flags if v2 else 0)
    for speed, mult in accel:
        b.u16(speed)
        b.u16(mult)
    if v2:
        b.u8(a.scroll_div or 0)
        b.u8(0)  # reserved
        for to in bmap or range(8):
            b.u8(to)
    if v3:
        b.u8(len(stages))
        b.u8(a.dpi_stage)
        for dpi in stages + [0] * (DPI_STAGES_MAX - len(stages)):
            b.u16(dpi)
    if v4:
        b.u16(a.report_rate)
    b.table_end()


def action_table(b: BlobBuilder, a: argparse.Namespace) -> None:
    """TBL_ACTION_BINDING: one DEVICE action per button (position = HID
    button index)."""
    actions = [parse_action(t) for t in a.button_action or []]
    if not actions:
        return
    b.table_begin(TBL_ACTION_BINDING, 1)
    b.u16(len(actions))
    b.u16(BUTTONS)  # num_positions
    for button, code, dpi in actions:
        b.u16(button)
        b.u8(ACT_DEVICE)
        b.u8(0)  # reserved
        b.u16(code)
        b.u16(dpi)
        b.u16(0)
    b.table_end()


def parse_sensor(text: str) -> tuple:
    """PART:SETTING:VALUE[:CH] -> (part, id, ch, value); SETTING a registry
    name (remappr_proto SENSOR_SETTING_IDS) or an id."""
    fields = text.split(":")
    if len(fields) not in (3, 4):
        raise SystemExit(f"--sensor {text!r}: want PART:SETTING:VALUE[:CH]")
    part, setting, value = fields[:3]
    sid = SENSOR_SETTING_IDS[setting] if setting in SENSOR_SETTING_IDS else int(setting, 0)
    ch = int(fields[3], 0) if len(fields) == 4 else 0
    return int(part, 0), sid, ch, int(value, 0)


def sensor_table(b: BlobBuilder, a: argparse.Namespace) -> None:
    """TBL_PART: settings by part index, registry id and channel."""
    b.part([parse_sensor(t) for t in a.sensor or []])


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("out")
    ap.add_argument("--version", type=int, required=True,
                    help="config_version (must be above the stored one)")
    ap.add_argument("--personality", type=int, default=PERSONALITY_MOUSE,
                    help="declared personality (default 2 = mouse; -1 = omit)")
    ap.add_argument("--cpi", type=int, help="DPI (0 = the sensor's own)")
    ap.add_argument("--accel", help="curve as speed:mult_x100,... ascending")
    ap.add_argument("--invert-x", action="store_true")
    ap.add_argument("--invert-y", action="store_true")
    ap.add_argument("--invert-wheel", action="store_true")
    ap.add_argument("--invert-hwheel", action="store_true")
    ap.add_argument("--swap-xy", action="store_true")
    ap.add_argument("--scroll-div", type=int_in(0, 16), help="wheel counts per step, 1..16")
    ap.add_argument("--button-map", help="8 entries: index 0..7 or 'off'")
    ap.add_argument("--report-rate", type=int_in(0, 8000),
                    help="report rate Hz the mouse starts at (0 = unpaced); a rate set live wins")
    ap.add_argument("--dpi-stages", help="1..5 DPIs the DPI buttons step through")
    ap.add_argument("--dpi-stage", type=int, default=0,
                    help="the stage to start on (index into --dpi-stages)")
    ap.add_argument("--button-action", action="append",
                    help="BUTTON:cycle|up|down|set=DPI|sniper=DPI (repeatable)")
    ap.add_argument("--radio-auto-pair", dest="auto_pair", choices=("on", "off"))
    ap.add_argument("--radio-keepalive-ms", dest="keepalive_ms", type=int_in(20, 1000))
    ap.add_argument("--radio-input-repeats", dest="input_repeats", type=int_in(1, 8))
    ap.add_argument("--radio-beacon-loss-ms", dest="beacon_loss_ms", type=int_in(200, 10000))
    ap.add_argument("--sensor", action="append",
                    help="PART:SETTING:VALUE[:CH], e.g. 0:lift-cutoff:20 (repeatable)")
    a = ap.parse_args()

    try:
        b = BlobBuilder()
        if a.personality >= 0:
            b.table_begin(TBL_PERSONALITY, 1)
            b.u8(a.personality)
            b.table_end()
        mouse_table(b, a)
        action_table(b, a)
        radio_table(b, a)
        sensor_table(b, a)
        blob = b.finalize(config_ver=a.version)
    except ValueError as e:  # a value the table cannot hold
        raise SystemExit(f"{a.out}: {e}") from e
    with open(a.out, "wb") as f:
        f.write(blob)
    print(f"{a.out}: {len(blob)} B, config_version {a.version}")


if __name__ == "__main__":
    main()
