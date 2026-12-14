# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""fwpkg's own pieces against known-good output. The whole pack + verify runs
on real builds in CI (hardware.yml)."""

import json
import os
import struct
import sys
import zipfile

import pytest
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import ec
from intelhex import IntelHex

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import fwpkg  # noqa: E402

# `nrfutil nrf5sdk-tools pkg generate --application-version 1 --hw-version 52
# --sd-req 0x00` on bytes(range(200)) at 0x1000.
NRFUTIL_DAT = bytes.fromhex(
    "0a420801123e080110341a010020002800300038c8014224080312206fec1d05f7420a54"
    "5c7ff61e44d099bf3af7cb656e63b2f6489b699f1cda01194800520408011200")


def test_init_packet_matches_nrfutil():
    assert fwpkg.nordic_init_packet(bytes(range(200))) == NRFUTIL_DAT


def test_nordic_zip_checks_and_catches_a_changed_app():
    good = fwpkg.nordic_zip(bytes(range(200)))
    fwpkg.check_nordic_zip(good)
    bad = fwpkg.io.BytesIO()
    with zipfile.ZipFile(fwpkg.io.BytesIO(good)) as src, zipfile.ZipFile(bad, "w") as dst:
        for n in src.namelist():
            dst.writestr(n, bytes(range(1, 201)) if n == "app.bin" else src.read(n))
    with pytest.raises(fwpkg.PkgError, match="hash"):
        fwpkg.check_nordic_zip(bad.getvalue())


def _uf2_block(fam, flags=fwpkg.UF2_FAMILY_FLAG):
    m0, m1, m_end = fwpkg.UF2_MAGIC
    return struct.pack("<8I", m0, m1, flags, 0, 256, 0, 1, fam) + bytes(476) + \
        struct.pack("<I", m_end)


def test_uf2_family():
    assert fwpkg.uf2_family(_uf2_block(0xADA52840) * 2) == 0xADA52840
    with pytest.raises(fwpkg.PkgError):
        fwpkg.uf2_family(_uf2_block(1) + _uf2_block(2))
    with pytest.raises(fwpkg.PkgError):
        fwpkg.uf2_family(_uf2_block(1, flags=0))


def _hex(tmp_path, name, addr, data):
    ih = IntelHex()
    ih.frombytes(data, offset=addr)
    path = str(tmp_path / name)
    ih.write_hex_file(path)
    return path


def test_full_image_pads_and_refuses_outside_ranges(tmp_path):
    boot = _hex(tmp_path, "b.hex", 0x0800_0000, b"\x01" * 16)
    app = _hex(tmp_path, "a.hex", 0x0801_0000, b"\x02" * 16)
    addr, data = fwpkg.full_image(boot, app, [(0x0800_0000, 0x1_0000), (0x0801_0000, 0x1_0000)])
    assert addr == 0x0800_0000 and len(data) == 0x1_0010
    assert data[16:32] == b"\xff" * 16 and data[-16:] == b"\x02" * 16
    with pytest.raises(fwpkg.PkgError, match="outside"):
        fwpkg.full_image(boot, app, [(0x0800_0000, 0x1_0000)])


def test_verify_catches_a_bad_manifest_signature(tmp_path):
    key = fwpkg.load_private(os.path.join(fwpkg.DEV_KEYS, "manifest.pem"))
    man = json.dumps({"format": 1, "identity": {"image_class": "sim"}, "probe_only": True,
                      "routes": [], "artifacts": []}).encode()
    path = tmp_path / "p.remappr-fw"
    for body, sig in ((man, key.sign(man, ec.ECDSA(hashes.SHA256()))),
                      (man.replace(b"sim", b"mis"), key.sign(man, ec.ECDSA(hashes.SHA256())))):
        with zipfile.ZipFile(path, "w") as z:
            z.writestr("manifest.json", body)
            z.writestr("manifest.sig", sig)
        if body is man:
            assert fwpkg.verify(str(path))["probe_only"]
        else:
            with pytest.raises(fwpkg.PkgError, match="signature"):
                fwpkg.verify(str(path))


def test_app_class_matches_bootloader_c():
    assert fwpkg.app_class({"CONFIG_REMAPPR_IMAGE_DONGLE": "y",
                            "CONFIG_REMAPPR_NODE_KEYBOARD": "y"}) == "dongle"
    assert fwpkg.app_class({"CONFIG_REMAPPR_NODE_MOUSE": "y"}) == "mouse"
    assert fwpkg.app_class({}) == ""


def test_nordic_zip_of_a_full_image_verifies_its_mcuboot_part():
    """On an MCUboot board the nordic-dfu zip holds MCUboot + the signed app
    from the boot partition start; verify slices slot 0 out of the zip's app."""
    flat = bytes([0xAA]) * 0x100 + bytes(range(256)) * 2
    parts = fwpkg._nordic_parts(fwpkg.nordic_zip(flat))
    assert parts[0] == flat
    assert parts[0][0x100:] == bytes(range(256)) * 2


def test_nordic_zip_pads_to_whole_words():
    """The Open Bootloader writes words: 0xFF pads the app to a multiple of 4."""
    app_bin = fwpkg._nordic_parts(fwpkg.nordic_zip(bytes(range(7))))[0]
    assert app_bin == bytes(range(7)) + b"\xff"
    fwpkg.check_nordic_zip(fwpkg.nordic_zip(bytes(range(7))))
