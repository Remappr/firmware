#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Refuse a keymap whose action parameters are out of range, or whose macro
calls form a cycle or nest deeper than the image plays.

The build runs this after devicetree (see the module CMakeLists.txt). It reads the
edtlib pickle, so importing it needs python-devicetree on PYTHONPATH.

    check_keymap.py --behaviors behaviors --edt <build>/zephyr/edt.pickle \
        --header lib/behavior/include/remappr/behavior_table.h --header lib/behavior/include/remappr/behavior.h
"""
from __future__ import annotations

import argparse
import pickle
import re
import sys
from dataclasses import dataclass
from pathlib import Path

import yaml
from gen_behaviors import FAMILIES, PARAM_MAX, Behavior, ManifestError, load_behaviors

COMMENT_RE = re.compile(r"/\*.*?\*/|//[^\n]*", re.DOTALL)
ENUM_RE = re.compile(r"\benum\s+\w+\s*\{(.*?)\}", re.DOTALL)
DEFINE_RE = re.compile(r"^\s*#define\s+(REMAPPR_\w+)\s+(\w+)\s*$", re.MULTILINE)
NUMBER_RE = re.compile(r"(0[xX][0-9a-fA-F]+|\d+)[uU]?\Z")
MACRO_SLOTS = "REMAPPR_BEHAVIOR_DYNMACRO_SLOTS"


@dataclass(frozen=True)
class Limits:
    constants: dict[str, int]
    layers: int
    macro_slots: int


def _number(text: str) -> int | None:
    match = NUMBER_RE.match(text.strip())
    return int(match.group(1), 0) if match else None


def _enum_values(body: str) -> dict[str, int]:
    values: dict[str, int] = {}
    following = 0
    for item in body.split(","):
        name, _, expression = item.strip().partition("=")
        if not name.strip():
            continue
        explicit = _number(expression) if expression else None
        value = following if explicit is None else explicit
        values[name.strip()] = value
        following = value + 1
    return values


def c_constants(text: str) -> dict[str, int]:
    """The enum values and simple #defines of a C header."""
    text = COMMENT_RE.sub("", text)
    values: dict[str, int] = {}
    for body in ENUM_RE.findall(text):
        values.update(_enum_values(body))
    for name, expression in DEFINE_RE.findall(text):
        value = values.get(expression, _number(expression))
        if value is not None:
            values[name] = value
    return values


def _layer_limit(_cells: dict, limits: Limits) -> tuple[int, str]:
    return limits.layers - 1, f"keymap has {limits.layers} layers"


def _slot_limit(_cells: dict, limits: Limits) -> tuple[int, str]:
    return limits.macro_slots - 1, f"device has {limits.macro_slots} macro slots"


def _mouse_limit(cells: dict, limits: Limits) -> tuple[int, str]:
    is_button = cells.get("param0", 0) == limits.constants["REMAPPR_MOUSE_KEY"]
    largest = limits.constants["REMAPPR_MBTN_LAST" if is_button else "REMAPPR_MDIR_LAST"]
    return largest, f"max {largest}"


DYNAMIC_LIMITS = {"layer": _layer_limit, "macro_slot": _slot_limit, "mouse_code": _mouse_limit}


def _limit(kind: str, cells: dict, limits: Limits) -> tuple[int, str]:
    if kind in DYNAMIC_LIMITS:
        return DYNAMIC_LIMITS[kind](cells, limits)
    fixed = PARAM_MAX[kind]
    largest = limits.constants[fixed] if isinstance(fixed, str) else fixed
    return largest, f"max {largest}"


def check_action(behavior: Behavior, token: str, where: str, cells: dict,
                 limits: Limits) -> list[str]:
    """One message per out-of-range parameter of one action."""
    errors = []
    for index, param in enumerate(behavior.params):
        value = cells.get(f"param{index}", 0)
        largest, detail = _limit(param["type"], cells, limits)
        if value > largest:
            errors.append(f"{where}: &{token} {param['name']} {value} is out of range ({detail})")
    return errors


def _composite_actions(edt):
    for node in edt.compat2okay.get("remappr,multitap", []):
        for index, entry in enumerate(node.props["steps"].val):
            yield f"{node.name} step {index}", entry
    for node in edt.compat2okay.get("remappr,modswap", []):
        for prop in ("normal", "swapped"):
            yield f"{node.name} {prop}", node.props[prop].val[0]


def built_behaviors(dotconfig: str, behaviors: list[Behavior]) -> set[str]:
    """The engine behaviors an image's .config builds: chosen, and family on."""
    on = set(re.findall(r"^CONFIG_(\w+)=y$", dotconfig, re.MULTILINE))
    return {b.name for b in behaviors if b.target is None
            and f"REMAPPR_BH_{b.name.upper()}" in on
            and (FAMILIES[b.family] is None or f"REMAPPR_BEHAVIOR_{FAMILIES[b.family]}" in on)}


def _check_entry(entry, where: str, by_id: dict, limits: Limits,
                 built: set[str] | None) -> list[str]:
    token = entry.controller
    behavior = by_id.get(token.props["bh-type"].val)
    if behavior is None:
        return [f"{where}: &{token.name} has unknown behavior id {token.props['bh-type'].val}"]
    engine = behavior.target or behavior.name
    if built is not None and engine not in built:
        return [(f"{where}: &{token.name} is not built in this image "
                f"(set CONFIG_REMAPPR_BH_{engine.upper()}=y)")]
    return check_action(behavior, token.name, where, entry.data, limits)


def check_edt(edt, behaviors: list[Behavior], constants: dict, macro_slots: int,
              built: set[str] | None = None) -> list[str]:
    """Check every layer action and every action inside a composite. With
    @p built, also refuse an action whose behavior the image does not build."""
    layers = edt.compat2okay.get("remappr,keymap-layer", [])
    if not layers:
        return []
    by_id = {behavior.id: behavior for behavior in behaviors}
    limits = Limits(constants, layers[0].parent.props["max-layers"].val, macro_slots)
    errors = []
    for layer in layers:
        for position, entry in enumerate(layer.props["actions"].val):
            errors += _check_entry(entry, f"{layer.name} position {position}", by_id,
                                   limits, built)
    for where, entry in _composite_actions(edt):
        errors += _check_entry(entry, where, by_id, limits, built)
    return errors


CALL_TARGETS = {"remappr,macro", "remappr,type"}


class _Cycle(Exception):
    def __init__(self, chain):
        super().__init__()
        self.chain = chain


def _calls(node) -> list:
    """The macro and type nodes a macro node's steps call (a <&macro_x> step)."""
    steps = node.props.get("steps")
    return [entry.controller for entry in (steps.val if steps else [])
            if entry is not None and CALL_TARGETS & set(entry.controller.compats)]


def _nested_calls(node, chain: list, memo: dict) -> int:
    """The longest chain of calls below @p node: a macro calling one that calls
    none is 1. Raises _Cycle when a macro reaches itself."""
    if any(link is node for link in chain):
        raise _Cycle(chain[next(i for i, link in enumerate(chain) if link is node):] + [node])
    if id(node) not in memo:
        memo[id(node)] = max((1 + _nested_calls(target, chain + [node], memo)
                              for target in _calls(node)), default=0)
    return memo[id(node)]


def check_macro_calls(edt, depth: int) -> list[str]:
    """Refuse a macro call cycle, or a macro nesting more than @p depth calls
    (CONFIG_REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH; 0 = calls built out)."""
    memo: dict = {}
    errors = []
    for node in edt.compat2okay.get("remappr,macro", []):
        try:
            nested = _nested_calls(node, [], memo)
        except _Cycle as cycle:
            return [(f"{node.name}: macro calls form a cycle "
                    f"({' -> '.join(link.name for link in cycle.chain)})")]
        if nested > depth:
            errors.append(f"{node.name}: macro nests {nested} calls, the image plays {depth} "
                          f"(CONFIG_REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH)")
    return errors


def run(args: argparse.Namespace) -> list[str]:
    constants: dict[str, int] = {}
    for header in args.header:
        constants.update(c_constants(Path(header).read_text(encoding="utf-8")))
    with open(args.edt, "rb") as stream:
        edt = pickle.load(stream)
    slots = args.macro_slots if args.macro_slots is not None else constants[MACRO_SLOTS]
    behaviors = load_behaviors(Path(args.behaviors))
    built = None
    if args.dotconfig:
        built = built_behaviors(Path(args.dotconfig).read_text(encoding="utf-8"), behaviors)
    return (check_edt(edt, behaviors, constants, slots, built)
            + check_macro_calls(edt, args.macro_call_depth))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("--behaviors", required=True, help="the behaviors/ folder")
    parser.add_argument("--edt", required=True, help="edt.pickle from the devicetree step")
    parser.add_argument("--header", action="append", required=True, help="C header with limits")
    parser.add_argument("--macro-slots", type=int, help="CONFIG value, when the image sets it")
    parser.add_argument("--macro-call-depth", type=int, default=0,
                        help="CONFIG value; unset (macros built out) = no calls")
    parser.add_argument("--dotconfig", help="the image's .config: refuse behaviors it does not build")
    try:
        errors = run(parser.parse_args())
    except (ManifestError, OSError, KeyError, yaml.YAMLError) as error:
        print(f"keymap check error: {error!r}", file=sys.stderr)
        return 1
    for error in errors:
        print(error, file=sys.stderr)
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
