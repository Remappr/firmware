#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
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

With --budget tools/ci/size_budget.json each hardware image must stay within its
ROM/RAM budget (invariant 1 of docs/plans/universal-device-model.md: the single app
must not grow any image). An image over budget, or one with no budget yet, fails
the run. After a deliberate growth, rewrite the budget from a full run:

    tools/ci/size_report.py twister-hw/twister.json --write-budget tools/ci/size_budget.json

A budget is the measured size plus a slack (ROM 1 KiB, RAM 256 B), rounded up to
that slack: build paths end up in the image as strings, so a CI build is a few
bytes off a local one.
"""

import argparse
import json
import sys

# Slack over the measured size, in bytes; the budget is rounded up to it.
SLACK = {"used_rom": 1024, "used_ram": 256}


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


def budget_key(key):
    return f"{key[0]}@{key[1]}"


def sized(suites):
    """The hardware images that built and have a size."""
    return {
        k: s for k, s in suites.items()
        if not k[1].startswith("native_sim") and s.get("used_rom") is not None
    }


def write_budget(suites, path):
    out = {}
    for key, s in sorted(sized(suites).items()):
        out[budget_key(key)] = {
            f: (s[f] + SLACK[f] + SLACK[f] - 1) // SLACK[f] * SLACK[f] for f in SLACK
        }
    with open(path, "w", encoding="utf-8") as f:
        json.dump(out, f, indent=1, sort_keys=True)
        f.write("\n")


def over_budget(suites, path):
    """Lines naming each image over its budget or without one."""
    with open(path, encoding="utf-8") as f:
        budget = json.load(f)
    bad = []
    for key, s in sorted(sized(suites).items()):
        b = budget.get(budget_key(key))
        if b is None:
            bad.append(f"`{budget_key(key)}`: no budget")
            continue
        for f, label in (("used_rom", "ROM"), ("used_ram", "RAM")):
            if s[f] > b[f]:
                bad.append(f"`{budget_key(key)}`: {label} {s[f]} > budget {b[f]} (+{s[f] - b[f]})")
    return bad


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("twister_json")
    ap.add_argument("--baseline", help="an earlier twister.json to compare against")
    ap.add_argument("--budget", help="fail an image over its ROM/RAM budget (JSON)")
    ap.add_argument("--write-budget", help="write the budget JSON from this run and exit")
    args = ap.parse_args()

    suites = load(args.twister_json)
    if args.write_budget:
        write_budget(suites, args.write_budget)
        return 0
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
    bad = over_budget(suites, args.budget) if args.budget else []
    if bad:
        print("\n**Over budget** (rewrite with --write-budget after a deliberate growth):\n")
        print("\n".join(f"- {b}" for b in bad))
    return 1 if failed or bad else 0


if __name__ == "__main__":
    sys.exit(main())
