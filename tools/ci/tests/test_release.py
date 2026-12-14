# pattern-check: skip pytest cases over fake VERSION files and twister output, no production logic
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""The release helpers stamp the version and pack the images they must.

Run: python3 -m pytest tools/ci/tests
"""

import hashlib
import os
import subprocess
import sys
import zipfile

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import collect_images  # noqa: E402
import stamp_version  # noqa: E402

REPO_VERSION = os.path.join(os.path.dirname(__file__), "..", "..", "..", "app", "remappr", "VERSION")

VERSION = """VERSION_MAJOR = 0 # x-release-please-major
VERSION_MINOR = 2 # x-release-please-minor
PATCHLEVEL = 0 # x-release-please-patch
VERSION_TWEAK = 0
EXTRAVERSION =
"""


def test_stable_tag_must_match_version():
    assert stamp_version.stamp(VERSION, "0.2.0") == VERSION
    with pytest.raises(ValueError, match="VERSION says 0.2.0"):
        stamp_version.stamp(VERSION, "0.3.0")


def test_prerelease_is_stamped_as_extraversion():
    out = stamp_version.stamp(VERSION, "0.3.0-beta.2")
    assert "VERSION_MINOR = 3 # x-release-please-minor" in out
    assert "EXTRAVERSION = beta.2\n" in out
    # and the stamped file is no longer a stable 0.3.0
    with pytest.raises(ValueError):
        stamp_version.stamp(out, "0.3.0")


@pytest.mark.parametrize("bad", ["v0.2.0", "0.2", "0.2.0-alpha.1", "0.256.0"])
def test_bad_versions_are_refused(bad):
    with pytest.raises(ValueError):
        stamp_version.stamp(VERSION, bad)


def test_repo_version_file_parses():
    with open(REPO_VERSION) as f:
        text = f.read()
    have = ".".join(stamp_version.read_field(text, f) for f in stamp_version.FIELDS)
    assert stamp_version.stamp(text, have) == text


def test_check_mode_validates_without_writing(tmp_path):
    vf = tmp_path / "VERSION"
    vf.write_text(VERSION)
    script = os.path.join(os.path.dirname(__file__), "..", "stamp_version.py")

    def run(*args):
        return subprocess.run([sys.executable, script, "--check", *args, str(vf)]).returncode

    assert run() == 0
    assert run("0.2.0") == 0
    assert run("0.3.0") != 0
    assert run("0.3.0-beta.1") == 0  # a pre-release is checkable, but not written
    assert vf.read_text() == VERSION


def touch(path, data=b"x"):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


def test_collect_packs_sysbuild_images_and_skips_native(tmp_path):
    out = tmp_path / "tw"
    kbd = out / "nrf52840dk_nrf52840/zephyr/remappr-firmware/app/remappr/app.remappr.keyboard.nrf52840dk"
    touch(str(kbd / "remappr/zephyr/zephyr.signed.bin"))
    touch(str(kbd / "remappr/zephyr/zephyr.elf"))
    touch(str(kbd / "mcuboot/zephyr/zephyr.hex"))
    touch(str(kbd / "merged.hex"))
    sim = out / "native_sim/zephyr/remappr-firmware/app/remappr/app.remappr.keyboard.native_sim"
    touch(str(sim / "zephyr/zephyr.exe"))

    dest = tmp_path / "images"
    assert collect_images.collect(str(out), "remappr-0.2.0", str(dest)) == [
        "remappr-0.2.0-keyboard.nrf52840dk.zip"]
    zpath = dest / "remappr-0.2.0-keyboard.nrf52840dk.zip"
    assert sorted(zipfile.ZipFile(zpath).namelist()) == [
        "mcuboot.zephyr.hex", "merged.hex", "remappr.zephyr.signed.bin"]
    digest = hashlib.sha256(zpath.read_bytes()).hexdigest()
    assert (dest / "SHA256SUMS").read_text() == f"{digest}  remappr-0.2.0-keyboard.nrf52840dk.zip\n"


def test_collect_fails_with_nothing_to_ship(tmp_path):
    touch(str(tmp_path / "tw/native_sim/app.remappr.dongle.native_sim/zephyr/zephyr.exe"))
    with pytest.raises(ValueError, match="no flashable image"):
        collect_images.collect(str(tmp_path / "tw"), "remappr-0.2.0", str(tmp_path / "images"))
