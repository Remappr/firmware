#!/usr/bin/env bash
# Run every cluster_sim scenario (§35) against the sim-preset images twister
# built from app/remappr/sample.yaml (the app.remappr.sim.* scenarios).
#
#   twister -T app -p native_sim -O twister-out
#   tools/ci/cluster_sim.sh twister-out
#
# Each scenario wires its nodes over host PTYs and exits non-zero when the
# end-to-end check fails; this script stops at the first failure.
#
# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
set -euo pipefail

out=${1:?usage: cluster_sim.sh <twister output dir>}
here=$(cd "$(dirname "${BASH_SOURCE[0]}")/../cluster_sim" && pwd)

# The zephyr.exe twister built for scenario app.remappr.sim.<name>.
img() {
	local exe
	exe=$(find "$out" -path "*/app.remappr.sim.$1/zephyr/zephyr.exe" -print -quit)
	if [[ -z $exe ]]; then
		echo "cluster_sim.sh: no image for app.remappr.sim.$1 under $out" >&2
		exit 1
	fi
	echo "$exe"
}

run() {
	local scenario=$1
	shift
	echo "::group::cluster_sim $scenario"
	python3 "$here/cluster_sim.py" "$here/scenarios/$scenario.json" "$@"
	echo "::endgroup::"
}

# §35 two-node: the child's input reaches the main's sink.
run two_node --bin main="$(img main)" --bin kbd="$(img node)" --duration 20

# §12 multi-hop input: the leaf's events (id=0x0003) reach the main two hops up.
run three_node_input --bin main="$(img main)" --bin mid="$(img input_mid)" \
	--bin leaf="$(img input_leaf)" --duration 20

# §6 election: the USB main wins; beacons reach the leaf through mid.
run three_node_election --bin main="$(img election_main)" --bin mid="$(img election_mid)" \
	--bin leaf="$(img election_leaf)" --duration 15

# §6 failover: cut the main's link; mid (lower node-id) is re-elected.
run three_node_failover --bin main="$(img election_main)" --bin mid="$(img election_mid)" \
	--bin leaf="$(img election_leaf)" --cut-at 4 --cut-link main:port_dn --duration 20

# §19 config replication, one hop and two (§12).
run two_node_config --bin main="$(img config_main)" --bin kbd="$(img config_mid)" --duration 15
run three_node_config --bin main="$(img config_main)" --bin mid="$(img config_mid)" \
	--bin leaf="$(img config_leaf)" --duration 20

# §9.2 function reports: with 2 % loss, and two hops through a relay.
run two_node_fn_report --bin main="$(img fn_main)" --bin pad="$(img fn_mid)" \
	--drop 0.02 --duration 30
run three_node_fn_report --bin main="$(img fn_main)" --bin mid="$(img fn_mid)" \
	--bin leaf="$(img fn_leaf)" --duration 30
