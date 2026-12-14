# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Rules of the behavior catalog generator, and the repo's own catalog."""
import sys
from pathlib import Path
from types import SimpleNamespace

import pytest
import yaml

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools" / "behaviors"))

import check_keymap  # noqa: E402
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


def test_repo_reference_is_current():
    behaviors = gen.load_behaviors(ROOT / "behaviors")
    committed = (ROOT / "behaviors" / gen.REFERENCE_FILE).read_text(encoding="utf-8")
    assert committed == gen.render_reference(behaviors), (
        "behaviors/REFERENCE.md is out of date: run "
        "tools/behaviors/gen_behaviors.py --behaviors behaviors --write-reference")


def test_reference_lists_every_behavior_once():
    behaviors = gen.load_behaviors(ROOT / "behaviors")
    rows = [line for line in gen.render_reference(behaviors).splitlines()
            if line.startswith("| `")]
    assert len(rows) == len(behaviors)
    alias = next(behavior for behavior in behaviors if behavior.target is not None)
    assert any(f"alias of `&{alias.target}`" in row for row in rows)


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
    assert "case REMAPPR_BH_HIDDEN:\n\t\treturn REMAPPR_BH_BUILT_HIDDEN;" in gate
    assert "(defined(CONFIG_REMAPPR_BH_HIDDEN) && REMAPPR_BEHAVIOR_HAS_MACROS)" in gate
    assert "(defined(CONFIG_REMAPPR_BH_SAMPLE))" in gate, "core: the option alone"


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
    assert [b.id for b in aliases] == list(range(0x80, 0x99))  # through &peerpair 0x98
    assert all(gen._lowering(b)[0].startswith("b->type = REMAPPR_BH_") for b in aliases)
    assert next(b for b in behaviors if b.name == "stickykey").token


def test_alias_can_override_target_metadata():
    _, alias = resolved_alias(category="system", recommended_for=["mouse"], requires=[])
    assert (alias.category, alias.recommended_for, alias.requires) == ("system", ("mouse",), ())


@pytest.mark.parametrize("changes, message", [
    ({"category": "nope"}, "unknown category"),
    ({"recommended_for": ["toaster"]}, "unknown recommended_for"),
    ({"requires": ["toaster"]}, "unknown requires"),
])
def test_invalid_alias_override_is_refused(changes, message):
    raw = {**ALIAS, **changes}
    with pytest.raises(gen.ManifestError, match=message):
        gen.parse_manifest(raw, raw["name"], "test")


@pytest.mark.parametrize("handlers, message", [
    ("key_press", "must be a mapping"),
    ({"cancel": "x"}, "unknown handlers"),
    ({"release": "Bad-Name"}, "invalid release"),
    ({"press": "Bad-Name"}, "invalid press"),
    ({"tick": "x_tick"}, "go together"),
    ({"tick": "x_tick", "deadline": "x_due", "order": "1"}, "must be an integer"),
])
def test_invalid_handlers_are_refused(handlers, message):
    with pytest.raises(gen.ManifestError, match=message):
        parse(handlers=handlers)


def test_package_with_handlers_needs_code_and_test(tmp_path):
    write_catalog(tmp_path, manifest(handlers={"press": "sample_press"}))
    with pytest.raises(gen.ManifestError, match="missing required test.c"):
        gen.load_behaviors(tmp_path)
    (tmp_path / "sample" / "test.c").write_text("", encoding="utf-8")
    with pytest.raises(gen.ManifestError, match="missing sample.c"):
        gen.load_behaviors(tmp_path)
    (tmp_path / "sample" / "sample.c").write_text("", encoding="utf-8")
    assert gen.load_behaviors(tmp_path)[0].handlers == {"press": "sample_press"}


def test_shared_engine_helper_needs_no_package_code(tmp_path):
    write_catalog(tmp_path, manifest(handlers={"press": "eng_shared_press"}))
    (tmp_path / "sample" / "test.c").write_text("", encoding="utf-8")
    behaviors = gen.load_behaviors(tmp_path)
    assert "sample.c" not in gen.render_c_packages(behaviors)


def test_behaviors_sharing_a_handler_share_a_case():
    shared = {"press": "eng_shared_press"}
    behaviors = [parse(handlers=shared), parse(name="other", id=51, const="OTHER", handlers=shared)]
    assert ("\tcase REMAPPR_BH_SAMPLE:\n#endif\n#if REMAPPR_BH_BUILT_OTHER\n"
            "\tcase REMAPPR_BH_OTHER:\n#endif\n"
            "\t\teng_shared_press(e, pos, bh, &ctx);\n\t\tbreak;") in gen.render_c_press(behaviors)


def test_timer_order_must_be_unique():
    timer = {"tick": "a_tick", "deadline": "a_due", "order": 1}
    behaviors = [parse(handlers=timer),
                 parse(name="other", id=51, const="OTHER", handlers=timer)]
    with pytest.raises(gen.ManifestError, match="order 1 is used by sample"):
        gen.check_timer_order(behaviors)


def test_rendered_dispatch():
    first = parse(handlers={"press": "sample_press", "tick": "sample_tick",
                            "deadline": "sample_due", "order": 20})
    second = parse(name="early", id=51, const="EARLY", latches=True,
                   handlers={"press": "early_press", "tick": "early_tick",
                             "deadline": "early_due", "order": 10})
    legacy = parse(name="legacy", id=52, const="LEGACY")
    behaviors = [first, second, legacy]
    assert '#include "sample/sample.c"\n' in gen.render_c_packages(behaviors)
    assert "legacy" not in gen.render_c_packages(behaviors)
    press = gen.render_c_press(behaviors)
    assert "case REMAPPR_BH_SAMPLE:\n\t\tsample_press(e, pos, bh, &ctx);\n\t\tbreak;" in press
    assert "LEGACY" not in press
    tick = gen.render_c_tick(behaviors)
    assert tick.index("early_tick") < tick.index("sample_tick")
    held = parse(name="held", id=53, const="HELD",
                 handlers={"press": "held_press", "release": "held_release"})
    release = gen.render_c_release([held, *behaviors])
    assert "\theld_release(e, pos, ps);\n" in release
    assert "sample" not in release
    assert "early_due(e, &due)" in gen.render_c_deadline(behaviors)
    stuck = gen.render_c_stuck(behaviors)
    assert "{ .cell = { .type = REMAPPR_BH_EARLY, .tap = 4 }, .latches = true }," in stuck
    assert "LEGACY" not in stuck


def test_repo_behaviors_all_own_their_handlers():
    for behavior in gen.load_behaviors(ROOT / "behaviors"):
        if behavior.target is None:
            assert behavior.handlers is not None, behavior.name


def test_c_constants_reads_enums_and_defines():
    values = check_keymap.c_constants(
        "enum a { A_ONE = 2, /* note */ A_TWO, };\n#define A_LAST A_TWO\n#define B_MAX 0xFFU\n"
        .replace("A_", "REMAPPR_A_").replace("B_MAX", "REMAPPR_B_MAX"))
    assert (values["REMAPPR_A_TWO"], values["REMAPPR_A_LAST"], values["REMAPPR_B_MAX"]) == (3, 3, 255)


def repo_constants():
    values = {}
    for header in ("behavior_table.h", "behavior.h"):
        text = (ROOT / "lib" / "behavior" / "include" / "remappr" / header).read_text(
            encoding="utf-8")
        values.update(check_keymap.c_constants(text))
    return values


def fake_token(name, behavior_id):
    return SimpleNamespace(name=name, props={"bh-type": SimpleNamespace(val=behavior_id)})


def fake_action(token, **cells):
    return SimpleNamespace(controller=token, data=cells)


def fake_edt(actions, **composites):
    parent = SimpleNamespace(props={"max-layers": SimpleNamespace(val=4)})
    layer = SimpleNamespace(name="layer_1", parent=parent,
                            props={"actions": SimpleNamespace(val=actions)})
    return SimpleNamespace(compat2okay={"remappr,keymap-layer": [layer], **composites})


def check(edt):
    behaviors = gen.load_behaviors(ROOT / "behaviors")
    return check_keymap.check_edt(edt, behaviors, repo_constants(), 2)


def test_keymap_error_names_key_value_and_limit():
    momentary = fake_token("momentary", 5)
    actions = [fake_action(momentary, param0=3)] * 3 + [fake_action(momentary, param0=7)]
    assert check(fake_edt(actions)) == [
        "layer_1 position 3: &momentary layer 7 is out of range (keymap has 4 layers)"]


@pytest.mark.parametrize("behavior_id, cells, valid", [
    (3, {"param0": 0xE1, "param1": 4}, True),      # &modtap
    (3, {"param0": 0x100, "param1": 4}, False),
    (17, {"param0": 0, "param1": 4}, True),        # &mouse KEY: five buttons
    (17, {"param0": 1, "param1": 4}, False),       # &mouse MOVE: four directions
    (18, {"param0": 7}, True),                     # &output
    (18, {"param0": 8}, False),
    (128, {"param0": 4}, True),                    # &mousebtn
    (128, {"param0": 5}, False),
    (35, {"param0": 1}, True),                     # &playmacro: two slots
    (35, {"param0": 2}, False),
])
def test_keymap_param_limits(behavior_id, cells, valid):
    errors = check(fake_edt([fake_action(fake_token("token", behavior_id), **cells)]))
    assert (not errors) == valid, errors


def test_keymap_check_covers_composites():
    bad = fake_action(fake_token("momentary", 5), param0=9)
    good = fake_action(fake_token("key", 2), param0=4)
    multitap = SimpleNamespace(name="dance", props={"steps": SimpleNamespace(val=[good, bad])})
    modswap = SimpleNamespace(name="swap", props={"normal": SimpleNamespace(val=[good]),
                                                  "swapped": SimpleNamespace(val=[bad])})
    errors = check(fake_edt([good], **{"remappr,multitap": [multitap],
                                       "remappr,modswap": [modswap]}))
    assert [error.split(":")[0] for error in errors] == ["dance step 1", "swap swapped"]


def test_keymap_check_refuses_unknown_behavior():
    errors = check(fake_edt([fake_action(fake_token("mystery", 0xFE))]))
    assert errors == ["layer_1 position 0: &mystery has unknown behavior id 254"]


def test_image_without_layers_passes():
    assert check_keymap.check_edt(SimpleNamespace(compat2okay={}), [], {}, 2) == []


def test_keymap_check_refuses_a_behavior_not_built():
    behaviors = gen.load_behaviors(ROOT / "behaviors")
    built = check_keymap.built_behaviors(
        "CONFIG_REMAPPR_BH_KEY=y\nCONFIG_REMAPPR_BH_MOUSE=y\n"
        "CONFIG_REMAPPR_BH_MODTAP=y\n# CONFIG_REMAPPR_BEHAVIOR_TAP_HOLD is not set\n",
        behaviors)
    assert built == {"key", "mouse"}, "a family off builds none of its behaviors"
    actions = [fake_action(fake_token("key", 2), param0=4),
               fake_action(fake_token("mousebtn", 128), param0=0),
               fake_action(fake_token("momentary", 5), param0=1)]
    errors = check_keymap.check_edt(fake_edt(actions), behaviors, repo_constants(), 2, built)
    assert errors == ["layer_1 position 2: &momentary is not built in this image "
                      "(set CONFIG_REMAPPR_BH_MOMENTARY=y)"]


def macro_graph(edges, types=()):
    """An edt with one remappr,macro node per key of @p edges, each calling the
    named macros or type nodes after one plain step."""
    nodes = {name: SimpleNamespace(name=name, compats=["remappr,macro"], props={})
             for name in edges}
    nodes.update({name: SimpleNamespace(name=name, compats=["remappr,type"], props={})
                  for name in types})
    plain = SimpleNamespace(name="mtap", compats=["remappr,macro-step"])
    for name, targets in edges.items():
        steps = [fake_action(plain)] + [fake_action(nodes[target]) for target in targets]
        nodes[name].props["steps"] = SimpleNamespace(val=steps)
    return SimpleNamespace(compat2okay={"remappr,macro": [nodes[name] for name in edges]})


def chain(count):
    return {f"m{i}": [f"m{i + 1}"] if i + 1 < count else [] for i in range(count)}


def test_macro_calls_nest_up_to_the_depth():
    assert check_keymap.check_macro_calls(macro_graph(chain(5)), 4) == []
    assert check_keymap.check_macro_calls(macro_graph(chain(6)), 4) == [
        "m0: macro nests 5 calls, the image plays 4 (CONFIG_REMAPPR_BEHAVIOR_MACRO_CALL_DEPTH)"]


def test_macro_call_to_a_type_counts():
    edt = macro_graph({"a": ["type_x"]}, types=["type_x"])
    assert check_keymap.check_macro_calls(edt, 1) == []
    assert len(check_keymap.check_macro_calls(edt, 0)) == 1, "depth 0 refuses any call"


def test_macro_call_cycle_is_refused():
    edt = macro_graph({"a": ["b"], "b": ["c"], "c": ["b"]})
    assert check_keymap.check_macro_calls(edt, 16) == [
        "a: macro calls form a cycle (b -> c -> b)"]


def test_rendered_kconfig():
    key = parse(name="key", id=60, const="KEY", recommended_for=["keyboard", "mouse"])
    tap = parse(name="tap", id=61, const="TAP", family="tap_hold", recommended_for=["keyboard"])
    kconfig = gen.render_kconfig([key, tap])
    assert "config REMAPPR_BH_KEY\n\tbool \"&key: " in kconfig
    assert ("default y if REMAPPR_BEHAVIORS_RECOMMENDED && (!REMAPPR_BEHAVIOR_TYPED || "
            "REMAPPR_BEHAVIOR_FOR_KEYBOARD || REMAPPR_BEHAVIOR_FOR_MOUSE)") in kconfig
    assert "config REMAPPR_BEHAVIOR_TAP_HOLD_CHOSEN\n\tdef_bool REMAPPR_BH_TAP\n" in kconfig
    assert "!REMAPPR_BH_KEY || !REMAPPR_BH_TAP || !REMAPPR_BEHAVIOR_TAP_HOLD" in kconfig


def test_rendered_host_outputs():
    key = parse(name="key", id=60, const="KEY")
    point = parse(name="point", id=61, const="POINT", requires=["pointer", "keyboard"])
    free = parse(name="free", id=62, const="FREE", requires=[])
    kconfig = gen.render_kconfig([key, point, free])
    assert ("config REMAPPR_BEHAVIOR_OUTPUT_MISSING\n\tdef_bool "
            "(REMAPPR_BH_KEY && !REMAPPR_BEHAVIOR_OUTPUT_KEYBOARD) || "
            "(REMAPPR_BH_POINT && !REMAPPR_BEHAVIOR_OUTPUT_KEYBOARD) || "
            "(REMAPPR_BH_POINT && !REMAPPR_BEHAVIOR_OUTPUT_POINTER)\n") in kconfig
    assert "def_bool n\n" in gen.render_kconfig([free])
    family = gen.render_c_family([key, point, free])
    assert "#define REMAPPR_BEHAVIOR_OUT_POINTER (1U << 2)\n" in family
    assert ("\tcase REMAPPR_BH_POINT:\n\t\treturn REMAPPR_BEHAVIOR_OUT_KEYBOARD | "
            "REMAPPR_BEHAVIOR_OUT_POINTER;\n") in family
    assert "case REMAPPR_BH_FREE:\n\t\treturn 0" not in family
    info = gen.render_c_info([point, key, free])
    assert info.index("REMAPPR_BH_KEY,") < info.index("REMAPPR_BH_POINT,"), "ID order"
    assert ('#if REMAPPR_BH_BUILT_FREE\n{ REMAPPR_BH_FREE, 0U, BH_NAME("free") },\n#endif\n'
            in info)


def test_output_bits_are_frozen():
    assert gen.OUTPUT_BITS == ("keyboard", "consumer", "pointer", "lighting", "sysctrl")


def test_repo_alias_option_pulls_in_its_target():
    kconfig = gen.render_kconfig(gen.resolve_aliases(gen.load_behaviors(ROOT / "behaviors")))
    block = kconfig[kconfig.index("config REMAPPR_BH_MOUSEBTN\n"):]
    assert block.split("\n\n")[0].endswith("\tselect REMAPPR_BH_MOUSE")


def test_rendered_gating():
    key = parse(name="key", id=60, const="KEY", handlers={"press": "key_press"})
    tap = parse(name="tap", id=61, const="TAP", family="tap_hold",
                handlers={"press": "eng_shared_press"})
    hold = parse(name="hold", id=62, const="HOLD", family="tap_hold",
                 handlers={"press": "eng_shared_press"})
    behaviors = [key, tap, hold]
    family = gen.render_c_family(behaviors)
    assert ("#if !defined(CONFIG_REMAPPR_BEHAVIOR) || (defined(CONFIG_REMAPPR_BH_TAP) && "
            "REMAPPR_BEHAVIOR_HAS_TAP_HOLD)\n#define REMAPPR_BH_BUILT_TAP 1\n") in family
    assert "\tcase REMAPPR_BH_KEY:\n\t\treturn REMAPPR_BH_BUILT_KEY;\n" in family
    assert '#if REMAPPR_BH_BUILT_KEY\n#include "key/key.c"\n#endif\n' in gen.render_c_packages(behaviors)
    press = gen.render_c_press(behaviors)
    assert ("#if REMAPPR_BH_BUILT_TAP || REMAPPR_BH_BUILT_HOLD\n"
            "#if REMAPPR_BH_BUILT_TAP\n\tcase REMAPPR_BH_TAP:\n#endif\n") in press
    assert "#if !REMAPPR_BH_BUILT_KEY\n{ .type = REMAPPR_BH_KEY" in gen.render_c_excluded(behaviors)
