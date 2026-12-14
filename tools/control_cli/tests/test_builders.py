# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Blob builders: range checks, TBL_JOYSTICK v2 + TBL_PART, and (when gcc
is present) a cross-check against the firmware's own C decoder (L2.16,
L2.17)."""

from __future__ import annotations

import glob
import os
import shutil
import struct
import subprocess
import sys

import pytest

import make_cluster_blob as mcb
import make_dongle_blob
import make_joystick_blob
import make_mouse_blob
import make_radio_blob

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))


def build(tmp_path, monkeypatch, module, *argv) -> bytes:
    out = tmp_path / "b.rmbc"
    monkeypatch.setattr(sys, "argv", [module.__name__, str(out), *argv])
    module.main()
    return out.read_bytes()


def tables(blob: bytes) -> dict:
    mcb.verify(blob)
    return {tid: (ver, payload) for tid, ver, payload in make_radio_blob.base_tables(blob)}


# ---- range checks -----------------------------------------------------------

@pytest.mark.parametrize("put, v", [("u8", 256), ("u8", -1), ("u16", 0x10000),
                                    ("u32", -1), ("i16", 0x8000), ("i32", 2**31)])
def test_builder_refuses_values_that_do_not_fit(put, v):
    with pytest.raises(ValueError):
        getattr(mcb.BlobBuilder(), put)(v)


@pytest.mark.parametrize("module, argv", [
    (make_dongle_blob, ["--hid-submit-ms", "300"]),     # was masked to 44
    (make_dongle_blob, ["--failsafe-ms", "10"]),
    (make_radio_blob, ["--keepalive-ms", "5"]),
    (make_radio_blob, ["--poll-ms", "41"]),
    (make_mouse_blob, ["--scroll-div", "17"]),
    (make_mouse_blob, ["--radio-input-repeats", "9"]),
    (make_mouse_blob, ["--button-map", "1,0,2,3,4,5,6,9"]),
    (make_mouse_blob, ["--dpi-stages", "400,800", "--dpi-stage", "2"]),
    (make_mouse_blob, ["--cpi", "70000"]),
    (make_joystick_blob, ["--button-action", "1:axis=z@40000"]),
])
def test_out_of_range_options_fail_before_writing(tmp_path, monkeypatch, module, argv):
    with pytest.raises(SystemExit):
        build(tmp_path, monkeypatch, module, "--version", "2", *argv)
    assert not (tmp_path / "b.rmbc").exists()


def test_radio_poll_fields_ride_the_12_byte_form(tmp_path, monkeypatch):
    """Link speed plan S2: --poll-ms / --poll-linger-ms fill bytes 8..11 and their set bits."""
    blob = build(tmp_path, monkeypatch, make_radio_blob, "--version", "2",
                 "--poll-ms", "2", "--poll-linger-ms", "400")
    ver, payload = tables(blob)[make_radio_blob.TBL_RADIO]
    assert ver == 1
    assert payload == struct.pack("<HBBHHHH", make_radio_blob.SET_POLL |
                                  make_radio_blob.SET_POLL_LINGER, 0, 0, 0, 0, 2, 400)


# ---- TBL_PART -----------------------------------------------------------------

def test_mouse_part_table_v1_and_v2(tmp_path, monkeypatch):
    t = tables(build(tmp_path, monkeypatch, make_mouse_blob, "--version", "2",
                     "--sensor", "0:lift-cutoff:2"))
    assert t[29] == (1, struct.pack("<HBBBBi", 1, 0, 0x10, 0, 0, 2))
    t = tables(build(tmp_path, monkeypatch, make_mouse_blob, "--version", "2",
                     "--sensor", "0:lift-cutoff:2", "--sensor", "1:deadband:-3:2"))
    assert t[29] == (2, struct.pack("<HBBBBiBBBBi", 2, 0, 0x10, 0, 0, 2, 1, 0x45, 2, 0, -3))


# ---- TBL_JOYSTICK -------------------------------------------------------------

AXES = ["--axis", "0:x:aggressive:8:5", "--axis", "1:y:linear:8:5:invert,radial"]


def test_joystick_v2_moves_shaping_to_part(tmp_path, monkeypatch):
    t = tables(build(tmp_path, monkeypatch, make_joystick_blob, "--version", "2",
                     "--hat-ways", "4", "--axes-part", "1", *AXES))
    assert t[28] == (2, bytes([4, 2, 0, 0, 1, 1]))
    ver, payload = t[29]
    entries = [struct.unpack_from("<BBBBi", payload, 2 + 8 * i) for i in range(10)]
    assert ver == 2 and struct.unpack_from("<H", payload)[0] == 10
    assert entries[:5] == [(1, 0x40, 0, 0, 0), (1, 0x41, 0, 0, 0), (1, 0x42, 0, 0, 1),
                           (1, 0x43, 0, 0, 8), (1, 0x44, 0, 0, 5)]
    assert entries[5:7] == [(1, 0x40, 1, 0, 1), (1, 0x41, 1, 0, 1)]


def test_joystick_v2_needs_the_axes_part(tmp_path, monkeypatch):
    with pytest.raises(SystemExit, match="--axes-part"):
        build(tmp_path, monkeypatch, make_joystick_blob, "--version", "2", *AXES)


def test_joystick_v1_layout_kept(tmp_path, monkeypatch):
    t = tables(build(tmp_path, monkeypatch, make_joystick_blob, "--version", "2",
                     "--table-version", "1", *AXES))
    assert t[28] == (1, bytes([0, 2, 0, 0, 0, 1, 8, 5, 0, 0, 1, 1, 3, 0, 8, 5, 0, 0]))
    assert 29 not in t


# ---- the firmware decoder ---------------------------------------------------

DECODER_MAIN = r"""
#include <stdio.h>
#include <remappr/config_blob.h>
int main(int argc, char **argv) {
	static uint8_t buf[8192];
	FILE *f = fopen(argv[1], "rb");
	size_t n = fread(buf, 1, sizeof(buf), f);
	struct remappr_joystick_config j;
	struct remappr_part_entry e[32];
	uint16_t c = 0;
	int v = remappr_blob_validate(buf, n, NULL);
	int rj = remappr_config_decode_joystick(buf, n, &j);
	int rp = remappr_config_decode_sensor(buf, n, e, 32, &c);
	printf("%d %d %u %u %d %u\n", v, rj, j.version, j.axis_set, rp, c);
	return 0;
}
"""


@pytest.fixture(scope="session")
def c_decoder(tmp_path_factory):
    cc = shutil.which("gcc") or shutil.which("cc")
    if cc is None:
        pytest.skip("no C compiler for the firmware decoder cross-check")
    d = tmp_path_factory.mktemp("cdec")
    (d / "main.c").write_text(DECODER_MAIN)
    srcs = ["lib/config_blob/config_blob.c", "lib/config_blob/decode_joystick.c",
            "lib/config_blob/decode_sensor.c", "lib/joystick/axis.c"]
    # Public headers live in include/ and in each module's include/.
    # behavior_table.h includes behavior_ids.gen.h, generated at build time.
    gen = d / "gen"
    subprocess.run([sys.executable, os.path.join(REPO, "tools", "behaviors", "gen_behaviors.py"),
                    "--behaviors", os.path.join(REPO, "behaviors"), "--out", str(gen)], check=True)
    incs = [str(gen / "include"), os.path.join(REPO, "include"),
            *glob.glob(os.path.join(REPO, "lib", "*", "include")),
            *glob.glob(os.path.join(REPO, "subsys", "remappr", "*", "include"))]
    subprocess.run([cc, "-std=gnu11", *[f"-I{i}" for i in incs], "-o",
                    str(d / "dec"), str(d / "main.c"), *[os.path.join(REPO, s) for s in srcs]],
                   check=True)
    return str(d / "dec")


def test_firmware_decodes_joystick_v2(tmp_path, monkeypatch, c_decoder):
    build(tmp_path, monkeypatch, make_joystick_blob, "--version", "2", "--hat-ways", "4",
          "--axes-part", "1", *AXES)
    out = subprocess.run([c_decoder, str(tmp_path / "b.rmbc")], capture_output=True,
                         text=True, check=True).stdout.split()
    assert out == ["0", "0", "2", "3", "0", "10"]


def test_firmware_decodes_mouse_part_v2(tmp_path, monkeypatch, c_decoder):
    build(tmp_path, monkeypatch, make_mouse_blob, "--version", "2",
          "--sensor", "1:deadband:-3:2")
    out = subprocess.run([c_decoder, str(tmp_path / "b.rmbc")], capture_output=True,
                         text=True, check=True).stdout.split()
    assert out[0] == "0" and out[4:] == ["0", "1"]
