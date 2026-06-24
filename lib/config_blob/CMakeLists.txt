# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(config_blob.c keymap_decode.c rgb_decode.c personality_decode.c
		       action_decode.c)
# keymap_decode is split per blob table for navigability; cross-TU decoders are
# the kmd_* declarations in keymap_decode_internal.h.
zephyr_library_sources(decode_macros.c decode_combos.c decode_conditionals.c
		       decode_key_overrides.c decode_leaders.c decode_poshold.c)

# Compiled-in recovery (safe) blob — links into the config_blob library so it can
# reuse remappr_crc32() / the wire constants (§G, Phase G).
zephyr_library_sources_ifdef(CONFIG_REMAPPR_SAFE_BLOB safe_blob.c)
