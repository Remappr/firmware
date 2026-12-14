# pattern-check: skip pytest cases over fake twister output, no production logic
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""The CI size budget and symbol-absence gates fail what they must.

Run: python3 -m pytest tools/ci/tests
"""

import json
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import size_report  # noqa: E402
import symbol_absence  # noqa: E402


def twister_json(tmp_path, rom, ram, name="app.remappr.mouse.nrf52840dk"):
    p = tmp_path / "twister.json"
    p.write_text(json.dumps({"testsuites": [
        {"name": name, "platform": "nrf52840dk/nrf52840", "status": "not run",
         "used_rom": rom, "used_ram": ram},
        {"name": "app.remappr.mouse.native_sim", "platform": "native_sim/native",
         "status": "not run", "used_rom": 1, "used_ram": 1},
    ]}))
    return p


def test_budget_holds_the_slack_and_fails_growth_past_it(tmp_path):
    budget = tmp_path / "budget.json"
    size_report.write_budget(size_report.load(twister_json(tmp_path, 100_000, 20_000)), budget)
    b = json.loads(budget.read_text())
    key = "app.remappr.mouse.nrf52840dk@nrf52840dk/nrf52840"
    assert list(b) == [key]  # native_sim has no budget
    assert b[key] == {"used_rom": 101_376, "used_ram": 20_480}

    within = size_report.load(twister_json(tmp_path, 101_376, 20_480))
    assert size_report.over_budget(within, budget) == []
    grown = size_report.load(twister_json(tmp_path, 101_377, 20_481))
    bad = size_report.over_budget(grown, budget)
    assert len(bad) == 2 and "ROM 101377 > budget 101376 (+1)" in bad[0]


def test_an_image_without_a_budget_fails(tmp_path):
    budget = tmp_path / "budget.json"
    budget.write_text("{}")
    bad = size_report.over_budget(size_report.load(twister_json(tmp_path, 1, 1)), budget)
    assert bad == ["`app.remappr.mouse.nrf52840dk@nrf52840dk/nrf52840`: no budget"]


def image(root, name, config):
    d = root / name / "zephyr"
    d.mkdir(parents=True)
    (d / ".config").write_text(config)
    (d / "zephyr.elf").write_bytes(b"")
    return str(d / "zephyr.elf")


def test_symbol_absence_flags_an_off_feature_with_code(tmp_path, monkeypatch):
    rules = tmp_path / "rules.txt"
    rules.write_text("# comment\nCONFIG_REMAPPR_BLE ^remappr_ble_  # trailing\n")
    leaky = image(tmp_path, "leaky", "CONFIG_REMAPPR=y\n# CONFIG_REMAPPR_BLE is not set\n")
    image(tmp_path, "ble", "CONFIG_REMAPPR=y\nCONFIG_REMAPPR_BLE=y\n")
    image(tmp_path, "mcuboot", "CONFIG_MCUBOOT=y\n")  # not a Remappr image
    syms = {leaky: {"main", "remappr_ble_init"}}
    monkeypatch.setattr(symbol_absence, "symbols",
                        lambda elf: syms.get(elf, {"main", "remappr_ble_init"}))

    count, hits = symbol_absence.check(str(tmp_path), symbol_absence.load_rules(rules))
    assert count == 2
    assert hits == ["leaky/zephyr: CONFIG_REMAPPR_BLE off, yet remappr_ble_init"]

    syms[leaky] = {"main"}
    assert symbol_absence.check(str(tmp_path), symbol_absence.load_rules(rules)) == (2, [])


def test_the_checked_in_rules_parse():
    rules = symbol_absence.load_rules(symbol_absence.RULES)
    assert len(rules) > 30
    assert all(k.startswith("CONFIG_") for k, _ in rules)
