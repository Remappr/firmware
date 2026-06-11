# cluster_sim — node-bus wiring harness (§35)

The flagship integration tool for the node bus: it runs N `cluster_node`
processes (`app/cluster_node`, native_sim), wires their node-bus ports together
through host PTYs per a topology file, and can inject latency, drops and link
cuts. It exercises the join pipeline, COBS/CRC framing and packet forwarding
end-to-end **before hardware exists** (milestone M4 runs on the simulator first).

## How it works

Each `cluster_node` binds its node-bus ports to `zephyr,native-pty-uart`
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
`-DEXTRA_CONF_FILE=main.conf` for the **main** image. The main consumes input
locally and logs every delivered event (`INPUT src=.. id=.. p=..`); a child
emits a synthetic key stream upstream once it has joined.

## Quick start

```sh
# In an activated west environment (ZEPHYR_BASE set):
tools/cluster_sim/run.sh                       # build + run the two_node scenario
tools/cluster_sim/run.sh scenarios/two_node.json --latency-ms 5 --drop 0.02
```

Or against pre-built images:

```sh
python3 tools/cluster_sim/cluster_sim.py scenarios/two_node.json \
  --bin main=build/cn-main/cluster_node/zephyr/zephyr.exe \
  --bin kbd=build/cn-node/cluster_node/zephyr/zephyr.exe
```

The harness exits 0 when the scenario's `success` marker appears, 1 otherwise —
so it doubles as a CI integration test.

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
- `success` — substring the harness watches for on a node's log.

## Fault injection

| flag | effect |
|------|--------|
| `--latency-ms N` | delay each relayed chunk by N ms |
| `--drop P`       | drop each relayed chunk with probability P |
| `--cut-at T`     | sever all links T seconds in (tests heartbeat-loss departure) |
| `--seed N`       | RNG seed for reproducible drops |
| `--duration S`   | max run time (exits early on success) |

## Limitations (M4)

- Static topology + roles; election, time-sync and config replication are M5.
- All child images share a node-id (addressing is unused for upstream input
  forwarding in M4); a `--cut-at` departure relies on heartbeat timeout.
