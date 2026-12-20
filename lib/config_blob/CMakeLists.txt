# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
zephyr_library_sources(config_blob.c keymap_decode.c keymap_encode.c
		       personality_decode.c action_decode.c config_check.c)
# keymap_decode is split per blob table for navigability; cross-TU decoders are
# the kmd_* declarations in keymap_decode_internal.h.
zephyr_library_sources(decode_alt_repeat.c decode_macros.c decode_combos.c decode_conditionals.c
		       decode_key_overrides.c decode_leaders.c decode_poshold.c
		       decode_encoders.c decode_sliders.c decode_mouse.c decode_cluster.c
		       decode_autocorrect.c decode_dongle.c
		       decode_radio.c decode_power.c decode_display.c decode_update.c
		       decode_lighting.c)
# Link/latency profile resolver + constraint table + its blob decoder (§8, N6).
zephyr_library_sources(link_profile.c decode_link_profile.c)
# GET_TABLE_LIMITS / GET_OP_SUPPORT page encoders (behavior-editing plan §2-3).
zephyr_library_sources(table_limits.c)

# Compiled-in recovery (safe) blob — links into the config_blob library so it can
# reuse remappr_crc32() / the wire constants (§G, Phase G).
zephyr_library_sources_ifdef(CONFIG_REMAPPR_SAFE_BLOB safe_blob.c)

# Per-key RGB decode is reachable only behind CONFIG_REMAPPR_RGB_LED (its sole
# caller — the keyboard_node RGB sink — is already #if'd on it), so drop the
# otherwise-dead TU on nodes without RGB. personality_decode stays
# unconditional: the boot identity path decodes a blob's declared personality
# regardless of the runtime personality-adapter feature, so it is NOT gateable
# under CONFIG_REMAPPR_PERSONALITY_ADAPTER.
zephyr_library_sources_ifdef(CONFIG_REMAPPR_RGB_LED rgb_decode.c)

# TBL_JOYSTICK reads through the joystick model (axis config range checks), so
# it builds only where that model does: the joystick image and the tests.
zephyr_library_sources_ifdef(CONFIG_REMAPPR_JOYSTICK decode_joystick.c)
# TBL_SENSOR decode: only where the sensor-settings library is (sensor-settings plan §4).
zephyr_library_sources_ifdef(CONFIG_REMAPPR_PART_SETTINGS decode_sensor.c)
