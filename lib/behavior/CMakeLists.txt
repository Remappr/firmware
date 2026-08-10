# SPDX-License-Identifier: Apache-2.0

zephyr_library()
# The engine is one cohesive pipeline split across TUs for navigability; the
# eng_* functions that cross TU boundaries are declared in behavior_internal.h.
zephyr_library_sources(behavior.c behavior_taphold.c behavior_combos.c
		       behavior_macros.c behavior_conditionals.c behavior_sequences.c
		       behavior_unicode.c)

# §5.2-E autocorrect glue: usage<->character mapping + correction playback over
# lib/autocorrect's matcher. Only built when the matcher is in the image.
zephyr_library_sources_ifdef(CONFIG_REMAPPR_AUTOCORRECT behavior_autocorrect.c)
