# Remappr pure-C libraries (behavior, config_blob, node_proto) — populated from M2

# HID report codec (pure, native_sim-testable) — used by subsys/remappr/hid.
add_subdirectory(hid_report)

# Behavior engine (pure C, injected time, native_sim-tested) — §28.
add_subdirectory_ifdef(CONFIG_REMAPPR_BEHAVIOR behavior)
