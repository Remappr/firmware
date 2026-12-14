#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
#
# Run the native_sim twister suites without hand-activating the workspace venv.
#
#   tools/dev/twister.sh                      # every suite under tests/
#   tools/dev/twister.sh tests/behavior       # one suite (or several)
#   tools/dev/twister.sh tests/crc -- -v      # extra twister args after --
#
# The workspace layout comes from west.yml: <ws>/zephyr, <ws>/.venv and this repo
# at <ws>/remappr-firmware. Override with ZEPHYR_BASE / REMAPPR_VENV if yours
# differs. Output lands in <ws>/testBuilds/twister-out (twister's own rotation
# applies); an -O after -- still wins.
#
# The machine stays usable while it runs. Twister defaults to one job per CPU
# thread, and its jobserver does not reach ninja (twister passes a pipe-style
# jobserver; ninja 1.13 only joins a FIFO one), so every build also compiled on
# every thread: a full run sat at a load of ~100 on 32 threads. Here twister
# runs half as many jobs, each build compiles one file at a time, and the
# whole run gets low CPU and I/O priority.
#   REMAPPR_TWISTER_JOBS=N       concurrent builds/tests (default: half the CPU threads)
#   CMAKE_BUILD_PARALLEL_LEVEL=N compile jobs per build (default 1)
#   REMAPPR_TWISTER_NICE=N       CPU niceness, 0-19 (default 10)
# A -j/--jobs after -- still wins (twister takes the last one).
set -euo pipefail

fw_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
ws_dir=$(cd "$fw_dir/.." && pwd)
venv=${REMAPPR_VENV:-$ws_dir/.venv}
export ZEPHYR_BASE=${ZEPHYR_BASE:-$ws_dir/zephyr}

if [[ ! -x $venv/bin/python3 ]]; then
	echo "twister.sh: no Python venv at $venv (set REMAPPR_VENV)" >&2
	exit 1
fi
if ! command -v cmake >/dev/null 2>&1; then
	echo "twister.sh: cmake not on PATH (install it, or 'pip install cmake' into $venv)" >&2
	exit 1
fi
export PATH=$venv/bin:$PATH

suites=()
while [[ $# -gt 0 && $1 != -- ]]; do
	suites+=("-T" "$fw_dir/${1#"$fw_dir"/}")
	shift
done
[[ ${1:-} == -- ]] && shift
[[ ${#suites[@]} -eq 0 ]] && suites=("-T" "$fw_dir/tests")

jobs=${REMAPPR_TWISTER_JOBS:-$(( $(nproc) / 2 ))}
(( jobs >= 1 )) || jobs=1
export CMAKE_BUILD_PARALLEL_LEVEL=${CMAKE_BUILD_PARALLEL_LEVEL:-1}
prio=(nice -n "${REMAPPR_TWISTER_NICE:-10}")
command -v ionice >/dev/null 2>&1 && prio+=(ionice -c 3)

cd "$ws_dir"
exec "${prio[@]}" python3 "$ZEPHYR_BASE/scripts/twister" -p native_sim --inline-logs \
	-j "$jobs" -O "$ws_dir/testBuilds/twister-out" "${suites[@]}" "$@"
