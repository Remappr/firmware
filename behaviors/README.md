# Behaviors

Every behavior is one folder here. The build reads each `behavior.yaml` and
generates the C enum, the devicetree IDs and keymap tokens, the family gate, the
parameter lowering and the keymap-build parameter checks.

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

A param with `optional: true` is read by the engine but takes no keymap cell, so
it is 0 when set from a keymap.

## Aliases

An alias is a keymap shortcut for another behavior with some fields fixed. It has
only a manifest, inherits its target's family, category and outputs, and is
replaced by its target before a config blob or the engine sees it.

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

## Adding a behavior

1. Create `behaviors/<name>/behavior.yaml` with the next free ID.
2. Add its handling to the engine (`lib/behavior/`). Later phases move this into
   the folder.
3. Freeze the ID:

```bash
python3 tools/behaviors/gen_behaviors.py --behaviors behaviors --write-lock
```

An alias needs steps 1 and 3 only.

## IDs

IDs are stored in saved configs and sent on the wire, so `ids.lock` freezes them.
The build fails if a locked ID changes or disappears.

| Range | Use |
| --- | --- |
| `0x00..0x7F` | Core behaviors |
| `0x80..0xBF` | Devicetree-only aliases |
| `0xC0..0xFE` | Reserved for product behaviors |
