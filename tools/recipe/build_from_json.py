# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Build a device from the recipe board-gen writes (build.json, track J1).

  build_from_json.py <bundle dir or build.json> [--out DIR] [--fw DIR] [--run]
                     [--release [--signing-key PEM]]

The bundle is board-gen's output: build.json beside boards/shields/<shield>/.
Prints one `west build` command per image (or runs them with --run). The traps
live here once: the shield and the snippets are image-scoped (-D<image>_SHIELD,
-D<image>_SNIPPET: `-S` would apply a snippet to MCUboot too), and the bundle is
a BOARD_ROOT so Zephyr finds its shield.

--release adds the remappr-release snippet to every image, last so its settings
win. Its configure-time checks refuse MCUboot's published dev key: give your own
with --signing-key (devices without MCUboot need none).

build.json (format 1):
  {"format": 1, "images": [{"name": "main", "app": "app/remappr",
    "board": "<Zephyr board target>", "preset": "<FILE_SUFFIX>",
    "shield": "<shield>", "snippets": [...], "extraConf": [...],
    "sysbuild": {"<SB_CONFIG_ name without prefix>": "y" | "n" | <int> | "<string>"},
    "flashmap": "<memory map overlay, relative to the bundle>"}]}
"""

import argparse
import json
import os
import shlex
import subprocess
import sys

FW = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", ".."))


# Kconfig takes a string symbol (SB_CONFIG_REMAPPR_HW_ID, _HW_HASH) only
# quoted. A JSON string is one unless it is y/n (a bool) or already quoted; a
# JSON number is an int. A hw hash can be all digits, so a string never counts
# as a number.
def sb_value(v):
    if not isinstance(v, str):
        return str(v)
    if v in ("y", "n") or (len(v) >= 2 and v[0] == v[-1] == '"'):
        return v
    return f'"{v}"'


def commands(recipe, bundle, fw, out, release=False, signing_key=None):
    if recipe.get("format") != 1:
        raise ValueError(f"build.json format {recipe.get('format')}, this tool reads 1")
    cmds = []
    for img in recipe["images"]:
        app_dir = os.path.join(fw, img["app"])
        image = os.path.basename(img["app"])
        cmd = ["west", "build", "-p", "always", "--sysbuild", "-b", img["board"],
               "-d", os.path.join(out, img["name"]), app_dir]
        cmd += ["--", f"-DFILE_SUFFIX={img['preset']}", f"-DBOARD_ROOT={bundle}"]
        if img.get("shield"):
            cmd.append(f"-D{image}_SHIELD={img['shield']}")
        snippets = img.get("snippets", []) + (["remappr-release"] if release else [])
        if snippets:
            cmd.append(f"-D{image}_SNIPPET={';'.join(snippets)}")
        if img.get("extraConf"):
            confs = ";".join(os.path.join(bundle, c) for c in img["extraConf"])
            cmd.append(f"-D{image}_EXTRA_CONF_FILE={confs}")
        if img.get("flashmap"):
            cmd.append(f"-DREMAPPR_FLASHMAP={os.path.join(bundle, img['flashmap'])}")
        for k, v in sorted(img.get("sysbuild", {}).items()):
            cmd.append(f"-DSB_CONFIG_{k}={sb_value(v)}")
        if signing_key:
            cmd.append(f"-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE={sb_value(os.path.abspath(signing_key))}")
        cmds.append(cmd)
    return cmds


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("recipe", help="bundle dir (holding build.json) or build.json")
    ap.add_argument("--out", default="build", help="build dir root (one subdir per image)")
    ap.add_argument("--fw", default=FW, help="firmware tree (default: this one)")
    ap.add_argument("--run", action="store_true", help="run the builds")
    ap.add_argument("--release", action="store_true", help="release build (remappr-release snippet)")
    ap.add_argument("--signing-key", help="MCUboot signing key (PEM) for a release build")
    a = ap.parse_args(argv)
    if a.signing_key and not a.release:
        ap.error("--signing-key goes with --release")
    path = os.path.join(a.recipe, "build.json") if os.path.isdir(a.recipe) else a.recipe
    with open(path) as f:
        recipe = json.load(f)
    try:
        cmds = commands(recipe, os.path.abspath(os.path.dirname(path)), a.fw, a.out,
                        a.release, a.signing_key)
    except (ValueError, KeyError) as e:
        sys.exit(f"build_from_json: {e}")
    for cmd in cmds:
        print(shlex.join(cmd))
        if a.run:
            subprocess.run(cmd, check=True)


if __name__ == "__main__":
    main()
