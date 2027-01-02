<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# engine

The input runtime of every node function (behavior-editing plan §1): the one
behavior engine over the node's positions, its keymap from the active config, and
the output routes it drives. The function keeps its hardware dispatch (matrix,
motion, axes, reports, cluster); the node's input router (`../node_input.c`) and
loop (`../main.c`) call `node_engine.h` for keys and buttons.

## Button contract

The router applies 1 and 2 to every edge of a mouse or joystick button.

1. A direct action (`TBL_ACTION_BINDING`) wins, explicit disable included, and
   never enters the engine. A combo naming such a button is refused at the
   store gate. An action this node has no function or route for
   (`node_action.h`) does not win: the button goes on to 2.
2. Otherwise, while the config has a keymap, the engine takes the edge. A cell
   transparent down to the base runs the native control
   (`CONFIG_REMAPPR_BEHAVIOR_NATIVE_FALLBACK`); `&block` consumes the press.
3. A combo miss replays the press through the keymap, so a native participant
   runs its native control exactly once.
4. The engine keeps each press's owner, so a release goes where its press went
   across layer and config changes. Native, direct and engine holds on one
   output are counted (`node_hold.h`, the joystick state), so one owner's
   release does not cancel another's hold. A new config quiesces the engine
   first.
5. Keys, media keys and system control go out the active host link. A build
   counts an output (`CONFIG_REMAPPR_BEHAVIOR_OUTPUT_*`) only where it builds a
   route: the keyboard interfaces in devicetree, the 2.4 GHz link or the
   cluster coordinator. A node that can be the coordinator itself
   (`CONFIG_REMAPPR_CLUSTER_COORD`) sends them through that service. `&mouse`
   presses the mouse's own buttons. The loop sends a report the host refused
   again (`node_engine_report_retry()`).
6. Lighting, haptic, BLE host and system bindings end in the sinks every node
   shares (`../node_sinks.c`, `../node_lighting.c`). A push that binds one this
   image cannot do is refused.

A config without a keymap leaves every button native, as 0.1.0 did.

A node with a keyboard follows the same contract with these differences: the
keyboard takes every edge itself, to give each position its place in the cluster
keymap; a key has no native control, so the keyboard gives a fallback keymap (its
built-in one, from the devicetree) that runs whenever the config's does not, and only
the buttons of a pointer in the same node have one; it has sinks of its own
(`kb_engine_sinks()`), whose mouse keys a follower forwards upstream; direct actions exist
only with `CONFIG_REMAPPR_PERSONALITY_ADAPTER`, which a pointer selects; and a combo
that names a directly bound position (a key, a button of the same node, a cluster
member's) is refused in a push only: a stored or synced config that has one still
runs, and that combo just cannot complete.

## Positions, encoders and sliders

Each function has a `node_counts.h` with what its node has, from the devicetree
or its own constants: `NODE_POSITIONS`, `NODE_ENCODERS` and `NODE_SLIDERS`. On a node
with several functions the keyboard's counts for the whole node, and
`NODE_POINTER_BASE` is the position of a pointer's first button. They
size the input queue, the keymap, the engine state and the binding pools (one entry per encoder
or slider and layer, plus an any-layer one), so they are also the limits a config
is checked against. A keyboard also gives its layers, cells and engine positions
there, since a cluster coordinator runs the whole cluster's keymap; its other
capacities are its `CONFIG_REMAPPR_KB_CFG_*` options.

- A mouse or joystick with a `gpio-qdec` in its devicetree has
  `CONFIG_REMAPPR_CONFIG_BLOB_ENCODERS` and its `encoder` hook calls
  `node_engine_encoder()` per detent. One with a `remappr,slider` has
  `CONFIG_REMAPPR_CONFIG_BLOB_SLIDERS`, and the loop polls the sliders into its
  `slider` hook, which calls `node_engine_slider()`. Without
  the hardware the code is not built and a config that binds one is refused.
- Every encoder can be bound, a mouse's wheels too. An entry (`TBL_ENCODER`) owns
  its encoder on its layer: a direction it leaves empty does nothing, and `&pass`
  in a direction runs the native control. Where no entry applies (no keymap, none
  for the active layer, recovery) the native control runs: a mouse scrolls on the
  encoder's axis, a joystick does nothing.
- A slider no entry names keeps its devicetree `function`, with no keymap too.
- A push that binds an encoder or slider but has no keymap is refused, since the
  engine is idle without one.

## Presets

Mouse and joystick only; a keyboard has the behaviors of its own build.
`REMAPPR_NODE_ENGINE_PRESET`:

| Preset | What it builds |
|---|---|
| Standard (default) | `&key`, `&mods`, `&consumer`, `&block`, `&pass`, `&momentary`, `&togglelayer`, `&setbase`, `&modtap`, `&layertap`, `&macro` (and `&mouse` on a mouse); `&light`, `&haptic` and `&output` where the image has RGB LEDs, a haptic actuator or BLE. No combos, conditional layers, key overrides, sequences, Unicode or macro recording. |
| Minimal | No engine: native controls and direct actions only. |
| All supported | Every behavior and rule table. Behaviors whose output has no route stay refused and are reported missing. |

Custom: any preset, then `CONFIG_REMAPPR_BH_*`, the families
(`CONFIG_REMAPPR_BEHAVIOR_*`) and the capacities (`CONFIG_REMAPPR_NODE_ENGINE_*`).

## Control

The node serves the KEYBOARD keymap verbs over its buttons:
`GET_KEYMAP_BOUNDS`, `GET_BEHAVIORS`, `GET_TABLE_LIMITS`, `GET_OP_SUPPORT`,
`GET_LAYER_STATE` and `SET_BASE_LAYER`. The limits are the decode pools.

Tests: `tests/node_engine` (this runtime), `tests/behavior` scenario
`remappr.behavior.native_fallback` (the engine hook), `tests/node_safe_mode`
scenarios `sinks` and `no_sinks` (the shared sinks on a real node loop).
