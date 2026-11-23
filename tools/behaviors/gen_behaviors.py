#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate the firmware's behavior mirrors from behaviors/<name>/behavior.yaml.

Each behavior is one folder. The build runs this before devicetree (see
modules/modules.cmake) and writes the C enum, the devicetree IDs and tokens, the
family gate, the parameter lowering and the keymap-build parameter checks, so none
of them can drift from the manifest. An alias names another behavior with `uses`
and exists only in keymaps: lowering turns it into its target.

    gen_behaviors.py --behaviors behaviors --out <build>/remappr_behaviors
    gen_behaviors.py --behaviors behaviors --check-lock
    gen_behaviors.py --behaviors behaviors --write-lock
"""
from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass, replace
from pathlib import Path

import yaml

CORE_ID_MAX = 0x7F
ALIAS_ID_FIRST = 0x80  # devicetree-only: lowering replaces these before a blob
ALIAS_ID_LAST = 0xBF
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
_U16 = "(v) <= 0xFFFFU"
# Param type -> C condition on its value `v`; `p0` is the token's first cell.
PARAM_CHECKS = {
    "key": _U16,
    "mods": "(v) <= 0xFFU",
    "layer": "(v) < REMAPPR_PARAM_LAYERS",
    "ms": _U16,
    "macro_slot": "(v) < REMAPPR_BEHAVIOR_DYNMACRO_SLOTS",
    "codepoint": _U16,
    "consumer_usage": _U16,
    "sysctrl_usage": _U16,
    "system_action": "(v) <= REMAPPR_SYS_ACTION_LAST",
    "lock_action": "(v) <= REMAPPR_LOCK_TOGGLE",
    "output_action": "(v) <= REMAPPR_OUT_ACTION_LAST",
    "output_profile": "(v) <= REMAPPR_OUTPUT_NO_PROFILE",
    "mouse_op": "(v) <= REMAPPR_MOUSE_OP_LAST",
    "mouse_code": "(v) <= ((p0) == REMAPPR_MOUSE_KEY ? (int)REMAPPR_MBTN_LAST "
                  ": (int)REMAPPR_MDIR_LAST)",
    "button": "(v) <= REMAPPR_MBTN_LAST",
    "direction": "(v) <= REMAPPR_MDIR_LAST",
    "lighting_action": "(v) <= REMAPPR_LIGHT_ACTION_LAST",
    "lighting_target": "(v) <= REMAPPR_LIGHT_TARGET_LAST",
    "peripheral_arg": _U16,
}
# Alias target -> prefix of the C constants its `set` values name.
SET_PREFIX = {
    "mouse": "REMAPPR_MOUSE_",
    "light": "REMAPPR_LIGHT_",
    "system": "REMAPPR_SYS_",
    "peripheral": "REMAPPR_PERIPH_",
}
SLOTS = ("tap", "hold")
DEVICE_TYPES = frozenset({"keyboard", "mouse", "joystick"})
OUTPUTS = frozenset({"keyboard", "pointer", "consumer", "sysctrl", "lighting"})

REQUIRED_FIELDS = frozenset({
    "name", "id", "const", "family", "category", "summary", "params",
    "recommended_for", "requires",
})
OPTIONAL_FIELDS = frozenset({"token"})
ALIAS_REQUIRED_FIELDS = frozenset({"name", "id", "const", "uses", "summary", "params"})
ALIAS_OPTIONAL_FIELDS = frozenset({"set", "token"})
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
    target: str | None = None  # alias only: the behavior it lowers to
    target_const: str = ""
    fixed: tuple[tuple[str, str], ...] = ()  # alias only: (slot, constant suffix)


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
        _require(PARAM_FIELDS <= set(param) <= PARAM_FIELDS | {"optional"}, where,
                 "a param needs name, type and slot")
        _require(param["type"] in PARAM_CHECKS, where, f"unknown param type {param['type']}")
        _require(param["slot"] in SLOTS, where, f"unknown param slot {param['slot']}")
        _require(isinstance(param.get("optional", False), bool), where,
                 "optional must be true or false")
    slots = [param["slot"] for param in params]
    _require(len(slots) == len(set(slots)), where, "two params use the same slot")
    flags = [param.get("optional", False) for param in params]
    _require(flags == sorted(flags), where, "an optional param must come last")


def _check_fields(raw: dict, where: str, required: frozenset, optional: frozenset) -> None:
    missing = sorted(required - set(raw))
    _require(not missing, where, f"missing fields: {', '.join(missing)}")
    unknown = sorted(set(raw) - required - optional)
    _require(not unknown, where, f"unknown fields: {', '.join(unknown)}")


def _check_names(raw: dict, folder: str, where: str) -> None:
    _require(raw["name"] == folder, where, f"name must match folder '{folder}'")
    _require(bool(NAME_RE.match(str(raw["name"]))), where, "invalid name")
    _require(bool(CONST_RE.match(str(raw["const"]))), where, "const must be UPPER_SNAKE")
    _require(type(raw["id"]) is int, where, "id must be an integer")


def _check_core_id(behavior_id: int, where: str) -> None:
    _require(0 <= behavior_id <= CORE_ID_MAX, where,
             f"core id must be 0..{CORE_ID_MAX:#x}; "
             f"{PRODUCT_ID_FIRST:#x}..{PRODUCT_ID_LAST:#x} is reserved for products")


def _check_summary(raw: dict, where: str) -> None:
    summary = raw["summary"]
    _require(isinstance(summary, str) and bool(summary.strip()), where, "summary is empty")
    _require("\n" not in summary and "*/" not in summary, where, "summary must be one plain line")
    _require(isinstance(raw.get("token", True), bool), where, "token must be true or false")


def _check_text(raw: dict, where: str) -> None:
    _require(raw["family"] in FAMILIES, where, f"unknown family {raw['family']}")
    _require(raw["category"] in CATEGORIES, where, f"unknown category {raw['category']}")
    _check_summary(raw, where)


def _check_fixed(fixed: dict, params: list, where: str) -> None:
    _require(isinstance(fixed, dict), where, "set must be a mapping")
    for slot, value in fixed.items():
        _require(slot in SLOTS, where, f"unknown set slot {slot}")
        _require(bool(CONST_RE.match(str(value))), where, f"set value {value} must be UPPER_SNAKE")
    taken = sorted(set(fixed) & {param["slot"] for param in params})
    _require(not taken, where, f"set and params both use: {', '.join(taken)}")


def _parse_alias(raw: dict, folder: str, where: str) -> Behavior:
    _check_fields(raw, where, ALIAS_REQUIRED_FIELDS, ALIAS_OPTIONAL_FIELDS)
    _check_names(raw, folder, where)
    _require(ALIAS_ID_FIRST <= raw["id"] <= ALIAS_ID_LAST, where,
             f"alias id must be {ALIAS_ID_FIRST:#x}..{ALIAS_ID_LAST:#x}")
    _check_summary(raw, where)
    _check_params(raw["params"], where)
    fixed = raw.get("set", {})
    _check_fixed(fixed, raw["params"], where)
    return Behavior(
        name=raw["name"], id=raw["id"], const=raw["const"], family="", category="",
        summary=raw["summary"], params=tuple(raw["params"]), recommended_for=(),
        requires=(), token=raw.get("token", True), target=raw["uses"],
        fixed=tuple(sorted(fixed.items())),
    )


def parse_manifest(raw: dict, folder: str, where: str) -> Behavior:
    """Validate one manifest and return its behavior."""
    _require(isinstance(raw, dict), where, "manifest must be a mapping")
    if "uses" in raw:
        return _parse_alias(raw, folder, where)
    _check_fields(raw, where, REQUIRED_FIELDS, OPTIONAL_FIELDS)
    _check_names(raw, folder, where)
    _check_core_id(raw["id"], where)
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


def resolve_aliases(behaviors: list[Behavior]) -> list[Behavior]:
    """An alias inherits its target's family, category and required outputs."""
    by_name = {behavior.name: behavior for behavior in behaviors}
    resolved = []
    for behavior in behaviors:
        if behavior.target is None:
            resolved.append(behavior)
            continue
        target = by_name.get(behavior.target)
        _require(target is not None and target.target is None, behavior.name,
                 f"uses unknown behavior {behavior.target}")
        _require(behavior.target in SET_PREFIX, behavior.name,
                 f"{behavior.target} cannot be an alias target")
        resolved.append(replace(
            behavior, target_const=target.const, family=target.family,
            category=target.category, recommended_for=target.recommended_for,
            requires=target.requires,
        ))
    return resolved


def load_behaviors(root: Path) -> list[Behavior]:
    """Load every behaviors/<name>/behavior.yaml, sorted by id."""
    behaviors = []
    for path in sorted(root.glob("*/behavior.yaml")):
        with path.open(encoding="utf-8") as stream:
            raw = yaml.safe_load(stream)
        behaviors.append(parse_manifest(raw, path.parent.name, str(path)))
    _require(bool(behaviors), str(root), "no behavior manifests found")
    check_unique(behaviors)
    return sorted(resolve_aliases(behaviors), key=lambda behavior: behavior.id)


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
    rows = "".join(f"\tREMAPPR_BH_{b.const} = {b.id}, /* {b.summary} */\n"
                   for b in behaviors if b.target is None)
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
        members = [b for b in behaviors if b.family == family and b.target is None]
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
        + "#define DT_BINDINGS_REMAPPR_BEHAVIOR_IDS_GEN_H_\n\n"
        + "/* Aliases start here. They exist only in keymaps and never reach a blob. */\n"
        + f"#define RBH_DSL_BASE {ALIAS_ID_FIRST:#04x}\n\n" + rows
        + "\n#endif /* DT_BINDINGS_REMAPPR_BEHAVIOR_IDS_GEN_H_ */\n"
    )


def render_dt_tokens(behaviors: list[Behavior]) -> str:
    nodes = ""
    for behavior in behaviors:
        if not behavior.token:
            continue
        count = sum(not param.get("optional", False) for param in behavior.params)
        nodes += (
            f"{behavior.name}: {behavior.name} {{\n"
            f"\tcompatible = \"remappr,action-{count}\";\n"
            f"\t#action-cells = <{count}>;\n"
            f"\tbh-type = <RBH_{behavior.const}>;\n"
            "};\n"
        )
    return _banner("/*", "*/") + nodes


def _lowering(behavior: Behavior) -> tuple[str, ...]:
    """The statements that fill an engine cell from a token's p0 and p1."""
    prefix = SET_PREFIX.get(behavior.target, "")
    values = {slot: f"{prefix}{value}" for slot, value in behavior.fixed}
    for index, param in enumerate(behavior.params):
        cell = f"t->p{index}"
        values[param["slot"]] = f"mods_param({cell})" if param["type"] == "mods" else cell
    retype = [f"b->type = REMAPPR_BH_{behavior.target_const};"] if behavior.target else []
    return tuple(retype + [f"b->{slot} = {values[slot]};" for slot in SLOTS if slot in values])


def render_c_lowering(behaviors: list[Behavior]) -> str:
    # One case per behavior: sharing case bodies made GCC emit larger code here.
    cases = ""
    for behavior in behaviors:
        body = _lowering(behavior)
        if not body:
            continue
        prefix = "RBH_" if behavior.target else "REMAPPR_BH_"
        cases += f"\tcase {prefix}{behavior.const}:\n"
        cases += "".join(f"\t\t{statement}\n" for statement in body) + "\t\tbreak;\n"
    return (
        _banner("/*", "*/")
        + "#ifndef REMAPPR_BEHAVIOR_LOWER_GEN_H_\n#define REMAPPR_BEHAVIOR_LOWER_GEN_H_\n\n"
        + "/* Include from keymap_parse.c only, after mods_param(). */\n"
        + "static inline void remappr_lower_params(struct remappr_behavior *b,\n"
        + "\t\t\t\t\tconst struct remappr_act_tok *t)\n{\n"
        + "\tswitch (t->type) {\n" + cases + "\tdefault:\n\t\tbreak;\n\t}\n}\n\n"
        + "#endif /* REMAPPR_BEHAVIOR_LOWER_GEN_H_ */\n"
    )


def render_c_params(behaviors: list[Behavior]) -> str:
    types = "".join(f"#define REMAPPR_PARAM_OK_{name}(v, p0) ({check})\n"
                    for name, check in PARAM_CHECKS.items())
    rows = ""
    for behavior in behaviors:
        checks = [f"REMAPPR_PARAM_OK_{param['type']}(p{index}, p0)"
                  for index, param in enumerate(behavior.params)]
        rows += (f"#define REMAPPR_PARAMS_OK_{behavior.id}(p0, p1) "
                 f"({' && '.join(checks) or '1'}) /* &{behavior.name} */\n")
    return (
        _banner("/*", "*/")
        + "#ifndef REMAPPR_BEHAVIOR_PARAMS_GEN_H_\n#define REMAPPR_BEHAVIOR_PARAMS_GEN_H_\n\n"
        + "/* Keymap-build parameter checks, one per behavior ID. The includer defines\n"
        + " * REMAPPR_PARAM_LAYERS. */\n" + types + "\n" + rows
        + "\n#endif /* REMAPPR_BEHAVIOR_PARAMS_GEN_H_ */\n"
    )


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
        "include/remappr/behavior_lower.gen.h": render_c_lowering,
        "include/remappr/behavior_params.gen.h": render_c_params,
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
