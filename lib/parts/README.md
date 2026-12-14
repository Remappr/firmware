# lib/parts — the pure side of the part interface (§29)

A part is one piece of hardware an image carries: a motion sensor today, and
matrices, encoders, analog axes, LEDs and the rest as they move onto the same
interface. Every part plugs in the same way: a driver, an adapter that
describes the part as data (settings, procedures, metrics) and its devicetree
binding. Nothing else names a part.

- `settings/` — what an adapter's descriptor means, value and config checks,
  and the replies of the namespace the parts are served under (SENSOR on the
  wire for now; docs/plans/sensor-settings-plan.md). The adapters and the registry
  are in `subsys/remappr/part`.

Pure, native_sim-testable models owned by no device type live here (mirroring
the `lib/ui/` grouping for UI controls + feedback). The pointer accumulator
(`lib/mouse`) and future analog/IMU/joystick models move here lazily, one at a
time, to keep each move's blast radius to the parent `lib/CMakeLists.txt` +
root `Kconfig` rsource lines.
