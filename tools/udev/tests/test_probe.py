# pattern-check: skip pytest cases over the udev probe script, no production logic
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""remappr-hid-probe tags Remappr control interfaces only, by descriptor.

Run: python3 -m pytest tools/udev/tests
"""

import os
import subprocess

PROBE = os.path.join(os.path.dirname(__file__), "..", "remappr-hid-probe")

REMAPPR = bytes((0x06, 0x52, 0xFF, 0x09, 0x52, 0xA1, 0x01, 0xB1, 0x02, 0xC0))
LEGACY = bytes((0x06, 0x00, 0xFF, 0x09, 0x01, 0xA1, 0x01, 0xC0))
VIA = bytes((0x06, 0x60, 0xFF, 0x09, 0x61, 0xA1, 0x01, 0xC0))
KEYBOARD = bytes((0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0xC0))


def probe(tmp_path, desc, name="hidraw3"):
    if desc is not None:
        d = tmp_path / "class" / "hidraw" / name / "device"
        d.mkdir(parents=True)
        (d / "report_descriptor").write_bytes(desc)
    r = subprocess.run(["sh", PROBE, name], capture_output=True, text=True,
                       env={**os.environ, "REMAPPR_SYSFS": str(tmp_path)})
    assert r.returncode == 0, r.stderr
    return r.stdout.strip()


def test_remappr_control_interface_is_tagged(tmp_path):
    assert probe(tmp_path, REMAPPR) == "REMAPPR_CONTROL=1"


def test_other_interfaces_are_not(tmp_path):
    for i, desc in enumerate((LEGACY, VIA, KEYBOARD, b"", REMAPPR[:4])):
        assert probe(tmp_path, desc, f"hidraw{i}") == ""


def test_missing_device_is_quiet(tmp_path):
    assert probe(tmp_path, None) == ""


def test_rules_reference_the_probe_and_no_custom_vid():
    rules = open(os.path.join(os.path.dirname(PROBE), "70-remappr.rules")).read()
    assert 'IMPORT{program}="remappr-hid-probe %k"' in rules
    vids = {line.split('ATTRS{idVendor}=="')[1][:4]
            for line in rules.splitlines() if 'ATTRS{idVendor}=="' in line}
    assert vids == {"1209"}, "only the legacy dev VID is named"
