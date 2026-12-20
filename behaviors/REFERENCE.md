# Behavior reference

<!-- Generated from behaviors/*/behavior.yaml. Do not edit; regenerate with
     tools/behaviors/gen_behaviors.py --behaviors behaviors --write-reference -->

Every behavior, by category. A name without `&` has no keymap token: a
keymap cannot name it directly. *Params* are the keymap arguments in order
(one in brackets takes no keymap cell). *Family* is the build-out group, *For*
the device types it is recommended for, and *Needs* the host outputs it
requires. See [README.md](README.md) for the fields.

## Keys

| Behavior | ID | Params | Family | For | Needs | Summary |
| --- | --- | --- | --- | --- | --- | --- |
| `&block` | `0x00` | - | core | keyboard, mouse, joystick | - | Do nothing and stop layer fall-through |
| `&pass` | `0x01` | - | core | keyboard, mouse, joystick | - | Use the binding from the layer below |
| `&key` | `0x02` | key | core | keyboard, mouse | keyboard | Press a key |
| `&stickymod` | `0x07` | mods | core | keyboard | keyboard | Apply modifiers to the next key |
| `&keylock` | `0x0d` | key | core | keyboard | keyboard | Toggle a key between held and released |
| `&repeat` | `0x0e` | - | core | keyboard | keyboard | Repeat the last key and its modifiers |
| `&capsword` | `0x0f` | - | core | keyboard | keyboard | Shift letters until the word ends |
| `&mods` | `0x16` | mods, key | core | keyboard | keyboard | Press a key with modifiers |
| `&altrepeat` | `0x17` | - | core | keyboard | keyboard | Press the directional opposite of the last key |
| `&stickykey` | `0x27` | key | core | keyboard | keyboard | Hold a key until the next key is released |

## Layers

| Behavior | ID | Params | Family | For | Needs | Summary |
| --- | --- | --- | --- | --- | --- | --- |
| `&momentary` | `0x05` | layer | core | keyboard, mouse, joystick | - | Turn a layer on while held |
| `&setbase` | `0x06` | layer | core | keyboard, mouse, joystick | - | Switch the base layer |
| `&stickylayer` | `0x08` | layer | core | keyboard | - | Turn a layer on for the next key |
| `&togglelayer` | `0x0c` | layer | core | keyboard, mouse, joystick | - | Toggle a layer on or off |
| `&layermod` | `0x18` | layer, mods | core | keyboard | - | Hold a layer and modifiers together |
| `&layerlock` | `0x1a` | - | core | keyboard, mouse, joystick | - | Keep the current top layer on until pressed again |
| `&setbasesaved` | `0x1b` | layer | core | keyboard, mouse, joystick | - | Switch the base layer and keep it after reboot |

## Tap-hold

| Behavior | ID | Params | Family | For | Needs | Summary |
| --- | --- | --- | --- | --- | --- | --- |
| `&modtap` | `0x03` | mods, key | tap_hold | keyboard | keyboard | Tap for a key, hold for modifiers |
| `&layertap` | `0x04` | layer, key | tap_hold | keyboard | keyboard | Tap for a key, hold for a layer |
| `&autoshift` | `0x14` | mods, key | tap_hold | keyboard | keyboard | Tap for a key, hold for its shifted form |
| `&taptoggle` | `0x19` | layer | tap_hold | keyboard | - | Hold for a layer, tap to toggle it |

## Composite

| Behavior | ID | Params | Family | For | Needs | Summary |
| --- | --- | --- | --- | --- | --- | --- |
| `modswap` | `0x09` | - | core | keyboard | - | Pick a behavior by the held modifiers |
| `multitap` | `0x0a` | - | sequences | keyboard | - | Pick a behavior by the tap count |
| `&leader` | `0x15` | window (ms) | sequences | keyboard | - | Start a leader sequence |

## Macros

| Behavior | ID | Params | Family | For | Needs | Summary |
| --- | --- | --- | --- | --- | --- | --- |
| `macro` | `0x0b` | - | macros | keyboard, mouse, joystick | - | Play a macro |
| `&recordmacro` | `0x22` | slot (macro_slot) | macros | keyboard | - | Record a macro into a slot |
| `&playmacro` | `0x23` | slot (macro_slot) | macros | keyboard, mouse, joystick | - | Play a recorded macro |

## Pointer

| Behavior | ID | Params | Family | For | Needs | Summary |
| --- | --- | --- | --- | --- | --- | --- |
| `&mouse` | `0x11` | op (mouse_op), code (mouse_code) | core | keyboard, mouse | pointer | Run a pointer action |
| `&autolayer` | `0x21` | layer | core | keyboard, mouse | pointer | Turn a layer on while the pointer moves |
| `&mousebtn` | `0x80` | button | core | keyboard, mouse | pointer | Press a mouse button (alias of `&mouse`) |
| `&mousemove` | `0x81` | direction | core | keyboard, mouse | pointer | Move the pointer while held (alias of `&mouse`) |
| `&mousescroll` | `0x82` | direction | core | keyboard, mouse | pointer | Scroll while held (alias of `&mouse`) |
| `&dragscroll` | `0x8b` | - | core | keyboard, mouse | pointer | Turn pointer motion into scrolling while held (alias of `&mouse`) |

## Media

| Behavior | ID | Params | Family | For | Needs | Summary |
| --- | --- | --- | --- | --- | --- | --- |
| `&consumer` | `0x25` | usage (consumer_usage) | core | keyboard, mouse, joystick | consumer | Press a media key |
| `&syscontrol` | `0x26` | usage (sysctrl_usage) | core | keyboard | sysctrl | Send power, sleep or wake to the host |

## Lighting

| Behavior | ID | Params | Family | For | Needs | Summary |
| --- | --- | --- | --- | --- | --- | --- |
| `&light` | `0x13` | action (lighting_action), target (lighting_target) | core | keyboard, mouse, joystick | lighting | Run a lighting action |
| `&backlight` | `0x83` | action (lighting_action) | core | keyboard, mouse, joystick | lighting | Run a backlight action (alias of `&light`) |
| `&ledmatrix` | `0x84` | action (lighting_action) | core | keyboard, mouse, joystick | lighting | Run a per-key LED action (alias of `&light`) |
| `&indicator` | `0x96` | action (lighting_action) | core | keyboard, mouse, joystick | lighting | Run a status LED action (alias of `&light`) |

## Connectivity

| Behavior | ID | Params | Family | For | Needs | Summary |
| --- | --- | --- | --- | --- | --- | --- |
| `&output` | `0x12` | route (output_action), [profile (output_profile)] | core | keyboard, mouse, joystick | - | Change the output route or profile |

## System

| Behavior | ID | Params | Family | For | Needs | Summary |
| --- | --- | --- | --- | --- | --- | --- |
| `&system` | `0x10` | action (system_action) | core | keyboard, mouse, joystick | - | Run a device system action |
| `&guilock` | `0x1c` | action (lock_action) | core | keyboard | keyboard | Block the GUI modifiers |
| `&secure` | `0x1d` | action (lock_action) | core | keyboard, mouse, joystick | - | Lock input until unlocked |
| `&tunetapterm` | `0x1e` | term (ms) | tap_hold | keyboard | - | Change the tap and hold time |
| `peripheral` | `0x24` | - | core | keyboard, mouse, joystick | - | Run a peripheral action |
| `&softoff` | `0x85` | - | core | keyboard, mouse, joystick | - | Power down until woken (alias of `&system`) |
| `&extpower` | `0x86` | - | core | keyboard, mouse, joystick | - | Toggle external power (alias of `&system`) |
| `&cleareeprom` | `0x87` | - | core | keyboard, mouse, joystick | - | Wipe the stored config (alias of `&system`) |
| `&debug` | `0x88` | - | core | keyboard, mouse, joystick | - | Toggle debug output (alias of `&system`) |
| `&nkro` | `0x89` | - | core | keyboard, mouse, joystick | - | Toggle N-key rollover (alias of `&system`) |
| `&swapkeys` | `0x8a` | - | core | keyboard, mouse, joystick | - | Apply runtime key swaps (alias of `&system`) |
| `&encoder` | `0x8c` | code (peripheral_arg) | core | keyboard, mouse, joystick | - | Send a verb to the encoder (alias of `&peripheral`) |
| `&dipswitch` | `0x8d` | code (peripheral_arg) | core | keyboard, mouse, joystick | - | Send a verb to the DIP switch (alias of `&peripheral`) |
| `&haptic` | `0x8e` | action (peripheral_arg) | core | keyboard, mouse, joystick | - | Run a haptic action (alias of `&peripheral`) |
| `&audio` | `0x8f` | action (peripheral_arg) | core | keyboard, mouse, joystick | - | Run an audio action (alias of `&peripheral`) |
| `&joystick` | `0x90` | button (peripheral_arg) | core | keyboard, mouse, joystick | - | Press a joystick button (alias of `&peripheral`) |
| `&midi` | `0x91` | code (peripheral_arg) | core | keyboard, mouse, joystick | - | Send a MIDI code (alias of `&peripheral`) |
| `&steno` | `0x92` | code (peripheral_arg) | core | keyboard, mouse, joystick | - | Send a steno code (alias of `&peripheral`) |
| `&sequencer` | `0x93` | code (peripheral_arg) | core | keyboard, mouse, joystick | - | Send a sequencer code (alias of `&peripheral`) |
| `&wpm` | `0x94` | [code (peripheral_arg)] | core | keyboard, mouse, joystick | - | Report typing speed (alias of `&peripheral`) |
| `&rawhid` | `0x95` | code (peripheral_arg) | core | keyboard, mouse, joystick | - | Send a raw HID code (alias of `&peripheral`) |
| `&unpair` | `0x97` | - | core | keyboard, mouse, joystick | - | Forget the dongle and pair again (alias of `&system`) |
| `&peerpair` | `0x98` | - | core | keyboard, mouse, joystick | - | Pair the two halves over the peer link (ESB or BLE) (alias of `&system`) |
| `&factoryreset` | `0x99` | - | core | keyboard, mouse, joystick | - | Wipe the config, bonds and cluster settings, then reboot (alias of `&system`) |

## Text

| Behavior | ID | Params | Family | For | Needs | Summary |
| --- | --- | --- | --- | --- | --- | --- |
| `&unicode` | `0x1f` | codepoint | unicode | keyboard | keyboard | Type a Unicode character |
| `&autocorrect` | `0x20` | action (lock_action) | core | keyboard | keyboard | Control on-device autocorrect |
