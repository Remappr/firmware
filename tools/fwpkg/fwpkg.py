# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Firmware update packages (docs/plans/firmware-update-plan.md, "Release package").

  fwpkg.py pack <build root> <dest dir> [--manifest-key PEM]
  fwpkg.py verify <package>... [--keys DIR]

pack walks <build root> for sysbuild builds (a twister output or one `west
build` dir) and writes one <scenario>-<version>.remappr-fw zip per build that
made a flashable image. Each package holds exactly the files the build's update
routes need: the routes declared in its devicetree (remappr,fw-update) and the
derived remappr-slot route of an MCUboot build. manifest.json lists the build
identity, the routes and the files; manifest.sig is an ECDSA P-256 signature of
manifest.json (DER, SHA-256) with the manifest key.

verify checks a package as the app will: the manifest signature, every file's
size and SHA-256, MCUboot signatures against the image class's key, the address
ranges of a full image, the Nordic DFU init packet and the UF2 family ID.

Needs ZEPHYR_BASE (python-devicetree, and MCUboot's imgtool when it is not
installed) and the `cryptography` and `intelhex` packages.
"""

import argparse
import hashlib
import io
import json
import os
import pickle
import struct
import sys
import tempfile
import zipfile

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from intelhex import IntelHex

FORMAT = 1
REPO = os.path.normpath(os.path.join(os.path.dirname(__file__), "..", ".."))
DEV_KEYS = os.path.join(REPO, "keys", "dev")
CLASSES = ("keyboard", "mouse", "joystick", "dongle", "coproc")
UF2_MAGIC = (0x0A324655, 0x9E5D5157, 0x0AB16F30)
UF2_FAMILY_FLAG = 0x00002000


class PkgError(Exception):
    pass


def _zephyr_paths():
    zb = os.environ.get("ZEPHYR_BASE")
    if not zb:
        return
    sys.path.insert(0, os.path.join(zb, "scripts", "dts", "python-devicetree", "src"))
    sys.path.append(os.path.join(zb, "..", "bootloader", "mcuboot", "scripts"))


_zephyr_paths()


def read_config(path):
    """A Kconfig .config as {name: value}, strings unquoted, `n` absent."""
    out = {}
    with open(path) as f:
        for line in f:
            if line.startswith("CONFIG_") or line.startswith("SB_CONFIG_"):
                k, v = line.rstrip("\n").split("=", 1)
                out[k] = json.loads(v) if v.startswith('"') else v
    return out


def app_class(cfg):
    """The image class the app reports in FW_GET_INFO (bootloader.c image_class())."""
    for sym, cls in (("CONFIG_REMAPPR_IMAGE_DONGLE", "dongle"),
                     ("CONFIG_REMAPPR_IMAGE_COPROC", "coproc"),
                     ("CONFIG_REMAPPR_NODE_KEYBOARD", "keyboard"),
                     ("CONFIG_REMAPPR_NODE_MOUSE", "mouse"),
                     ("CONFIG_REMAPPR_NODE_JOYSTICK", "joystick")):
        if cfg.get(sym) == "y":
            return cls
    return ""


def sha256(b):
    return hashlib.sha256(b).hexdigest()


def key_fingerprint(pub):
    der = pub.public_bytes(serialization.Encoding.DER,
                           serialization.PublicFormat.SubjectPublicKeyInfo)
    return sha256(der)


def load_private(path):
    with open(path, "rb") as f:
        return serialization.load_pem_private_key(f.read(), password=None)


# ---- Nordic Secure DFU (nrfutil pkg generate, unsigned, application only) ----

def _varint(n):
    out = bytearray()
    while True:
        b = n & 0x7F
        n >>= 7
        out.append(b | (0x80 if n else 0))
        if not n:
            return bytes(out)


def _field(num, wire, payload):
    tag = _varint(num << 3 | wire)
    if wire == 0:
        return tag + _varint(payload)
    return tag + _varint(len(payload)) + payload


def nordic_init_packet(app_bin, fw_version=1, hw_version=52):
    """dfu-cc.proto Packet{Command{INIT, InitCommand}} as nrfutil writes it for
    `--application-version 1 --hw-version 52 --sd-req 0x00`. The SHA-256 is
    stored little-endian (byte-reversed), as nrfutil does."""
    digest = hashlib.sha256(app_bin).digest()[::-1]
    init = (_field(1, 0, fw_version) + _field(2, 0, hw_version)
            + _field(3, 2, _varint(0))        # sd_req [0x00], packed
            + _field(4, 0, 0)                 # type APPLICATION
            + _field(5, 0, 0) + _field(6, 0, 0)
            + _field(7, 0, len(app_bin))
            + _field(8, 2, _field(1, 0, 3) + _field(2, 2, digest))  # SHA256
            + _field(9, 0, 0)                 # is_debug false
            + _field(10, 2, _field(1, 0, 1) + _field(2, 2, b"")))  # boot validation: CRC
    return _field(1, 2, _field(1, 0, 1) + _field(2, 2, init))


def _read_fields(b):
    """Top-level protobuf fields of b as {num: [value]}."""
    out, i = {}, 0
    while i < len(b):
        n = s = 0
        while True:
            n |= (b[i] & 0x7F) << s
            s += 7
            i += 1
            if not b[i - 1] & 0x80:
                break
        num, wire = n >> 3, n & 7
        v = s = 0
        while True:
            v |= (b[i] & 0x7F) << s
            s += 7
            i += 1
            if not b[i - 1] & 0x80:
                break
        if wire == 2:
            v, i = b[i:i + v], i + v
        elif wire != 0:
            raise PkgError(f"init packet: wire type {wire}")
        out.setdefault(num, []).append(v)
    return out


def nordic_zip(app_bin):
    # The bootloader writes whole words: an image not a multiple of 4 fails its
    # CRC check. nrfutil pads the same way.
    app_bin += b"\xff" * (-len(app_bin) % 4)
    buf = io.BytesIO()
    man = {"manifest": {"application": {"bin_file": "app.bin", "dat_file": "app.dat"}}}
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("manifest.json", json.dumps(man, indent=4))
        z.writestr("app.bin", app_bin)
        z.writestr("app.dat", nordic_init_packet(app_bin))
    return buf.getvalue()


def _nordic_parts(data):
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        app = json.loads(z.read("manifest.json"))["manifest"]["application"]
        return z.read(app["bin_file"]), z.read(app["dat_file"])


def check_nordic_zip(data):
    app_bin, dat = _nordic_parts(data)
    init = _read_fields(_read_fields(_read_fields(dat)[1][0])[2][0])
    if init[4][0] != 0 or init[7][0] != len(app_bin):
        raise PkgError("nordic zip: init packet type or size does not match the app")
    h = _read_fields(init[8][0])
    if h[1][0] != 3 or h[2][0] != hashlib.sha256(app_bin).digest()[::-1]:
        raise PkgError("nordic zip: init packet hash does not match the app")


# ---- UF2 ----

def uf2_family(data):
    """The one family ID every block of a UF2 file carries."""
    fams = set()
    for off in range(0, len(data), 512):
        m0, m1, flags, _a, _s, _n, _t, fam = struct.unpack_from("<8I", data, off)
        (m_end,) = struct.unpack_from("<I", data, off + 508)
        if (m0, m1, m_end) != UF2_MAGIC or not flags & UF2_FAMILY_FLAG:
            raise PkgError("uf2: bad block or no family ID")
        fams.add(fam)
    if len(fams) != 1 or len(data) % 512:
        raise PkgError("uf2: mixed families or a short block")
    return fams.pop()


# ---- MCUboot images ----

def mcuboot_verify(image, pem_path):
    """imgtool's own check: hash and signature against this key."""
    from imgtool import image as imgtool_image
    from imgtool.keys import load as imgtool_load

    with tempfile.NamedTemporaryFile(suffix=".bin") as f:
        f.write(image)
        f.flush()
        res = imgtool_image.Image.verify(f.name, imgtool_load(pem_path))
    if res[0] != imgtool_image.VerifyResult.OK:
        raise PkgError(f"MCUboot image: {res[0].name}")


def full_image(boot_hex, app_hex, ranges):
    """MCUboot + the signed app as one flat image from the start of the boot
    partition, 0xFF between. Refuses data outside the given (addr, size) ranges."""
    ih = IntelHex()
    ih.merge(IntelHex(boot_hex), overlap="error")
    ih.merge(IntelHex(app_hex), overlap="error")
    for start, end in ih.segments():
        if not any(a <= start and end <= a + s for a, s in ranges):
            raise PkgError(f"full image: data at {start:#x}-{end:#x} outside boot/slot0")
    ih.padding = 0xFF
    return ih.minaddr(), ih.tobinstr()


# ---- pack ----

def builds(root):
    """Each sysbuild build dir under root (it has a domains.yaml)."""
    if os.path.isfile(os.path.join(root, "domains.yaml")):
        yield root
        return
    for dirpath, dirs, files in os.walk(root):
        if "domains.yaml" in files:
            dirs.clear()
            yield dirpath


def _default_image(build):
    with open(os.path.join(build, "domains.yaml")) as f:
        for line in f:
            if line.startswith("default:"):
                return line.split(":", 1)[1].strip()
    raise PkgError("domains.yaml names no default image")


def _part(edt, label):
    node = edt.label2node.get(label)
    if node is None:
        return None
    addr, size = node.regs[0].addr, node.regs[0].size
    # Partitions are offsets inside their flash; the flash node gives the base.
    flash = node.parent.parent
    base = flash.regs[0].addr if flash.regs else 0
    return base + addr, size


def _routes(edt):
    nodes = edt.compat2nodes.get("remappr,fw-update", [])
    if len(nodes) > 1:
        raise PkgError("more than one remappr,fw-update node")
    out = []
    listed = list(nodes[0].props["routes"].val) if nodes else []
    # MCUboot's USB DFU mode: the app lists it after the board's routes.
    dfu = edt.label2node.get("mcuboot_usb_dfu")
    if dfu is not None and dfu.status == "okay":
        listed.append(dfu)
    for n in listed:
        p = n.props
        r = {"kind": p["kind"].val, "software": False}
        if "usb-id" in p:
            r["usb_id"] = [f"{v:04x}" for v in p["usb-id"].val]
        if "manual-entry" in p:
            r["manual_entry"] = p["manual-entry"].val
        for name in ("entry-retained-mem", "entry-reset-gpios"):
            if name in p:
                r["software"] = True
        if "entry-rom-jump" in p:
            r["software"] = True
            r["rom_jump"] = f"{p['entry-rom-jump'].val:#010x}"
        out.append(r)
    return out


def pack_build(build, dest, manifest_key):
    """Write one package for a sysbuild build; returns its path or None."""
    sb = read_config(os.path.join(build, "zephyr", ".config"))
    app_dir = os.path.join(build, _default_image(build))
    zdir = os.path.join(app_dir, "zephyr")
    if not os.path.isfile(os.path.join(zdir, "zephyr.hex")):
        return None  # native_sim: nothing to flash
    cfg = read_config(os.path.join(zdir, ".config"))
    cls = sb.get("SB_CONFIG_REMAPPR_IMAGE_CLASS", "")
    if cls != app_class(cfg):
        raise PkgError(f"sysbuild image class '{cls}' but the app reports '{app_class(cfg)}'")
    with open(os.path.join(zdir, "edt.pickle"), "rb") as f:
        edt = pickle.load(f)
    with open(os.path.join(zdir, "include", "generated", "zephyr", "app_version.h")) as f:
        version = next(line.split('"')[1] for line in f if "APP_VERSION_STRING" in line)

    board = cfg["CONFIG_BOARD_TARGET"]
    stem = f"{cls or 'sim'}-{board.replace('/', '_')}"
    mcuboot = cfg.get("CONFIG_BOOTLOADER_MCUBOOT") == "y"
    routes = _routes(edt)
    if mcuboot and _part(edt, "slot1_partition"):
        routes.insert(0, {"kind": "remappr-slot", "software": True, "derived": True})

    files, artifacts = {}, []

    def add(name, data, route, **extra):
        files[name] = data
        artifacts.append({"file": name, "route": route, "image": "app", "size": len(data),
                          "sha256": sha256(data), **extra})

    signed_key = None
    if mcuboot:
        signed_key = key_fingerprint(
            load_private(sb["SB_CONFIG_BOOT_SIGNATURE_KEY_FILE"]).public_key())
    for r in routes:
        kind = r["kind"]
        if kind == "remappr-slot":
            with open(os.path.join(zdir, "zephyr.signed.bin"), "rb") as f:
                add(f"{stem}.signed.bin", f.read(), kind,
                    load_address=_part(edt, "slot0_partition")[0], key=signed_key)
        elif kind == "usb-dfu":  # MCUboot's own DFU mode: the signed app into slot 1
            with open(os.path.join(zdir, "zephyr.signed.bin"), "rb") as f:
                add(f"{stem}.signed.bin", f.read(), kind, key=signed_key)
        elif kind in ("usb-dfuse", "wb32-dfu") and mcuboot:
            ranges = [_part(edt, "boot_partition"), _part(edt, "slot0_partition")]
            addr, data = full_image(
                os.path.join(build, "mcuboot", "zephyr", "zephyr.hex"),
                os.path.join(zdir, "zephyr.signed.hex"), ranges)
            add(f"{stem}.full.bin", data, kind, load_address=addr, key=signed_key,
                ranges=[list(x) for x in ranges], slot0=ranges[1][0])
        elif kind in ("usb-dfuse", "wb32-dfu"):
            ih = IntelHex(os.path.join(zdir, "zephyr.hex"))
            add(f"{stem}.bin", ih.tobinstr(), kind, load_address=ih.minaddr())
        elif kind == "uf2":
            with open(os.path.join(zdir, "zephyr.uf2"), "rb") as f:
                add(f"{stem}.uf2", f.read(), kind,
                    family_id=int(cfg["CONFIG_BUILD_OUTPUT_UF2_FAMILY_ID"], 0))
        elif kind == "nordic-dfu" and mcuboot:
            # The Nordic bootloader writes at its own app start, where MCUboot
            # sits: MCUboot and the signed app go as one image.
            ranges = [_part(edt, "boot_partition"), _part(edt, "slot0_partition")]
            addr, data = full_image(
                os.path.join(build, "mcuboot", "zephyr", "zephyr.hex"),
                os.path.join(zdir, "zephyr.signed.hex"), ranges)
            add(f"{stem}.nordic.zip", nordic_zip(data), kind, load_address=addr,
                key=signed_key, ranges=[list(x) for x in ranges], slot0=ranges[1][0])
        elif kind == "nordic-dfu":
            ih = IntelHex(os.path.join(zdir, "zephyr.hex"))
            add(f"{stem}.nordic.zip", nordic_zip(ih.tobinstr()), kind,
                load_address=ih.minaddr())
        else:
            raise PkgError(f"no artifact rule for route kind '{kind}' yet")

    # board-gen's build identity; a hand-written overlay has none.
    ident = edt.compat2nodes.get("remappr,build-identity", [])
    hw_hash = bytes(ident[0].props["hw-hash"].val).hex() if ident else None
    source = ident[0].props["source"].val if ident else "local"
    manifest = {
        "format": FORMAT,
        "identity": {"version": version, "board": board, "image_class": cls,
                     "hw_id": cfg.get("CONFIG_REMAPPR_HW_ID", board),
                     "scenario": os.path.basename(build), "hw_hash": hw_hash,
                     "source": source},
        "probe_only": not routes,
        "routes": routes,
        "artifacts": artifacts,
    }
    man = json.dumps(manifest, indent=2, sort_keys=True).encode() + b"\n"
    sig = manifest_key.sign(man, ec.ECDSA(hashes.SHA256()))
    name = f"{os.path.basename(build).removeprefix('app.remappr.')}-{version}.remappr-fw"
    path = os.path.join(dest, name)
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("manifest.json", man)
        z.writestr("manifest.sig", sig)
        for fname, data in files.items():
            z.writestr(fname, data)
    return path


# ---- verify ----

def verify(path, keys_dir=DEV_KEYS):
    """Check one package; returns its manifest. Raises PkgError."""
    with zipfile.ZipFile(path) as z:
        names = set(z.namelist())
        man_bytes, sig = z.read("manifest.json"), z.read("manifest.sig")
        mkey = load_private(os.path.join(keys_dir, "manifest.pem")).public_key()
        try:
            mkey.verify(sig, man_bytes, ec.ECDSA(hashes.SHA256()))
        except InvalidSignature:
            raise PkgError("manifest signature does not verify") from None
        m = json.loads(man_bytes)
        if m.get("format") != FORMAT:
            raise PkgError(f"manifest format {m.get('format')}")
        listed = {a["file"] for a in m["artifacts"]}
        if names != listed | {"manifest.json", "manifest.sig"}:
            raise PkgError(f"files {sorted(names)} do not match the manifest")
        if m["probe_only"] != (not m["routes"]):
            raise PkgError("probe_only does not match the routes")
        if {r["kind"] for r in m["routes"]} != {a["route"] for a in m["artifacts"]}:
            raise PkgError("a route has no file or a file no route")
        cls = m["identity"]["image_class"]
        for a in m["artifacts"]:
            data = z.read(a["file"])
            if len(data) != a["size"] or sha256(data) != a["sha256"]:
                raise PkgError(f"{a['file']}: size or SHA-256 does not match")
            if a.get("key"):
                if cls not in CLASSES:
                    raise PkgError(f"signed image without an image class ('{cls}')")
                pem = os.path.join(keys_dir, f"{cls}.pem")
                pub = load_private(pem).public_key()
                if key_fingerprint(pub) != a["key"]:
                    raise PkgError(f"{a['file']}: not signed with the {cls} key")
                image = _nordic_parts(data)[0] if a["route"] == "nordic-dfu" else data
                if "ranges" in a:  # MCUboot + app: boot partition start to slot 0 end
                    (boot, _), (slot0, size) = a["ranges"]
                    if a["load_address"] != boot or boot + len(image) > slot0 + size:
                        raise PkgError(f"{a['file']}: not inside boot + slot 0")
                    image = image[slot0 - boot:]
                mcuboot_verify(image, pem)
            if a["route"] == "nordic-dfu":
                check_nordic_zip(data)
            if a["route"] == "uf2" and uf2_family(data) != a["family_id"]:
                raise PkgError(f"{a['file']}: UF2 family ID does not match")
    return m


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("pack")
    p.add_argument("root")
    p.add_argument("dest")
    p.add_argument("--manifest-key", default=os.path.join(DEV_KEYS, "manifest.pem"))
    v = sub.add_parser("verify")
    v.add_argument("packages", nargs="+")
    v.add_argument("--keys", default=DEV_KEYS)
    args = ap.parse_args(argv)
    try:
        if args.cmd == "pack":
            os.makedirs(args.dest, exist_ok=True)
            key = load_private(args.manifest_key)
            made = [p for b in sorted(builds(args.root)) if (p := pack_build(b, args.dest, key))]
            if not made:
                raise PkgError(f"no flashable build under {args.root}")
            if len(set(map(os.path.basename, made))) != len(made):
                raise PkgError("two builds pack to the same name")
            print("\n".join(made))
        else:
            for p in args.packages:
                m = verify(p, args.keys)
                files = ", ".join(a["file"] for a in m["artifacts"]) or "probe only"
                print(f"ok {os.path.basename(p)}: {files}")
    except PkgError as e:
        sys.exit(f"fwpkg: {e}")


if __name__ == "__main__":
    main()
