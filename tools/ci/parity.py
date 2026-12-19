# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""JSON parity: a real-device scenario and its device.json build the same image.

  parity.py --boardgen <boardGen.js> --catalog <boards checkout> [--out DIR]
            [--cmake-arg -DX=Y ...] [scenario ...]
  parity.py --check

For each pair in tools/ci/parity.yaml: configures the scenario as twister does
(its snippets and extra_args) and the device.json through board-gen and
build_from_json.py, both with --cmake-only, then diffs every image's .config and
zephyr.dts. Differences the plan rules expected are dropped first: build paths,
the shield's name (the JSON copy is ci_-prefixed so Zephyr builds it, not the
catalog's own generated shield), the hardware hash, comments. Anything else
fails. --check only verifies that parity.yaml pairs or skips every hardware
scenario that names a shield and no test rig. Run inside a west workspace.
"""

import argparse
import difflib
import json
import os
import re
import shlex
import subprocess
import sys

import yaml

FW = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", ".."))
APP = os.path.join(FW, "app", "remappr")


def scenarios():
    with open(os.path.join(APP, "sample.yaml")) as f:
        return yaml.safe_load(f)["tests"]


def listed():
    with open(os.path.join(FW, "tools", "ci", "parity.yaml")) as f:
        return yaml.safe_load(f)


def args_of(t):
    ea = t.get("extra_args", [])
    return [ea] if isinstance(ea, str) else ea


def board_of(t):
    pa = t["platform_allow"]
    return pa if isinstance(pa, str) else pa[0]


def real_devices(tests):
    """Hardware scenarios that name a shield and no test rig."""
    return {n for n, t in tests.items()
            if "native_sim" not in board_of(t)
            and any("_SHIELD=" in a for a in args_of(t))
            and not any("tests/rigs" in a for a in args_of(t))}


def coverage_errors(tests, lst):
    paired = [p["scenario"] for p in lst["pairs"]]
    skipped = set(lst.get("skip") or {})
    errors = [f"{n}: in parity.yaml but not in sample.yaml" for n in paired + sorted(skipped) if n not in tests]
    errors += [f"{n}: paired and skipped" for n in paired if n in skipped]
    errors += [f"{n}: real-device scenario neither paired nor skipped in tools/ci/parity.yaml"
               for n in sorted(real_devices(tests) - set(paired) - skipped)]
    return errors


def run(cmd, log):
    os.makedirs(os.path.dirname(log), exist_ok=True)
    with open(log, "w") as f:
        rc = subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT, check=False).returncode
    if rc:
        with open(log) as f:
            tail = f.read()[-2000:]
        raise RuntimeError(f"{shlex.join(cmd[:8])} ... failed ({log}):\n{tail}")


def configure_scenario(name, t, out, extra):
    d = os.path.join(out, "scenario", name)
    cmd = ["west", "build", "-p", "always", "--cmake-only", "--sysbuild", "-b", board_of(t), "-d", d, APP]
    for s in t.get("required_snippets", []):
        cmd += ["-S", s]
    cmd += ["--"] + ["-D" + a.replace('"', "") for a in args_of(t)] + extra
    run(cmd, d + ".log")
    return d


def put(obj, dotted, value):
    *path, last = dotted.split(".")
    for k in path:
        obj = obj.setdefault(k, {})
    obj[last] = value


def configure_json(pair, boardgen, catalog, out, extra):
    name = pair["scenario"]
    with open(os.path.join(catalog, "devices", pair["device"], "device.json")) as f:
        dev = json.load(f)
    dev["keyboard"]["id"] = "ci_" + dev["keyboard"]["id"]
    for k, v in (pair.get("set") or {}).items():
        put(dev, k, v)
    work = os.path.join(out, "json", name)
    os.makedirs(work, exist_ok=True)
    src = os.path.join(work, "device.json")
    with open(src, "w") as f:
        json.dump(dev, f, indent=2)
    run(["node", boardgen, src, "--out", os.path.join(work, "bundle"), "--source", catalog,
         "--source-class", "official", "--fw", FW], os.path.join(work, "board-gen.log"))
    printed = subprocess.run([sys.executable, os.path.join(FW, "tools", "recipe", "build_from_json.py"),
                              os.path.join(work, "bundle"), "--out", os.path.join(work, "build"), "--fw", FW],
                             capture_output=True, text=True, check=True).stdout.strip().splitlines()
    if len(printed) != 1:
        raise RuntimeError(f"{name}: {len(printed)} images; parity compares one")
    cmd = shlex.split(printed[0])
    cmd.insert(cmd.index("--"), "--cmake-only")
    cmd += extra
    run(cmd, os.path.join(work, "build.log"))
    return os.path.join(work, "build", "main")


def config_lines(path):
    with open(path) as f:
        return sorted(line.rstrip() for line in f
                      if line.strip() and not line.startswith("#") and not line.startswith("CONFIG_SHIELD_"))


def dts_lines(path, build):
    with open(path) as f:
        text = f.read()
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.DOTALL)
    text = re.sub(r"\bhw-hash = \[[^\]]*\];", "hw-hash = <expected>;", text)
    text = text.replace(build, "<build>")
    return [line.rstrip() for line in text.splitlines() if line.strip()]


def images(build):
    return sorted(d for d in os.listdir(build) if os.path.isfile(os.path.join(build, d, "zephyr", ".config")))


def compare(a, b):
    """Differences between two configured builds, after the expected ones go."""
    out = []
    ia, ib = images(a), images(b)
    if ia != ib:
        out.append(f"images differ: scenario {ia}, JSON {ib}")
    for img in sorted(set(ia) & set(ib)):
        for label, read in ((".config", lambda p, _b: config_lines(p)), ("zephyr.dts", dts_lines)):
            fa = os.path.join(a, img, "zephyr", label)
            fb = os.path.join(b, img, "zephyr", label)
            diff = [line for line in difflib.unified_diff(read(fa, a), read(fb, b), "scenario", "json", lineterm="", n=0)
                    if line[:1] in "+-" and line[:3] not in ("+++", "---")]
            if diff:
                out.append(f"{img}/{label}:\n" + "\n".join("    " + line for line in diff))
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("pairs", nargs="*", help="scenario names (default: all pairs)")
    ap.add_argument("--check", action="store_true", help="only check parity.yaml against sample.yaml")
    ap.add_argument("--boardgen", help="board-gen CLI (dist/cli/boardGen.js)")
    ap.add_argument("--catalog", help="Remappr/boards checkout")
    ap.add_argument("--out", default="parity", help="work dir")
    ap.add_argument("--cmake-arg", action="append", default=[],
                    help="extra CMake argument for both builds (e.g. -DZEPHYR_MODULES=... in a worktree)")
    a = ap.parse_args(argv)
    tests, lst = scenarios(), listed()
    errors = coverage_errors(tests, lst)
    if errors or a.check:
        print("\n".join(errors) or "parity.yaml covers every real-device scenario")
        return 1 if errors else 0
    if not (a.boardgen and a.catalog):
        ap.error("--boardgen and --catalog are required to build")
    out = os.path.abspath(a.out)
    failed = 0
    for pair in lst["pairs"]:
        name = pair["scenario"]
        if a.pairs and name not in a.pairs:
            continue
        try:
            diff = compare(configure_scenario(name, tests[name], out, a.cmake_arg),
                           configure_json(pair, os.path.abspath(a.boardgen), os.path.abspath(a.catalog), out,
                                          a.cmake_arg))
        except (RuntimeError, subprocess.CalledProcessError) as e:
            diff = [str(e)]
        failed += bool(diff)
        print(f"{'FAIL' if diff else 'ok  '} {name} <- {pair['device']}")
        for d in diff:
            print("  " + d)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
