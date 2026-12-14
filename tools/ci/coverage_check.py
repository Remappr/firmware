# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Track J1 coverage check (docs/plans/firmware-update-plan.md): no Zephyr SDK.

Usage: coverage_check.py [<firmware tree>]

Fails when a binding in dts/bindings/, or a compatible used by an overlay,
snippet, shield, board file or catalog entry, has no entry in dts/coverage.yaml,
or an entry has an unknown kind or emitter. Entries nothing uses any more are
reported, not failed: board-gen may emit an upstream compatible no bench file
uses.
"""

import os
import re
import sys

import yaml

KINDS = {"hardware", "default-keymap", "catalog", "build", "plumbing", "bench-only"}
EMITTER = re.compile(r"^(board-gen|none|todo J[1-6])$")
COMPAT = re.compile(r'compatible\s*=\s*((?:"[^"]+"\s*,?\s*)+);')
SCAN = ("app", "boards", "snippets", "dts/remappr")
EXTS = (".overlay", ".dts", ".dtsi")


def used(root):
    """compatible -> first file that uses it."""
    out = {}
    for top in SCAN:
        for dirpath, _dirs, files in os.walk(os.path.join(root, top)):
            for f in files:
                if not f.endswith(EXTS):
                    continue
                path = os.path.join(dirpath, f)
                with open(path, errors="replace") as fh:
                    for m in COMPAT.finditer(fh.read()):
                        for c in re.findall(r'"([^"]+)"', m.group(1)):
                            out.setdefault(c, os.path.relpath(path, root))
    return out


def bindings(root):
    out = {}
    bdir = os.path.join(root, "dts", "bindings")
    for dirpath, _dirs, files in os.walk(bdir):
        for f in files:
            if f.endswith(".yaml"):
                with open(os.path.join(dirpath, f)) as fh:
                    c = (yaml.safe_load(fh) or {}).get("compatible")
                if c:
                    out[c] = os.path.relpath(os.path.join(dirpath, f), root)
    return out


def check(root):
    """Returns (errors, notes)."""
    with open(os.path.join(root, "dts", "coverage.yaml")) as f:
        cov = yaml.safe_load(f)
    errors, notes = [], []
    for c, e in cov.items():
        if not isinstance(e, dict) or e.get("kind") not in KINDS:
            errors.append(f"{c}: kind must be one of {sorted(KINDS)}")
        elif not EMITTER.match(str(e.get("emitter", ""))):
            errors.append(f"{c}: emitter must be board-gen, none or todo J<n>")
        elif e["kind"] == "hardware" and e["emitter"] == "none":
            errors.append(f"{c}: a hardware entry needs board-gen or todo J<n>")
    need = {**used(root), **bindings(root)}
    for c, where in sorted(need.items()):
        if c not in cov:
            errors.append(f"{c} ({where}) is not in dts/coverage.yaml")
    for c in sorted(set(cov) - set(need)):
        notes.append(f"{c}: listed, used by no file here")
    return errors, notes


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "..")
    errors, notes = check(os.path.normpath(root))
    for n in notes:
        print(f"note: {n}")
    for e in errors:
        print(f"error: {e}")
    sys.exit(1 if errors else 0)


if __name__ == "__main__":
    main()
