# pattern-check: skip pytest cases over a stub twister, no production logic
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""tools/dev/gate.sh runs one small job beside one big job, and no more.

Run: python3 -m pytest tools/ci/tests/test_gate_lanes.py
"""

import os
import pathlib
import shutil
import subprocess
import tempfile
import time

import pytest

GATE = os.environ.get("GATE_SH") or os.path.join(os.path.dirname(__file__), "..", "..", "dev", "gate.sh")

# Selects --n configurations; a run of --tag lasts --secs and exits with --rc.
TWISTER = """
import sys, time
args = dict(zip(sys.argv, sys.argv[1:]))
log = lambda what: print(what, args["--tag"], args["-O"], args["-j"], file=open(sys.path[0] + "/log", "a"))
if "--save-tests" in args:
    if args["--n"] == "?":
        sys.exit(1)
    open(args["--save-tests"], "w").write('"run_id"\\n' * int(args["--n"]))
    sys.exit()
log("start")
time.sleep(float(args["--secs"]))
log("end")
sys.exit(int(args.get("--rc", 0)))
"""


class Workspace:
    def __init__(self, root):
        self.root = root
        for folder in ("zephyr/scripts", ".venv/bin", "one/tools/dev", "one/tests"):
            (root / folder).mkdir(parents=True)
        shutil.copy(GATE, root / "one/tools/dev/gate.sh")
        (root / "zephyr/scripts/twister").write_text(TWISTER)
        west = root / ".venv/bin/west"
        west.write_text("#!/bin/sh\n")
        west.chmod(0o755)
        git = ["git", "-c", "user.name=t", "-c", "user.email=t@t", "-C", str(root / "one")]
        for cmd in (["init", "-q"], ["add", "."], ["commit", "-qm", "x"], ["worktree", "add", "-q", str(root / "two")]):
            subprocess.run(git + cmd, check=True)
        (root / "two/tests").mkdir(exist_ok=True)
        self.calls = []

    def gate(self, tag, n, secs=6, checkout="one", rc=0):
        cmd = [str(self.root / checkout / "tools/dev/gate.sh"), "nat", "tests", "--"]
        cmd += ["--tag", tag, "--n", str(n), "--secs", str(secs), "--rc", str(rc)]
        env = {k: v for k, v in os.environ.items() if k != "GATE_LOCKED"}
        call = subprocess.Popen(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.calls.append(call)
        return call

    def log(self):
        path = self.root / "zephyr/scripts/log"
        return [line.split() for line in path.read_text().splitlines()] if path.exists() else []

    def order(self):
        return [" ".join(line[:2]) for line in self.log()]

    def wait_for(self, event):
        end = time.monotonic() + 30
        while event not in self.order():
            assert time.monotonic() < end, f"no '{event}' in {self.order()}"
            time.sleep(0.1)


@pytest.fixture
def ws():
    # Not tmp_path: gate.sh cuts the command it names at 200 characters, so paths must be short.
    with tempfile.TemporaryDirectory(prefix="g") as root:
        workspace = Workspace(pathlib.Path(root))
        yield workspace
        for call in workspace.calls:
            call.communicate(timeout=60)


def test_small_runs_beside_big_and_a_second_small_waits(ws):
    big = ws.gate("big", 74, secs=14)
    ws.wait_for("start big")
    first = ws.gate("s1", 8, secs=5, rc=1)
    ws.wait_for("start s1")
    second = ws.gate("s2", 1, secs=0, checkout="two")
    out1, out2 = first.communicate()[0], second.communicate()[0]
    big.communicate()
    assert ws.order() == ["start big", "start s1", "end s1", "start s2", "end s2", "end big"]
    assert (big.returncode, first.returncode, second.returncode) == (0, 1, 0)
    assert "may run beside" in out1 and "--tag big" in out1 and "queued" not in out1
    assert "queued behind" in out2 and "--tag s1" in out2.split("queued behind")[1]
    folders = {line[1]: line[2] for line in ws.log()}
    assert len(set(folders.values())) == 3
    assert {line[3] for line in ws.log() if line[1] != "big"} == {"2"}
    assert all(int(line[3]) >= max(2, os.cpu_count() // 4) for line in ws.log() if line[1] == "big")


@pytest.mark.parametrize("n", [9, "?"])
def test_big_or_unknown_waits_and_names_the_holder(ws, n):
    ws.gate("big", 74, secs=6)
    ws.wait_for("start big")
    ws.gate("b2", 74, secs=0)
    time.sleep(1.5)  # b2 now waits too: the message must still name the holder
    out = ws.gate("b3", n, secs=0, checkout="two").communicate()[0]
    assert ws.order()[:2] == ["start big", "end big"]
    assert "queued behind" in out and "--tag big" in out


def test_plain_flock_excludes_big_but_not_small(ws):
    old = subprocess.Popen(["flock", str(ws.root / ".bp_gate.lock"), "sleep", "9"])
    time.sleep(0.3)
    big = ws.gate("big", 74, secs=0)
    small = ws.gate("small", 1, secs=0, checkout="two")
    small.communicate()
    assert old.poll() is None and ws.order() == ["start small", "end small"]
    big.communicate()
    assert old.poll() == 0


def test_small_alone_runs_at_once_and_reports_failure(ws):
    call = ws.gate("small", 1, secs=0, rc=1)
    out = call.communicate()[0]
    assert call.returncode == 1 and "queued" not in out and "beside" not in out
