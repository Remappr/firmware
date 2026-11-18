# pattern-check: skip pytest cases over fake PTY nodes, no production logic
"""cluster_sim harness tests against fake nodes (no Zephyr build needed).

A fake node is a small Python program that binds PTYs and prints the same
``<port> connected to pseudotty: /dev/pts/N`` lines a native_sim sim-preset node
does, then follows a per-node script: log lines at set times, send a byte on a
port at a set wall-clock time, log when a byte arrives.

Run: python3 -m pytest tools/cluster_sim/tests
"""
import json
import re
import subprocess
import sys
import textwrap
import time
from pathlib import Path

HARNESS = Path(__file__).resolve().parents[1] / "cluster_sim.py"

FAKE_NODE = textwrap.dedent("""\
    #!{python}
    import os, select, sys, time, tty
    spec = {spec!r}
    ports = {{}}
    for name in spec["ports"]:
        m, s = os.openpty()
        tty.setraw(m)
        tty.setraw(s)
        ports[name] = (m, s)
        print(f"{{name}} connected to pseudotty: {{os.ttyname(s)}}", flush=True)
    t0 = time.time()
    logs = sorted(spec.get("log", []))
    sends = sorted(spec.get("send", []))
    while time.time() - t0 < spec.get("life", 30):
        now = time.time()
        while logs and now - t0 >= logs[0][0]:
            print(logs.pop(0)[1], flush=True)
        while sends and now >= sends[0][0]:
            _, port = sends.pop(0)
            os.write(ports[port][0], b"x")
            print(f"TX {{port}} {{time.time():.3f}}", flush=True)
        r, _, _ = select.select([m for m, _ in ports.values()], [], [], 0.01)
        for name, (m, _) in ports.items():
            if m in r and os.read(m, 64):
                print(f"RX {{name}} {{time.time():.3f}}", flush=True)
    """)


def fake(tmp_path, name, **spec):
    path = tmp_path / f"{name}.py"
    path.write_text(FAKE_NODE.format(python=sys.executable, spec=spec))
    path.chmod(0o755)
    return f"{name}={path}"


def run(tmp_path, topo, bins, *args):
    t = tmp_path / "topo.json"
    t.write_text(json.dumps(topo))
    return subprocess.run([sys.executable, str(HARNESS), str(t), *bins, *args],
                          capture_output=True, text=True, timeout=60)


FAILOVER = {
    "nodes": [{"name": "main", "role": "main"}, {"name": "mid", "role": "node"}],
    "links": [{"a": "main:port_dn", "b": "mid:port_up"}],
    "success": {"node": "mid", "contains": "ELECTED MAIN", "after_cut": True},
}


def test_marker_before_the_cut_does_not_pass(tmp_path):
    # mid logs the marker at boot, long before the cut: that is not a failover.
    bins = ["--bin", fake(tmp_path, "main", ports=["port_dn"]),
            "--bin", fake(tmp_path, "mid", ports=["port_up"],
                          log=[(0.1, "ELECTED MAIN epoch=1 node=1")])]
    r = run(tmp_path, FAILOVER, bins, "--cut-at", "1", "--duration", "3")
    assert r.returncode == 1, r.stdout


def test_marker_after_the_cut_passes(tmp_path):
    bins = ["--bin", fake(tmp_path, "main", ports=["port_dn"]),
            "--bin", fake(tmp_path, "mid", ports=["port_up"],
                          log=[(0.1, "ELECTED MAIN epoch=1 node=1"),
                               (2.0, "ELECTED MAIN epoch=2 node=1")])]
    r = run(tmp_path, FAILOVER, bins, "--cut-at", "1", "--duration", "5")
    assert r.returncode == 0, r.stdout
    assert "PASS" in r.stdout


def test_after_cut_needs_a_cut(tmp_path):
    bins = ["--bin", fake(tmp_path, "main", ports=["port_dn"]),
            "--bin", fake(tmp_path, "mid", ports=["port_up"])]
    r = run(tmp_path, FAILOVER, bins, "--duration", "1")
    assert r.returncode != 0
    assert "after_cut" in r.stdout + r.stderr


def test_latency_delays_each_direction_on_its_own(tmp_path):
    # Both ends send one byte at the same instant. Each byte must arrive one
    # latency later; a relay that sleeps in one shared pump delivers the second
    # byte a full latency late.
    at = time.time() + 2.5
    topo = {"nodes": [{"name": "a"}, {"name": "b"}],
            "links": [{"a": "a:port_dn", "b": "b:port_up"}]}
    bins = ["--bin", fake(tmp_path, "a", ports=["port_dn"], send=[(at, "port_dn")]),
            "--bin", fake(tmp_path, "b", ports=["port_up"], send=[(at, "port_up")])]
    r = run(tmp_path, topo, bins, "--latency-ms", "400", "--duration", "5")
    assert r.returncode == 0, r.stdout
    tx = {n: float(t) for n, t in re.findall(r"\[(\w)\] TX \w+ ([\d.]+)", r.stdout)}
    rx = {n: float(t) for n, t in re.findall(r"\[(\w)\] RX \w+ ([\d.]+)", r.stdout)}
    assert set(rx) == {"a", "b"}, r.stdout
    for node, peer in (("a", "b"), ("b", "a")):
        delay = rx[node] - tx[peer]
        assert 0.35 <= delay <= 0.65, (node, delay, r.stdout)
