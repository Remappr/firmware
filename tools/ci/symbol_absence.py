#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Fail an image that keeps the code of a feature its config turned off.

    twister -T app --all --build-only -O twister-hw
    tools/ci/symbol_absence.py twister-hw

Invariant 1 of docs/plans/universal-device-model.md: a feature a preset does not use
adds no code. Each rule in tools/ci/symbol_rules.txt names a Kconfig symbol and
a regex over ELF symbol names; in every Remappr app image whose .config does
not set that Kconfig symbol, no ELF symbol may match the regex. The images are
found under the twister output (each zephyr/zephyr.elf with a .config that sets
CONFIG_REMAPPR, so MCUboot and other sysbuild images are skipped). Exits 1 on
any hit and lists them.
"""

import argparse
import os
import re
import sys

from elftools.elf.elffile import ELFFile
from elftools.elf.sections import SymbolTableSection

RULES = os.path.join(os.path.dirname(os.path.abspath(__file__)), "symbol_rules.txt")


def load_rules(path):
    """[(kconfig, compiled regex)] from 'CONFIG_X <regex>' lines; # comments."""
    rules = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            kconfig, regex = line.split(None, 1)
            rules.append((kconfig, re.compile(regex)))
    return rules


def enabled(config_path):
    """The CONFIG_ symbols a .config sets (=y, =m, or a value)."""
    on = set()
    with open(config_path, encoding="utf-8") as f:
        for line in f:
            if line.startswith("CONFIG_") and "=" in line:
                name, value = line.strip().split("=", 1)
                if value != "n":
                    on.add(name)
    return on


def symbols(elf_path):
    with open(elf_path, "rb") as f:
        elf = ELFFile(f)
        names = set()
        for sec in elf.iter_sections():
            if isinstance(sec, SymbolTableSection):
                names.update(s.name for s in sec.iter_symbols() if s.name)
        return names


def images(root):
    """(build dir, .config path, elf path) of every Remappr app image."""
    for dirpath, _dirs, files in os.walk(root):
        if os.path.basename(dirpath) != "zephyr" or "zephyr.elf" not in files:
            continue
        config = os.path.join(dirpath, ".config")
        if os.path.exists(config) and "CONFIG_REMAPPR" in enabled(config):
            yield dirpath, config, os.path.join(dirpath, "zephyr.elf")


def check(root, rules):
    hits, count = [], 0
    for build, config, elf in sorted(images(root)):
        count += 1
        on = enabled(config)
        names = None
        for kconfig, regex in rules:
            if kconfig in on:
                continue
            names = names if names is not None else symbols(elf)
            found = sorted(n for n in names if regex.search(n))
            if found:
                shown = ", ".join(found[:5]) + (" …" if len(found) > 5 else "")
                hits.append(f"{os.path.relpath(build, root)}: {kconfig} off, yet {shown}")
    return count, hits


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("root", help="twister output directory (or any build tree)")
    ap.add_argument("--rules", default=RULES)
    args = ap.parse_args()

    count, hits = check(args.root, load_rules(args.rules))
    if count == 0:
        print(f"symbol_absence: no Remappr image under {args.root}", file=sys.stderr)
        return 1
    if hits:
        print(f"symbol_absence: {len(hits)} feature(s) left code behind:")
        print("\n".join(f"- {h}" for h in hits))
        return 1
    print(f"symbol_absence: {count} images clean")
    return 0


if __name__ == "__main__":
    sys.exit(main())
