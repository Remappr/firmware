#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate the firmware's behavior mirrors from behaviors/<name>/behavior.yaml.

Each behavior is one folder. The build runs this before devicetree (see
modules/modules.cmake) and writes the C enum, the devicetree IDs and tokens, and
the family gate, so none of them can drift from the manifest.

    gen_behaviors.py --behaviors behaviors --out <build>/remappr_behaviors
    gen_behaviors.py --behaviors behaviors --check-lock
    gen_behaviors.py --behaviors behaviors --write-lock
"""
from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass
from pathlib import Path

import yaml

CORE_ID_MAX = 0x7F  # 0x80..0xBF is the devicetree-only alias band
PRODUCT_ID_FIRST = 0xC0
PRODUCT_ID_LAST = 0xFE
MAX_PARAMS = 2
LOCK_FILE = "ids.lock"

# Family -> REMAPPR_BEHAVIOR_HAS_<x>; core behaviors are always present.
FAMILIES = {
    "core": None,
    "tap_hold": "TAP_HOLD",
    "combos": "COMBOS",
    "macros": "MACROS",
    "sequences": "SEQUENCES",
    "unicode": "UNICODE",
    "conditionals": "CONDITIONALS",
    "key_overrides": "KEY_OVERRIDES",
}
CATEGORIES = frozenset({
    "keys", "layers", "tap_hold", "composite", "macros", "pointer", "media",
    "lighting", "connectivity", "system", "text",
})
PARAM_TYPES = frozenset({
    "key", "mods", "layer", "ms", "macro_slot", "codepoint", "consumer_usage",
    "sysctrl_usage", "system_action", "lock_action", "output_action", "mouse_op",
    "mouse_code", "lighting_action", "lighting_target",
})
SLOTS = frozenset({"tap", "hold"})
DEVICE_TYPES = frozenset({"keyboard", "mouse", "joystick"})
OUTPUTS = frozenset({"keyboard", "pointer", "consumer", "sysctrl", "lighting"})

REQUIRED_FIELDS = frozenset({
    "name", "id", "const", "family", "category", "summary", "params",
    "recommended_for", "requires",
})
OPTIONAL_FIELDS = frozenset({"token"})
PARAM_FIELDS = frozenset({"name", "type", "slot"})
CONST_RE = re.compile(r"[A-Z][A-Z0-9_]*\Z")
NAME_RE = re.compile(r"[a-z][a-z0-9_]*\Z")


class ManifestError(Exception):
    """A behavior manifest or the ID lock is invalid."""


@dataclass(frozen=True)
class Behavior:
    name: str
    id: int
    const: str
    family: str
    category: str
    summary: str
    params: tuple[dict, ...]
    recommended_for: tuple[str, ...]
    requires: tuple[str, ...]
    token: bool


def _require(ok: bool, where: str, message: str) -> None:
    if not ok:
        raise ManifestError(f"{where}: {message}")


def _check_subset(values: list, allowed: frozenset, where: str, field: str) -> None:
    _require(isinstance(values, list), where, f"{field} must be a list")
    unknown = sorted(str(v) for v in values if v not in allowed)
    _require(not unknown, where, f"unknown {field}: {', '.join(unknown)}")


def _check_params(params: list, where: str) -> None:
    _require(isinstance(params, list), where, "params must be a list")
    _require(len(params) <= MAX_PARAMS, where, f"at most {MAX_PARAMS} params")
    for param in params:
        _require(isinstance(param, dict), where, "each param must be a mapping")
        _require(set(param) == PARAM_FIELDS, where, "a param needs name, type and slot")
        _require(param["type"] in PARAM_TYPES, where, f"unknown param type {param['type']}")
        _require(param["slot"] in SLOTS, where, f"unknown param slot {param['slot']}")
    slots = [param["slot"] for param in params]
    _require(len(slots) == len(set(slots)), where, "two params use the same slot")


def _check_fields(raw: dict, where: str) -> None:
    _require(isinstance(raw, dict), where, "manifest must be a mapping")
    missing = sorted(REQUIRED_FIELDS - set(raw))
    _require(not missing, where, f"missing fields: {', '.join(missing)}")
    unknown = sorted(set(raw) - REQUIRED_FIELDS - OPTIONAL_FIELDS)
    _require(not unknown, where, f"unknown fields: {', '.join(unknown)}")


def _check_identity(raw: dict, folder: str, where: str) -> None:
    _require(raw["name"] == folder, where, f"name must match folder '{folder}'")
    _require(bool(NAME_RE.match(str(raw["name"]))), where, "invalid name")
    _require(bool(CONST_RE.match(str(raw["const"]))), where, "const must be UPPER_SNAKE")
    behavior_id = raw["id"]
    _require(type(behavior_id) is int, where, "id must be an integer")
    _require(0 <= behavior_id <= CORE_ID_MAX, where,
             f"core id must be 0..{CORE_ID_MAX:#x}; "
             f"{PRODUCT_ID_FIRST:#x}..{PRODUCT_ID_LAST:#x} is reserved for products")


def _check_text(raw: dict, where: str) -> None:
    _require(raw["family"] in FAMILIES, where, f"unknown family {raw['family']}")
    _require(raw["category"] in CATEGORIES, where, f"unknown category {raw['category']}")
    summary = raw["summary"]
    _require(isinstance(summary, str) and bool(summary.strip()), where, "summary is empty")
    _require("\n" not in summary and "*/" not in summary, where, "summary must be one plain line")
    _require(isinstance(raw.get("token", True), bool), where, "token must be true or false")


def parse_manifest(raw: dict, folder: str, where: str) -> Behavior:
    """Validate one manifest and return its behavior."""
    _check_fields(raw, where)
    _check_identity(raw, folder, where)
    _check_text(raw, where)
    _check_params(raw["params"], where)
    _check_subset(raw["recommended_for"], DEVICE_TYPES, where, "recommended_for")
    _check_subset(raw["requires"], OUTPUTS, where, "requires")
    return Behavior(
        name=raw["name"], id=raw["id"], const=raw["const"], family=raw["family"],
        category=raw["category"], summary=raw["summary"], params=tuple(raw["params"]),
        recommended_for=tuple(raw["recommended_for"]), requires=tuple(raw["requires"]),
        token=raw.get("token", True),
    )


def check_unique(behaviors: list[Behavior]) -> None:
    """Refuse two behaviors that share an id or a constant."""
    for field in ("id", "const"):
        seen: dict = {}
        for behavior in behaviors:
            value = getattr(behavior, field)
            other = seen.setdefault(value, behavior.name)
            _require(other == behavior.name, behavior.name,
                     f"{field} {value} is already used by {other}")


def load_behaviors(root: Path) -> list[Behavior]:
    """Load every behaviors/<name>/behavior.yaml, sorted by id."""
    behaviors = []
    for path in sorted(root.glob("*/behavior.yaml")):
        with path.open(encoding="utf-8") as stream:
            raw = yaml.safe_load(stream)
        behaviors.append(parse_manifest(raw, path.parent.name, str(path)))
    _require(bool(behaviors), str(root), "no behavior manifests found")
    check_unique(behaviors)
    return sorted(behaviors, key=lambda behavior: behavior.id)


def read_lock(path: Path) -> dict[int, str]:
    """Read the frozen `<id> <name>` table."""
    lock: dict[int, str] = {}
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        text = line.split("#", 1)[0].strip()
        if not text:
            continue
        fields = text.split()
        _require(len(fields) == 2 and fields[0].isdigit(), f"{path}:{number}",
                 "expected '<id> <name>'")
        behavior_id = int(fields[0])
        _require(behavior_id not in lock, f"{path}:{number}", f"duplicate id {behavior_id}")
        lock[behavior_id] = fields[1]
    return lock


def changed_lock_entries(behaviors: list[Behavior], lock: dict[int, str]) -> list[str]:
    """A locked id is on the wire and in saved configs, so it can never change."""
    by_id = {behavior.id: behavior.name for behavior in behaviors}
    errors = []
    for behavior_id, name in sorted(lock.items()):
        current = by_id.get(behavior_id)
        if current != name:
            errors.append(f"id {behavior_id} is frozen as '{name}', found '{current}'")
    return errors


def unlocked_behaviors(behaviors: list[Behavior], lock: dict[int, str]) -> list[Behavior]:
    return [behavior for behavior in behaviors if behavior.id not in lock]


def _banner(comment_open: str, comment_close: str = "") -> str:
    return (f"{comment_open} Generated by tools/behaviors/gen_behaviors.py from "
            f"each behavior manifest. Do not edit. {comment_close}".rstrip() + "\n")


def render_c_ids(behaviors: list[Behavior]) -> str:
    rows = "".join(f"\tREMAPPR_BH_{b.const} = {b.id}, /* {b.summary} */\n" for b in behaviors)
    return (
        _banner("/*", "*/")
        + "#ifndef REMAPPR_BEHAVIOR_IDS_GEN_H_\n#define REMAPPR_BEHAVIOR_IDS_GEN_H_\n\n"
        + "/** Behavior kind for one keymap cell or combo output. */\n"
        + "enum remappr_behavior_type {\n" + rows + "};\n\n"
        + "/* IDs reserved for behaviors defined outside the core firmware. */\n"
        + f"#define REMAPPR_BH_PRODUCT_FIRST {PRODUCT_ID_FIRST:#04x}\n"
        + f"#define REMAPPR_BH_PRODUCT_LAST  {PRODUCT_ID_LAST:#04x}\n\n"
        + "#endif /* REMAPPR_BEHAVIOR_IDS_GEN_H_ */\n"
    )


def render_c_family(behaviors: list[Behavior]) -> str:
    cases = ""
    for family, flag in FAMILIES.items():
        members = [b for b in behaviors if b.family == family]
        if flag is None or not members:
            continue
        labels = "".join(f"\tcase REMAPPR_BH_{b.const}:\n" for b in members)
        cases += f"{labels}\t\treturn REMAPPR_BEHAVIOR_HAS_{flag};\n"
    return (
        _banner("/*", "*/")
        + "#ifndef REMAPPR_BEHAVIOR_FAMILY_GEN_H_\n#define REMAPPR_BEHAVIOR_FAMILY_GEN_H_\n\n"
        + "/** Is behavior @p type built into this image? False only for a type whose\n"
        + " *  family the image built out; a core or unknown type is \"present\" (the\n"
        + " *  engine treats an unknown type as a no-op). */\n"
        + "static inline bool remappr_behavior_type_present(uint8_t type)\n{\n"
        + "\tswitch (type) {\n" + cases + "\tdefault:\n\t\treturn true;\n\t}\n}\n\n"
        + "#endif /* REMAPPR_BEHAVIOR_FAMILY_GEN_H_ */\n"
    )


def render_dt_ids(behaviors: list[Behavior]) -> str:
    rows = "".join(f"#define RBH_{b.const} {b.id}\n" for b in behaviors)
    return (
        _banner("/*", "*/")
        + "#ifndef DT_BINDINGS_REMAPPR_BEHAVIOR_IDS_GEN_H_\n"
        + "#define DT_BINDINGS_REMAPPR_BEHAVIOR_IDS_GEN_H_\n\n" + rows
        + "\n#endif /* DT_BINDINGS_REMAPPR_BEHAVIOR_IDS_GEN_H_ */\n"
    )


def render_dt_tokens(behaviors: list[Behavior]) -> str:
    nodes = ""
    for behavior in behaviors:
        if not behavior.token:
            continue
        count = len(behavior.params)
        nodes += (
            f"{behavior.name}: {behavior.name} {{\n"
            f"\tcompatible = \"remappr,action-{count}\";\n"
            f"\t#action-cells = <{count}>;\n"
            f"\tbh-type = <RBH_{behavior.const}>;\n"
            "};\n"
        )
    return _banner("/*", "*/") + nodes


def write_if_changed(path: Path, text: str) -> None:
    """Keep the timestamp of an unchanged file, so nothing rebuilds needlessly."""
    if path.exists() and path.read_text(encoding="utf-8") == text:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def generate(behaviors: list[Behavior], out: Path) -> None:
    outputs = {
        "include/remappr/behavior_ids.gen.h": render_c_ids,
        "include/remappr/behavior_family.gen.h": render_c_family,
        "include/dt-bindings/remappr/behavior_ids.gen.h": render_dt_ids,
        "dts/remappr/behavior-tokens.gen.dtsi": render_dt_tokens,
    }
    for relative, render in outputs.items():
        write_if_changed(out / relative, render(behaviors))


def write_lock(behaviors: list[Behavior], path: Path) -> None:
    rows = "".join(f"{behavior.id} {behavior.name}\n" for behavior in behaviors)
    path.write_text(
        "# Frozen behavior IDs: they are on the wire and in saved configs.\n"
        "# Never change or remove a line. Add new behaviors with:\n"
        "#   tools/behaviors/gen_behaviors.py --behaviors behaviors --write-lock\n" + rows,
        encoding="utf-8",
    )


def run(args: argparse.Namespace) -> None:
    root = Path(args.behaviors)
    behaviors = load_behaviors(root)
    lock_path = root / LOCK_FILE
    lock = read_lock(lock_path) if lock_path.exists() else {}
    errors = changed_lock_entries(behaviors, lock)
    _require(not errors, str(lock_path), "; ".join(errors))
    if args.write_lock:
        write_lock(behaviors, lock_path)
        return
    if args.check_lock:
        missing = [behavior.name for behavior in unlocked_behaviors(behaviors, lock)]
        _require(not missing, str(lock_path),
                 f"not locked: {', '.join(missing)} (run with --write-lock)")
        return
    _require(args.out is not None, "arguments", "--out is required")
    generate(behaviors, Path(args.out))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("--behaviors", required=True, help="the behaviors/ folder")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--out", help="output directory for generated files")
    mode.add_argument("--check-lock", action="store_true", help="fail if an ID is not locked")
    mode.add_argument("--write-lock", action="store_true", help="add new IDs to the lock")
    try:
        run(parser.parse_args())
    except (ManifestError, OSError, yaml.YAMLError) as error:
        print(f"behavior catalog error: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
