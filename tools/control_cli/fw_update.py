# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Host update core (docs/plans/firmware-update-plan.md, phases 2 and 3).

  prepare  read FW_GET_INFO, pick the route (level A remappr-slot before a
           bootloader route), check the package against the unit, cache the
           image, the package and a backup of the active config under the unit
  install  remappr-slot: the FW verbs, resumable, then confirm. A bootloader
           route: ENTER_BOOTLOADER (or the manual-entry instructions), find the
           bootloader by the USB serial the unit reported, write it with the
           route's backend (dfu-util, nrfutil, a UF2 copy)
  finish   reconnect to the same unit, check it runs the new image and the
           config it ran before, keep the package as the unit's last good one
           (the one before it stays as `previous`, D11), drop the cache entry
  recover  a bootloader on USB, entered by hand or left by a failed update:
           match it to a unit by its serial and install that unit's pending
           update or last good package

The cache lives on disk (~/.cache/remappr/updates, or $REMAPPR_UPDATE_CACHE),
so `update --resume` carries on after a pulled cable or a closed CLI.
"""

import glob
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time

from remappr_link import STATUS_OK, status_name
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
    FW_APPLY_REASONS,
    FW_CLASSES,
    FW_ENTER_GUARD,
    FW_INFO_BOARD,
    FW_INFO_BOOT_SERIAL,
    FW_INFO_CLASS,
    FW_INFO_HW_HASH,
    FW_INFO_HW_ID,
    FW_INFO_ROUTE,
    FW_INFO_SLOT,
    FW_INFO_UNIT_ID,
    FW_INFO_VERSION,
    FW_MANUAL_ENTRY,
    FW_ROUTE_F_SOFTWARE,
    FW_ROUTE_F_USB_ID,
    FW_ROUTE_KINDS,
    FW_SLOT_F_TEST,
    NS_COMMON,
    RMBC_HEADER_LEN,
    ControlError,
    StatusError,
    parse_limits,
    parse_rmbc_header,
)

STATE_FILE = "state.json"
IMAGE_FILE = "image.bin"
CONFIG_FILE = "config.bin"
PACKAGE_FILE = "package.remappr-fw"
UNITS_FILE = "units.json"
REPORT_LEN = 64
UNIVERSAL_OVERHEAD = 1 + 8 + 4  # 0xE2 tag, UCH, inner cmd/seq/len
WRITE_CHUNK = REPORT_LEN - UNIVERSAL_OVERHEAD - 4  # FW_WRITE: u32 offset + bytes
RECONNECT_S = 60.0
BOOTLOADER_APPEAR_S = 20.0
MANUAL_ENTRY_S = 120.0
RETRIES = 5
REPO = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", ".."))


def cache_root() -> str:
    return os.environ.get("REMAPPR_UPDATE_CACHE") or os.path.join(
        os.path.expanduser("~"), ".cache", "remappr", "updates")


# ---- what the unit says about itself ------------------------------------------

def read_info(ctrl) -> dict:
    """FW_GET_INFO, every page, as a dict. Routes are dicts in the device's order,
    each with its bootloader's USB serial when the device reports one."""
    blob, total = b"", None
    while total is None or len(blob) < total:
        data = ctrl.universal_ok(NS_COMMON, CMD_FW_GET_INFO, 0,
                                 struct.pack("<H", len(blob)), retries=2)
        if len(data) < 2 or (len(data) == 2 and len(blob) < struct.unpack_from("<H", data)[0]):
            raise ControlError("fw-info page carried nothing")
        total = struct.unpack_from("<H", data)[0]
        blob += data[2:]
    info: dict = {"routes": [], "versions": {}}
    serials = {}
    o = 0
    while o + 2 <= len(blob):
        t, n = blob[o], blob[o + 1]
        v = blob[o + 2:o + 2 + n]
        o += 2 + n
        if t == FW_INFO_CLASS:
            info["class"] = FW_CLASSES.get(v[0], str(v[0]))
        elif t == FW_INFO_UNIT_ID:
            info["unit"] = v.hex()
        elif t == FW_INFO_BOARD:
            info["board"] = v.decode(errors="replace")
        elif t == FW_INFO_HW_ID:
            info["hw_id"] = v.decode(errors="replace")
        elif t == FW_INFO_VERSION:
            info["versions"][v[0]] = f"{v[1]}.{v[2]}.{v[3]}"
        elif t == FW_INFO_HW_HASH:
            info["hw_hash"] = v.hex()
        elif t == FW_INFO_ROUTE:
            idx, kind, flags, manual, vid, pid = struct.unpack("<BBBBHH", v[:8])
            info["routes"].append({
                "index": idx, "kind": FW_ROUTE_KINDS.get(kind, str(kind)), "flags": flags,
                "manual": FW_MANUAL_ENTRY.get(manual) if manual else None,
                "usb_id": [vid, pid] if flags & FW_ROUTE_F_USB_ID else None})
        elif t == FW_INFO_BOOT_SERIAL:
            serials[v[0]] = v[1:].decode(errors="replace")
        elif t == FW_INFO_SLOT:
            info["slot"] = {"running": "{}.{}.{}".format(*struct.unpack("<BBH", v[1:5])),
                            "flags": v[9], "max": struct.unpack("<I", v[10:14])[0]}
    for r in info["routes"]:
        r["serial"] = serials.get(r["index"])
    if "unit" not in info:
        raise ControlError("the device reports no unit id")
    remember_unit(info)
    return info


def image_version(image: bytes) -> str:
    """An MCUboot image's header version, as FW_GET_INFO's SLOT record gives it."""
    return "{}.{}.{}".format(*struct.unpack_from("<BBH", image, 20))


# ---- units this host has seen (recover matches bootloaders against them) -------

def _units_path() -> str:
    return os.path.join(cache_root(), UNITS_FILE)


def units() -> dict:
    try:
        with open(_units_path()) as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def remember_unit(info: dict) -> None:
    all_units = units()
    all_units[info["unit"]] = {"board": info.get("board"), "class": info.get("class"),
                               "routes": info["routes"]}
    os.makedirs(cache_root(), exist_ok=True)
    tmp = _units_path() + ".tmp"
    with open(tmp, "w") as f:
        json.dump(all_units, f, indent=2)
    os.replace(tmp, _units_path())


# ---- the config backup ----------------------------------------------------------

def config_header(ctrl) -> dict | None:
    """The active config's RMBC header, or None when the device runs on defaults."""
    try:
        return parse_rmbc_header(ctrl.read(NS_COMMON, CMD_GET_CONFIG_METADATA, 0, b"\x00"))
    except StatusError:
        return None


def read_config(ctrl, h: dict) -> bytes:
    """READ_CONFIG_CHUNK the active config. Private macros and the cluster PSK read
    back as zeros, so the backup is for a device that lost its config, not a copy."""
    total = RMBC_HEADER_LEN + h["body_len"]
    chunk = parse_limits(ctrl.read(NS_COMMON, CMD_GET_LIMITS))["max_unsealed_chunk"]
    blob = bytearray()
    while len(blob) < total:
        part = ctrl.read(NS_COMMON, CMD_READ_CONFIG_CHUNK, 0,
                         struct.pack("<IH", len(blob), min(chunk, total - len(blob))))
        if not part:
            raise ControlError(f"READ_CONFIG_CHUNK @{len(blob)} returned no data")
        blob += part
    return bytes(blob)


# ---- the package and the route --------------------------------------------------

def _fwpkg():
    sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "fwpkg"))
    import fwpkg
    return fwpkg


def pick_route(info: dict, offered, want_kind: str | None) -> dict:
    """The route to update through: @p want_kind if given, else the best level the
    unit has (remappr-slot first, then its bootloader routes in its own order),
    among those this host has a backend for and @p offered has a file for."""
    usable = [r for r in info["routes"] if r["kind"] in REGISTRY and r["kind"] in offered]
    if want_kind:
        usable = [r for r in usable if r["kind"] == want_kind]
    usable.sort(key=lambda r: REGISTRY[r["kind"]].level)
    if not usable:
        have = ", ".join(r["kind"] for r in info["routes"]) or "none"
        raise ControlError(f"no route to update through (the unit has: {have}; "
                           f"wanted: {want_kind or 'any'}; on offer: {', '.join(offered)})")
    return usable[0]


def load_package(path: str, info: dict, keys_dir: str | None,
                 want_kind: str | None = None) -> tuple[bytes, dict]:
    """The image a .remappr-fw package holds for the route it picks, checked as the
    app will: the manifest signature and hashes (tools/fwpkg), then the unit's
    class and board. A different hardware hash is a warning: a hardware change
    rebuilds."""
    import zipfile

    fwpkg = _fwpkg()
    try:
        m = fwpkg.verify(path, keys_dir) if keys_dir else fwpkg.verify(path)
    except fwpkg.PkgError as e:
        raise ControlError(f"package refused: {e}") from None
    ident = m["identity"]
    # hw_id (TLV 0xa1): the board target on firmware and packages from before it.
    want = ident.get("hw_id", ident["board"])
    have = info.get("hw_id", info.get("board"))
    if ident["image_class"] != info.get("class") or want != have:
        raise ControlError(f"package is for {ident['image_class']} on {want}, "
                           f"the unit is {info.get('class')} on {have}")
    if ident.get("hw_hash") and info.get("hw_hash") and ident["hw_hash"] != info["hw_hash"]:
        print("  warning: the package's hardware hash differs from the unit's "
              "(a hardware change in the JSON)", file=sys.stderr)
    arts = {a["route"]: a for a in m["artifacts"]}
    route = pick_route(info, arts, want_kind)
    art = arts[route["kind"]]
    with zipfile.ZipFile(path) as z:
        return z.read(art["file"]), {"version": ident["version"], "package": path,
                                     "route": route, "load_address": art.get("load_address")}


def raw_image(path: str, info: dict, want_kind: str | None) -> tuple[bytes, dict]:
    """Bench: a file with no package around it, so no checks. A remappr-slot
    image, a Nordic DFU .zip or a .uf2; not a DfuSe image (no load address)."""
    kind = {".zip": "nordic-dfu", ".uf2": "uf2"}.get(os.path.splitext(path)[1], "remappr-slot")
    route = pick_route(info, [want_kind or kind], want_kind or kind)
    with open(path, "rb") as f:
        return f.read(), {"version": None, "package": None, "route": route}


# ---- level A: remappr-slot --------------------------------------------------------

def _call(ctrl, cmd: int, arg: bytes = b"") -> tuple[int, bytes]:
    """(status, data): FW_WRITE and FW_APPLY carry data with a refusal too.
    Sealed when a session is up."""
    if ctrl.session is not None and ctrl.session_target == 0:
        status, data, _ = ctrl.sealed_universal(NS_COMMON, cmd, 0, arg)
        return status, data
    return ctrl.universal_request(NS_COMMON, cmd, 0, arg)


def _ok(ctrl, cmd: int, arg: bytes = b"") -> bytes:
    status, data = _call(ctrl, cmd, arg)
    if status != STATUS_OK:
        raise StatusError(f"cmd 0x{cmd:02x} -> {status_name(status)}", status)
    return data


class SlotBackend:
    """remappr-slot: the FW verbs into MCUboot's slot 1 over the control link."""

    kind = "remappr-slot"
    level = 0  # A

    def write(self, ctrl, image: bytes, progress=None) -> None:
        tid = hashlib.sha256(image).digest()[:8]
        have = struct.unpack("<I", _ok(ctrl, CMD_FW_BEGIN,
                                       struct.pack("<BI", 0, len(image)) + tid)[:4])[0]
        if have:
            print(f"  resuming at {have} of {len(image)} B")
        while have < len(image):
            arg = struct.pack("<I", have) + image[have:have + WRITE_CHUNK]
            status, data = _call(ctrl, CMD_FW_WRITE, arg)
            if len(data) < 4:
                raise StatusError(f"FW_WRITE @{have} -> {status_name(status)}", status)
            got = struct.unpack("<I", data[:4])[0]
            if status != STATUS_OK and got == have:
                raise StatusError(f"FW_WRITE @{have} -> {status_name(status)}", status)
            have = got  # a gap or a resend: the device says where to go on
            if progress:
                progress(have, len(image))

    def apply(self, ctrl) -> None:
        status, data = _call(ctrl, CMD_FW_APPLY)
        if status != STATUS_OK:
            why = FW_APPLY_REASONS.get(data[0], data[0]) if data else status_name(status)
            raise ControlError(f"the device refused the image: {why}")


# ---- level C: vendor bootloaders --------------------------------------------------

def catalog_usb_ids() -> dict:
    """{kind: [(vid, pid)]} from the bootloader catalog (dts/remappr/fw-update/),
    so `recover` knows what to look for without a unit to ask."""
    ids: dict = {}
    for path in glob.glob(os.path.join(REPO, "dts", "remappr", "fw-update", "*.dtsi")):
        with open(path) as f:
            text = f.read()
        kind = re.search(r'kind\s*=\s*"([^"]+)"', text)
        usb = re.search(r"usb-id\s*=\s*<\s*(0x[0-9a-fA-F]+)\s+(0x[0-9a-fA-F]+)\s*>", text)
        if kind and usb:
            ids.setdefault(kind.group(1), []).append((int(usb.group(1), 16),
                                                      int(usb.group(2), 16)))
    return ids


def _run(args: list[str], what: str) -> subprocess.CompletedProcess:
    try:
        return subprocess.run(args, capture_output=True, text=True, check=False)
    except FileNotFoundError:
        raise ControlError(f"{args[0]} not found on PATH (needed for {what})") from None


class UsbBootBackend:
    """A bootloader found on USB by vendor/product id, told apart by its serial.
    Read from sysfs: the serial is world-readable there, while reading it
    through libusb needs write access to the device node."""

    level = 2  # C
    SYSFS = "/sys/bus/usb/devices"

    def sight(self, usb_ids) -> list[dict]:
        def attr(dev: str, name: str) -> str | None:
            try:
                with open(os.path.join(dev, name)) as f:
                    return f.read().strip()
            except OSError:
                return None

        want = {(vid, pid) for vid, pid in usb_ids}
        found = []
        for dev in glob.glob(os.path.join(self.SYSFS, "*")):
            vid, pid = attr(dev, "idVendor"), attr(dev, "idProduct")
            if vid and pid and (int(vid, 16), int(pid, 16)) in want:
                found.append({"kind": self.kind, "serial": attr(dev, "serial"),
                              "usb_id": [int(vid, 16), int(pid, 16)]})
        return found


class UsbDfuBackend(UsbBootBackend):
    """usb-dfu (MCUboot's own DFU mode): dfu-util writes the signed image with
    alt 1, which MCUboot's DFU class puts over slot 0; MCUboot checks its
    signature at the next boot. No revert."""

    kind = "usb-dfu"
    level = 1  # B

    def write(self, sighting: dict, image: bytes, meta: dict) -> None:
        vid, pid = sighting["usb_id"]
        with tempfile.NamedTemporaryFile(suffix=".bin") as f:
            f.write(image)
            f.flush()
            # alt 1: the only alt MCUboot's DFU class lets the host write.
            args = ["dfu-util", "-d", f"{vid:04x}:{pid:04x}", "-a", "1", "-D", f.name]
            if sighting.get("serial"):
                args[3:3] = ["-S", sighting["serial"]]
            r = _run(args, "usb-dfu")
        # MCUboot resets once the image is in: a status error after it is normal.
        if "Download done" not in r.stdout + r.stderr:
            raise ControlError(f"dfu-util failed: {(r.stderr or r.stdout).strip()[-300:]}")


class DfuseBackend(UsbBootBackend):
    """usb-dfuse (the ST ROM): dfu-util writes the image at its load address and
    leaves, so the chip resets into it."""

    kind = "usb-dfuse"

    def write(self, sighting: dict, image: bytes, meta: dict) -> None:
        if meta.get("load_address") is None:
            raise ControlError("a DfuSe write needs the package's load address")
        vid, pid = sighting["usb_id"]
        with tempfile.NamedTemporaryFile(suffix=".bin") as f:
            f.write(image)
            f.flush()
            args = ["dfu-util", "-d", f"{vid:04x}:{pid:04x}", "-a", "0",
                    "-s", f"0x{meta['load_address']:08x}:leave", "-D", f.name]
            if sighting.get("serial"):
                args[3:3] = ["-S", sighting["serial"]]
            r = _run(args, "usb-dfuse")
        # dfu-util reports a get_status error once the chip has left DFU: normal.
        if "File downloaded successfully" not in r.stdout + r.stderr:
            raise ControlError(f"dfu-util failed: {(r.stderr or r.stdout).strip()[-300:]}")


class NordicDfuBackend(UsbBootBackend):
    """nordic-dfu (the stick's Open Bootloader): nrfutil programs a DFU zip."""

    kind = "nordic-dfu"

    def write(self, sighting: dict, image: bytes, meta: dict) -> None:
        with tempfile.NamedTemporaryFile(suffix=".zip") as f:
            f.write(image)
            f.flush()
            args = ["nrfutil", "device", "program", "--firmware", f.name, "--traits", "nordicDfu"]
            if sighting.get("serial"):
                args += ["--serial-number", sighting["serial"]]
            r = _run(args, "nordic-dfu")
        if r.returncode != 0:  # nrfutil prints nothing when piped: rc is the answer
            raise ControlError(f"nrfutil program failed: {r.stderr.strip()[-300:]}")


class Uf2Backend:
    """uf2: the bootloader is a USB drive; copying the file onto it installs it.
    The drive does not show the chip's serial, so a unit is matched only by the
    one-appeared fallback, or by hand."""

    kind = "uf2"
    level = 2  # C

    @staticmethod
    def _mounts() -> list[str]:
        try:
            with open("/proc/mounts") as f:
                return [line.split()[1].replace("\\040", " ") for line in f]
        except OSError:
            return []

    def sight(self, _usb_ids=None) -> list[dict]:
        found = []
        for m in self._mounts():
            info = os.path.join(m, "INFO_UF2.TXT")
            if os.path.isfile(info):
                with open(info, errors="replace") as f:
                    board = re.search(r"Board-ID:\s*(\S+)", f.read())
                found.append({"kind": self.kind, "serial": None, "mount": m,
                              "board": board.group(1) if board else None})
        return found

    def write(self, sighting: dict, image: bytes, meta: dict) -> None:
        dest = os.path.join(sighting["mount"], "NEW.UF2")
        with open(dest, "wb") as f:
            f.write(image)
            f.flush()
            os.fsync(f.fileno())


REGISTRY = {b.kind: b for b in (SlotBackend(), UsbDfuBackend(), DfuseBackend(),
                                NordicDfuBackend(), Uf2Backend())}


def sightings(route: dict | None = None) -> list[dict]:
    """Bootloaders on USB now: of @p route's kind and USB id, or every known one."""
    if route is not None:
        ids = [tuple(route["usb_id"])] if route.get("usb_id") else []
        return REGISTRY[route["kind"]].sight(ids)
    out = []
    for kind, ids in catalog_usb_ids().items():
        if kind in REGISTRY and kind != "uf2":
            out += REGISTRY[kind].sight(ids)
    return out + REGISTRY["uf2"].sight()


# ---- the flow -----------------------------------------------------------------

def _dir(unit: str) -> str:
    return os.path.join(cache_root(), unit)


def _kept(unit: str) -> str:
    return os.path.join(cache_root(), "kept", unit)


def _save(d: str, state: dict) -> None:
    tmp = os.path.join(d, STATE_FILE + ".tmp")
    with open(tmp, "w") as f:
        json.dump(state, f, indent=2)
    os.replace(tmp, os.path.join(d, STATE_FILE))


def previous_package(unit: str) -> str:
    p = os.path.join(_kept(unit), "previous.remappr-fw")
    if not os.path.isfile(p):
        raise ControlError(f"no previous package kept for unit {unit}")
    return p


def last_good_package(unit: str) -> str | None:
    p = os.path.join(_kept(unit), "last_good.remappr-fw")
    return p if os.path.isfile(p) else None


def prepare(ctrl, image: bytes, meta: dict, info: dict) -> tuple[str, dict]:
    """Cache the image, its package and the config backup under the unit; nothing
    on the device changes."""
    if info.get("slot", {}).get("flags", 0) & FW_SLOT_F_TEST:
        raise ControlError("the unit runs a test image that is not confirmed yet: "
                           "`update --resume` finishes that first")
    d = _dir(info["unit"])
    os.makedirs(d, exist_ok=True)
    with open(os.path.join(d, IMAGE_FILE), "wb") as f:
        f.write(image)
    if meta.get("package"):
        shutil.copyfile(meta["package"], os.path.join(d, PACKAGE_FILE))
    h = config_header(ctrl)
    if h is not None:
        with open(os.path.join(d, CONFIG_FILE), "wb") as f:
            f.write(read_config(ctrl, h))
    route = meta["route"]
    state = {"unit": info["unit"], "route": route["kind"], "route_info": route,
             "phase": "prepared", "from_version": info["versions"].get(0),
             "sha256": hashlib.sha256(image).hexdigest(),
             "from_slot": info.get("slot", {}).get("running"),
             "config": None if h is None else {"version": h["config_version"],
                                               "crc32": h["crc32"]},
             "version": meta.get("version"), "load_address": meta.get("load_address"),
             "kept_package": bool(meta.get("package"))}
    _save(d, state)
    return d, state


def wait_unit(open_ctrl, unit: str, timeout_s: float = RECONNECT_S):
    """Reopen the link until the unit with @p unit's id answers."""
    end = time.monotonic() + timeout_s
    last = None
    while time.monotonic() < end:
        try:
            ctrl = open_ctrl(unit)
        except (ControlError, OSError) as e:
            last = e
            time.sleep(0.5)
            continue
        try:
            if read_info(ctrl)["unit"] == unit:
                return ctrl
            last = ControlError("another unit answered")
        except (ControlError, OSError) as e:
            last = e
        ctrl.close()
        time.sleep(0.5)
    raise ControlError(f"unit {unit} did not come back within {timeout_s:.0f} s ({last})")


def _image(d: str, state: dict) -> bytes:
    with open(os.path.join(d, IMAGE_FILE), "rb") as f:
        image = f.read()
    if hashlib.sha256(image).hexdigest() != state["sha256"]:
        raise ControlError(f"cached image in {d} is damaged; run the update again")
    return image


def install(open_ctrl, d: str, state: dict) -> None:
    """Install the cached update through its route; resumable at each phase from
    the state on disk."""
    image = _image(d, state)
    if REGISTRY[state["route"]].level == 0:
        _install_slot(open_ctrl, d, state, image)
    else:
        _install_boot(open_ctrl, d, state, image)
    _finish(d, state)


def _install_slot(open_ctrl, d: str, state: dict, image: bytes) -> None:
    backend = REGISTRY[state["route"]]
    if state["phase"] in ("prepared", "writing"):
        ctrl = wait_unit(open_ctrl, state["unit"], 5.0)
        state["phase"] = "writing"
        _save(d, state)
        t0 = time.monotonic()
        step = max(len(image) // 20, 1)
        marks = {"next": step}

        def progress(have, total):
            if have >= marks["next"] or have == total:
                print(f"\r  writing {have * 100 // total:3d}%", end="", flush=True)
                marks["next"] = have + step

        for attempt in range(RETRIES):
            try:
                backend.write(ctrl, image, progress)
                break
            except (ControlError, OSError) as e:
                if attempt == RETRIES - 1:
                    raise
                print(f"\n  ({e}; reconnecting to resume)")
                ctrl.close()
                ctrl = wait_unit(open_ctrl, state["unit"])
        print(f"\n  written: {len(image)} B in {time.monotonic() - t0:.1f} s")
        backend.apply(ctrl)
        state["phase"] = "applied"
        _save(d, state)
        ctrl.close()
        print("  applied: the unit reboots into the new image")
        time.sleep(1.0)

    ctrl = wait_unit(open_ctrl, state["unit"])
    try:
        info = read_info(ctrl)
        slot = info.get("slot", {})
        running, want = slot.get("running"), image_version(image)
        # The new image may have confirmed itself already (its checks held
        # before we looked), so its version, not the test flag, says it runs.
        # A reinstall of the running version can only tell by the test flag.
        took = running == want and (want != state.get("from_slot")
                                    or slot.get("flags", 0) & FW_SLOT_F_TEST)
        if state["phase"] == "applied" and not took:
            raise ControlError(f"the unit runs {running}, not the new image {want}: "
                               "MCUboot refused it (signature) or it reverted")
        _ok(ctrl, CMD_FW_CONFIRM)
        state["phase"] = "confirmed"
        _save(d, state)
        print(f"  confirmed: running {running}")
        check_config(ctrl, d, state)
    finally:
        ctrl.close()


def _wait_bootloader(route: dict, before: list[dict], timeout_s: float) -> dict:
    """The route's bootloader once it shows: the one with the serial the unit
    reported; without one, the only new one (never a guess between several)."""
    end = time.monotonic() + timeout_s
    old = {(s.get("serial"), s.get("mount")) for s in before}
    while time.monotonic() < end:
        now = sightings(route)
        if route.get("serial"):
            hit = [s for s in now if s.get("serial") == route["serial"]]
            if hit:
                return hit[0]
        else:
            new = [s for s in now if (s.get("serial"), s.get("mount")) not in old]
            if len(new) == 1:
                return new[0]
            if len(new) > 1:
                raise ControlError(f"{len(new)} {route['kind']} bootloaders appeared and the "
                                   "unit reports no serial: unplug the others, or `recover`")
        time.sleep(0.5)
    raise ControlError(f"the {route['kind']} bootloader did not show within {timeout_s:.0f} s"
                       + (f" (serial {route['serial']})" if route.get("serial") else ""))


def _install_boot(open_ctrl, d: str, state: dict, image: bytes) -> None:
    route = state["route_info"]
    backend = REGISTRY[route["kind"]]
    if state["phase"] in ("prepared", "entering"):
        before = sightings(route)
        state["phase"] = "entering"
        _save(d, state)
        if route["flags"] & FW_ROUTE_F_SOFTWARE:
            ctrl = wait_unit(open_ctrl, state["unit"], 5.0)
            try:
                _enter(ctrl, route["index"])
            finally:
                ctrl.close()
            print(f"  the unit reboots into its {route['kind']} bootloader")
            wait = BOOTLOADER_APPEAR_S
        else:
            print(f"  enter the {route['kind']} bootloader by hand: "
                  f"{route.get('manual') or 'see the board'}")
            wait = MANUAL_ENTRY_S
        sighting = _wait_bootloader(route, before, wait)
    else:  # "writing": a write cut off, the bootloader is still up
        sighting = _wait_bootloader(route, [], BOOTLOADER_APPEAR_S)
    state["phase"] = "writing"
    _save(d, state)
    print(f"  bootloader up ({sighting.get('serial') or sighting.get('mount')}); writing "
          f"{len(image)} B")
    t0 = time.monotonic()
    backend.write(sighting, image, state)
    state["phase"] = "written"
    _save(d, state)
    print(f"  written in {time.monotonic() - t0:.1f} s; waiting for the unit")

    ctrl = wait_unit(open_ctrl, state["unit"])
    try:
        info = read_info(ctrl)
        running = info["versions"].get(0)
        if state.get("version") and running != state["version"]:
            raise ControlError(f"the unit runs {running}, not the package's {state['version']}")
        print(f"  running {running}")
        check_config(ctrl, d, state)
    finally:
        ctrl.close()


def _enter(ctrl, route_index: int) -> None:
    arg = bytes([route_index]) + FW_ENTER_GUARD
    if ctrl.session is not None and ctrl.session_target == 0:
        ctrl.sealed_ok(NS_COMMON, CMD_ENTER_BOOTLOADER, 0, arg)
    else:
        ctrl.universal_ok(NS_COMMON, CMD_ENTER_BOOTLOADER, 0, arg)


def _finish(d: str, state: dict) -> None:
    """Keep the installed package as the unit's last good one, the one before it
    as `previous` (D11), and drop the cache entry."""
    pkg = os.path.join(d, PACKAGE_FILE)
    if state.get("kept_package") and os.path.isfile(pkg):
        k = _kept(state["unit"])
        os.makedirs(k, exist_ok=True)
        last = os.path.join(k, "last_good.remappr-fw")
        if os.path.isfile(last):
            os.replace(last, os.path.join(k, "previous.remappr-fw"))
        shutil.copyfile(pkg, last)
    shutil.rmtree(d)


def check_config(ctrl, d: str, state: dict) -> None:
    """The config partitions survive an update; say so, or say what changed. A
    redacted backup is never pushed back on its own: it would drop private
    macros and the cluster PSK."""
    want = state["config"]
    h = config_header(ctrl)
    if want is None:
        print("  config: none before, none now" if h is None
              else f"  config: v{h['config_version']} (none before)")
        return
    if h is not None and (h["config_version"], h["crc32"]) == (want["version"], want["crc32"]):
        print(f"  config intact: v{h['config_version']} crc32 0x{h['crc32']:08x}")
        return
    keep = os.path.join(os.path.dirname(d), f"{state['unit']}-config-v{want['version']}.bin")
    shutil.copyfile(os.path.join(d, CONFIG_FILE), keep)
    raise ControlError(f"the active config changed across the update (was v{want['version']}); "
                       f"its backup is {keep}: push it with `push {keep}` once checked")


def pending(unit: str) -> dict | None:
    p = os.path.join(_dir(unit), STATE_FILE)
    if not os.path.isfile(p):
        return None
    with open(p) as f:
        return json.load(f)


def status(ctrl) -> tuple[dict, dict | None]:
    """The device's FW_STATUS and this host's cache entry for the unit."""
    info = read_info(ctrl)
    dev = {"info": info}
    try:
        d = ctrl.read(NS_COMMON, CMD_FW_STATUS)
        dev.update(state=d[0], received=struct.unpack_from("<I", d, 1)[0],
                   size=struct.unpack_from("<I", d, 5)[0], id=d[9:17].hex())
    except StatusError:
        pass  # no remappr-slot route on this unit
    return dev, pending(info["unit"])


# ---- recover --------------------------------------------------------------------

def match(sighting: dict) -> str | None:
    """The unit whose route of this kind reported this bootloader's serial."""
    if not sighting.get("serial"):
        return None
    for unit, u in units().items():
        for r in u.get("routes", []):
            if r["kind"] == sighting["kind"] and r.get("serial") == sighting["serial"]:
                return unit
    return None


def recover(open_ctrl, package: str | None = None, serial: str | None = None,
            keys_dir: str | None = None) -> None:
    """Install into a bootloader on USB. It is matched to a unit by its serial;
    that unit's pending update for this route, else @p package, else its last
    good package, goes in. Without a match it needs exactly one bootloader (or
    @p serial) and @p package; it never writes on a guess."""
    found = sightings()
    if serial:
        found = [s for s in found if s.get("serial") == serial]
    if not found:
        raise ControlError("no bootloader on USB")
    for s in found:
        print(f"  {s['kind']} bootloader {s.get('serial') or s.get('mount')}"
              f" -> {match(s) or 'unknown unit'}")
    if len(found) > 1:
        raise ControlError("several bootloaders: pick one with --serial")
    s = found[0]
    unit = match(s)
    u = units().get(unit or "", {})
    route = next((r for r in u.get("routes", []) if r["kind"] == s["kind"]), None)
    st = pending(unit) if unit else None
    if st and st["route"] == s["kind"] and not package:
        print(f"  resuming the pending update of {unit}")
        st["phase"] = "writing"
        _save(_dir(unit), st)
        install(open_ctrl, _dir(unit), st)
        return
    package = package or (last_good_package(unit) if unit else None)
    if package is None:
        raise ControlError("no unit matches this bootloader and no package was given: "
                           "pass --package")
    if unit is None or route is None:
        # An unknown unit: write the package's file for this kind, report, stop.
        image, meta = _package_for_kind(package, s["kind"], keys_dir)
        REGISTRY[s["kind"]].write(s, image, meta)
        print(f"  written {os.path.basename(package)}; the unit is not known to this "
              "host, so its config was not checked")
        return
    info = {"unit": unit, "board": u["board"], "class": u["class"], "routes": [route],
            "versions": {}}
    image, meta = load_package(package, info, keys_dir, s["kind"])
    d = _dir(unit)
    os.makedirs(d, exist_ok=True)
    with open(os.path.join(d, IMAGE_FILE), "wb") as f:
        f.write(image)
    shutil.copyfile(package, os.path.join(d, PACKAGE_FILE))
    state = {"unit": unit, "route": s["kind"], "route_info": route, "phase": "writing",
             "sha256": hashlib.sha256(image).hexdigest(), "config": None,
             "version": meta["version"], "load_address": meta.get("load_address"),
             "kept_package": True}
    _save(d, state)
    print(f"  installing {os.path.basename(package)} into {unit} (config not backed up: "
          "the unit is in its bootloader)")
    install(open_ctrl, d, state)


def _package_for_kind(path: str, kind: str, keys_dir: str | None) -> tuple[bytes, dict]:
    import zipfile

    fwpkg = _fwpkg()
    try:
        m = fwpkg.verify(path, keys_dir) if keys_dir else fwpkg.verify(path)
    except fwpkg.PkgError as e:
        raise ControlError(f"package refused: {e}") from None
    art = next((a for a in m["artifacts"] if a["route"] == kind), None)
    if art is None:
        raise ControlError(f"the package has no {kind} file")
    with zipfile.ZipFile(path) as z:
        return z.read(art["file"]), {"load_address": art.get("load_address")}
