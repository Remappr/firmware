# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
import glob
import json
import os
import sys

import pytest


sys.path.insert(0, os.path.dirname(__file__))
import check_edt  # noqa: E402

WS = "/home/wolffyx/Projects/remappr-ws"
PICKLES = sorted(glob.glob(f"{WS}/builds/fw1c/u5a5_alone/remappr/zephyr/edt.pickle"))
pytestmark = pytest.mark.skipif(not PICKLES, reason="no real edt.pickle on this machine")


@pytest.fixture(scope="module")
def edt():
    return check_edt.load(PICKLES[0])


def test_real_pickle_passes(edt):
    exp = {"config_slots": True, "safe_boot": True, "fw_update": ["fw-route-st-rom-stm32u5"],
           "status_leds": 1, "matrix": {"rows": 4, "cols": 4},
           "compatibles": {"remappr,kbd-matrix": 1}}
    res = check_edt.run_checks(edt, exp)
    assert all(ok for _, ok, _ in res), res


def test_mismatch_fails(edt):
    exp = {"matrix": {"rows": 9, "cols": 9}, "status_leds": 99, "fw_update": ["nope"]}
    res = {n: ok for n, ok, _ in check_edt.run_checks(edt, exp)}
    assert not res["matrix 9x9"] and not res["status-led >= 99"] and not res["route nope"]


def test_bench_leak_detected(edt):
    # this build still uses the bench keyboard overlay (plan F1) -> must be flagged
    res = check_edt.run_checks(edt, {"forbid_files": check_edt.BENCH_FILES})
    assert res[0][1] is False


def test_cli_exit_codes(edt, tmp_path):
    good = tmp_path / "g.json"
    good.write_text(json.dumps({"config_slots": True}))
    bad = tmp_path / "b.json"
    bad.write_text(json.dumps({"status_leds": 99}))
    assert check_edt.main(["--edt", PICKLES[0], "--expect", str(good)]) == 0
    assert check_edt.main(["--edt", PICKLES[0], "--expect", str(bad)]) == 1


def test_device_json_derivation():
    d = {"board": {"matrix": {"rows": 4, "cols": 4}, "update": {}}}
    e = check_edt.expect_from_device(d)
    assert e["matrix"] == {"rows": 4, "cols": 4} and e["fw_update"] and e["safe_boot"]


def test_expect_from_device_counts_pin_lists():
    d = {"board": {"matrix": {"rows": ["&gpioa 1 0", "&gpioa 2 0"], "cols": ["&gpiob 1 0"]}}}
    assert check_edt.expect_from_device(d)["matrix"] == {"rows": 2, "cols": 1}
