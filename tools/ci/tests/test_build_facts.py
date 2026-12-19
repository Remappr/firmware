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
