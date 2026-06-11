#!/usr/bin/env bash
# Build the cluster_node main + node images and run a cluster_sim scenario.
# Requires an activated west/Zephyr environment (ZEPHYR_BASE set, west on PATH).
#
# Usage: tools/cluster_sim/run.sh [scenario.json] [extra cluster_sim args...]
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
APP="$HERE/../../app/cluster_node"
OUT="${OUT:-/tmp/cluster_sim}"

# First arg is the scenario only if it is not an option flag.
if [ "${1:-}" ] && [ "${1#-}" = "$1" ]; then
	SCENARIO="$1"
	shift
else
	SCENARIO="$HERE/scenarios/two_node.json"
fi

west build -p always -b native_sim "$APP" -d "$OUT/main" -- -DEXTRA_CONF_FILE=main.conf
west build -p always -b native_sim "$APP" -d "$OUT/node"

exec python3 "$HERE/cluster_sim.py" "$SCENARIO" \
	--bin main="$OUT/main/cluster_node/zephyr/zephyr.exe" \
	--bin kbd="$OUT/node/cluster_node/zephyr/zephyr.exe" \
	"$@"
