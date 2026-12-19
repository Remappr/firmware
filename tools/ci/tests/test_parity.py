# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""tools/ci/parity.yaml pairs or skips every real-device scenario.

Run: python3 -m pytest tools/ci/tests
"""

import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import parity  # noqa: E402


def test_the_repo_is_covered():
    assert parity.coverage_errors(parity.scenarios(), parity.listed()) == []


def test_a_new_real_device_scenario_must_be_listed():
    tests = {
        "dev": {"platform_allow": "b", "extra_args": ["remappr_SHIELD=s"]},
        "rig": {"platform_allow": "b", "extra_args": ["remappr_SHIELD=s", "x=../../tests/rigs/k.overlay"]},
        "sim": {"platform_allow": "native_sim", "extra_args": ["remappr_SHIELD=s"]},
        "bare": {"platform_allow": "b"},
    }
    assert parity.coverage_errors(tests, {"pairs": [], "skip": {}}) == [
        "dev: real-device scenario neither paired nor skipped in tools/ci/parity.yaml"]
    assert parity.coverage_errors(tests, {"pairs": [{"scenario": "dev"}], "skip": {"gone": "r"}}) == [
        "gone: in parity.yaml but not in sample.yaml"]


def test_expected_differences_are_dropped(tmp_path):
    a, b = tmp_path / "a", tmp_path / "b"
    for d, shield, h in ((a, "X", "01 02"), (b, "CI_X", "03 04")):
        z = d / "remappr" / "zephyr"
        z.mkdir(parents=True)
        (z / ".config").write_text(f"# c\nCONFIG_SHIELD_{shield}=y\nCONFIG_A=y\n")
        (z / "zephyr.dts").write_text(f"/* {d} */\n/ {{\n\thw-hash = [ {h} ];\n\tpath = \"{d}/x\";\n}};\n")
    assert parity.compare(str(a), str(b)) == []
    (b / "remappr" / "zephyr" / ".config").write_text("CONFIG_A=n\n")
    assert "CONFIG_A=n" in parity.compare(str(a), str(b))[0]
