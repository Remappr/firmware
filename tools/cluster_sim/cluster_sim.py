#!/usr/bin/env python3
"""Remappr cluster simulator — node-bus wiring harness (architecture plan §35).

Launches N native_sim cluster_node processes, scrapes the host PTY each
node-bus port is bound to (``<port> connected to pseudotty: /dev/pts/N``), and
relays bytes between PTYs according to a topology file. The relay can inject
latency, drops and link cuts so the join pipeline, framing and forwarding are
exercised end-to-end before hardware exists.

Each node runs under ``-rt`` (host real time) so firmware timers line up with
the wall-clock relay. The harness watches a target node's log for a success
marker and exits 0/1 accordingly, so it doubles as an integration test.

Topology JSON::

    {
      "nodes": [{"name": "main", "role": "main"},
                {"name": "kbd",  "role": "node"}],
      "links": [{"a": "main:port_dn", "b": "kbd:port_up"}],
      "success": {"node": "main", "contains": "INPUT src="}
    }

Binaries are supplied out-of-band (paths are environment-specific)::

    cluster_sim.py topo.json --bin main=/path/main.exe --bin kbd=/path/node.exe

SPDX-License-Identifier: Apache-2.0
"""

import argparse
import json
import os
import random
import re
import select
import subprocess
import sys
import threading
import time
import tty

PSEUDOTTY_RE = re.compile(r"(\S+) connected to pseudotty: (\S+)")


class Node:
    def __init__(self, name, role, binary):
        self.name = name
        self.role = role
        self.binary = binary
        self.proc = None
        self.ptys = {}          # port device name -> /dev/pts/N
        self.lines = []         # captured log lines (thread-safe append)
        self._lock = threading.Lock()

    def add_line(self, line):
        with self._lock:
            self.lines.append(line)

    def log_contains(self, needle):
        with self._lock:
            return any(needle in ln for ln in self.lines)


def reader_thread(node, echo, stop):
    """Drain a node's merged stdout/stderr: parse PTY bindings, keep the rest."""
    for raw in iter(node.proc.stdout.readline, ""):
        if stop.is_set():
            break
        line = raw.rstrip("\n")
        m = PSEUDOTTY_RE.search(line)
        if m:
            node.ptys[m.group(1)] = m.group(2)
        else:
            node.add_line(line)
            if echo:
                sys.stdout.write(f"[{node.name}] {line}\n")
                sys.stdout.flush()


def open_pty(path):
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
    tty.setraw(fd)  # pass bytes through unmodified (binary COBS frames)
    return fd


class Link:
    """A bidirectional relay between two PTY fds with fault injection."""

    def __init__(self, fd_a, fd_b, name, opts, rng):
        self.fds = {fd_a: fd_b, fd_b: fd_a}
        self.name = name
        self.opts = opts
        self.rng = rng
        self.cut = False

    def pump(self, stop):
        fds = list(self.fds.keys())
        while not stop.is_set():
            try:
                readable, _, _ = select.select(fds, [], [], 0.1)
            except (OSError, ValueError):
                break
            for fd in readable:
                try:
                    data = os.read(fd, 4096)
                except OSError:
                    return
                if not data or self.cut:
                    continue
                if self.opts.drop and self.rng.random() < self.opts.drop:
                    continue
                if self.opts.latency_ms:
                    time.sleep(self.opts.latency_ms / 1000.0)
                try:
                    os.write(self.fds[fd], data)
                except OSError:
                    return


def parse_endpoint(ep):
    node, _, port = ep.partition(":")
    if not port:
        raise ValueError(f"endpoint '{ep}' must be node:port")
    return node, port


def main():
    ap = argparse.ArgumentParser(description="Remappr cluster simulator")
    ap.add_argument("topology", help="topology JSON file")
    ap.add_argument("--bin", action="append", default=[], metavar="name=path",
                    help="binary for a node (repeat per node)")
    ap.add_argument("--duration", type=float, default=10.0,
                    help="max run time in seconds (default 10)")
    ap.add_argument("--latency-ms", type=int, default=0,
                    help="per-hop relay latency")
    ap.add_argument("--drop", type=float, default=0.0,
                    help="per-chunk drop probability [0,1]")
    ap.add_argument("--cut-at", type=float, default=0.0,
                    help="cut links this many seconds in (0 = never)")
    ap.add_argument("--cut-link", default="",
                    help="only cut links whose name contains this substring "
                         "(default: all links). The name is 'a<->b'.")
    ap.add_argument("--seed", type=int, default=1, help="RNG seed")
    ap.add_argument("--quiet", action="store_true", help="suppress node logs")
    opts = ap.parse_args()

    topo = json.load(open(opts.topology))
    bins = dict(b.split("=", 1) for b in opts.bin)
    rng = random.Random(opts.seed)

    nodes = {}
    for n in topo["nodes"]:
        name = n["name"]
        if name not in bins:
            sys.exit(f"error: no --bin for node '{name}'")
        nodes[name] = Node(name, n.get("role", "node"), bins[name])

    stop = threading.Event()
    readers = []
    try:
        # Launch every node under host real time.
        for node in nodes.values():
            node.proc = subprocess.Popen(
                [node.binary, "-rt"],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                bufsize=1, text=True)
            t = threading.Thread(target=reader_thread,
                                 args=(node, not opts.quiet, stop), daemon=True)
            t.start()
            readers.append(t)

        # Wait for every referenced port to announce its PTY.
        needed = {}
        for link in topo["links"]:
            for ep in (link["a"], link["b"]):
                nn, pp = parse_endpoint(ep)
                needed.setdefault(nn, set()).add(pp)

        deadline = time.time() + 10.0
        while time.time() < deadline:
            if all(needed[nn] <= set(nodes[nn].ptys) for nn in needed):
                break
            time.sleep(0.05)
        else:
            missing = {nn: needed[nn] - set(nodes[nn].ptys) for nn in needed}
            sys.exit(f"error: PTYs not discovered: {missing}")

        # Open PTYs and start the relays.
        open_fds = []
        links = []
        link_threads = []
        for i, link in enumerate(topo["links"]):
            na, pa = parse_endpoint(link["a"])
            nb, pb = parse_endpoint(link["b"])
            fa = open_pty(nodes[na].ptys[pa])
            fb = open_pty(nodes[nb].ptys[pb])
            open_fds += [fa, fb]
            lk = Link(fa, fb, f"{link['a']}<->{link['b']}", opts, rng)
            links.append(lk)
            t = threading.Thread(target=lk.pump, args=(stop,), daemon=True)
            t.start()
            link_threads.append(t)
        print(f"cluster_sim: {len(nodes)} nodes, {len(links)} link(s) wired")

        # Run until the success marker appears or the duration elapses.
        success = topo.get("success")
        ok = False
        cut_done = False
        start = time.time()
        while time.time() - start < opts.duration:
            if opts.cut_at and not cut_done and \
                    time.time() - start >= opts.cut_at:
                hit = [lk for lk in links if opts.cut_link in lk.name]
                for lk in hit:
                    lk.cut = True
                cut_done = True
                which = opts.cut_link or "all"
                print(f"cluster_sim: cut {len(hit)} link(s) [{which}] "
                      f"at {opts.cut_at:.1f}s")
            if success and nodes[success["node"]].log_contains(
                    success["contains"]):
                ok = True
                break
            if any(n.proc.poll() is not None for n in nodes.values()):
                print("cluster_sim: a node exited early")
                break
            time.sleep(0.1)

        if success:
            print(f"cluster_sim: {'PASS' if ok else 'FAIL'} "
                  f"(marker {success['contains']!r} on {success['node']})")
            return 0 if ok else 1
        return 0
    finally:
        stop.set()
        for node in nodes.values():
            if node.proc and node.proc.poll() is None:
                node.proc.terminate()
                try:
                    node.proc.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    node.proc.kill()


if __name__ == "__main__":
    sys.exit(main())
