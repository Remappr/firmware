# Golden blobs

Two kinds of locked blob live here. Each one is decoded by a `remappr.config_blob`
suite, and the TS client (`remapprClientFirmware`) keeps byte-identical copies.
Keep the copies in step when a file changes.

## Firmware-produced

What `remappr_config_encode_keymap` (`lib/config_blob/keymap_encode.c`) writes
for the two keymaps in `../src/test_golden_encode.c`. A fresh device returns
this encoder's output, so every host decoder must read these exact bytes. The
suite fails if the encoder output drifts from a file.

| File | Keymap | Tables |
| --- | --- | --- |
| `fw_keymap_plain.bin` | 1 layer x 3 keys (A, B, transparent), config version 1 | LAYER (v4 tail, all 0 but the 200 ms term), BEHAVIOR, BINDING |
| `fw_keymap_rich.bin` | 2 layers x 4 keys, config version 5 | LAYER (every v3 and v4 tail field set), BEHAVIOR (key, mod-tap with quick-tap, prior-idle and hold-on-release, layer-tap, KBD_EXT usage 0x87, mod-morph, tap-dance, two macros), BINDING, SUBS, MACRO v2 (macro 0 private), POSHOLD, NAMES |

The client decodes its copies in `src/config/__tests__/fixtures/firmware/`.

To regenerate after an intended encoder change: run the `remappr.config_blob`
suite, take the hex the failing test prints, and write it back with
`xxd -r -p blob.hex fw_keymap_<name>.bin`.

## Client-compiled

What the client compiler (`src/config/compilers/remappr`, the one the app
pushes with) writes for a canonical JSON config. `../src/test_golden.c` asserts
the firmware decodes it to the JSON's semantics.

| File | Source | Tables |
| --- | --- | --- |
| `client_basic.bin` | `client_basic.keymap.json`: 2 layers x 6 keys, config version 7 (mod-tap with quick-tap and prior-idle, layer-tap, sticky shift, KBD_EXT usage 0x87, one combo) | LAYER, BEHAVIOR, BINDING, COMBO |

Compiled by `remapprClientFirmware` commit `410aa84` with
`buildRemapprBlob(parseKeymap(json), { configVersion: 7 })`. To regenerate after
an intended compiler change, run that call on the JSON in the client and write
the bytes back here. The client should lock the same bytes in its own tests.
