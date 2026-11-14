# Firmware-produced golden blobs

What `remappr_config_encode_keymap` (`lib/config_blob/keymap_encode.c`) writes
for the two keymaps in `../src/test_golden_encode.c`. A fresh device returns
this encoder's output, so every host decoder must read these exact bytes. The
suite fails if the encoder output drifts from a file.

| File | Keymap | Tables |
| --- | --- | --- |
| `fw_keymap_plain.bin` | 1 layer x 3 keys (A, B, transparent), config version 1 | LAYER (v3 timing tail, all 0 but the 200 ms term), BEHAVIOR, BINDING |
| `fw_keymap_rich.bin` | 2 layers x 4 keys, config version 5 | LAYER (every v3 tail field set), BEHAVIOR (key, mod-tap with quick-tap, prior-idle and hold-on-release, layer-tap, KBD_EXT usage 0x87, mod-morph, tap-dance, two macros), BINDING, SUBS, MACRO v2 (macro 0 private), POSHOLD, NAMES |

Raw bytes, no padding. Consumers: the TS client decodes copies of these files
(`remapprClientFirmware`, `src/config/__tests__/fixtures/firmware/`); keep the
copies in step when a file changes.

To regenerate after an intended encoder change: run the `remappr.config_blob`
suite, take the hex the failing test prints, and write it back with
`xxd -r -p blob.hex fw_keymap_<name>.bin`.
