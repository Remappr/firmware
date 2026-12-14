#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""C2 devicetree check (docs/boards-and-config-plan.md 6.2).

  check_edt.py --edt <build>/zephyr/edt.pickle (--device device.json | --expect expect.json)

Loads Zephyr's edt.pickle with edtlib (no zephyr.dts text parsing) and checks it
holds what the device declares. Prints a checklist, exits 1 on any FAIL.

expect.json (all keys optional; a device.json may carry the same object under
"expect", otherwise a best-effort set is derived from it, see expect_from_device):
  {"config_slots": true,          # config_a_partition + config_b_partition labels
   "safe_boot": true,             # /aliases safe-boot resolves to a node
   "fw_update": true,             # /fw-update node with >= 1 route (or a list of route node names)
   "status_leds": 1,              # at least N remappr,status-led nodes
   "matrix": {"rows": 4, "cols": 4},
   "compatibles": {"worldsemi,ws2812-spi": 1},   # exact node counts
   "forbid_files": ["regex"]}     # no node defined in a matching file (bench leak)

Leak check: edtlib only records the file that *defines* a node, so an overlay that
merely edits an existing node is not seen (shortcut: node-level only).
"""
import argparse
import json
import os
import pickle
import re
import sys

ZEPHYR = os.environ.get("ZEPHYR_BASE") or "/home/wolffyx/Projects/remappr-ws/zephyr"
sys.path.insert(0, os.path.join(ZEPHYR, "scripts", "dts", "python-devicetree", "src"))

# Bench-rig files that must not shape a product build (plan F1/F2).
BENCH_FILES = [r"/app/remappr/boards/[^/]*\.overlay$", r"/tests/rigs/",
               r"/snippets/remappr-(ble|radio-spi|node-bus-main|onboard-btn)/"]


def load(path):
    with open(path, "rb") as f:
        return pickle.load(f)


def expect_from_device(dev):
    """Best-effort: an explicit "expect" wins, else read common device.json fields."""
    if "expect" in dev:
        return dev["expect"]
    board = dev.get("board", dev)
    exp = {"config_slots": board.get("configStore", True) is not False,
           "safe_boot": board.get("safeBoot", True) is not False,
           "forbid_files": BENCH_FILES}
    if board.get("update") is not None:
        exp["fw_update"] = True
    m = board.get("matrix")
    if isinstance(m, dict) and "rows" in m and "cols" in m:
        # A device JSON lists the pins; an expect.json gives the counts.
        n = [len(v) if isinstance(v, list) else v for v in (m["rows"], m["cols"])]
        exp["matrix"] = {"rows": n[0], "cols": n[1]}
    return exp


def alias_target(edt, name):
    node = edt.get_node("/aliases")
    prop = node._node.props.get(name)  # edtlib keeps no props for binding-less nodes
    return prop.to_path().path if prop else None


def run_checks(edt, exp):
    res = []

    def chk(name, ok, detail=""):
        res.append((name, bool(ok), detail))

    nodes = list(edt.nodes)
    if exp.get("config_slots"):
        for lbl in ("config_a_partition", "config_b_partition"):
            chk(lbl, lbl in edt.label2node)
    if exp.get("safe_boot"):
        t = alias_target(edt, "safe-boot")
        chk("safe-boot alias", t, t or "missing")
    fu = exp.get("fw_update")
    if fu:
        try:
            n = edt.get_node("/fw-update")
            routes = [r.name for r in n.props["routes"].val]
        except Exception:
            routes = []
        chk("fw-update route", routes, ",".join(routes) or "no /fw-update or empty routes")
        if isinstance(fu, list):
            for r in fu:
                chk(f"route {r}", r in routes)
    if "status_leds" in exp:
        c = sum("remappr,status-led" in n.compats for n in nodes)
        chk(f"status-led >= {exp['status_leds']}", c >= exp["status_leds"], f"found {c}")
    if "matrix" in exp:
        ms = [n for n in nodes if "remappr,kbd-matrix" in n.compats]
        if len(ms) != 1:
            chk("kbd-matrix", False, f"{len(ms)} nodes")
        else:
            got = (len(ms[0].props["row-gpios"].val), len(ms[0].props["col-gpios"].val))
            want = (exp["matrix"]["rows"], exp["matrix"]["cols"])
            chk(f"matrix {want[0]}x{want[1]}", got == want, f"got {got[0]}x{got[1]}")
    for comp, want in exp.get("compatibles", {}).items():
        c = sum(comp in n.compats for n in nodes)
        chk(f"{comp} x{want}", c == want, f"found {c}")
    pats = [re.compile(p) for p in exp.get("forbid_files", [])]
    if pats:
        bad = sorted({f"{n.path} <- {n.filename}" for n in nodes
                      if n.filename and any(p.search(n.filename) for p in pats)})
        chk("no bench-rig nodes", not bad, "; ".join(bad[:5]))
    return res


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--edt", required=True)
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--device")
    g.add_argument("--expect")
    a = ap.parse_args(argv)
    with open(a.device or a.expect) as f:
        doc = json.load(f)
    exp = expect_from_device(doc) if a.device else doc
    res = run_checks(load(a.edt), exp)
    for name, ok, detail in res:
        print(f"[{'PASS' if ok else 'FAIL'}] {name}" + (f"  ({detail})" if detail else ""))
    fails = sum(not ok for _, ok, _ in res)
    print(f"{len(res) - fails}/{len(res)} passed")
    return 1 if fails or not res else 0


if __name__ == "__main__":
    sys.exit(main())
