# SPDX-License-Identifier: Apache-2.0
"""Rules of the behavior catalog generator, and the repo's own catalog."""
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
