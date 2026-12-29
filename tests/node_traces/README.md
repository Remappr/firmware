<!-- SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception -->
# node_traces

Recordings of what a keyboard node sends for a fixed input script. They pin
today's behavior, so that a change of the node's runtime can be judged against
it: the same scripts must give the same recordings.

The node is real (`app/remappr/src/node`: its `main()`, loop, input path, engine
glue and config load). Only the drivers at its edge are stand-ins:

| Goes in | Comes out |
|---|---|
| input events of the matrix, the encoder push, two encoders and an unknown pointing device | keyboard, media, system control and mouse reports, at the USB interface |
| the voltage on the slider's ADC | the BLE host choice |
| control frames: config push, base layer, unicode mode | the pixels of the LED strip, the haptic motor, the switched power rail |
| a cluster's members on the node bus: keys, usages, pointer, leaving | (merged into the same reports) |
| power-on, with flash and settings kept | a reset, the rollover mode, the app's live key view |

## Run

    west twister -T tests/node_traces -p native_sim

A mismatch prints the first line that differs. The recording is `<script>.txt`
in the build folder, next to `golden/<script>.txt` here: compare them with `diff`.

## Change the golden files on purpose

    TRACES_UPDATE=1 west twister -T tests/node_traces -p native_sim -s remappr.node_traces.direct_actions

This is the only way to write them. That scenario has every script. Read the
diff of `golden/` before you commit it: each changed line is something a user
can notice.

## How it works

- Each power-on is a process of its own, with its own flash file. So a restart
  is a true first boot: no static state survives it.
- A script on one config (`TRACE`) runs three times: twice with the config
  pushed to a running node, and once booted with it already in flash. All three
  recordings must be the same.
- A script over several power-ons (`TRACE_PARTS`) runs twice.
- `remappr.node_traces.direct_actions` runs the same scripts with direct actions
  built in, against the same golden files. It adds `direct_and_keymap`: a
  position with both a direct action and a keymap binding runs only the direct
  action.

- `remappr.node_traces.composite` is the same keyboard with a trackball
  (`composite.overlay`), one node with two functions. It has its own scripts
  (`src/test_composite.c`) and golden files (`golden/composite/`); write them with
  `-s remappr.node_traces.composite`.

- `remappr.node_traces.gamepad` adds a stick, a d-pad and two gamepad buttons to that
  (`gamepad.overlay`, `src/test_gamepad.c`, `golden/gamepad/`).

- `remappr.node_traces.cluster_gamepad` is that keyboard as the coordinator of two
  members that have a gamepad too (`src/test_cluster_gamepad.c`,
  `golden/cluster_gamepad/`).

- `remappr.node_traces.members_gamepad` is a coordinator with the gamepad interface but
  no gamepad controls of its own (`src/test_members_gamepad.c`,
  `golden/members_gamepad/`).

- `remappr.node_traces.member_gamepad` is the keyboard with gamepad controls while another
  node leads the cluster (`parent.overlay`, `src/test_member_gamepad.c`,
  `golden/member_gamepad/`). `../node_safe_mode/src/parent.c` plays that coordinator.

- `remappr.node_traces.cluster` is the keyboard as the coordinator of two members
  (`cluster.overlay`, `src/test_cluster.c`, `golden/cluster/`). The node bus is the
  real one; `src/member.c` plays the members in the frames a follower sends. The
  composite and the gamepad keyboard have the same bus.

- `remappr.node_traces.cluster_positions` is that coordinator built to take the
  members' positions instead of their usages, on a keymap of the whole cluster
  (`src/test_cluster_positions.c`, `golden/cluster_positions/`).

## Times

The first column is milliseconds from the start of the script. `>` is an input,
`#` a note, anything else an output.

native_sim runs code in zero time, so every time comes from a deadline or a
poll, cut to whole milliseconds. A test tick is 1 us: on hardware a deadline can
be met a tick later, which these files do not show. Each input has its own part
of a millisecond, so it never ties with a deadline.

native_sim's timer has an event for every tick, a million per second here.
`src/host.c` lets it skip those that the kernel does not wait for.

Some times hang on when the loop happens to pass, not on a deadline. They are
kept loose on purpose, and only they:

- **Held mouse keys** move once per loop tick. Reports of one step are one line:
  the step, how often, and how long, rounded up to 10 ms (100 ms from 100 ms on).
  The first report after a rest has its exact time; `~` marks one rounded down
  to 10 ms. A different step, rate or acceleration still shows.
- **What a poll finds**: a report the host did not take (`host_away`). That
  recording says from where its times are rounded up to 100 ms.

The slider's driver reads and filters by itself, counted from power-on.

## Write a script

Name positions, configs and time only, never a symbol of the node: a script must
run on any runtime behind the same inputs. Add it to `src/test_node_traces.c`,
then write its golden file as above.
