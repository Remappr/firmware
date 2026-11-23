# Behaviors

Every behavior is one folder here. The build reads each `behavior.yaml` and
generates the C enum, the devicetree IDs and keymap tokens, and the family gate.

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

## Adding a behavior

1. Create `behaviors/<name>/behavior.yaml` with the next free ID.
2. Add its handling to the engine (`lib/behavior/`) and parameter mapping
   (`lib/keymap_parse/keymap_parse.c`). Later phases move this into the folder.
3. Freeze the ID:

```bash
python3 tools/behaviors/gen_behaviors.py --behaviors behaviors --write-lock
```

## IDs

IDs are stored in saved configs and sent on the wire, so `ids.lock` freezes them.
The build fails if a locked ID changes or disappears.

| Range | Use |
| --- | --- |
| `0x00..0x7F` | Core behaviors |
| `0x80..0xBF` | Devicetree-only aliases |
| `0xC0..0xFE` | Reserved for product behaviors |
