# SPDX-License-Identifier: Apache-2.0
"""Host update core (docs/firmware-update-plan.md, phase 2).

  prepare  read FW_GET_INFO, check the package against the unit, cache the
           image and a backup of the active config under the unit's id
  write    hand the image to the backend for the route (the registry; phase 2
           has remappr-slot only), resumable from the device's FW_STATUS
  finish   reconnect to the same unit, confirm the new image, check that the
           config it runs is the one backed up, then drop the cache entry

The cache lives on disk (~/.cache/remappr/updates/<unit id>/, or
$REMAPPR_UPDATE_CACHE), so `update --resume` carries on after a pulled cable
or a closed CLI. Bootloader routes, their serial matching and the recovery
watcher are phase 3.
"""

import hashlib
import json
import os
import shutil
import struct
import sys
import time

from remappr_proto import (
    CMD_FW_APPLY, CMD_FW_BEGIN, CMD_FW_CONFIRM, CMD_FW_GET_INFO, CMD_FW_STATUS, CMD_FW_WRITE,
    CMD_GET_CONFIG_METADATA, CMD_GET_LIMITS, CMD_READ_CONFIG_CHUNK, FW_APPLY_REASONS,
    FW_CLASSES, FW_INFO_BOARD, FW_INFO_CLASS, FW_INFO_HW_HASH, FW_INFO_ROUTE, FW_INFO_SLOT,
    FW_INFO_UNIT_ID, FW_INFO_VERSION, FW_ROUTE_KINDS, FW_SLOT_F_TEST, NS_COMMON,
    RMBC_HEADER_LEN, ControlError, StatusError, parse_limits, parse_rmbc_header,
)
from remappr_link import STATUS_OK, status_name

STATE_FILE = "state.json"
IMAGE_FILE = "image.bin"
CONFIG_FILE = "config.bin"
REPORT_LEN = 64
UNIVERSAL_OVERHEAD = 1 + 8 + 4  # 0xE2 tag, UCH, inner cmd/seq/len
WRITE_CHUNK = REPORT_LEN - UNIVERSAL_OVERHEAD - 4  # FW_WRITE: u32 offset + bytes
RECONNECT_S = 60.0
RETRIES = 5


def cache_root() -> str:
    return os.environ.get("REMAPPR_UPDATE_CACHE") or os.path.join(
        os.path.expanduser("~"), ".cache", "remappr", "updates")


# ---- what the unit says about itself ------------------------------------------

def read_info(ctrl) -> dict:
    """FW_GET_INFO, every page, as a dict (lists for repeated records)."""
    blob, total = b"", None
    while total is None or len(blob) < total:
        data = ctrl.universal_ok(NS_COMMON, CMD_FW_GET_INFO, 0,
                                 struct.pack("<H", len(blob)), retries=2)
        if len(data) < 2 or (len(data) == 2 and len(blob) < struct.unpack_from("<H", data)[0]):
            raise ControlError("fw-info page carried nothing")
        total = struct.unpack_from("<H", data)[0]
        blob += data[2:]
    info: dict = {"routes": [], "versions": {}}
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
        elif t == FW_INFO_VERSION:
            info["versions"][v[0]] = f"{v[1]}.{v[2]}.{v[3]}"
        elif t == FW_INFO_HW_HASH:
            info["hw_hash"] = v.hex()
        elif t == FW_INFO_ROUTE:
            info["routes"].append(FW_ROUTE_KINDS.get(v[1], str(v[1])))
        elif t == FW_INFO_SLOT:
            info["slot"] = {"running": "%d.%d.%d" % struct.unpack("<BBH", v[1:5]),
                            "flags": v[9], "max": struct.unpack("<I", v[10:14])[0]}
    if "unit" not in info:
        raise ControlError("the device reports no unit id")
    return info


def image_version(image: bytes) -> str:
    """An MCUboot image's header version, as FW_GET_INFO's SLOT record gives it."""
    return "%d.%d.%d" % struct.unpack_from("<BBH", image, 20)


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


# ---- the package --------------------------------------------------------------

def load_package(path: str, info: dict, keys_dir: str | None) -> tuple[bytes, dict]:
    """The remappr-slot image of a .remappr-fw package, checked as the app will:
    the manifest signature and hashes (tools/fwpkg), then the unit's class and
    board. A different hardware hash is a warning: a hardware change rebuilds."""
    sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "fwpkg"))
    import fwpkg  # noqa: E402 — needs cryptography/intelhex only when used
    import zipfile

    try:
        m = fwpkg.verify(path, keys_dir) if keys_dir else fwpkg.verify(path)
    except fwpkg.PkgError as e:
        raise ControlError(f"package refused: {e}") from None
    ident = m["identity"]
    if ident["image_class"] != info.get("class") or ident["board"] != info.get("board"):
        raise ControlError(f"package is for {ident['image_class']} on {ident['board']}, "
                           f"the unit is {info.get('class')} on {info.get('board')}")
    if ident.get("hw_hash") and info.get("hw_hash") and ident["hw_hash"] != info["hw_hash"]:
        print("  warning: the package's hardware hash differs from the unit's "
              "(a hardware change in the JSON)", file=sys.stderr)
    art = next((a for a in m["artifacts"] if a["route"] == "remappr-slot"), None)
    if art is None:
        raise ControlError(f"package has no remappr-slot image (routes: "
                           f"{', '.join(r['kind'] for r in m['routes'])})")
    with zipfile.ZipFile(path) as z:
        return z.read(art["file"]), {"version": ident["version"], "package": path}


# ---- backends -----------------------------------------------------------------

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


REGISTRY = {b.kind: b for b in (SlotBackend(),)}


# ---- the flow -----------------------------------------------------------------

def _dir(unit: str) -> str:
    return os.path.join(cache_root(), unit)


def _save(d: str, state: dict) -> None:
    tmp = os.path.join(d, STATE_FILE + ".tmp")
    with open(tmp, "w") as f:
        json.dump(state, f, indent=2)
    os.replace(tmp, os.path.join(d, STATE_FILE))


def prepare(ctrl, image: bytes, meta: dict, info: dict) -> tuple[str, dict]:
    """Cache the image and the config backup under the unit; nothing on the
    device changes."""
    route = next((r for r in info["routes"] if r in REGISTRY), None)
    if route is None:
        raise ControlError(f"no backend for this unit's routes ({', '.join(info['routes'])})")
    if info.get("slot", {}).get("flags", 0) & FW_SLOT_F_TEST:
        raise ControlError("the unit runs a test image that is not confirmed yet: "
                           "`update --resume` finishes that first")
    d = _dir(info["unit"])
    os.makedirs(d, exist_ok=True)
    with open(os.path.join(d, IMAGE_FILE), "wb") as f:
        f.write(image)
    h = config_header(ctrl)
    if h is not None:
        with open(os.path.join(d, CONFIG_FILE), "wb") as f:
            f.write(read_config(ctrl, h))
    state = {"unit": info["unit"], "route": route, "phase": "prepared",
             "from_version": info["versions"].get(0), "sha256": hashlib.sha256(image).hexdigest(),
             "from_slot": info.get("slot", {}).get("running"),
             "config": None if h is None else {"version": h["config_version"],
                                               "crc32": h["crc32"]},
             **meta}
    _save(d, state)
    return d, state


def wait_unit(open_ctrl, unit: str, timeout_s: float = RECONNECT_S):
    """Reopen the link until the unit with @p unit's id answers."""
    end = time.monotonic() + timeout_s
    last = None
    while time.monotonic() < end:
        try:
            ctrl = open_ctrl()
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


def install(open_ctrl, d: str, state: dict) -> None:
    """Write, apply, reconnect, confirm and check the config; resumable at each
    phase from the state on disk."""
    backend = REGISTRY[state["route"]]
    with open(os.path.join(d, IMAGE_FILE), "rb") as f:
        image = f.read()
    if hashlib.sha256(image).hexdigest() != state["sha256"]:
        raise ControlError(f"cached image in {d} is damaged; run the update again")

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
    d = ctrl.read(NS_COMMON, CMD_FW_STATUS)
    dev = {"state": d[0], "received": struct.unpack_from("<I", d, 1)[0],
           "size": struct.unpack_from("<I", d, 5)[0], "id": d[9:17].hex(), "info": info}
    return dev, pending(info["unit"])
