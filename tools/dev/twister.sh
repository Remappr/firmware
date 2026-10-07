#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Run the native_sim twister suites without hand-activating the workspace venv.
#
#   tools/dev/twister.sh                      # every suite under tests/
#   tools/dev/twister.sh tests/behavior       # one suite (or several)
#   tools/dev/twister.sh tests/crc -- -v      # extra twister args after --
#
# The workspace layout comes from west.yml: <ws>/zephyr, <ws>/.venv and this repo
# at <ws>/remappr-firmware. Override with ZEPHYR_BASE / REMAPPR_VENV if yours
# differs. Output lands in <ws>/twister-out (twister's own rotation applies).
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

cd "$ws_dir"
exec python3 "$ZEPHYR_BASE/scripts/twister" -p native_sim --inline-logs "${suites[@]}" "$@"
