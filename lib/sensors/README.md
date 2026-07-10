# lib/sensors — sensor input seam (§29)

Reserved grouping for pure, native_sim-testable sensor models that are owned
by no device type (mirroring the `lib/ui/` grouping for UI controls + feedback).

Currently empty by design: the pointer accumulator (`lib/mouse`) and future
analog/IMU/joystick models move here lazily, one at a time, to keep each move's
blast radius to the parent `lib/CMakeLists.txt` + root `Kconfig` rsource lines.
Kconfig symbol names (`CONFIG_REMAPPR_*`) and the flat `include/remappr/*.h`
public headers do not change on a move.
