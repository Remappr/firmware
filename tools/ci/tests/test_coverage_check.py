# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import coverage_check as cc  # noqa: E402


def _tree(tmp_path, coverage, overlay="", binding=None):
    (tmp_path / "dts" / "bindings").mkdir(parents=True)
    (tmp_path / "dts" / "coverage.yaml").write_text(coverage)
    (tmp_path / "boards").mkdir()
    (tmp_path / "boards" / "x.overlay").write_text(overlay)
    if binding:
        (tmp_path / "dts" / "bindings" / "b.yaml").write_text(f"compatible: \"{binding}\"\n")
    return str(tmp_path)


def test_the_repo_passes():
    errors, _ = cc.check(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
    assert errors == []


def test_unlisted_binding_and_used_compatible_fail(tmp_path):
    root = _tree(tmp_path, "a,b: {kind: hardware, emitter: board-gen}\n",
                 overlay='n { compatible = "c,d", "e,f"; };', binding="g,h")
    errors, _ = cc.check(root)
    assert sorted(e.split()[0] for e in errors) == ["c,d", "e,f", "g,h"]


def test_bad_entries_fail(tmp_path):
    root = _tree(tmp_path, "a,b: {kind: hardware, emitter: none}\n"
                           "c,d: {kind: nope, emitter: board-gen}\n"
                           "e,f: {kind: plumbing, emitter: someday}\n")
    errors, notes = cc.check(root)
    assert len(errors) == 3 and len(notes) == 3
