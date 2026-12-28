#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
#
# The local gate before a push, one stage per call, for the checkout or worktree this
# script lies in. Call it, do not copy it: copies lose the limits below.
#
#   tools/dev/gate.sh nat tests/cluster tests/node_bus   # the suites your change can reach
#   tools/dev/gate.sh san tests/cluster                  # the same under ASan + UBSan
#   tools/dev/gate.sh hw                                 # every hardware image, sizes, symbols
#   tools/dev/gate.sh hw -- -s app.remappr.mouse.nrf52840dk.ble   # twister args after --
#   BASELINE=<twister.json> tools/dev/gate.sh hw         # show sizes against an earlier run
#
# CI runs every suite, plain and sanitized, on each PR, so nat and san want the suites
# named here (`tests` means all). The exit code is 0 only if everything passed.
#
# Builds of all checkouts share one lock and run one at a time, on the CPU threads that
# are free at that moment less four, and on a quarter of all threads at least. Only a small
# job, at most 8 configurations, does not wait for a big one: it runs beside it with 2
# jobs, one small job at a time. A call that has to wait says what it waits for: run it in
# the background. Nothing is deleted: twister renames the last output,
# <ws>/testBuilds/gate/<checkout>_<stage> (with _small after it for a job that ran beside
# another), to .1, .2 and so on.
set -euo pipefail

die() {
	echo "gate.sh: $*" >&2
	exit 2
}

argv=("$@")
stage=${1:-}
[[ $# -gt 0 ]] && shift
fw=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
# A worktree may lie anywhere; the workspace is where the main checkout lies.
ws=$(dirname "$(dirname "$(git -C "$fw" rev-parse --path-format=absolute --git-common-dir)")")

roots=()
while [[ $# -gt 0 && $1 != -- ]]; do
	[[ -d $fw/$1 ]] || die "no folder $1 in $fw"
	roots+=(-T "$fw/$1")
	shift
done
[[ ${1:-} == -- ]] && shift

case $stage in
nat) args=(-p native_sim) ;;
# Warnings are nat's to catch (ci.yml says why). The node_traces suites need minutes here.
san) args=(-p native_sim --enable-asan --enable-ubsan --disable-warnings-as-errors --timeout-multiplier 4) ;;
hw) args=(--all --build-only --disable-warnings-as-errors --enable-size-report) ;;
*) die "usage: gate.sh nat|san|hw [folder...] [-- twister args]" ;;
esac
if [[ ${#roots[@]} -eq 0 ]]; then
	[[ $stage == hw ]] || die "name the suites your change can reach (CI runs all of them; tests = all)"
	roots=(-T "$fw/app")
fi
[[ -x $ws/.venv/bin/west && -d $ws/zephyr ]] || die "no workspace with .venv and zephyr at $ws"

export ZEPHYR_BASE=$ws/zephyr PATH=$ws/.venv/bin:$PATH
if [[ $stage == hw ]]; then
	export ZEPHYR_TOOLCHAIN_VARIANT=zephyr
	export ZEPHYR_SDK_INSTALL_DIR=${ZEPHYR_SDK_INSTALL_DIR:-$(printf '%s\n' "$HOME"/zephyr-sdk-* | sort -V | tail -1)}
else
	export ZEPHYR_TOOLCHAIN_VARIANT=host
fi
# A cache of its own: the user's default one is small and shared with other projects.
# Relative paths, so that another output folder or worktree finds the same objects.
export CCACHE_DIR=$ws/.ccache CCACHE_MAXSIZE=30G CCACHE_BASEDIR=$ws CCACHE_NOHASHDIR=1

# This checkout in place of the workspace's own, which west would build.
modules=$fw
while read -r name path; do
	[[ $name == manifest || $name == zephyr ]] || modules+=";$path"
done < <(cd "$ws" && west list -f '{name} {abspath}')

out=$ws/testBuilds/gate/$(basename "$fw")_$stage
lock=$ws/.bp_gate.lock small_lock=$ws/.bp_gate_small.lock small_max=8
twister=(python3 "$ZEPHYR_BASE/scripts/twister" "${args[@]}" "${roots[@]}" -x "ZEPHYR_MODULES=$modules")

holder() { # age and command of the call that has lock $1; waiting calls have mode WRITE*
	local pid
	pid=$(lslocks -rnuo PID,MODE,PATH | awk -v l="$1" '$3 == l && $2 == "WRITE" { p = $1 } END { print p }')
	ps -o etime=,args= -p "${pid:-0}" | cut -c1-200
}
if [[ -z ${GATE_LOCKED:-} ]]; then
	export GATE_LOCKED=big
	if ! flock -n "$lock" true; then
		# Small is what twister selects, not what the caller says; no answer counts as big.
		mkdir -p "$out.plan"
		n=$(cd "$ws" && nice -n 19 "${twister[@]}" "$@" --no-clean -O "$out.plan" \
			--save-tests /dev/fd/3 3>&1 >/dev/null 2>&1 | grep -c '"run_id"') || n=0
		if ((n > 0 && n <= small_max)); then
			echo "gate.sh: small ($n configurations), may run beside: $(holder "$lock")"
			GATE_LOCKED=small lock=$small_lock
		fi
		flock -n "$lock" true || echo "gate.sh: queued behind: $(holder "$lock")"
	fi
	exec flock "$lock" "${BASH_SOURCE[0]}" "${argv[@]}"
fi

# One compile per build: ninja takes every thread otherwise, times the number of builds.
export CMAKE_BUILD_PARALLEL_LEVEL=1
cpu() { awk '/^cpu /{ print $2+$3+$4+$7+$8+$9, $2+$3+$4+$5+$6+$7+$8+$9 }' /proc/stat; }
read -r busy0 all0 < <(cpu)
sleep 2
read -r busy1 all1 < <(cpu)
# Two threads stay free for the user, and two for a small job that may start later.
jobs=$(($(nproc) - 4 - $(nproc) * (busy1 - busy0) / (all1 - all0)))
# This is one short reading: a burst elsewhere must not cripple a run of many minutes.
# A quarter of the threads is safe, builds give way to everything else.
min=$(($(nproc) / 4))
((min >= 2)) || min=2
((jobs >= min)) || jobs=$min
# A name of its own: the big run beside it may be this checkout's, with the same stage.
[[ $GATE_LOCKED == small ]] && jobs=2 out+=_small
run=(nice -n 19)
[[ -x $ws/lowprio ]] && run=(env LOWPRIO_CPUS="$jobs" "$ws/lowprio")

mkdir -p "${out%/*}"
echo "gate.sh: $stage of $fw, $jobs jobs, output in $out"
rc=0
(cd "$ws" && "${run[@]}" "${twister[@]}" --inline-logs -j "$jobs" -O "$out" "$@" 2>&1) |
	tr '\r' '\n' | sed -u '/Total complete:/d' || rc=1

if [[ $stage == hw && -f $out/twister.json ]]; then
	python3 "$fw/tools/ci/size_report.py" "$out/twister.json" --budget "$fw/tools/ci/size_budget.json" \
		${BASELINE:+--baseline "$BASELINE"} >"$out/size.md" || rc=1
	sed '/^|/d' "$out/size.md"
	python3 "$fw/tools/ci/symbol_absence.py" "$out" || rc=1
fi
echo "gate.sh: $stage $([[ $rc == 0 ]] && echo passed || echo FAILED) in $((SECONDS / 60)) min $((SECONDS % 60)) s"
exit $rc
