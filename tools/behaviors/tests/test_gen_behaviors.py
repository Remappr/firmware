# SPDX-License-Identifier: Apache-2.0
"""Rules of the behavior catalog generator, and the repo's own catalog."""
import shutil
import subprocess
import sys
from pathlib import Path

import pytest
import yaml

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools" / "behaviors"))

import gen_behaviors as gen  # noqa: E402

BASE = {
    "name": "sample",
    "id": 50,
    "const": "SAMPLE",
    "family": "core",
    "category": "keys",
    "summary": "A sample behavior",
    "params": [{"name": "key", "type": "key", "slot": "tap"}],
    "recommended_for": ["keyboard"],
    "requires": ["keyboard"],
}


def manifest(**changes):
    return {**BASE, **changes}


def parse(**changes):
    raw = manifest(**changes)
    return gen.parse_manifest(raw, raw["name"], "test")


def write_catalog(root, *manifests):
    for raw in manifests:
        folder = root / raw["name"]
        folder.mkdir()
        (folder / "behavior.yaml").write_text(yaml.safe_dump(raw), encoding="utf-8")


def test_repo_catalog_is_valid_and_locked():
    behaviors = gen.load_behaviors(ROOT / "behaviors")
    lock = gen.read_lock(ROOT / "behaviors" / gen.LOCK_FILE)
    assert gen.changed_lock_entries(behaviors, lock) == []
    assert gen.unlocked_behaviors(behaviors, lock) == []


def test_repo_catalog_keeps_the_original_ids():
    lock = gen.read_lock(ROOT / "behaviors" / gen.LOCK_FILE)
    assert (lock[0], lock[2], lock[3], lock[25], lock[39]) == (
        "block", "key", "modtap", "taptoggle", "stickykey")
    assert sorted(lock)[:40] == list(range(40))


@pytest.mark.parametrize("changes, message", [
    ({"id": 0x80}, "core id"),
    ({"id": 0xC0}, "reserved for products"),
    ({"id": True}, "integer"),
    ({"const": "lower"}, "UPPER_SNAKE"),
    ({"family": "nope"}, "unknown family"),
    ({"category": "nope"}, "unknown category"),
    ({"summary": "closes */ a comment"}, "one plain line"),
    ({"recommended_for": ["toaster"]}, "unknown recommended_for"),
    ({"requires": ["toaster"]}, "unknown requires"),
    ({"extra": 1}, "unknown fields"),
    ({"params": [{"name": "x", "type": "nope", "slot": "tap"}]}, "unknown param type"),
    ({"params": [{"name": "x", "type": "key", "slot": "nope"}]}, "unknown param slot"),
    ({"params": [{"name": "a", "type": "key", "slot": "tap"},
                 {"name": "b", "type": "key", "slot": "tap"}]}, "same slot"),
])
def test_invalid_manifest_is_refused(changes, message):
    with pytest.raises(gen.ManifestError, match=message):
        parse(**changes)


def test_folder_must_match_name():
    with pytest.raises(gen.ManifestError, match="must match folder"):
        gen.parse_manifest(manifest(), "other", "test")


@pytest.mark.parametrize("second", [
    {"name": "other", "const": "OTHER"},
    {"name": "other", "id": 51},
])
def test_duplicate_id_or_const_is_refused(tmp_path, second):
    write_catalog(tmp_path, manifest(), manifest(**second))
    with pytest.raises(gen.ManifestError, match="already used"):
        gen.load_behaviors(tmp_path)


def test_locked_id_cannot_change_or_disappear():
    behaviors = [parse()]
    assert gen.changed_lock_entries(behaviors, {50: "sample"}) == []
    assert gen.changed_lock_entries(behaviors, {50: "renamed"})
    assert gen.changed_lock_entries(behaviors, {50: "sample", 51: "removed"})


def test_new_behavior_is_reported_as_unlocked():
    assert [b.name for b in gen.unlocked_behaviors([parse()], {})] == ["sample"]


def test_rendered_outputs():
    behaviors = [
        parse(),
        parse(name="hidden", id=51, const="HIDDEN", family="macros", params=[], token=False),
    ]
    c_ids = gen.render_c_ids(behaviors)
    assert "REMAPPR_BH_SAMPLE = 50," in c_ids
    assert "#define RBH_HIDDEN 51\n" in gen.render_dt_ids(behaviors)
    tokens = gen.render_dt_tokens(behaviors)
    assert 'sample: sample {\n\tcompatible = "remappr,action-1";' in tokens
    assert "hidden" not in tokens
    gate = gen.render_c_family(behaviors)
    assert "case REMAPPR_BH_HIDDEN:\n\t\treturn REMAPPR_BEHAVIOR_HAS_MACROS;" in gate
    assert "REMAPPR_BH_SAMPLE" not in gate


def test_banner_is_a_single_comment():
    banner = gen.render_c_ids([parse()]).splitlines()[0]
    assert banner.count("/*") == 1 and banner.count("*/") == 1


def test_generation_keeps_unchanged_files(tmp_path):
    behaviors = [parse()]
    gen.generate(behaviors, tmp_path)
    path = tmp_path / "include/remappr/behavior_ids.gen.h"
    before = path.stat().st_mtime_ns
    gen.generate(behaviors, tmp_path)
    assert path.stat().st_mtime_ns == before


MOUSE = manifest(
    name="mouse", id=17, const="MOUSE", category="pointer", requires=["pointer"],
    params=[{"name": "op", "type": "mouse_op", "slot": "tap"},
            {"name": "code", "type": "mouse_code", "slot": "hold"}],
)
ALIAS = {
    "name": "samplealias",
    "id": 0x80,
    "const": "SAMPLE_ALIAS",
    "uses": "mouse",
    "set": {"tap": "KEY"},
    "summary": "A sample alias",
    "params": [{"name": "button", "type": "button", "slot": "hold"}],
}


def resolved_alias(**changes):
    raw = {**ALIAS, **changes}
    target = gen.parse_manifest(MOUSE, "mouse", "test")
    return target, gen.resolve_aliases([target, gen.parse_manifest(raw, raw["name"], "test")])[1]


def test_alias_inherits_from_target_and_lowers_to_it():
    target, alias = resolved_alias()
    assert (alias.family, alias.category, alias.requires) == (
        target.family, target.category, target.requires)
    lowering = gen.render_c_lowering([target, alias])
    assert ("case RBH_SAMPLE_ALIAS:\n\t\tb->type = REMAPPR_BH_MOUSE;\n"
            "\t\tb->tap = REMAPPR_MOUSE_KEY;\n\t\tb->hold = t->p0;\n\t\tbreak;") in lowering


def test_alias_is_devicetree_only():
    target, alias = resolved_alias()
    assert "SAMPLE_ALIAS" not in gen.render_c_ids([target, alias])
    assert "SAMPLE_ALIAS" not in gen.render_c_family([target, alias])
    assert "#define RBH_SAMPLE_ALIAS 128\n" in gen.render_dt_ids([target, alias])
    assert "samplealias: samplealias {" in gen.render_dt_tokens([target, alias])


@pytest.mark.parametrize("changes, message", [
    ({"id": 0x7F}, "alias id"),
    ({"id": 0xC0}, "alias id"),
    ({"set": {"code": "KEY"}}, "unknown set slot"),
    ({"set": {"hold": "KEY"}}, "both use"),
    ({"set": {"tap": "key"}}, "UPPER_SNAKE"),
    ({"family": "core"}, "unknown fields"),
])
def test_invalid_alias_is_refused(changes, message):
    raw = {**ALIAS, **changes}
    with pytest.raises(gen.ManifestError, match=message):
        gen.parse_manifest(raw, raw["name"], "test")


@pytest.mark.parametrize("uses", ["missing", "other", "sample"])
def test_alias_target_must_be_a_real_mapped_behavior(uses):
    other = gen.parse_manifest({**ALIAS, "name": "other", "id": 0x81, "const": "OTHER"},
                               "other", "test")
    alias = gen.parse_manifest({**ALIAS, "uses": uses}, ALIAS["name"], "test")
    with pytest.raises(gen.ManifestError):
        gen.resolve_aliases([parse(), other, alias])


def test_optional_param_takes_no_keymap_cell():
    params = [{"name": "route", "type": "output_action", "slot": "tap"},
              {"name": "profile", "type": "output_profile", "slot": "hold", "optional": True}]
    behavior = parse(params=params)
    assert '#action-cells = <1>;' in gen.render_dt_tokens([behavior])
    assert "b->hold = t->p1;" in gen.render_c_lowering([behavior])


def test_optional_param_must_come_last():
    params = [{"name": "route", "type": "output_action", "slot": "tap", "optional": True},
              {"name": "profile", "type": "output_profile", "slot": "hold"}]
    with pytest.raises(gen.ManifestError, match="must come last"):
        parse(params=params)


def test_repo_aliases():
    behaviors = gen.load_behaviors(ROOT / "behaviors")
    aliases = [b for b in behaviors if b.target]
    assert [b.id for b in aliases] == list(range(0x80, 0x98))
    assert all(gen._lowering(b)[0].startswith("b->type = REMAPPR_BH_") for b in aliases)
    assert next(b for b in behaviors if b.name == "stickykey").token


@pytest.mark.parametrize("expression, valid", [
    ("REMAPPR_PARAMS_OK_5(3, 0)", True),       # &momentary: layer 3 of 4
    ("REMAPPR_PARAMS_OK_5(4, 0)", False),
    ("REMAPPR_PARAMS_OK_3(0xE1, 4)", True),    # &modtap
    ("REMAPPR_PARAMS_OK_3(0x100, 4)", False),
    ("REMAPPR_PARAMS_OK_17(0, 4)", True),      # &mouse KEY: five buttons
    ("REMAPPR_PARAMS_OK_17(1, 4)", False),     # &mouse MOVE: four directions
    ("REMAPPR_PARAMS_OK_18(7, 0)", True),      # &output
    ("REMAPPR_PARAMS_OK_18(8, 0)", False),
    ("REMAPPR_PARAMS_OK_128(4, 0)", True),     # &mousebtn
    ("REMAPPR_PARAMS_OK_128(5, 0)", False),
])
def test_generated_param_checks_compile(tmp_path, expression, valid):
    compiler = shutil.which("gcc")
    if compiler is None:
        pytest.skip("gcc not installed")
    gen.generate(gen.load_behaviors(ROOT / "behaviors"), tmp_path)
    source = tmp_path / "check.c"
    source.write_text(
        "#include <remappr/behavior_table.h>\n"
        "#define REMAPPR_PARAM_LAYERS 4\n#define REMAPPR_BEHAVIOR_DYNMACRO_SLOTS 2\n"
        "#include <remappr/behavior_params.gen.h>\n"
        f'_Static_assert({expression}, "out of range");\n', encoding="utf-8")
    result = subprocess.run(
        [compiler, "-std=gnu11", "-fsyntax-only", "-I", str(tmp_path / "include"),
         "-I", str(ROOT / "include"), str(source)],
        capture_output=True, text=True, check=False)
    assert (result.returncode == 0) == valid, result.stderr
