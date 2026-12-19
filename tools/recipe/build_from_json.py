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


# The shield names in <root>/boards/shields, found the way Zephyr's
# scripts/list_shields.py finds them: {name: shield dir}.
def shields_in(root):
    import yaml
    found = {}
    shields = os.path.join(root, "boards", "shields")
    if not os.path.isdir(shields):
        return found
    for d in sorted(os.listdir(shields)):
        sd = os.path.join(shields, d)
        if not os.path.isdir(sd):
            continue
        yml = os.path.join(sd, "shield.yml")
        if os.path.isfile(yml):
            with open(yml) as f:
                data = yaml.safe_load(f) or {}
            for s in data.get("shields") or [data.get("shield") or {}]:
                if s.get("name"):
                    found[s["name"]] = sd
        elif os.path.isfile(os.path.join(sd, "Kconfig.shield")):
            for f in os.listdir(sd):
                if f.endswith(".overlay"):
                    found[f[:-len(".overlay")]] = sd
    return found


# The board roots Zephyr adds after -DBOARD_ROOT: every west module's
# board_root, and Zephyr's own. None when there is no west workspace.
def west_board_roots(cwd):
    import yaml
    try:
        out = subprocess.run(["west", "list", "-f", "{name} {abspath}"], check=False, cwd=cwd,
                             capture_output=True, text=True)
    except OSError:
        return None
    if out.returncode:
        return None
    roots = []
    for line in out.stdout.splitlines():
        name, path = line.split(" ", 1)
        if name == "zephyr":
            roots.append(path)
            continue
        yml = os.path.join(path, "zephyr", "module.yml")
        if os.path.isfile(yml):
            with open(yml) as f:
                br = ((yaml.safe_load(f) or {}).get("build") or {}).get("settings", {}).get("board_root")
            if br:
                roots.append(os.path.join(path, br))
    return roots


# Zephyr's shields.cmake keeps the last board root that has a shield name, and
# module roots come after -DBOARD_ROOT: a bundle shield named like one of
# theirs is silently built from their copy. Returns (name, their dir) clashes.
def shield_clashes(bundle, roots):
    ours = shields_in(bundle)
    clashes = []
    for root in roots:
        for name, sd in shields_in(root).items():
            if name in ours and os.path.realpath(sd) != os.path.realpath(ours[name]):
                clashes.append((name, sd))
    return clashes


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
    roots = west_board_roots(a.fw)
    if roots is None:
        print("build_from_json: no west workspace, shield name clash check skipped", file=sys.stderr)
    for name, sd in shield_clashes(os.path.dirname(os.path.abspath(path)), roots or []):
        sys.exit(f"build_from_json: the bundle's shield {name} is also in {sd}, and Zephyr "
                 "would build that copy instead. Give the device its own keyboard.id "
                 "(board-gen names the shield after it).")
    for cmd in cmds:
        print(shlex.join(cmd))
        if a.run:
            subprocess.run(cmd, check=True)


if __name__ == "__main__":
    main()
