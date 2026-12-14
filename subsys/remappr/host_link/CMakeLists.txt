# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception

zephyr_library()
# Arbiter core — no transport dependency, builds everywhere (native_sim test).
zephyr_library_sources(host_link.c)
# Built-in transport sink adapters — each is #if-gated on its transport, so the
# file is inert when none are enabled (e.g. the native_sim contract test).
zephyr_library_sources(host_link_sinks.c)
