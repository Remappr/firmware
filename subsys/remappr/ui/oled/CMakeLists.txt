# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources(oled.c)
# The display as a part: "In sleep" off / dim / on.
zephyr_library_sources_ifdef(CONFIG_REMAPPR_OLED_PART oled_part.c)
