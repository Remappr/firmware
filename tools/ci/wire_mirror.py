#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Fail when a host copy of a wire value drifts from include/remappr/wire_constants.h.

    tools/ci/wire_mirror.py                      # C header vs control_cli (Python)
    tools/ci/wire_mirror.py --ts <client>/src    # ... and the client lib (TypeScript)

wire_constants.h is the one source of the frozen wire values; control_cli and the
client lib copy them by hand (docs: usb-ids plan Q15: hand mirrors plus this
check, no code generation). MIRRORS below names, for every REMAPPR_WIRE_* value,
where each host keeps its copy, or None where a host has none. A header value
missing from MIRRORS fails too, so a new wire value forces that decision.

Host files are read as text (Python by its AST, TypeScript by a few patterns):
nothing is imported or executed. Exits 1 on any mismatch and lists them.
"""

import argparse
import ast
import os
import re
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
HEADER = os.path.join(ROOT, "include", "remappr", "wire_constants.h")
PY_DIR = os.path.join(ROOT, "tools", "control_cli")
TS_FILES = {"protocol": "clients/remappr/protocol.ts",
            "identity": "clients/remappr/deviceIdentity.ts"}

# header name (without REMAPPR_WIRE_) -> (python ref, typescript ref).
# A ref is "file:path" (file: remappr_proto / remappr_link, or protocol /
# identity for TypeScript); path is NAME, NAME[i], NAME.member, or NAME@value
# (the key whose value is "value", for name tables keyed by the wire value).
MIRRORS = {
    "UNIVERSAL_TAG": ("remappr_proto:UNIVERSAL_TAG", "protocol:UNIVERSAL_TAG"),
    "SEALED_TAG": ("remappr_proto:SEALED_TAG", "protocol:SEALED_TAG"),
    "PEER_PIPE_TAG": (None, None),  # node bus only, no host speaks it
    "UCH_LEN": ("remappr_proto:UCH_LEN", "protocol:UCH_LEN"),
    "UCH_VERSION": ("remappr_proto:UCH_VERSION", "protocol:UCH_VERSION"),
    "UCH_REQUEST_ID_NONE": ("remappr_proto:UCH_REQUEST_ID_NONE",
                            "protocol:UCH_REQ_FIRE_AND_FORGET"),
    "UCH_FLAG_RESP": ("remappr_proto:UCH_FLAG_RESP", "protocol:UchFlag.RESP"),
    "UCH_FLAG_EVENT": ("remappr_proto:UCH_FLAG_EVENT", "protocol:UchFlag.EVENT"),
    "UCH_FLAG_FRAG_MORE": ("remappr_proto:UCH_FLAG_FRAG_MORE", "protocol:UchFlag.FRAG_MORE"),
    "UCH_FLAG_FRAG_FIRST": ("remappr_proto:UCH_FLAG_FRAG_FIRST",
                            "protocol:UchFlag.FRAG_FIRST"),
    "CMD_AUTH_BEGIN": ("remappr_link:CMD_CONTROL_AUTH_BEGIN", "protocol:Cmd.CONTROL_AUTH_BEGIN"),
    "CMD_AUTH_FINISH": ("remappr_link:CMD_CONTROL_AUTH_FINISH",
                        "protocol:Cmd.CONTROL_AUTH_FINISH"),
    "CTRL_USAGE_PAGE": ("remappr_proto:CONTROL_USAGE_PAGE", "protocol:USB_USAGE_PAGE"),
    "CTRL_USAGE": ("remappr_proto:CONTROL_USAGE", "protocol:USB_USAGE"),
    "ID_MAGIC_0": ("remappr_proto:ID_MAGIC[0]", "identity:IDENTITY_MAGIC[0]"),
    "ID_MAGIC_1": ("remappr_proto:ID_MAGIC[1]", "identity:IDENTITY_MAGIC[1]"),
    "ID_MAGIC_2": ("remappr_proto:ID_MAGIC[2]", "identity:IDENTITY_MAGIC[2]"),
    "ID_MAGIC_3": ("remappr_proto:ID_MAGIC[3]", "identity:IDENTITY_MAGIC[3]"),
    "ID_HDR_LEN": ("remappr_proto:ID_HDR_LEN", "identity:HDR_LEN"),
    "ID_CRC_LEN": (None, "identity:CRC_LEN"),  # Python slices the CRC inline
    "PROTO_MAJOR": (None, None),  # = UCH_VERSION; hosts read it from the block
    "PROTO_MINOR": (None, None),
    "ID_PERSONALITY": ("remappr_proto:ID_FIELD_NAMES@personality", "identity:FIELDS.personality"),
    "ID_FLAGS": ("remappr_proto:ID_FIELD_NAMES@flags", "identity:FIELDS.flags"),
    "ID_HW_CAPS": ("remappr_proto:ID_FIELD_NAMES@hw_caps", "identity:FIELDS.hwCaps"),
    "ID_UID": ("remappr_proto:ID_FIELD_NAMES@uid", "identity:FIELDS.uid"),
    "ID_CLUSTER": ("remappr_proto:ID_FIELD_NAMES@cluster", "identity:FIELDS.clusterId"),
    "ID_FW_VERSION": ("remappr_proto:ID_FIELD_NAMES@fw_version", "identity:FIELDS.fwVersion"),
    "ID_BOARD": ("remappr_proto:ID_FIELD_NAMES@board", "identity:FIELDS.board"),
    "ID_CONFIG_VERSION": ("remappr_proto:ID_FIELD_NAMES@config_version",
                          "identity:FIELDS.configVersion"),
    "ID_NODE": ("remappr_proto:ID_FIELD_NAMES@node", "identity:FIELDS.nodes"),
    "ID_NODE_LEN": ("remappr_proto:ID_NODE_LEN", "identity:NODE_LEN"),
    "IDN_ONLINE": ("remappr_proto:ID_NODE_STATE_NAMES@online", "identity:NodeState.ONLINE"),
    "IDN_SECURED": ("remappr_proto:ID_NODE_STATE_NAMES@secured", "identity:NodeState.SECURED"),
    "IDN_MEMBER": ("remappr_proto:ID_NODE_STATE_NAMES@member", "identity:NodeState.MEMBER"),
    "IDF_AUTH_REQUIRED": ("remappr_proto:ID_FLAG_NAMES@auth-required",
                          "identity:IdentityFlag.AUTH_REQUIRED"),
    "IDF_CONFIG_LOCKED": ("remappr_proto:ID_FLAG_NAMES@config-locked",
                          "identity:IdentityFlag.CONFIG_LOCKED"),
    "IDF_BOOTLOADER": ("remappr_proto:ID_FLAG_NAMES@bootloader", "identity:IdentityFlag.BOOTLOADER"),
    "IDF_SAFE_MODE": ("remappr_proto:ID_FLAG_NAMES@safe-mode", "identity:IdentityFlag.SAFE_MODE"),
    "IDF_FACTORY_CONFIG": ("remappr_proto:ID_FLAG_NAMES@factory-config",
                           "identity:IdentityFlag.FACTORY_CONFIG"),
    "IDF_LINK_BUSY": ("remappr_proto:ID_FLAG_NAMES@link-busy", "identity:IdentityFlag.LINK_BUSY"),
    "IDF_COORDINATOR": ("remappr_proto:ID_FLAG_NAMES@coordinator",
                        "identity:IdentityFlag.COORDINATOR"),
    "IDF_RELAYS": ("remappr_proto:ID_FLAG_NAMES@relays", "identity:IdentityFlag.RELAYS"),
    "IDF_DEV_USB_IDS": ("remappr_proto:ID_FLAG_NAMES@dev-usb-ids",
                        "identity:IdentityFlag.DEV_USB_IDS"),
}

_DEFINE = re.compile(r"^#define\s+REMAPPR_WIRE_(\w+)\s+(\w+)", re.MULTILINE)
_INT_EXPR = re.compile(r"^[0-9a-fA-FxX\s<>|()+]+$")


def header_values(text: str) -> dict:
    """{name: int} of every REMAPPR_WIRE_* define; aliases resolved."""
    raw = dict(_DEFINE.findall(text))
    out = {}
    for name, val in raw.items():
        while val.startswith("REMAPPR_WIRE_"):
            val = raw[val[len("REMAPPR_WIRE_"):]]
        out[name] = int(val.rstrip("uU"), 0)
    return out


def _int(expr: str):
    """An integer expression of literals, shifts and ors, or None."""
    expr = expr.strip().rstrip(",;").strip()
    return eval(expr) if expr and _INT_EXPR.match(expr) else None  # filtered: ints only


# ---- Python ----------------------------------------------------------------

def python_constants(text: str) -> dict:
    """{name: value} of the module's top-level literal assignments."""
    out = {}
    for node in ast.parse(text).body:
        if isinstance(node, ast.Assign) and len(node.targets) == 1 \
                and isinstance(node.targets[0], ast.Name):
            try:
                out[node.targets[0].id] = ast.literal_eval(node.value)
            except ValueError:
                pass
    return out


def python_lookup(consts: dict, path: str):
    if "@" in path:
        name, want = path.split("@", 1)
        hits = [k for k, v in consts.get(name, {}).items() if v == want]
        return hits[0] if len(hits) == 1 else None
    m = re.fullmatch(r"(\w+)\[(\d+)\]", path)
    if m:
        seq = consts.get(m.group(1))
        return seq[int(m.group(2))] if seq is not None and int(m.group(2)) < len(seq) else None
    return consts.get(path)


# ---- TypeScript ------------------------------------------------------------

def _ts_block(text: str, name: str) -> str | None:
    """The text between the braces/brackets that open `const NAME ... = `."""
    m = re.search(r"const\s+" + re.escape(name) + r"\b[^=]*=\s*", text)
    if not m:
        return None
    i = m.end()
    while i < len(text) and text[i] not in "{[\n":
        i += 1
    if i >= len(text) or text[i] == "\n":
        return None
    opener, closer = text[i], "}" if text[i] == "{" else "]"
    depth = 0
    for j in range(i, len(text)):
        depth += text[j] == opener
        depth -= text[j] == closer
        if depth == 0:
            return text[i + 1:j]
    return None


def ts_lookup(text: str, path: str):
    m = re.fullmatch(r"(\w+)\[(\d+)\]", path)
    if m:
        body = _ts_block(text, m.group(1))
        items = [_int(x) for x in body.split(",")] if body is not None else []
        items = [x for x in items if x is not None]
        return items[int(m.group(2))] if int(m.group(2)) < len(items) else None
    if "." in path:
        name, member = path.split(".", 1)
        body = _ts_block(text, name)
        if body is None:
            return None
        row = re.search(r"^\s*" + re.escape(member) + r"\s*:\s*([^,\n]+)", body, re.MULTILINE)
        if row:
            return _int(row.group(1))
        # Map rows: [value, (id, v) => (id.member = ...)]
        row = re.search(r"\[\s*([^,\[\]]+?)\s*,\s*\([^)]*\)\s*=>[\s(]*id\."
                        + re.escape(member) + r"\b", body)
        return _int(row.group(1)) if row else None
    m = re.search(r"const\s+" + re.escape(path) + r"\b[^=\n]*=\s*([^\n]+)", text)
    return _int(re.sub(r"\s*(//.*|as const)$", "", m.group(1))) if m else None


# ---- check -----------------------------------------------------------------

def check(header_text: str, py_texts: dict, ts_texts: dict | None) -> list[str]:
    """Every problem found, as one line each; empty when the copies agree."""
    values = header_values(header_text)
    problems = [f"REMAPPR_WIRE_{n}: not in MIRRORS (say where hosts keep it, or None)"
                for n in values if n not in MIRRORS]
    problems += [f"REMAPPR_WIRE_{n}: in MIRRORS but not in the header"
                 for n in MIRRORS if n not in values]
    py_consts = {f: python_constants(t) for f, t in py_texts.items()}
    for name, (py_ref, ts_ref) in MIRRORS.items():
        if name not in values:
            continue
        want = values[name]
        for lang, ref, look in (("python", py_ref, lambda f, p: python_lookup(py_consts[f], p)),
                                ("typescript", ts_ref if ts_texts is not None else None,
                                 lambda f, p: ts_lookup(ts_texts[f], p))):
            if ref is None:
                continue
            f, p = ref.split(":", 1)
            got = look(f, p)
            if got != want:
                shown = "missing" if got is None else hex(got) if isinstance(got, int) else got
                problems.append(f"REMAPPR_WIRE_{name} = {hex(want)}: {lang} {ref} is {shown}")
    return problems


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--ts", metavar="SRC",
                    help="also check the client lib (its src/ directory)")
    args = ap.parse_args(argv)
    with open(HEADER) as f:
        header = f.read()
    py = {}
    for name in ("remappr_proto", "remappr_link"):
        with open(os.path.join(PY_DIR, name + ".py")) as f:
            py[name] = f.read()
    ts = None
    if args.ts:
        ts = {}
        for key, rel in TS_FILES.items():
            with open(os.path.join(args.ts, rel)) as f:
                ts[key] = f.read()
    problems = check(header, py, ts)
    for p in problems:
        print(p)
    checked = "Python + TypeScript" if ts is not None else "Python"
    print(f"wire_mirror: {len(problems)} problem(s), {checked} checked against "
          "wire_constants.h")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
