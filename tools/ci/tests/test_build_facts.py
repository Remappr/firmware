# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""app/remappr/build-facts.json says what the Kconfig and snippets/ say.

board-gen reads the file to pick a memory map whose config slot holds the
largest config the image accepts (CONFIG_REMAPPR_DEVICE_CONFIG_MAX_BYTES,
asserted against the slot in device_config.c). A Kconfig default changed
without the file fails here.

Run: python3 -m pytest tools/ci/tests
"""

import json
import os
import re

FW = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))


def defaults(kconfig):
    """The `default` lines of REMAPPR_DEVICE_CONFIG_MAX_BYTES in one file:
    [(value, condition or None)]."""
    with open(os.path.join(FW, kconfig)) as f:
        text = f.read()
    block = re.search(r"^config REMAPPR_DEVICE_CONFIG_MAX_BYTES\n(.*?)(?=^\S)", text, re.M | re.S)
    assert block, f"{kconfig}: no REMAPPR_DEVICE_CONFIG_MAX_BYTES"
    return [(int(v), c or None) for v, c in re.findall(r"^\s+default (\d+)(?: if (\S+))?$", block.group(1), re.M)]


def test_config_bytes_match_kconfig():
    with open(os.path.join(FW, "app/remappr/build-facts.json")) as f:
        facts = json.load(f)
    assert facts["format"] == 1
    assert defaults("subsys/remappr/device_config/Kconfig") == [(facts["configBytes"]["default"], None)]
    assert defaults("app/remappr/src/node/keyboard/Kconfig") == [
        (facts["configBytes"]["keyboard+node-bus"], "REMAPPR_NODE_BUS"),
        (facts["configBytes"]["keyboard"], None),
    ]


def test_snippets_match_the_tree():
    with open(os.path.join(FW, "app/remappr/build-facts.json")) as f:
        facts = json.load(f)
    root = os.path.join(FW, "snippets")
    assert facts["snippets"] == sorted(
        d for d in os.listdir(root) if os.path.isfile(os.path.join(root, d, "snippet.yml")))


def kconfig_files():
    for top in ("app", "lib", "subsys", "drivers"):
        for root, _dirs, files in os.walk(os.path.join(FW, top)):
            for name in files:
                if name.startswith("Kconfig"):
                    yield os.path.join(root, name)


def symbol_block(sym):
    """The body of `config SYM` with a prompt (the one that sets default and range)."""
    for path in kconfig_files():
        with open(path) as f:
            text = f.read()
        for block in re.findall(rf"^config {sym}\n(.*?)(?=^\S)", text + "\n#", re.M | re.S):
            if re.search(r"^\s+(int|bool) \"", block, re.M):
                return block
    raise AssertionError(f"{sym}: no Kconfig definition with a prompt")


def test_capacities_match_kconfig():
    """board-gen raises a pool past its default, never past its range
    (client buildGates.ts, device JSON v2 phase 2)."""
    with open(os.path.join(FW, "app/remappr/build-facts.json")) as f:
        facts = json.load(f)
    for sym, cap in facts["capacities"].items():
        block = symbol_block(sym)
        defaults = re.findall(r"^\s+default (\d+)$", block, re.M)
        ranges = re.findall(r"^\s+range (\d+) (\d+)$", block, re.M)
        assert defaults == [str(cap["default"])], f"{sym}: Kconfig default {defaults}, build-facts {cap['default']}"
        assert len(ranges) == 1 and int(ranges[0][1]) == cap["max"], f"{sym}: Kconfig range {ranges}, build-facts max {cap['max']}"


def test_preset_behaviors_match_the_standard_engine():
    """The behaviors a mouse or joystick's standard engine builds: board-gen
    names only the others a config uses."""
    with open(os.path.join(FW, "app/remappr/build-facts.json")) as f:
        facts = json.load(f)
    with open(os.path.join(FW, "app/remappr/src/node/engine/Kconfig")) as f:
        text = f.read()
    block = re.search(r"^if REMAPPR_NODE_ENGINE_STANDARD\n(.*?)^endif", text, re.M | re.S).group(1)
    every = re.findall(r"^config (REMAPPR_BH_\w+)\n\tdefault y$", block, re.M)
    mouse = re.findall(r"^config (REMAPPR_BH_\w+)\n\tdefault y if REMAPPR_NODE_MOUSE$", block, re.M)
    assert facts["presetBehaviors"]["joystick"] == sorted(every)
    assert facts["presetBehaviors"]["mouse"] == sorted(every + mouse)
