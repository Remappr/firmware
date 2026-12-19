# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
import os
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import build_from_json as b


def test_one_image_with_the_known_traps():
    recipe = {"format": 1, "images": [{
        "name": "main", "app": "app/remappr", "board": "nucleo_u5a5zj_q/stm32u5a5xx",
        "preset": "keyboard", "shield": "my_kbd", "snippets": ["remappr-radio-spi"],
        "extraConf": ["extra.conf"], "sysbuild": {"REMAPPR_MCUBOOT": "y"},
        "flashmap": "memory.overlay"}]}
    (cmd,) = b.commands(recipe, "/bundle", "/fw", "out")
    assert cmd == [
        "west", "build", "-p", "always", "--sysbuild", "-b", "nucleo_u5a5zj_q/stm32u5a5xx",
        "-d", "out/main", "/fw/app/remappr", "--",
        "-DFILE_SUFFIX=keyboard", "-DBOARD_ROOT=/bundle", "-Dremappr_SHIELD=my_kbd",
        "-Dremappr_SNIPPET=remappr-radio-spi",
        "-Dremappr_EXTRA_CONF_FILE=/bundle/extra.conf",
        "-DREMAPPR_FLASHMAP=/bundle/memory.overlay", "-DSB_CONFIG_REMAPPR_MCUBOOT=y"]


def test_unknown_format_refused():
    with pytest.raises(ValueError):
        b.commands({"format": 2, "images": []}, "/b", "/fw", "o")


def test_sysbuild_strings_are_quoted():
    recipe = {"format": 1, "images": [{
        "name": "main", "app": "app/remappr", "board": "b", "preset": "keyboard",
        "sysbuild": {"REMAPPR_HW_ID": "acme/pad/main@2", "REMAPPR_HW_HASH": "0011223344556677",
                     "REMAPPR_MCUBOOT": "n", "SOME_INT": 3,
                     "ALREADY": '"q"'}}]}
    (cmd,) = b.commands(recipe, "/bundle", "/fw", "out")
    assert [a for a in cmd if a.startswith("-DSB_CONFIG_")] == [
        '-DSB_CONFIG_ALREADY="q"', '-DSB_CONFIG_REMAPPR_HW_HASH="0011223344556677"',
        '-DSB_CONFIG_REMAPPR_HW_ID="acme/pad/main@2"', "-DSB_CONFIG_REMAPPR_MCUBOOT=n",
        "-DSB_CONFIG_SOME_INT=3"]


def test_snippets_are_one_image_scoped_list():
    recipe = {"format": 1, "images": [{
        "name": "main", "app": "app/remappr", "board": "b", "preset": "keyboard",
        "snippets": ["remappr-radio-local", "remappr-esb-peer"]}]}
    (cmd,) = b.commands(recipe, "/bundle", "/fw", "out")
    assert "-S" not in cmd
    assert "-Dremappr_SNIPPET=remappr-radio-local;remappr-esb-peer" in cmd


def _shield(root, name, files=("Kconfig.shield",)):
    d = os.path.join(root, "boards", "shields", name)
    os.makedirs(d)
    for f in files + (f"{name}.overlay",):
        open(os.path.join(d, f), "w").close()
    return d


def test_bundle_shield_named_like_a_module_shield_clashes(tmp_path):
    bundle, module = str(tmp_path / "bundle"), str(tmp_path / "module")
    _shield(bundle, "remappr_radio_nrf")
    _shield(bundle, "mine")
    theirs = _shield(module, "remappr_radio_nrf")
    _shield(module, "other")
    assert b.shield_clashes(bundle, [module]) == [("remappr_radio_nrf", theirs)]


def test_shield_yml_names_and_the_bundle_itself_as_a_root(tmp_path):
    bundle, module = str(tmp_path / "bundle"), str(tmp_path / "module")
    _shield(bundle, "kbd")
    d = os.path.join(module, "boards", "shields", "x")
    os.makedirs(d)
    with open(os.path.join(d, "shield.yml"), "w") as f:
        f.write("shields:\n  - name: kbd\n  - name: kbd_right\n")
    assert b.shield_clashes(bundle, [bundle]) == []
    assert b.shield_clashes(bundle, [module]) == [("kbd", d)]


def test_release_adds_the_snippet_last_and_the_key():
    recipe = {"format": 1, "images": [{"name": "main", "app": "app/remappr", "board": "b",
                                       "preset": "keyboard", "snippets": ["remappr-ble"]}]}
    (cmd,) = b.commands(recipe, "/bundle", "/fw", "out", release=True, signing_key="/k/key.pem")
    assert "-Dremappr_SNIPPET=remappr-ble;remappr-release" in cmd
    assert '-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE="/k/key.pem"' in cmd
    (cmd,) = b.commands(recipe, "/bundle", "/fw", "out")
    assert not any("release" in c or "SIGNATURE" in c for c in cmd)
