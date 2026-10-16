# lib/sensors — sensor input seam (§29)

Reserved grouping for pure, native_sim-testable sensor models that are owned
by no device type (mirroring the `lib/ui/` grouping for UI controls + feedback).

- `settings/` — generic sensor settings: what an adapter's descriptor means,
  value and config checks, and the SENSOR-namespace replies
  (docs/sensor-settings-plan.md). The adapters and the registry are in
  `subsys/remappr/sensor`.

Otherwise empty by design: the pointer accumulator (`lib/mouse`) and future
analog/IMU/joystick models move here lazily, one at a time, to keep each move's
blast radius to the parent `lib/CMakeLists.txt` + root `Kconfig` rsource lines.
Kconfig symbol names (`CONFIG_REMAPPR_*`) and the flat `include/remappr/*.h`
public headers do not change on a move.
