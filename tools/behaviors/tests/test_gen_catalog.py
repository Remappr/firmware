# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""The editor catalog covers every manifest and every independent rule table."""
import sys
from pathlib import Path

import pytest
import yaml

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools" / "behaviors"))

import gen_behaviors as gb  # noqa: E402
import gen_catalog as gc  # noqa: E402

BEHAVIORS = ROOT / "behaviors"
# Blob tables the editor does not list: the keymap's parts (the `keymap` entry stands for
# them), settings singletons with their own editors, secrets and node-only configuration.
NOT_COLLECTIONS = {
    "LAYER", "LAYOUT", "BEHAVIOR", "RGB", "MOUSE", "PROFILE", "ALIAS", "SECURITY", "SUBS",
    "PERSONALITY", "NAMES", "CLUSTER", "CLUSTER_SEC", "LINK_PROFILE", "DONGLE", "RADIO",
    "UPDATE", "JOYSTICK", "SENSOR", "POWER", "DISPLAY",
}


@pytest.fixture(scope="module")
def catalog():
    return gc.build_catalog(BEHAVIORS)


def test_every_manifest_is_in_the_catalog(catalog):
    names = {b["name"] for b in catalog["behaviors"]}
    folders = {p.parent.name for p in BEHAVIORS.glob("*/behavior.yaml")}
    assert names == folders


def test_every_blob_table_is_a_collection_or_explicitly_not(catalog):
    blob = gc.read_blob_tables(ROOT / gc.BLOB_HEADER)
    listed = {t["table"] for t in catalog["tables"]}
    assert listed <= set(blob), "tables.yaml names a table config_blob.h lacks"
    missing = set(blob) - listed - NOT_COLLECTIONS
    assert not missing, f"add {sorted(missing)} to behaviors/tables.yaml or NOT_COLLECTIONS"


def test_table_ids_are_checked_against_the_blob_header(tmp_path):
    blob = gc.read_blob_tables(ROOT / gc.BLOB_HEADER)
    behaviors = gb.load_behaviors(BEHAVIORS)
    bad = {"tables": [{"key": "x", "table": "COMBO", "id": 99, "family": "combos", "editor": "collection",
                       "summary": "s", "resources": ["primary"]}]}
    (tmp_path / gc.TABLES_FILE).write_text(yaml.safe_dump(bad))
    with pytest.raises(gb.ManifestError, match="REMAPPR_TBL_COMBO"):
        gc.load_tables(tmp_path, behaviors, blob)


def test_a_behavior_must_name_a_known_table(tmp_path):
    behaviors = gb.load_behaviors(BEHAVIORS)
    macro = next(b for b in behaviors if b.name == "macro")
    (tmp_path / gc.TABLES_FILE).write_text("tables: []\n")
    with pytest.raises(gb.ManifestError, match="not in tables.yaml"):
        gc.load_tables(tmp_path, [macro], None)


def test_owners_of_tables(catalog):
    owners = {t: [b["name"] for b in catalog["behaviors"] if b.get("table") == t]
              for t in {b.get("table") for b in catalog["behaviors"]} - {None}}
    assert owners["macros"] == ["macro"]
    assert owners["modMorphs"] == ["modswap"]
    assert owners["tapDances"] == ["multitap"]
    assert sorted(owners["holdTaps"]) == ["layertap", "modtap"]


def test_aliases_carry_their_target(catalog):
    by_name = {b["name"]: b for b in catalog["behaviors"]}
    alias = by_name["mousebtn"]
    assert alias["alias"]["target"] == "mouse"
    assert alias["alias"]["targetId"] == by_name["mouse"]["id"]


def test_the_checked_in_client_catalog_is_current():
    # The client repo sits next to the firmware's remappr-app link; skip when absent.
    out = ROOT / "remappr-app/src/firmware/clients/remappr/behaviorCatalog.generated.ts"
    if not out.is_file():
        pytest.skip("client repository not checked out")
    assert out.read_text(encoding="utf-8") == gc.render(gc.build_catalog(BEHAVIORS))
