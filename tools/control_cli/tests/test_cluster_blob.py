# pattern-check: skip pytest cases for the cluster blob builder, no production logic
"""make_cluster_blob takes every board fact as an argument (later audit L2.18).

The hashes are of the blobs the tool wrote before that change, when it had the
bench14 matrix, the B1 button and the follower UID format built in. Passing the
same facts as arguments must give the same bytes.

Run: python3 -m pytest tools/control_cli/tests
"""
import hashlib
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import make_cluster_blob as mcb

KEYS = [mcb.usage(k) for k in ["1", "2", "3", "q", "w", "e", "a", "s", "d", "f", "z", "x", "c", "v"]]
WITH_B1 = KEYS + [mcb.usage("0")]
UID1 = bytes.fromhex("0100aa55")


def digest(blob):
    mcb.verify(blob)
    return hashlib.sha256(blob).hexdigest()


def cluster(coord, key="9", uid=UID1):
    return mcb.Cluster(coord=coord, follower=[mcb.usage(key)], follower_uid=uid)


def test_single_matches_the_old_bench_blob():
    assert digest(mcb.build_coordinator(cluster(KEYS), 1)) == \
        "7f0cba3bb46dc39f44449361fbe71078d99f1af27d2e66417ddac789dcb88a21"
    b1 = cluster(WITH_B1, "enter", bytes.fromhex("0200aa55"))
    assert digest(mcb.build_coordinator(b1, 1)) == \
        "78913f4272f82d69f07f9b6e32a8d47949d7384d478027b1b796621070355f2c"


def test_follower_blob_unchanged():
    assert digest(mcb.build_follower(1)) == \
        "92c5502775e14bc84c844b1a5417d57aaf54abd32f982ffffff5578e2519c8d3"


def test_layer_combo_matches_the_old_bench_blob():
    blob = mcb.build_layer_combo(cluster(WITH_B1), mcb.usage("5"), mcb.usage("x"), 1)
    assert digest(blob) == \
        "4733590f543722aaf037a04a484479f791eb8b132b7132bfef771aeda72fbfb8"


def test_hotplug_matches_the_old_bench_blob():
    c = cluster(WITH_B1, uid=b"")
    assert digest(mcb.build_hotplug(c, 40, 1)) == \
        "2a21eadcf1e9889966d06445a77c57f4c3758c6a3483b12347f8ac3aff65c4f4"
    enc = (mcb.usage("4"), mcb.usage("5"))
    assert digest(mcb.build_hotplug(c, 40, 1, enc)) == \
        "8cebf69ced531bf3d29eb874144ec063478b340ebcef39e593a03d13233329d5"


def test_other_boards_build():
    c = mcb.Cluster(coord=[mcb.usage("a"), 0x87, 0], follower=[4, 5, 6, 7],
                    follower_uid=b"\x07", rows=2)
    t = mcb.verify(mcb.build_coordinator(c, 3))["tables"]
    _, cl = t[mcb.TBL_CLUSTER]
    assert cl[2 + 1 + 16:2 + 1 + 16 + 4] == bytes([3, 0, 2, 2])  # base 3, 2x2


@pytest.mark.parametrize("bad", [
    mcb.Cluster(coord=[], follower=[4], follower_uid=UID1),
    mcb.Cluster(coord=[4], follower=[4, 5, 6], follower_uid=UID1, rows=2),
    mcb.Cluster(coord=[4], follower=[4], follower_uid=b""),
])
def test_bad_clusters_refused(bad):
    with pytest.raises(ValueError):
        mcb.build_coordinator(bad, 1)


def test_key_names():
    assert mcb.usage("A") == 0x04 and mcb.usage("0x87") == 0x87
    with pytest.raises(ValueError):
        mcb.usage("nope")
    with pytest.raises(ValueError):
        mcb.usage("0x01")


def test_sides_blob_carries_the_v2_side_map():
    c = mcb.Cluster(coord=[4, 5, 6], follower=[7, 8, 9, 10], rows=2)
    ver, cl = mcb.verify(mcb.build_sides(c, 2))["tables"][mcb.TBL_CLUSTER]
    assert ver == 2
    assert cl == bytes([0, 0, 2, 0, 0, 1, 3, 0, 0, 1, 2, 2, 0, 0])


def test_sides_cluster_power_byte():
    c = mcb.Cluster(coord=[4, 5, 6], follower=[7, 8, 9, 10], rows=2)
    _, per = mcb.verify(mcb.build_sides(c, 2, cluster_power=2))["tables"][mcb.TBL_PERSONALITY]
    assert per[3:] == bytes([0, 2])  # cluster_mode AUTO, cluster_power OWN
    _, per = mcb.verify(mcb.build_sides(c, 2))["tables"][mcb.TBL_PERSONALITY]
    assert len(per) == 3  # no bytes asked for: the old table


def test_single_stays_v1():
    ver, _ = mcb.verify(mcb.build_coordinator(cluster(KEYS), 1))["tables"][mcb.TBL_CLUSTER]
    assert ver == 1
