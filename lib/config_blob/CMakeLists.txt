# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(config_blob.c keymap_decode.c rgb_decode.c personality_decode.c
		       action_decode.c)
