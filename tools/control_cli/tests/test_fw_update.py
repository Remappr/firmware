# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""The host update core (fw_update.py) against a fake remappr-slot device that
follows subsys/remappr/bootloader/fw_slot.c: resume from the received count,
gaps refused with the count, APPLY's refusal reason, a reboot into a test
image, FW_CONFIRM, and the config check after."""

import struct
import subprocess
from pathlib import Path

import fw_update
import pytest
import remappr_link as rl
from conftest import ERR_STATE, OK, FakeNode
from remappr_proto import (
    CMD_ENTER_BOOTLOADER,
    CMD_FW_APPLY,
    CMD_FW_BEGIN,
    CMD_FW_CONFIRM,
    CMD_FW_GET_INFO,
    CMD_FW_STATUS,
    CMD_FW_WRITE,
    CMD_GET_CONFIG_METADATA,
    CMD_GET_LIMITS,
    CMD_READ_CONFIG_CHUNK,
    NS_COMMON,
    ControlError,
)

UNIT = bytes(range(12))


class SlotDevice:
    """The device side of the FW verbs, plus FW_GET_INFO and the config reads."""

    def __init__(self, node: FakeNode, config: bytes):
        self.version = (1, 0, 0)
        self.test = False
        self.size = 0
        self.slot1 = bytearray()
        self.config = config
        self.refuse = 0         # FW_APPLY's reason, 0 = take it
        self.mcuboot_ok = True  # False: MCUboot refuses the swap (bad signature)
        self.cut_at = None      # drop the link once this many bytes are in
        self.applied = False
        self.confirms = 0
        for cmd, fn in ((CMD_FW_GET_INFO, self.info), (CMD_FW_BEGIN, self.begin),
                        (CMD_FW_WRITE, self.write), (CMD_FW_STATUS, self.status),
                        (CMD_FW_APPLY, self.apply), (CMD_FW_CONFIRM, self.confirm),
                        (CMD_GET_CONFIG_METADATA, self.meta), (CMD_GET_LIMITS, self.limits),
                        (CMD_READ_CONFIG_CHUNK, self.read_cfg)):
            node.handlers[(NS_COMMON, cmd)] = fn

    def info(self, arg, _t):
        slot = struct.pack("<BBBHBBHBI", 0, *self.version[:2], self.version[2], 0, 0, 0,
                           0x02 if self.test else 0x01, 0x1d0000)
        recs = (bytes([1, 1, 1]) + bytes([2, len(UNIT)]) + UNIT +
                bytes([3, 6]) + b"u5a5/x" + bytes([4, 4, 0, *self.version]) +
                bytes([5, 8, 1, 7, 0x18, 0, 0, 0, 0, 0]) + bytes([8, len(slot)]) + slot)
        off = struct.unpack("<H", arg)[0]
        return OK, struct.pack("<H", len(recs)) + recs[off:off + 40]

    def begin(self, arg, _t):
        _img, size = struct.unpack_from("<BI", arg)
        if size != self.size:
            self.size, self.slot1 = size, bytearray()
        return OK, struct.pack("<I", len(self.slot1))

    def write(self, arg, _t):
        off = struct.unpack_from("<I", arg)[0]
        data = arg[4:]
        if off > len(self.slot1):
            return ERR_STATE, struct.pack("<I", len(self.slot1))
        self.slot1 = self.slot1[:off] + data if off + len(data) > len(self.slot1) else self.slot1
        if self.cut_at is not None and len(self.slot1) >= self.cut_at:
            self.cut_at = None
            raise OSError("cable pulled")
        return OK, struct.pack("<I", len(self.slot1))

    def status(self, _a, _t):
        return OK, bytes([1]) + struct.pack("<II", len(self.slot1), self.size) + bytes(8)

    def apply(self, _a, _t):
        if len(self.slot1) != self.size:
            return ERR_STATE, b"\x01"
        if self.refuse:
            return ERR_STATE, bytes([self.refuse])
        self.applied = True
        if self.mcuboot_ok:  # the reboot: MCUboot swaps the new image in for a test
            self.version, self.test = (2, 0, 0), True
        return OK, b""

    def confirm(self, _a, _t):
        self.confirms += 1
        self.test = False
        return OK, b""

    def meta(self, _a, _t):
        return OK, self.config[:20]

    def limits(self, _a, _t):
        return OK, struct.pack("<HHHHHBBI", 48, 16, 64, 16, 8192, 4, 1, 0)

    def read_cfg(self, arg, _t):
        off, n = struct.unpack("<IH", arg)
        return OK, self.config[off:off + n]


def rmbc(version: int, crc: int, body: bytes = b"\xAA" * 30) -> bytes:
    return struct.pack("<IHHIII", 0x434D4252, 1, 1, version, len(body), crc) + body


@pytest.fixture
def dev(node, tmp_path, monkeypatch):
    monkeypatch.setenv("REMAPPR_UPDATE_CACHE", str(tmp_path / "cache"))
    monkeypatch.setattr(fw_update.time, "sleep", lambda _s: None)
    return SlotDevice(node, rmbc(197, 0x1234))


def opener(node):
    return lambda _unit=None: rl.Link(backend=node)


# An image whose MCUboot header says 2.0.0 (bytes 20..23), what apply swaps in.
IMAGE = bytes(20) + bytes([2, 0, 0, 0]) + bytes((i * 13) & 0xFF for i in range(4976))


def run(node, image=IMAGE):
    ctrl = rl.Link(backend=node)
    info = fw_update.read_info(ctrl)
    meta = {"version": "2.0.0", "route": fw_update.pick_route(info, ["remappr-slot"], None)}
    d, state = fw_update.prepare(ctrl, image, meta, info)
    fw_update.install(opener(node), d, state)
    return d


def test_update_confirms_and_keeps_the_config(node, dev, capsys):
    d = run(node)
    assert bytes(dev.slot1) == IMAGE and dev.applied and dev.confirms == 1
    assert dev.version == (2, 0, 0) and not dev.test
    assert "config intact: v197" in capsys.readouterr().out
    assert not (fw_update.os.path.exists(d)), "the cache entry is dropped when done"


def test_image_that_confirmed_itself_counts(node, dev, capsys):
    """The U5A5 confirms on usb: by the time the host looks, the test flag is gone."""
    orig = dev.apply

    def apply_and_self_confirm(a, t):
        rc = orig(a, t)
        dev.test = False
        return rc

    node.handlers[(NS_COMMON, CMD_FW_APPLY)] = apply_and_self_confirm
    run(node)
    assert "confirmed: running 2.0.0" in capsys.readouterr().out


def test_cut_transfer_resumes_where_the_device_is(node, dev, capsys):
    dev.cut_at = 2000
    run(node)
    assert bytes(dev.slot1) == IMAGE
    out = capsys.readouterr().out
    assert "reconnecting to resume" in out and "resuming at" in out


def test_gap_resyncs_to_the_device_count(node, dev):
    ctrl = rl.Link(backend=node)
    dev.size, dev.slot1 = len(IMAGE), bytearray(IMAGE[:100])
    fw_update.SlotBackend().write(ctrl, IMAGE)
    assert bytes(dev.slot1) == IMAGE


def test_apply_refusal_names_the_reason(node, dev):
    dev.refuse = 5
    with pytest.raises(ControlError, match="other board"):
        run(node)
    assert fw_update.pending(UNIT.hex())["phase"] == "writing", "kept for a retry"


def test_mcuboot_refusal_is_reported(node, dev):
    dev.mcuboot_ok = False
    with pytest.raises(ControlError, match="MCUboot refused it"):
        run(node)
    assert dev.confirms == 0


def test_changed_config_is_kept_not_pushed(node, dev):
    orig = dev.apply

    def apply_and_lose_config(a, t):
        dev.config = rmbc(1, 0x9999)
        return orig(a, t)

    node.handlers[(NS_COMMON, CMD_FW_APPLY)] = apply_and_lose_config
    with pytest.raises(ControlError, match="config changed across the update"):
        run(node)


def test_unconfirmed_test_image_blocks_a_new_update(node, dev):
    dev.test = True
    ctrl = rl.Link(backend=node)
    with pytest.raises(ControlError, match="not confirmed"):
        fw_update.prepare(ctrl, IMAGE, {"route": {}}, fw_update.read_info(ctrl))


# ---- level C: a bootloader route (phase 3) ---------------------------------------

BOOT_SERIAL = "203731583936"


class BootDevice(SlotDevice):
    """The same unit with a usb-dfuse route that software can enter, reporting its
    bootloader's serial; ENTER_BOOTLOADER puts a fake bootloader on "USB"."""

    def __init__(self, node, config, serial=BOOT_SERIAL):
        super().__init__(node, config)
        self.serial = serial
        self.in_boot = False
        self.entered = 0
        node.handlers[(NS_COMMON, CMD_ENTER_BOOTLOADER)] = self.enter

    def info(self, arg, _t):
        recs = (bytes([1, 1, 1]) + bytes([2, len(UNIT)]) + UNIT + bytes([3, 6]) + b"u5a5/x" +
                bytes([4, 4, 0, *self.version]) +
                bytes([5, 8, 0, 2, 0x05, 4, 0x83, 0x04, 0x11, 0xdf]))
        if self.serial:
            recs += bytes([0x0A, 1 + len(self.serial), 0]) + self.serial.encode()
        off = struct.unpack("<H", arg)[0]
        return OK, struct.pack("<H", len(recs)) + recs[off:off + 40]

    def enter(self, arg, _t):
        assert arg == b"\x00DFU!", "route 0 and the guard"
        self.entered += 1
        self.in_boot = True
        return OK, b""


class FakeDfuse:
    kind = "usb-dfuse"
    level = 1

    def __init__(self, dev, extra=()):
        self.dev, self.extra, self.written = dev, list(extra), []

    def sight(self, _ids):
        boot = [{"kind": self.kind, "serial": self.dev.serial}] if self.dev.in_boot else []
        return boot + self.extra

    def write(self, sighting, image, meta):
        self.written.append((sighting["serial"], len(image), meta["load_address"]))
        self.dev.version, self.dev.in_boot = (0, 2, 0), False


@pytest.fixture
def boot(node, tmp_path, monkeypatch):
    monkeypatch.setenv("REMAPPR_UPDATE_CACHE", str(tmp_path / "cache"))
    monkeypatch.setattr(fw_update.time, "sleep", lambda _s: None)
    d = BootDevice(node, rmbc(197, 0x1234))
    fake = FakeDfuse(d)
    monkeypatch.setitem(fw_update.REGISTRY, "usb-dfuse", fake)
    return d, fake


def boot_update(node, tmp_path, name="a"):
    pkg = tmp_path / f"{name}.remappr-fw"
    pkg.write_bytes(name.encode())
    ctrl = rl.Link(backend=node)
    info = fw_update.read_info(ctrl)
    meta = {"version": "0.2.0", "package": str(pkg), "load_address": 0x08000000,
            "route": fw_update.pick_route(info, ["usb-dfuse"], None)}
    d, state = fw_update.prepare(ctrl, IMAGE, meta, info)
    fw_update.install(opener(node), d, state)


def test_bootloader_route_found_by_serial(node, boot, tmp_path, capsys):
    dev, fake = boot
    boot_update(node, tmp_path)
    assert dev.entered == 1 and fake.written == [(BOOT_SERIAL, len(IMAGE), 0x08000000)]
    out = capsys.readouterr().out
    assert "running 0.2.0" in out and "config intact" in out


def test_last_good_and_previous_are_kept(node, boot, tmp_path):
    boot_update(node, tmp_path, "a")
    boot_update(node, tmp_path, "b")
    assert Path(fw_update.last_good_package(UNIT.hex())).read_bytes() == b"b"
    assert Path(fw_update.previous_package(UNIT.hex())).read_bytes() == b"a"


def test_no_serial_and_two_new_bootloaders_is_refused(node, boot, tmp_path):
    dev, fake = boot
    dev.serial = None
    fake.extra = []
    orig = fake.sight
    fake.sight = lambda ids: orig(ids) + ([{"kind": "usb-dfuse", "serial": "other"}]
                                          if dev.in_boot else [])
    with pytest.raises(ControlError, match="2 usb-dfuse bootloaders appeared"):
        boot_update(node, tmp_path)
    assert fake.written == [], "never written on a guess"


def test_recover_matches_by_serial_and_installs_last_good(node, boot, tmp_path, monkeypatch,
                                                          capsys):
    dev, fake = boot
    boot_update(node, tmp_path, "a")
    dev.in_boot, fake.written = True, []  # entered by hand later
    monkeypatch.setattr(fw_update, "catalog_usb_ids", lambda: {"usb-dfuse": [(0x0483, 0xdf11)]})
    monkeypatch.setitem(fw_update.REGISTRY, "uf2", type("NoUf2", (), {"sight": lambda s: []})())
    monkeypatch.setattr(fw_update, "load_package",
                        lambda p, info, k, kind: (IMAGE, {"version": "0.2.0",
                                                          "load_address": 0x08000000}))
    fw_update.recover(opener(node))
    assert fake.written == [(BOOT_SERIAL, len(IMAGE), 0x08000000)]
    assert f"-> {UNIT.hex()}" in capsys.readouterr().out


def test_route_choice_prefers_level_a(node, dev):
    info = {"routes": [{"index": 0, "kind": "usb-dfuse"}, {"index": 1, "kind": "remappr-slot"}]}
    assert fw_update.pick_route(info, ["usb-dfuse", "remappr-slot"], None)["kind"] == "remappr-slot"
    assert fw_update.pick_route(info, ["usb-dfuse", "remappr-slot"], "usb-dfuse")["index"] == 0
    with pytest.raises(ControlError, match="no route"):
        fw_update.pick_route(info, ["uf2"], None)


def test_route_levels_slot_then_mcuboot_dfu_then_vendor(node, dev):
    """The stick's order: remappr-slot, MCUboot's usb-dfu, then nordic-dfu,
    whatever order the unit lists them in."""
    info = {"routes": [{"index": 0, "kind": "nordic-dfu"}, {"index": 1, "kind": "usb-dfu"},
                       {"index": 2, "kind": "remappr-slot"}]}
    kinds = ["nordic-dfu", "usb-dfu", "remappr-slot"]
    assert fw_update.pick_route(info, kinds, None)["kind"] == "remappr-slot"
    assert fw_update.pick_route(info, kinds[:2], None)["kind"] == "usb-dfu"


def test_usb_dfu_writes_slot_1_of_the_unit(monkeypatch):
    """dfu-util writes alt 1 of the bootloader with the unit's serial; MCUboot
    resets once the image is in, so "Download done" is success."""
    seen = []

    def run(args, what):
        seen.append(args)
        return subprocess.CompletedProcess(args, 74, "Download done.\n", "error get_status\n")

    monkeypatch.setattr(fw_update, "_run", run)
    fw_update.UsbDfuBackend().write({"usb_id": [0x1209, 0x0005], "serial": "C8C31DCD4C2D1234"},
                                    IMAGE, {})
    args = seen[0]
    assert args[:5] == ["dfu-util", "-d", "1209:0005", "-S", "C8C31DCD4C2D1234"]
    assert args[5:8] == ["-a", "1", "-D"]
    monkeypatch.setattr(fw_update, "_run",
                        lambda a, w: subprocess.CompletedProcess(a, 74, "", "No DFU capable USB device"))
    with pytest.raises(ControlError, match="dfu-util failed"):
        fw_update.UsbDfuBackend().write({"usb_id": [0x1209, 0x0005]}, IMAGE, {})


def test_usb_bootloaders_are_read_from_sysfs(tmp_path, monkeypatch):
    """The serial comes from sysfs, which needs no access to the device node."""
    for name, vid, pid, sn in (("1-1", "0483", "df11", "203731583936"),
                               ("1-2", "1915", "521f", "C8C31DCD4C2D"),
                               ("1-3", "046d", "c52b", "X")):
        d = tmp_path / name
        d.mkdir()
        (d / "idVendor").write_text(vid + "\n")
        (d / "idProduct").write_text(pid + "\n")
        (d / "serial").write_text(sn + "\n")
    monkeypatch.setattr(fw_update.UsbBootBackend, "SYSFS", str(tmp_path))
    got = fw_update.NordicDfuBackend().sight([(0x1915, 0x521F)])
    assert got == [{"kind": "nordic-dfu", "serial": "C8C31DCD4C2D", "usb_id": [0x1915, 0x521F]}]


def test_reopen_finds_the_unit_among_several(monkeypatch):
    """`recover` brings a dongle back while a node is attached: the reopen
    tries every control interface, not the one a WANT picks."""
    import control_cli as cc

    class FakeLink:
        def __init__(self, backend):
            self.unit, self.closed = backend, False

        def close(self):
            self.closed = True

    opened = []
    monkeypatch.setattr(cc, "list_control_interfaces", lambda vid: ["node", "dongle"])
    monkeypatch.setattr(cc, "open_interface", lambda ci: ci)
    monkeypatch.setattr(cc, "Link", lambda backend: opened.append(FakeLink(backend)) or opened[-1])
    monkeypatch.setattr(cc.fw_update, "read_info", lambda c: {"unit": c.unit})
    assert cc._open_unit(0x1209, "dongle").unit == "dongle"
    assert opened[0].closed and not opened[1].closed
    with pytest.raises(ControlError, match="not among"):
        cc._open_unit(0x1209, "gone")
