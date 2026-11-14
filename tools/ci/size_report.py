#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Per-preset ROM/RAM table from a twister run.

    twister -T app --all --build-only --enable-size-report -O twister-hw
    tools/ci/size_report.py twister-hw/twister.json >> "$GITHUB_STEP_SUMMARY"

Prints a Markdown table (one row per scenario and platform, sorted) of the
application image's ROM and RAM as twister measured them from the ELF. With
--baseline OLD.json it adds the change against an earlier run, so a PR that
grows an image shows by how much. native_sim images (no target size) are left
out unless they failed; a failed build is listed without numbers. Exits 1 when
any scenario failed or errored, so the step fails too while the summary still
shows what did build.
"""

import argparse
import json
import sys


def load(path):
    """{(scenario, platform): suite} from a twister.json."""
    with open(path, encoding="utf-8") as f:
        suites = json.load(f).get("testsuites", [])
    return {(s["name"], s["platform"]): s for s in suites}


def kib(n):
    return f"{n / 1024:.1f}"


def delta(now, old):
    if now is None or old is None or now == old:
        return ""
    return f" ({'+' if now > old else ''}{now - old})"


def row(key, s, base):
    name, platform = key
    rom, ram = s.get("used_rom"), s.get("used_ram")
    old = base.get(key, {})
    # Twister calls a build_only scenario that built "not run".
    status = {"not run": "built"}.get(s.get("status"), s.get("status", "?"))
    if rom is None:
        return f"| `{name}` | {platform} | – | – | {status} |"
    return (
        f"| `{name}` | {platform} | {kib(rom)}{delta(rom, old.get('used_rom'))} "
        f"| {kib(ram)}{delta(ram, old.get('used_ram'))} | {status} |"
    )


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("twister_json")
    ap.add_argument("--baseline", help="an earlier twister.json to compare against")
    args = ap.parse_args()

    suites = load(args.twister_json)
    base = load(args.baseline) if args.baseline else {}

    print("### Firmware image sizes (KiB; change in bytes)\n")
    print("| Scenario | Platform | ROM | RAM | Status |")
    print("|---|---|---:|---:|---|")
    for key in sorted(suites):
        s = suites[key]
        if key[1].startswith("native_sim") and s.get("status") not in ("failed", "error"):
            continue
        print(row(key, s, base))

    failed = sorted(
        f"{n} on {p}" for (n, p), s in suites.items() if s.get("status") in ("failed", "error")
    )
    if failed:
        print("\n**Failed:** " + ", ".join(failed))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
