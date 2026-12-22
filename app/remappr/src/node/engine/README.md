<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# engine

The shared input runtime of the mouse and joystick nodes
(behavior-editing plan §1): one behavior engine over the node's button
positions, its keymap from the active config, and the output routes it drives.
The node keeps its hardware dispatch (motion, axes, reports) and calls
`node_engine.h` for the buttons.

## Button contract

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
   cluster coordinator. `&mouse` presses the mouse's own buttons.
6. Lighting, haptic, BLE host and system bindings end in the sinks every node
   shares (`../node_sinks.c`, `../node_lighting.c`). A push that binds one this
   image cannot do is refused.

A config without a keymap leaves every button native, as 0.1.0 did.

## Positions, encoders and sliders

Each function has a `node_counts.h` with what its node has, from the devicetree
or its own constants: `NODE_POSITIONS`, `NODE_ENCODERS` and `NODE_SLIDERS`. They
size the keymap, the engine state and the binding pools (one entry per encoder
or slider and layer, plus an any-layer one), so they are also the limits a config
is checked against.

- A node that routes encoders sets `CONFIG_REMAPPR_CONFIG_BLOB_ENCODERS` and calls
  `node_engine_encoder()` per detent. One that reads sliders sets
  `CONFIG_REMAPPR_CONFIG_BLOB_SLIDERS` and calls
  `remappr_slider_poll(node_engine_slider)` each loop pass. Without the option the
  code is not built and a config that binds one is refused.
- No mouse or joystick does either yet: an encoder on a mouse is its wheel.
- A push that binds an encoder or slider but has no keymap is refused, since the
  engine is idle without one.

## Presets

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
