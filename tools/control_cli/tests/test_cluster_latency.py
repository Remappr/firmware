# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""GET_LATENCY reply decode and the firmware's percentile rule (§11.1)."""

import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from remappr_proto import decode_cluster_latency, latency_percentile_us  # noqa: E402


def reply(counts):
    return struct.pack("<BHBBB", 1, 2, 1, len(counts), 7) + struct.pack(f"<{len(counts)}H", *counts)


def test_decode_bounds_and_counts():
    r = decode_cluster_latency(reply([0, 0, 98, 0, 1] + [0] * 6 + [1]))
    assert (r["short_id"], r["link"]) == (2, 1)
    assert r["buckets"][0] == (128, 0)
    assert r["buckets"][2] == (512, 98)
    assert r["buckets"][-1] == (None, 1)


def test_percentiles_match_firmware():
    b = decode_cluster_latency(reply([0, 0, 98, 0, 1] + [0] * 6 + [1]))["buckets"]
    assert latency_percentile_us(b, 50) == 512
    assert latency_percentile_us(b, 99) == 2048
    assert latency_percentile_us(b, 100) is None
    assert latency_percentile_us(decode_cluster_latency(reply([0] * 12))["buckets"], 99) == 0
