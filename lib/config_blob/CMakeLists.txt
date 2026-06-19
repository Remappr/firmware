# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(config_blob.c keymap_decode.c rgb_decode.c personality_decode.c
		       action_decode.c)

# Compiled-in recovery (safe) blob — links into the config_blob library so it can
# reuse remappr_crc32() / the wire constants (§G, Phase G).
zephyr_library_sources_ifdef(CONFIG_REMAPPR_SAFE_BLOB safe_blob.c)
