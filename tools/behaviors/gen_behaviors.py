#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Generate the firmware's behavior mirrors from behaviors/<name>/behavior.yaml.

Each behavior is one folder. The build runs this before devicetree (see
modules/modules.cmake) and writes the C enum, the devicetree IDs and tokens, the
family gate, the parameter lowering and the keymap-build parameter checks, so none
of them can drift from the manifest. An alias names another behavior with `uses`
and exists only in keymaps: lowering turns it into its target.

    gen_behaviors.py --behaviors behaviors --out <build>/remappr_behaviors
    gen_behaviors.py --behaviors behaviors --check-lock
    gen_behaviors.py --behaviors behaviors --write-lock
    gen_behaviors.py --behaviors behaviors --write-reference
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
REFERENCE_FILE = "REFERENCE.md"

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
# Category -> heading in behaviors/REFERENCE.md, in the order it lists them.
CATEGORY_TITLES = {
    "keys": "Keys",
    "layers": "Layers",
    "tap_hold": "Tap-hold",
    "composite": "Composite",
    "macros": "Macros",
    "pointer": "Pointer",
    "media": "Media",
    "lighting": "Lighting",
    "connectivity": "Connectivity",
    "system": "System",
    "text": "Text",
}
CATEGORIES = frozenset(CATEGORY_TITLES)
_U16 = 0xFFFF
# Param type -> largest valid value: a number or the C constant naming it. None
# means it depends on the image or another cell (see check_keymap.py).
PARAM_MAX = {
    "key": _U16,
    "mods": 0xFF,
    "layer": None,
    "ms": _U16,
    "macro_slot": None,
    "codepoint": _U16,
    "consumer_usage": _U16,
    "sysctrl_usage": _U16,
    "system_action": "REMAPPR_SYS_ACTION_LAST",
    "lock_action": "REMAPPR_LOCK_TOGGLE",
    "output_action": "REMAPPR_OUT_ACTION_LAST",
    "output_profile": "REMAPPR_OUTPUT_NO_PROFILE",
    "mouse_op": "REMAPPR_MOUSE_OP_LAST",
    "mouse_code": None,
    "button": "REMAPPR_MBTN_LAST",
    "direction": "REMAPPR_MDIR_LAST",
    "lighting_action": "REMAPPR_LIGHT_ACTION_LAST",
    "lighting_target": "REMAPPR_LIGHT_TARGET_LAST",
    "peripheral_arg": _U16,
}
# Values the generated nothing-stuck test presses; other param types use 0.
PARAM_SAMPLE = {"key": 0x04, "mods": 0x02, "layer": 1}
# Alias target -> prefix of the C constants its `set` values name.
SET_PREFIX = {
    "mouse": "REMAPPR_MOUSE_",
    "light": "REMAPPR_LIGHT_",
    "system": "REMAPPR_SYS_",
    "peripheral": "REMAPPR_PERIPH_",
}
SLOTS = ("tap", "hold")
DEVICE_TYPES = frozenset({"keyboard", "mouse", "joystick"})
# Host outputs a behavior may require, in their frozen wire bit order (GET_BEHAVIORS).
OUTPUT_BITS = ("keyboard", "consumer", "pointer", "lighting", "sysctrl")
OUTPUTS = frozenset(OUTPUT_BITS)

REQUIRED_FIELDS = frozenset({
    "name", "id", "const", "family", "category", "summary", "params",
    "recommended_for", "requires",
})
OPTIONAL_FIELDS = frozenset({"token", "handlers", "latches", "editor", "table"})
# How an editor treats a behavior: bind it (default), or manage reusable definitions.
EDITOR_KINDS = frozenset({"binding", "definition"})
ALIAS_REQUIRED_FIELDS = frozenset({"name", "id", "const", "uses", "summary", "params"})
ALIAS_OPTIONAL_FIELDS = frozenset({"set", "token", "category", "recommended_for", "requires"})
PARAM_FIELDS = frozenset({"name", "type", "slot"})
HANDLER_FIELDS = frozenset({"press", "release", "tick", "deadline", "order"})
TIMER_FIELDS = frozenset({"tick", "deadline", "order"})
ENGINE_HELPER_PREFIX = "eng_"  # a handler the engine provides, shared by packages
CONST_RE = re.compile(r"[A-Z][A-Z0-9_]*\Z")
NAME_RE = re.compile(r"[a-z][a-z0-9_]*\Z")
TABLE_KEY_RE = re.compile(r"[a-z][A-Za-z0-9]*\Z")  # tables.yaml key, as the client names it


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
    handlers: dict | None = None  # None until the package owns its engine code
    latches: bool = False  # stays active after release until cleared on purpose
    editor: str = "binding"  # "definition": its entries are created and named apart from bindings
    table: str | None = None  # key in tables.yaml of the rule table that stores its entries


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
        _require(param["type"] in PARAM_MAX, where, f"unknown param type {param['type']}")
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


def _check_alias_overrides(raw: dict, where: str) -> None:
    if "category" in raw:
        _require(raw["category"] in CATEGORIES, where, f"unknown category {raw['category']}")
    if "recommended_for" in raw:
        _check_subset(raw["recommended_for"], DEVICE_TYPES, where, "recommended_for")
    if "requires" in raw:
        _check_subset(raw["requires"], OUTPUTS, where, "requires")


def _optional_tuple(raw: dict, field: str) -> tuple[str, ...] | None:
    return tuple(raw[field]) if field in raw else None


def _parse_alias(raw: dict, folder: str, where: str) -> Behavior:
    _check_fields(raw, where, ALIAS_REQUIRED_FIELDS, ALIAS_OPTIONAL_FIELDS)
    _check_names(raw, folder, where)
    _require(ALIAS_ID_FIRST <= raw["id"] <= ALIAS_ID_LAST, where,
             f"alias id must be {ALIAS_ID_FIRST:#x}..{ALIAS_ID_LAST:#x}")
    _check_summary(raw, where)
    _check_params(raw["params"], where)
    _check_alias_overrides(raw, where)
    fixed = raw.get("set", {})
    _check_fixed(fixed, raw["params"], where)
    return Behavior(
        name=raw["name"], id=raw["id"], const=raw["const"], family="",
        category=raw.get("category", ""), summary=raw["summary"],
        params=tuple(raw["params"]),
        recommended_for=_optional_tuple(raw, "recommended_for"),
        requires=_optional_tuple(raw, "requires"), token=raw.get("token", True),
        target=raw["uses"], fixed=tuple(sorted(fixed.items())),
    )


def _check_handlers(handlers: object, where: str) -> None:
    if handlers is None:
        return
    _require(isinstance(handlers, dict), where, "handlers must be a mapping")
    unknown = sorted(str(field) for field in set(handlers) - HANDLER_FIELDS)
    _require(not unknown, where, f"unknown handlers: {', '.join(unknown)}")
    for field in ("press", "release", "tick", "deadline"):
        if field in handlers:
            _require(bool(NAME_RE.match(str(handlers[field]))), where, f"invalid {field} name")
    timer = TIMER_FIELDS & set(handlers)
    _require(not timer or timer == TIMER_FIELDS, where, "tick, deadline and order go together")
    if "order" in handlers:
        _require(type(handlers["order"]) is int, where, "order must be an integer")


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
    _check_handlers(raw.get("handlers"), where)
    _require(isinstance(raw.get("latches", False), bool), where, "latches must be true or false")
    _require(raw.get("editor", "binding") in EDITOR_KINDS, where,
             f"editor must be one of {', '.join(sorted(EDITOR_KINDS))}")
    _require(raw.get("table") is None or bool(TABLE_KEY_RE.match(str(raw["table"]))), where,
             "invalid table key")
    return Behavior(
        name=raw["name"], id=raw["id"], const=raw["const"], family=raw["family"],
        category=raw["category"], summary=raw["summary"], params=tuple(raw["params"]),
        recommended_for=tuple(raw["recommended_for"]), requires=tuple(raw["requires"]),
        token=raw.get("token", True), handlers=raw.get("handlers"),
        latches=raw.get("latches", False), editor=raw.get("editor", "binding"),
        table=raw.get("table"),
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
        recommended = behavior.recommended_for
        requires = behavior.requires
        resolved.append(replace(
            behavior, target_const=target.const, family=target.family,
            category=behavior.category or target.category,
            recommended_for=target.recommended_for if recommended is None else recommended,
            requires=target.requires if requires is None else requires,
        ))
    return resolved


def _owns_code(behavior: Behavior) -> bool:
    """False when every handler is a shared engine helper (named eng_*)."""
    names = [str(value) for field, value in (behavior.handlers or {}).items() if field != "order"]
    return any(not name.startswith(ENGINE_HELPER_PREFIX) for name in names)


def check_timer_order(behaviors: list[Behavior]) -> None:
    """Timer owners run in a fixed order, so two cannot share a position."""
    seen: dict[int, str] = {}
    for behavior in behaviors:
        if not behavior.handlers or "order" not in behavior.handlers:
            continue
        order = behavior.handlers["order"]
        other = seen.setdefault(order, behavior.name)
        _require(other == behavior.name, behavior.name, f"order {order} is used by {other}")


def _check_package_files(behavior: Behavior, folder: Path) -> None:
    """A package that owns engine code carries that code and its required test."""
    if behavior.handlers is None:
        return
    _require((folder / "test.c").is_file(), str(folder), "missing required test.c")
    if _owns_code(behavior):
        _require((folder / f"{behavior.name}.c").is_file(), str(folder),
                 f"missing {behavior.name}.c")


def load_behaviors(root: Path) -> list[Behavior]:
    """Load every behaviors/<name>/behavior.yaml, sorted by id."""
    behaviors = []
    for path in sorted(root.glob("*/behavior.yaml")):
        with path.open(encoding="utf-8") as stream:
            raw = yaml.safe_load(stream)
        behavior = parse_manifest(raw, path.parent.name, str(path))
        _check_package_files(behavior, path.parent)
        behaviors.append(behavior)
    _require(bool(behaviors), str(root), "no behavior manifests found")
    check_unique(behaviors)
    check_timer_order(behaviors)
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


def _engine(behaviors: list[Behavior]) -> list[Behavior]:
    return [b for b in behaviors if b.target is None]


def _option(behavior: Behavior) -> str:
    """The behavior's Kconfig option, named after its keymap token."""
    return f"REMAPPR_BH_{behavior.name.upper()}"


def _built(behavior: Behavior) -> str:
    """C macro: 1 when the image builds this behavior."""
    return f"REMAPPR_BH_BUILT_{behavior.name.upper()}"


def _output_bit(output: str) -> str:
    return f"REMAPPR_BEHAVIOR_OUT_{output.upper()}"


def _requires_mask(behavior: Behavior) -> str:
    bits = [_output_bit(o) for o in OUTPUT_BITS if o in behavior.requires]
    return " | ".join(bits) if bits else "0U"


def _render_outputs() -> str:
    """The output bits, and which of them this image can send (all without the engine)."""
    bits = "".join(f"#define {_output_bit(o)} (1U << {i})\n" for i, o in enumerate(OUTPUT_BITS))
    have = ""
    for o in OUTPUT_BITS:
        name = f"REMAPPR_BEHAVIOR_HAS_OUTPUT_{o.upper()}"
        have += (f"#if !defined(CONFIG_REMAPPR_BEHAVIOR) || "
                 f"defined(CONFIG_REMAPPR_BEHAVIOR_OUTPUT_{o.upper()})\n"
                 f"#define {name} {_output_bit(o)}\n#else\n#define {name} 0U\n#endif\n")
    mask = " | ".join(f"REMAPPR_BEHAVIOR_HAS_OUTPUT_{o.upper()}" for o in OUTPUT_BITS)
    return ("/* Host outputs (manifest `requires`), as GET_BEHAVIORS reports them. */\n" + bits
            + "\n/* The outputs this image can send (CONFIG_REMAPPR_BEHAVIOR_OUTPUT_<NAME>). */\n"
            + have + f"#define REMAPPR_BEHAVIOR_OUTPUTS ({mask})\n\n")


def render_c_family(behaviors: list[Behavior]) -> str:
    # An image without the engine has nothing to build out: every behavior reads
    # as built there, as every family does.
    flags = ""
    for b in _engine(behaviors):
        flag = FAMILIES[b.family]
        family = f" && REMAPPR_BEHAVIOR_HAS_{flag}" if flag else ""
        flags += (f"#if !defined(CONFIG_REMAPPR_BEHAVIOR) || "
                  f"(defined(CONFIG_{_option(b)}){family})\n"
                  f"#define {_built(b)} 1\n#else\n#define {_built(b)} 0\n#endif\n")
    cases = "".join(f"\tcase REMAPPR_BH_{b.const}:\n\t\treturn {_built(b)};\n"
                    for b in _engine(behaviors))
    needs = "".join(f"\tcase REMAPPR_BH_{b.const}:\n\t\treturn {_requires_mask(b)};\n"
                    for b in _engine(behaviors) if b.requires)
    return (
        _banner("/*", "*/")
        + "#ifndef REMAPPR_BEHAVIOR_FAMILY_GEN_H_\n#define REMAPPR_BEHAVIOR_FAMILY_GEN_H_\n\n"
        + "/* Each behavior: chosen (CONFIG_REMAPPR_BH_<NAME>) and its family built. */\n"
        + flags + "\n"
        + "/** Every behavior and family is built: nothing for a push check to refuse. */\n"
        + "#if !defined(CONFIG_REMAPPR_BEHAVIOR) || !defined(CONFIG_REMAPPR_BEHAVIOR_SOME_OUT)\n"
        + "#define REMAPPR_BEHAVIOR_ALL_BUILT 1\n#else\n#define REMAPPR_BEHAVIOR_ALL_BUILT 0\n"
        + "#endif\n\n"
        + "/** Is behavior @p type built into this image? False for a type the image\n"
        + " *  built out; an unknown type is \"present\" (the engine treats it as a\n"
        + " *  no-op). */\n"
        + "static inline bool remappr_behavior_type_present(uint8_t type)\n{\n"
        + "\tswitch (type) {\n" + cases + "\tdefault:\n\t\treturn true;\n\t}\n}\n\n"
        + _render_outputs()
        + "/** The host outputs behavior @p type needs (REMAPPR_BEHAVIOR_OUT_*). */\n"
        + "static inline unsigned int remappr_behavior_requires(uint8_t type)\n{\n"
        + "\tswitch (type) {\n" + needs + "\tdefault:\n\t\treturn 0U;\n\t}\n}\n\n"
        + "#endif /* REMAPPR_BEHAVIOR_FAMILY_GEN_H_ */\n"
    )


def _when(behavior: Behavior, text: str) -> str:
    return f"#if {_built(behavior)}\n{text}#endif\n"


def render_kconfig(behaviors: list[Behavior]) -> str:
    """One option per behavior and alias, the start choice, and what they derive."""
    def default(b: Behavior) -> str:
        types = " || ".join(f"REMAPPR_BEHAVIOR_FOR_{t.upper()}" for t in sorted(b.recommended_for))
        typed = f" || {types}" if types else ""
        return ("\tdefault y if REMAPPR_BEHAVIORS_ALL\n"
                f"\tdefault y if REMAPPR_BEHAVIORS_RECOMMENDED && (!REMAPPR_BEHAVIOR_TYPED{typed})\n")

    engine = _engine(behaviors)
    by_name = {b.name: b for b in behaviors}
    options = ""
    for b in behaviors:
        if b.target is None:
            options += f"config {_option(b)}\n\tbool \"&{b.name}: {b.summary}\"\n" + default(b) + "\n"
            continue
        target = by_name[b.target]
        options += (f"config {_option(b)}\n\tbool \"&{b.name}: {b.summary} (adds &{target.name})\"\n"
                    f"\tselect {_option(target)}\n\n")
    members = ""
    for family, flag in FAMILIES.items():
        names = [_option(b) for b in engine if b.family == family]
        if flag is None or not names:
            continue
        members += (f"config REMAPPR_BEHAVIOR_{flag}_CHOSEN\n\tdef_bool "
                    + " || ".join(names) + "\n\n")
    families = [f"REMAPPR_BEHAVIOR_{flag}" for flag in FAMILIES.values() if flag]
    out = " || ".join(f"!{name}" for name in [_option(b) for b in engine] + families)
    missing = " || ".join(f"({_option(b)} && !REMAPPR_BEHAVIOR_OUTPUT_{o.upper()})"
                          for b in engine for o in OUTPUT_BITS if o in b.requires) or "n"
    return (
        _banner("#")
        + "\nchoice REMAPPR_BEHAVIORS_START\n\tprompt \"Behaviors to start from\"\n"
        + "\tdefault REMAPPR_BEHAVIORS_RECOMMENDED\n\thelp\n"
        + "\t  The set each behavior option defaults to. Set an option to add or\n"
        + "\t  remove one behavior from it.\n\n"
        + "config REMAPPR_BEHAVIORS_RECOMMENDED\n\tbool \"Recommended for this device type\"\n\n"
        + "config REMAPPR_BEHAVIORS_ALL\n\tbool \"All\"\n\n"
        + "config REMAPPR_BEHAVIORS_NONE\n\tbool \"None\"\n\nendchoice\n\n"
        + "# An image with no device type (a test) is recommended every behavior.\n"
        + "config REMAPPR_BEHAVIOR_TYPED\n\tdef_bool "
        + " || ".join(f"REMAPPR_BEHAVIOR_FOR_{t.upper()}" for t in sorted(DEVICE_TYPES)) + "\n\n"
        + options
        + "# A family with a behavior builds only when one of them is chosen.\n"
        + members
        + "# Something a config may use is not built, so a host push that uses it is\n"
        + "# refused while a stored or synced config still loads.\n"
        + "config REMAPPR_BEHAVIOR_SOME_OUT\n\tdef_bool " + out + "\n"
        + "\tselect REMAPPR_DEVICE_CONFIG_PUSH_CHECK if REMAPPR_DEVICE_CONFIG\n\n"
        + "# A chosen behavior needs a host output the image does not count, so a\n"
        + "# host push that uses it is refused.\n"
        + "config REMAPPR_BEHAVIOR_OUTPUT_MISSING\n\tdef_bool " + missing + "\n"
        + "\tselect REMAPPR_DEVICE_CONFIG_PUSH_CHECK if REMAPPR_DEVICE_CONFIG\n"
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


def _has_code(behavior: Behavior) -> bool:
    return bool(behavior.handlers) and "press" in behavior.handlers


def _timer_owners(behaviors: list[Behavior]) -> list[Behavior]:
    owners = [b for b in behaviors if b.handlers and "tick" in b.handlers]
    return sorted(owners, key=lambda behavior: behavior.handlers["order"])


def render_c_packages(behaviors: list[Behavior]) -> str:
    rows = "".join(_when(b, f'#include "{b.name}/{b.name}.c"\n')
                   for b in behaviors if _owns_code(b))
    return _banner("/*", "*/") + rows


def render_c_press(behaviors: list[Behavior]) -> str:
    # Behaviors sharing a handler share a case, so it has one call site and inlines.
    groups: dict[str, list[Behavior]] = {}
    for behavior in behaviors:
        if _has_code(behavior):
            groups.setdefault(behavior.handlers["press"], []).append(behavior)
    cases = ""
    for press, members in groups.items():
        labels = "".join(_when(b, f"\tcase REMAPPR_BH_{b.const}:\n") for b in members)
        call = f"\t\t{press}(e, pos, bh, &ctx);\n\t\tbreak;\n"
        if len(members) == 1:
            cases += _when(members[0], f"\tcase REMAPPR_BH_{members[0].const}:\n" + call)
            continue
        cases += ("#if " + " || ".join(_built(b) for b in members) + "\n"
                  + labels + call + "#endif\n")
    return _banner("/*", "*/") + cases


def render_c_release(behaviors: list[Behavior]) -> str:
    # Each handler checks what its position owns, so a layer change during a hold
    # still releases it.
    calls = "".join(_when(b, f"\t{b.handlers['release']}(e, pos, ps);\n")
                    for b in behaviors if b.handlers and "release" in b.handlers)
    return _banner("/*", "*/") + calls


def render_c_tick(behaviors: list[Behavior]) -> str:
    calls = "".join(_when(b, f"\t\tagain = {b.handlers['tick']}(e, now_us) || again;\n")
                    for b in _timer_owners(behaviors))
    return _banner("/*", "*/") + calls


def render_c_deadline(behaviors: list[Behavior]) -> str:
    calls = "".join(_when(
        b, f"\t{{\n\t\tuint32_t due = 0U;\n\t\tbool armed = {b.handlers['deadline']}(e, &due);\n\n"
        "\t\tnearest(armed, due, &any, &best);\n\t}\n")
        for b in _timer_owners(behaviors))
    return _banner("/*", "*/") + calls


def _sample_cell(behavior: Behavior) -> str:
    fields = [f".type = REMAPPR_BH_{behavior.const}"]
    fields += [f".{param['slot']} = {PARAM_SAMPLE.get(param['type'], 0)}"
               for param in behavior.params]
    return ", ".join(fields)


def render_c_stuck(behaviors: list[Behavior]) -> str:
    rows = "".join(_when(
        b, f"{{ .cell = {{ {_sample_cell(b)} }}, .latches = {'true' if b.latches else 'false'} }},\n")
        for b in behaviors if b.handlers is not None)
    return _banner("/*", "*/") + rows


def render_c_excluded(behaviors: list[Behavior]) -> str:
    # Each behavior the image built out, pressed and released: nothing happens.
    rows = "".join(f"#if !{_built(b)}\n{{ {_sample_cell(b)} }},\n#endif\n"
                   for b in _engine(behaviors))
    return _banner("/*", "*/") + rows


def render_c_info(behaviors: list[Behavior]) -> str:
    # Each built behavior in ID order: { id, requires, BH_NAME("name") }. The
    # includer defines BH_NAME, so names can be left out of the image.
    rows = "".join(_when(b, f"{{ REMAPPR_BH_{b.const}, {_requires_mask(b)}, BH_NAME(\"{b.name}\") }},\n")
                   for b in sorted(_engine(behaviors), key=lambda b: b.id))
    return _banner("/*", "*/") + rows


def _cell(values: tuple[str, ...]) -> str:
    return ", ".join(values) if values else "-"


def _reference_params(behavior: Behavior) -> str:
    names = []
    for param in behavior.params:
        name = param["name"] if param["name"] == param["type"] else f"{param['name']} ({param['type']})"
        names.append(f"[{name}]" if param.get("optional", False) else name)
    return _cell(tuple(names))


def _reference_row(behavior: Behavior) -> str:
    name = f"`&{behavior.name}`" if behavior.token else f"`{behavior.name}`"
    summary = behavior.summary
    if behavior.target is not None:
        summary += f" (alias of `&{behavior.target}`)"
    return (f"| {name} | `{behavior.id:#04x}` | {_reference_params(behavior)} | "
            f"{behavior.family} | {_cell(behavior.recommended_for)} | "
            f"{_cell(behavior.requires)} | {summary} |\n")


def render_reference(behaviors: list[Behavior]) -> str:
    """behaviors/REFERENCE.md: every behavior by category, then by ID."""
    text = (
        "# Behavior reference\n\n"
        "<!-- Generated from behaviors/*/behavior.yaml. Do not edit; regenerate with\n"
        "     tools/behaviors/gen_behaviors.py --behaviors behaviors --write-reference -->\n\n"
        "Every behavior, by category. A name without `&` has no keymap token: a\n"
        "keymap cannot name it directly. *Params* are the keymap arguments in order\n"
        "(one in brackets takes no keymap cell). *Family* is the build-out group, *For*\n"
        "the device types it is recommended for, and *Needs* the host outputs it\n"
        "requires. See [README.md](README.md) for the fields.\n"
    )
    for category, title in CATEGORY_TITLES.items():
        rows = [behavior for behavior in behaviors if behavior.category == category]
        if not rows:
            continue
        text += (f"\n## {title}\n\n"
                 "| Behavior | ID | Params | Family | For | Needs | Summary |\n"
                 "| --- | --- | --- | --- | --- | --- | --- |\n")
        text += "".join(_reference_row(behavior) for behavior in rows)
    return text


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
        "include/remappr/behavior_packages.gen.inc": render_c_packages,
        "include/remappr/behavior_press.gen.inc": render_c_press,
        "include/remappr/behavior_release.gen.inc": render_c_release,
        "include/remappr/behavior_tick.gen.inc": render_c_tick,
        "include/remappr/behavior_deadline.gen.inc": render_c_deadline,
        "include/remappr/behavior_stuck.gen.inc": render_c_stuck,
        "include/remappr/behavior_excluded.gen.inc": render_c_excluded,
        "include/remappr/behavior_info.gen.inc": render_c_info,
        "Kconfig.behaviors": render_kconfig,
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
    if args.write_reference:
        write_if_changed(root / REFERENCE_FILE, render_reference(behaviors))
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
    mode.add_argument("--write-reference", action="store_true",
                      help=f"regenerate {REFERENCE_FILE} from the manifests")
    try:
        run(parser.parse_args())
    except (ManifestError, OSError, yaml.YAMLError) as error:
        print(f"behavior catalog error: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
