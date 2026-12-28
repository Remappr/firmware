# cluster_sim — node-bus wiring harness (§35)

The flagship integration tool for the node bus: it runs N simulator nodes
(the `sim` preset of `app/remappr`, native_sim), wires their node-bus ports together
through host PTYs per a topology file, and can inject latency, drops and link
cuts. It exercises the join pipeline, COBS/CRC framing and packet forwarding
end-to-end **before hardware exists** (milestone M4 runs on the simulator first).

## How it works

Each simulator node binds its node-bus ports to `zephyr,native-pty-uart`
devices. At boot the simulator prints, per port:

```
port_dn connected to pseudotty: /dev/pts/3
port_up connected to pseudotty: /dev/pts/4
```

`cluster_sim.py` launches every node (under `-rt`, host real time), scrapes
those PTY paths, opens the slave side of each, and relays bytes between the
PTYs named by the topology's `links`. The two node-bus ports (`port_up`,
`port_dn`) cover every M4 role: a leaf uses `port_up` (faces the parent), the
main uses `port_dn` (faces a child), a relay uses both.

Role is compile-time: build once plain for a **node** image, and once with
`-DEXTRA_CONF_FILE=main_sim.conf` for the **main** image. The main consumes input
locally and logs every delivered event (`INPUT src=.. id=.. p=..`); a child
emits a synthetic key stream upstream once it has joined.

## Quick start

```sh
# In an activated west environment (ZEPHYR_BASE set):
tools/cluster_sim/run.sh                       # build + run the two_node scenario
tools/cluster_sim/run.sh tools/cluster_sim/scenarios/three_node_failover.json
tools/cluster_sim/run.sh tools/cluster_sim/scenarios/two_node.json --latency-ms 5 --drop 0.02
```

`run.sh` knows every scenario in `scenarios/`: it builds the images that
scenario's nodes need (the recipes below) into `$OUT` (default
`build/cluster_sim`) and passes the scenario's usual `--duration` and cut
flags. Extra arguments override them.

Or against pre-built images:

```sh
python3 tools/cluster_sim/cluster_sim.py scenarios/two_node.json \
  --bin main=build/cn-main/zephyr/zephyr.exe \
  --bin kbd=build/cn-node/zephyr/zephyr.exe
```

The harness exits 0 when the scenario's `success` marker appears, 1 otherwise —
so it doubles as a CI integration test. Its own tests run against fake PTY
nodes, with no Zephyr build: `python3 -m pytest tools/cluster_sim/tests`.

## Topology file

```json
{
  "nodes": [{"name": "main", "role": "main"},
            {"name": "kbd",  "role": "node"}],
  "links": [{"a": "main:port_dn", "b": "kbd:port_up"}],
  "success": {"node": "main", "contains": "INPUT src="}
}
```

- `nodes` — logical name + role (binary supplied via `--bin name=path`).
- `links` — `node:port` ↔ `node:port` PTY bridges (`port_up` / `port_dn`).
- `success` — substring the harness watches for on a node's log. With
  `"after_cut": true` only lines logged after `--cut-at` fires count, so a
  marker a node prints at boot cannot pass a failover run (the failover
  scenario sets it).

## Fault injection

| flag | effect |
|------|--------|
| `--latency-ms N` | delay each relayed chunk by N ms; each direction has its own queue, so one direction never waits on the other |
| `--drop P`       | drop each relayed chunk with probability P |
| `--cut-at T`     | sever links T seconds in (tests heartbeat-loss / failover) |
| `--cut-link S`   | with `--cut-at`, cut only links whose name (`a<->b`) contains S |
| `--seed N`       | RNG seed for reproducible drops |
| `--duration S`   | max run time (exits early on success) |

## Cluster id scenario (§5.1)

`two_node_cluster_id.json` uses the two_node images. Neither node has a
cluster id; the main mints one when it admits the child (`minted cluster id
..`) and floods it in ROSTER_SYNC, and the child logs `adopting cluster id ..`.
`cluster_sim.py` starts each node with its own `--device_id`, so every node
has a distinct UID (§9.4).

```sh
tools/cluster_sim/run.sh tools/cluster_sim/scenarios/two_node_cluster_id.json
```

## Election scenarios (§6, M5.5)

Build each image with `election_sim.conf` to run the scored election instead of the
static role. The main keeps `main_sim.conf` for its USB transport class; leaves get
distinct node-ids so the inverted-UID tiebreak is deterministic:

```sh
A=app/remappr
west build -p always -b native_sim --no-sysbuild $A -d build/cn-emain -- -DFILE_SUFFIX=sim -DEXTRA_CONF_FILE="main_sim.conf;election_sim.conf"
west build -p always -b native_sim --no-sysbuild $A -d build/cn-emid -- -DFILE_SUFFIX=sim -DEXTRA_CONF_FILE=election_sim.conf -DCONFIG_REMAPPR_NODE_BUS_NODE_ID=1
west build -p always -b native_sim --no-sysbuild $A -d build/cn-eleaf -- -DFILE_SUFFIX=sim -DEXTRA_CONF_FILE=election_sim.conf -DCONFIG_REMAPPR_NODE_BUS_NODE_ID=2

S=tools/cluster_sim
# The USB main wins; the leaf hears it through mid.
python3 $S/cluster_sim.py $S/scenarios/three_node_election.json \
  --bin main=build/cn-emain/zephyr/zephyr.exe \
  --bin mid=build/cn-emid/zephyr/zephyr.exe \
  --bin leaf=build/cn-eleaf/zephyr/zephyr.exe --duration 15

# Cut the main's link; the mid-leaf subtree re-elects mid as the new main.
python3 $S/cluster_sim.py $S/scenarios/three_node_failover.json \
  --bin main=... --bin mid=... --bin leaf=... \
  --cut-at 4 --cut-link main:port_dn --duration 20
```

The elected main logs `ELECTED MAIN epoch=.. node=..`; followers log `FOLLOWER`.

## Config replication scenarios (§19, §12 multi-hop)

Build each image with `config_sync_sim.conf` to un-stub the join CONFIG_CHECK step.
The main keeps `main_sim.conf` so it seeds the authoritative blob at boot; a child
pulls it over real PTY-framed `CONFIG_SYNC` REQ/CHUNK during its join, and a
relay serves it onward to a grandchild (multi-hop join — each node parents on
its downstream link, joins on its upstream link):

```sh
A=app/remappr
west build -p always -b native_sim --no-sysbuild $A -d build/cn-cmain -- -DFILE_SUFFIX=sim -DEXTRA_CONF_FILE="main_sim.conf;config_sync_sim.conf"
west build -p always -b native_sim --no-sysbuild $A -d build/cn-cmid -- -DFILE_SUFFIX=sim -DEXTRA_CONF_FILE=config_sync_sim.conf -DCONFIG_REMAPPR_NODE_BUS_NODE_ID=1
west build -p always -b native_sim --no-sysbuild $A -d build/cn-cleaf -- -DFILE_SUFFIX=sim -DEXTRA_CONF_FILE=config_sync_sim.conf -DCONFIG_REMAPPR_NODE_BUS_NODE_ID=2

S=tools/cluster_sim
# Two-node: the main's direct child pulls v1.
python3 $S/cluster_sim.py $S/scenarios/two_node_config.json \
  --bin main=build/cn-cmain/zephyr/zephyr.exe \
  --bin kbd=build/cn-cmid/zephyr/zephyr.exe --duration 15

# Three-node line: mid pulls from main, then serves leaf — the blob travels two hops.
python3 $S/cluster_sim.py $S/scenarios/three_node_config.json \
  --bin main=build/cn-cmain/zephyr/zephyr.exe \
  --bin mid=build/cn-cmid/zephyr/zephyr.exe \
  --bin leaf=build/cn-cleaf/zephyr/zephyr.exe --duration 20
```

The main logs `SEED config loaded -> v1 crc ..`; each puller logs `config stale
.. — pulling` then `config updated -> v1 crc ..`. This drives the real on-wire
pull (the `node_bus` unit tests exercise the same code over the emul FIFO).

## Multi-hop input scenario (§12)

Multi-hop **input** routing works: the main mints globally-unique short-IDs
(a relay requests one per child via `ROUTE_UPDATE`), so a relay forwards a
grandchild's INPUT upstream with the child's own `src` intact and the main
tells every source apart. `three_node_input.json` tags each child's events with
`input_id = 1 + node_id`; the leaf's `id=0x0003` reaching the main proves the
two-hop path. Build plain images with distinct node-ids:

```sh
A=app/remappr
west build -p always -b native_sim --no-sysbuild $A -d build/cn-main -- -DFILE_SUFFIX=sim -DEXTRA_CONF_FILE=main_sim.conf
west build -p always -b native_sim --no-sysbuild $A -d build/cn-imid -- -DFILE_SUFFIX=sim -DCONFIG_REMAPPR_NODE_BUS_NODE_ID=1
west build -p always -b native_sim --no-sysbuild $A -d build/cn-ileaf -- -DFILE_SUFFIX=sim -DCONFIG_REMAPPR_NODE_BUS_NODE_ID=2

S=tools/cluster_sim
python3 $S/cluster_sim.py $S/scenarios/three_node_input.json \
  --bin main=build/cn-main/zephyr/zephyr.exe \
  --bin mid=build/cn-imid/zephyr/zephyr.exe \
  --bin leaf=build/cn-ileaf/zephyr/zephyr.exe --duration 20
```

## Limitations

- Multi-hop time-sync is one-shot per join: a leaf chains to its parent's
  root_offset at join time and is not periodically re-synced, so its clock
  carries the parent's then-current sync error.
- Short-IDs saturate at 254 (the `src` field is one byte); a cluster never
  approaches that, but ids are not reclaimed when a node departs.

## Function report scenarios (§9.2)

Build each image with `fn_report_sim.conf`. Every child then plays a gamepad
beside its key: a button that tells its node-id (`0x2` for node 1, `0x4` for
node 2) is held for 50 ms and let go. The main logs each report and counts the
complete holds (`FN_REPORT buttons=.. let go n=..`).

- `two_node_fn_report.json` runs with 2 % loss.
- `three_node_fn_report.json` waits for the leaf's reports through the relay.

```sh
tools/cluster_sim/run.sh tools/cluster_sim/scenarios/two_node_fn_report.json
tools/cluster_sim/run.sh tools/cluster_sim/scenarios/three_node_fn_report.json
```
