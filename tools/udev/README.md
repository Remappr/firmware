# Linux device access (udev)

The Remappr app and `control_cli` open the device's HID control interface
(`/dev/hidrawN`); `dfu-util` opens MCUboot's DFU mode as a USB device. Both need
access for the logged-in user. These rules grant it **without naming any USB
vendor id**, so a board with its maker's own ids works with no rule of its own.

| Rule | Matches |
|---|---|
| control interface | a hidraw whose report descriptor opens with the Remappr usage pair `0xFF52:0x52` (checked by `remappr-hid-probe`, which only reads sysfs) |
| legacy beta images | hidraw on the development VID `0x1209` (usage page `0xFF00`) |
| MCUboot USB DFU | the USB device whose product string is `Remappr Bootloader` |

## Install

```bash
sudo install -m 0755 tools/udev/remappr-hid-probe /usr/lib/udev/remappr-hid-probe
```

```bash
sudo install -m 0644 tools/udev/70-remappr.rules /etc/udev/rules.d/70-remappr.rules
```

```bash
sudo udevadm control --reload && sudo udevadm trigger --subsystem-match=hidraw --subsystem-match=usb
```

Then replug the device. Check with `udevadm info /dev/hidrawN | grep REMAPPR_CONTROL`.

Older single-line rules keyed on `ATTRS{idVendor}=="1209"` can be removed.
