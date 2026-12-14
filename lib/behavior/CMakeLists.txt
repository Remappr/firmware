# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
# The engine is one cohesive pipeline split across TUs for navigability; the
# eng_* functions that cross TU boundaries are declared in behavior_internal.h.
# behavior_shared.c holds the helpers every family calls.
zephyr_library_sources(behavior.c behavior_shared.c behavior_info.c)
# behavior.c includes each package's code from behaviors/<name>/<name>.c.
zephyr_library_include_directories(${CMAKE_CURRENT_LIST_DIR} ${CMAKE_CURRENT_LIST_DIR}/../../behaviors)

# Behavior families (lib/behavior/Kconfig): a family built out has no TU here,
# and behavior_internal.h gives the core its no-op hooks instead.
zephyr_library_sources_ifdef(CONFIG_REMAPPR_BEHAVIOR_TAP_HOLD behavior_taphold.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_BEHAVIOR_COMBOS behavior_combos.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_BEHAVIOR_MACRO_PLAYER behavior_macro_player.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_BEHAVIOR_MACROS behavior_macros.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_BEHAVIOR_SEQUENCES behavior_sequences.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_BEHAVIOR_UNICODE behavior_unicode.c)
zephyr_library_sources_ifdef(CONFIG_REMAPPR_BEHAVIOR_CONDITIONALS behavior_conditionals.c)

# §5.2-E autocorrect glue: usage<->character mapping + correction playback over
# lib/autocorrect's matcher. Only built when the matcher is in the image.
zephyr_library_sources_ifdef(CONFIG_REMAPPR_AUTOCORRECT behavior_autocorrect.c)
