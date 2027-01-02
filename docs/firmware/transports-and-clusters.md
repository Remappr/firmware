<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# Transports and clusters

How input leaves a device for the host, how several devices act as one, and how
the app talks to all of them.

## Host links

A node can reach a host three ways. Each one is a **HID sink**
([`hid_sink.h`](../../subsys/remappr/host_link/include/remappr/hid_sink.h)) with
the same small API (set the report state, submit, ready).

| Link | Service | Reports |
| --- | --- | --- |
| USB | `subsys/remappr/hid` | Keyboard (boot and NKRO), consumer, system control; mouse (`CONFIG_REMAPPR_HID_MOUSE`) and gamepad (`CONFIG_REMAPPR_HID_GAMEPAD`) where the image has them. A vendor-defined HID interface carries the control plane. |
| BLE | `subsys/remappr/ble` | HID over GATT, with the same report codec as USB so both are byte-identical. A GATT control service is the wireless twin of the USB control interface. |
| 2.4 GHz | `subsys/remappr/radio_link` | A proprietary low-latency link to a Remappr dongle, which presents the reports on its own USB interface. |

**BLE multi-host profiles.** The pure manager in `lib/profile_slots` owns N
profile slots, each a separate host identity with its own bond. One slot is
active; switching to a bonded slot reconnects with directed advertising, an
empty slot opens pairing, and clearing a slot deletes its bond. The glue maps
each slot to its own Bluetooth identity. Connection parameters follow the
config's link profile (battery or fast).

**2.4 GHz radio.** The link core and protocol are pure (`lib/radio_link`,
`lib/radio_proto`, `lib/radio_crypto`): pairing with key agreement, per-session
encryption, a sync beacon, channel hopping and an adaptive channel map. The
radio hardware sits behind one PHY interface
([`radio_phy.h`](../../subsys/remappr/wireless/include/remappr/radio_phy.h)) with a
device role and a hub role. `subsys/remappr/wireless` selects the backend by
wireless family; today the Nordic family provides an ESB backend, and the other
families are placeholders behind the same seam. A conformance suite
(`tests/radio_phy`) checks any backend against the contract. On a chip with no
radio, the `remappr-radio-spi` snippet drives an external radio coprocessor
over SPI instead: the coprocessor runs the whole link core, crypto and bonds.

**The dongle** (`app/remappr/src/dongle`, core in `lib/dongle_hub`) keeps one
bond and session per radio pipe, merges every bonded keyboard into one
keyboard report, forwards mice and joysticks, and clears a pipe's keys if its
link goes quiet (failsafe). It also relays control frames to the nodes behind
it.

**Arbitration.** Exactly one transport carries the reports at a time
([`host_link.h`](../../subsys/remappr/host_link/include/remappr/host_link.h)). The
arbiter picks by priority: USB, then the 2.4 GHz dongle, then BLE. On a
switch it releases every key on the sink it leaves before driving the new
one, so no key is left held and no host types twice. With
`CONFIG_REMAPPR_HOST_LINK_HEALTH`, a link that reports ready but whose host is
not draining reports counts as a failure, and the arbiter picks again.

Adding a radio: [adding a wireless family](../dev/adding-a-wireless-family.md)
and [adding a radio backend](../dev/adding-a-radio-backend.md).

## Clusters

A cluster is several nodes acting as one device: the halves of a split
keyboard, a keyboard plus a numpad, a keyboard plus a mouse. One node is the
**coordinator**; the others are **followers**. The coordinator owns the host
link and the keymap; followers send it their input.

**Node bus** (`subsys/remappr/node_bus`, wire codec in `lib/node_proto`). Wired
members connect over UART ports declared in devicetree
(`remappr,node-bus-port`). Each port runs a join pipeline: hello and version
negotiation, short-id assignment, two-way time sync, and a config check. Input
events are COBS-framed with a CRC and routed toward the coordinator; a node
with two ports relays. When a member leaves, the coordinator releases its
keys. With config sync on, a follower pulls a newer config from its parent.

**Wireless peers.** Two halves can also link without a wire or dongle
([`peer.h`](../../subsys/remappr/cluster/include/remappr/peer.h)); an image
builds one peer transport:

- **ESB peer** (`CONFIG_REMAPPR_CLUSTER_ESB_PEER`): the coordinator runs a
  one-member hub and the follower runs the ordinary device link, on one radio
  that switches roles.
- **BLE peer** (`CONFIG_REMAPPR_CLUSTER_BLE_PEER`): the coordinator is a BLE
  central to the follower over a GATT link, while staying a peripheral to the
  host.

Pairing a peer goes through one entry, `remappr_peer_pair()`, reached from the
control verb, a key behavior or a bound button.

**Cluster identity** (`subsys/remappr/cluster`) stores the cluster id and the
side each half plays, and forwards keyboard, mouse and motion input from
members. When both halves run the same image, parts that exist on one side
only are listed in a `remappr,side-parts` devicetree node; the other side
keeps them off.

**Coordinator election and failover.** By default the coordinator is fixed at
build time (`remappr-node-bus-main` snippet): a keyboard, or
[a mouse](../../app/remappr/src/node/mouse/README.md#a-keyboard-that-types-through-the-mouse)
that a wired keyboard types through. Two snippets change that:

- `remappr-failover-degrade` keeps a roster of members; a follower whose
  coordinator goes silent becomes standalone and types on its own host link,
  then rejoins as a follower once the coordinator is back.
- `remappr-failover-election` replaces the fixed coordinator with a scored
  election (`lib/node_proto`, `node_election.h`): nodes campaign once their
  link is stable, the winner consumes input and the rest forward to it, and
  a coordinator that stops sending heartbeats is replaced by a new election.
  Election and roster traffic is authenticated with the cluster key when one
  is provisioned.

The design is in the [node system plan](../plans/universal-node-system-plan.md)
and the [universal device model](../plans/universal-device-model.md).

## Control plane

The app and the host tools reach every device through one request/response
protocol, **RUCP**
([specification](../protocols/universal-request-response-protocol.md)):

- **Framing.** Each request starts with the `0xE2` envelope marker and a small
  header naming a namespace and a verb. Long replies are split into fragments
  and reassembled by the host. The same frames ride USB vendor HID, the BLE
  GATT control service and the dongle relay.
- **Namespaces** group verbs by area (`REMAPPR_NS_*` in
  [`control.h`](../../subsys/remappr/control/include/remappr/control.h)): common
  (lifecycle, config, auth, diagnostics, discovery), keyboard, mouse,
  joystick, lighting, profiles, dongle, radio, input, part, host and cluster.
  A device lists the namespaces and verbs it serves, so the app discovers
  what is there instead of assuming it.
- **Config transfer.** Config is written in chunks into the staging slot and
  committed atomically (see [overview](overview.md#config-storage-safe-mode-and-recovery)).
- **Control auth** (`subsys/remappr/control_auth`). When enabled, a host must
  complete a handshake and mutating verbs travel sealed (authenticated
  encryption); reads stay open. A release build turns it on.
- **Dongle relay.** A frame addressed to a node's short id goes to the dongle,
  which forwards it over the radio and returns the reply. Sealed frames pass
  through unchanged.

Formats: [PART namespace](../protocols/part-wire-v1.md),
[app ↔ firmware contract](../protocols/remappr-app-client-firmware-spec.md),
[keymap devicetree DSL](../protocols/keymap-dsl.md). The reference host client
is [`tools/control_cli`](../../tools/control_cli/README.md).
