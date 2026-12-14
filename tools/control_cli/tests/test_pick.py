# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Device pick by role and personality, and which device a command wants
(L2.7, L2.8)."""

from __future__ import annotations

import pytest

import control_cli as cc
import remappr_link as rl
from remappr_proto import ControlError

KBD = rl.ControlInterface("/dev/hidraw1", 0x1209, 0x0001, "hidraw")
DGL = rl.ControlInterface("/dev/hidraw2", 0x1209, 0x0002, "hidraw")
MOUSE = rl.ControlInterface("/dev/hidraw3", 0x1209, 0x0001, "hidraw")  # same PID
OLD = rl.ControlInterface("/dev/hidraw4", 0x1209, 0x0009, "hidraw")

IDS = {KBD: (0, 1), DGL: (1, 4), MOUSE: (0, 2), OLD: (None, None)}


def attached(monkeypatch, *cis):
    monkeypatch.setattr(rl, "list_control_interfaces", lambda vid: list(cis))
    return lambda ci: rl.Found(ci, *IDS[ci])


def test_pick_by_role_and_personality(monkeypatch):
    probe = attached(monkeypatch, KBD, DGL, MOUSE)
    assert rl.pick_device(rl.WANT_DONGLE, probe=probe) == DGL
    assert rl.pick_device(cc.WANT_BY_FAMILY["mouse"], probe=probe) == MOUSE
    assert rl.pick_device(cc.WANT_BY_FAMILY["keyboard"], probe=probe) == KBD


def test_any_node_ambiguous_lists_devices(monkeypatch):
    probe = attached(monkeypatch, KBD, DGL, MOUSE)
    with pytest.raises(ControlError, match="several nodes.*--hidraw"):
        rl.pick_device(rl.WANT_NODE, probe=probe)


def test_lone_dongle_serves_node_commands(monkeypatch):
    probe = attached(monkeypatch, DGL)
    assert rl.pick_device(rl.WANT_NODE, probe=probe) == DGL


def test_missing_device_names_what_was_found(monkeypatch):
    probe = attached(monkeypatch, KBD, OLD)
    with pytest.raises(ControlError, match="no joystick attached.*hidraw4.*no personality map"):
        rl.pick_device(cc.WANT_BY_FAMILY["joystick"], probe=probe)


def test_nothing_attached(monkeypatch):
    probe = attached(monkeypatch)
    with pytest.raises(ControlError, match="no Remappr control interface"):
        rl.pick_device(rl.WANT_NODE, probe=probe)


@pytest.mark.parametrize("argv, want", [
    (["list-nodes"], rl.WANT_DONGLE),
    (["change-channels"], rl.WANT_DONGLE),            # was opened on the keyboard
    (["get-inputs", "--short-id", "2"], rl.WANT_DONGLE),
    (["unicode-mode", "--short-id", "2"], rl.WANT_DONGLE),
    (["set-unicode", "linux", "--short-id", "2"], rl.WANT_DONGLE),
    (["host-keys", "--short-id", "2"], rl.WANT_DONGLE),
    (["host-clear", "--short-id", "0x10"], rl.WANT_DONGLE),
    (["get-inputs"], rl.WANT_NODE),
    (["unicode-mode"], cc.WANT_BY_FAMILY["keyboard"]),
    (["joy-state"], cc.WANT_BY_FAMILY["joystick"]),
    (["set-dpi", "800"], cc.WANT_BY_FAMILY["mouse"]),
    (["sensors"], rl.WANT_NODE),
    (["info"], rl.WANT_NODE),
])
def test_want_for(argv, want):
    """Any nonzero short id means relayed, whatever the command."""
    assert cc.want_for(cc.build_parser().parse_args(argv)) == want
