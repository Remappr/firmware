#!/usr/bin/env bash
# Build the sim-preset images (app/remappr, -DFILE_SUFFIX=sim) a cluster_sim
# scenario needs, then run it.
# Requires an activated west/Zephyr environment (ZEPHYR_BASE set, west on PATH).
#
# Usage: tools/cluster_sim/run.sh [scenario.json] [extra cluster_sim args...]
#
# Every scenario in scenarios/ is known here: two_node, two_node_cluster_id,
# two_node_config, two_node_fn_report and the five three-node ones. Each node gets the image its
# README section describes (role conf files and node-id). Images go to $OUT
# (default build/cluster_sim).
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
APP="$HERE/../../app/remappr"
OUT="${OUT:-build/cluster_sim}"

# First arg is the scenario only if it is not an option flag.
if [ "${1:-}" ] && [ "${1#-}" = "$1" ]; then
    SCENARIO="$1"
    shift
else
    SCENARIO="$HERE/scenarios/two_node.json"
fi

BINS=()
DEFAULTS=()

# image <node> <build-dir name> [extra cmake args...]: build one image, bind it.
image() {
    local node=$1 dir=$2
    shift 2
    west build -p always -b native_sim --no-sysbuild "$APP" -d "$OUT/$dir" -- \
        -DFILE_SUFFIX=sim "$@"
    BINS+=(--bin "$node=$OUT/$dir/zephyr/zephyr.exe")
}

case "$(basename "$SCENARIO" .json)" in
two_node | two_node_cluster_id)
    image main main -DEXTRA_CONF_FILE=main_sim.conf
    image kbd node
    DEFAULTS=(--duration 20)
    ;;
three_node_input)
    image main main -DEXTRA_CONF_FILE=main_sim.conf
    image mid imid -DCONFIG_REMAPPR_NODE_BUS_NODE_ID=1
    image leaf ileaf -DCONFIG_REMAPPR_NODE_BUS_NODE_ID=2
    DEFAULTS=(--duration 20)
    ;;
three_node_election | three_node_failover)
    image main emain "-DEXTRA_CONF_FILE=main_sim.conf;election_sim.conf"
    image mid emid -DEXTRA_CONF_FILE=election_sim.conf -DCONFIG_REMAPPR_NODE_BUS_NODE_ID=1
    image leaf eleaf -DEXTRA_CONF_FILE=election_sim.conf -DCONFIG_REMAPPR_NODE_BUS_NODE_ID=2
    DEFAULTS=(--duration 15)
    if [ "$(basename "$SCENARIO" .json)" = three_node_failover ]; then
        DEFAULTS=(--cut-at 4 --cut-link main:port_dn --duration 20)
    fi
    ;;
two_node_config)
    image main cmain "-DEXTRA_CONF_FILE=main_sim.conf;config_sync_sim.conf"
    image kbd cmid -DEXTRA_CONF_FILE=config_sync_sim.conf -DCONFIG_REMAPPR_NODE_BUS_NODE_ID=1
    DEFAULTS=(--duration 15)
    ;;
three_node_config)
    image main cmain "-DEXTRA_CONF_FILE=main_sim.conf;config_sync_sim.conf"
    image mid cmid -DEXTRA_CONF_FILE=config_sync_sim.conf -DCONFIG_REMAPPR_NODE_BUS_NODE_ID=1
    image leaf cleaf -DEXTRA_CONF_FILE=config_sync_sim.conf -DCONFIG_REMAPPR_NODE_BUS_NODE_ID=2
    DEFAULTS=(--duration 20)
    ;;
two_node_fn_report)
    image main fmain "-DEXTRA_CONF_FILE=main_sim.conf;fn_report_sim.conf"
    image pad fmid -DEXTRA_CONF_FILE=fn_report_sim.conf -DCONFIG_REMAPPR_NODE_BUS_NODE_ID=1
    DEFAULTS=(--drop 0.02 --duration 30)
    ;;
three_node_fn_report)
    image main fmain "-DEXTRA_CONF_FILE=main_sim.conf;fn_report_sim.conf"
    image mid fmid -DEXTRA_CONF_FILE=fn_report_sim.conf -DCONFIG_REMAPPR_NODE_BUS_NODE_ID=1
    image leaf fleaf -DEXTRA_CONF_FILE=fn_report_sim.conf -DCONFIG_REMAPPR_NODE_BUS_NODE_ID=2
    DEFAULTS=(--duration 30)
    ;;
*)
    echo "run.sh: no image recipe for $SCENARIO; build the images and call" \
        "cluster_sim.py with --bin name=path" >&2
    exit 2
    ;;
esac

# Caller args come last, so they override the scenario defaults.
exec python3 "$HERE/cluster_sim.py" "$SCENARIO" "${BINS[@]}" "${DEFAULTS[@]}" "$@"
