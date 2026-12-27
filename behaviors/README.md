# Behaviors

Every behavior is one folder here. The build reads each `behavior.yaml` and
generates the C enum, the devicetree IDs and keymap tokens, the family gate, the
parameter lowering and the engine dispatch. It also checks every keymap parameter
and fails with the key and the limit:

```text
layer_1 position 3: &momentary layer 7 is out of range (keymap has 4 layers)
```

```yaml
name: momentary          # folder name and keymap token (&momentary)
id: 5                    # frozen wire ID, 0..127
const: MOMENTARY         # REMAPPR_BH_MOMENTARY and RBH_MOMENTARY
family: core             # build-out group
category: layers         # how lists are grouped
summary: Turn a layer on while held
params:                  # keymap arguments, at most two
  - { name: layer, type: layer, slot: hold }
recommended_for: [keyboard, mouse, joystick]
requires: []             # host outputs it needs
token: true              # optional; false when a keymap cannot name it directly
```

Valid values for each field are listed at the top of
[`tools/behaviors/gen_behaviors.py`](../tools/behaviors/gen_behaviors.py).

[`REFERENCE.md`](REFERENCE.md) lists every behavior with its ID, params and
outputs. It is generated from the manifests; regenerate it after changing one:

```bash
python3 tools/behaviors/gen_behaviors.py --behaviors behaviors --write-reference
```

A param with `optional: true` is read by the engine but takes no keymap cell, so
it is 0 when set from a keymap.

## Aliases

An alias is a keymap shortcut for another behavior with some fields fixed. It has
only a manifest and is replaced by its target before a config blob or the engine
sees it. It inherits its target's family, and also its `category`,
`recommended_for` and `requires` unless it sets its own.

```yaml
name: mousebtn           # folder name and keymap token (&mousebtn)
id: 0x80                 # devicetree-only ID, 0x80..0xBF
const: MOUSE_BTN         # RBH_MOUSE_BTN
uses: mouse              # target behavior
set: { tap: KEY }        # fixed field; KEY means REMAPPR_MOUSE_KEY
summary: Press a mouse button
params:
  - { name: button, type: button, slot: hold }
```

## Handlers

A package with a `handlers` field owns its engine code in `<name>.c` and must have
a `test.c`. Every behavior has one; only aliases go without.

```yaml
handlers: { press: capsword_press, tick: capsword_tick, deadline: capsword_deadline, order: 20 }
latches: true            # optional; stays active after release until cleared
```

- `press` runs when the key goes down.
- `tick` and `deadline` belong to a package that owns a timer. `order` fixes when
  it runs among the other timers.
- `release` takes `(e, pos, ps)`, where `ps` is that position's state, and runs on every key release, in ID order. It
  checks what that position still owns and undoes only that, so a layer change
  during a hold cannot leave anything stuck. Most packages need none: the engine
  already undoes keys, modifiers and layers a position holds.

The engine includes each `<name>.c` into one source file, so handlers are
`static inline`, take `(e, pos, bh, ctx)` and use `<remappr/behavior_api.h>`.

A handler named `eng_*` is a shared engine helper, so a package that only uses
one needs no `<name>.c`. Behaviors sharing a handler share one switch case.

## Choosing behaviors

An image builds only the behaviors it chooses. Each behavior and alias has an
option, `CONFIG_REMAPPR_BH_<NAME>`, named after its keymap token. The options
default to the set `REMAPPR_BEHAVIORS_START` names:

| Start | Default set |
| --- | --- |
| `REMAPPR_BEHAVIORS_RECOMMENDED` (default) | `recommended_for` the device type; every behavior on an image with no type |
| `REMAPPR_BEHAVIORS_ALL` | Every behavior |
| `REMAPPR_BEHAVIORS_NONE` | Nothing |

Set an option in the preset's conf to add or remove one behavior:

```text
CONFIG_REMAPPR_BEHAVIORS_NONE=y
CONFIG_REMAPPR_BH_KEY=y
CONFIG_REMAPPR_BH_MOMENTARY=y
CONFIG_REMAPPR_BH_MOUSEBTN=y   # an alias: adds &mouse
```

- A behavior left out does nothing. A host push that binds it is refused, and a
  stored or synced config that binds it still loads.
- A built-in keymap that uses one fails the build, naming the key.
- A family's code builds only while one of its behaviors is chosen and the family
  option is on. A behavior of a family that is off is not built.

### Outputs

A behavior's `requires` names the host outputs it needs. The image counts each
output through an option:

| Option | Default |
| --- | --- |
| `CONFIG_REMAPPR_BEHAVIOR_OUTPUT_KEYBOARD` | on |
| `CONFIG_REMAPPR_BEHAVIOR_OUTPUT_CONSUMER` | on, unless the board turned `hid_consumer` off and no dongle link, BLE report or node bus carries it |
| `CONFIG_REMAPPR_BEHAVIOR_OUTPUT_SYSCTRL` | on, unless the board turned `hid_sysctrl` off and no dongle link, BLE report or node bus carries it |
| `CONFIG_REMAPPR_BEHAVIOR_OUTPUT_POINTER` | on with a mouse interface or the node bus (a follower forwards pointer edges) |
| `CONFIG_REMAPPR_BEHAVIOR_OUTPUT_LIGHTING` | on with RGB LEDs |

A host push that binds a behavior whose output is off is refused. Turn an option
on to count an output the coordinator has, or off to count only local ones.

### Listing

The KEYBOARD `GET_BEHAVIORS` verb lists the built behaviors, the ones the active
keymap binds but the image lacks, the outputs each one misses, and how many keys
do nothing (docs/protocols/universal-request-response-protocol.md §5.3). Set
`CONFIG_REMAPPR_BEHAVIOR_NAMES=n` to leave the names out of the image.

## Adding a behavior

1. Create `behaviors/<name>/behavior.yaml` with the next free ID.
2. Add `<name>.c` with its handlers and list them under `handlers`.
3. Add `test.c`, registering its tests in the `behavior_packages` suite.
4. Freeze the ID and regenerate the reference:

```bash
python3 tools/behaviors/gen_behaviors.py --behaviors behaviors --write-lock
python3 tools/behaviors/gen_behaviors.py --behaviors behaviors --write-reference
```

An alias needs steps 1 and 4 only.

## IDs

IDs are stored in saved configs and sent on the wire, so `ids.lock` freezes them.
The build fails if a locked ID changes or disappears.

| Range | Use |
| --- | --- |
| `0x00..0x7F` | Core behaviors |
| `0x80..0xBF` | Devicetree-only aliases |
| `0xC0..0xFE` | Reserved for product behaviors |
