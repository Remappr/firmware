# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Pack the images of a twister hardware run for a GitHub release.

Usage: collect_images.py <twister out> <prefix> <dest dir>

One zip per scenario, <prefix>-<preset.board>.zip (app.remappr. dropped from
the scenario name), holding each sysbuild image's zephyr.{hex,bin,uf2} and
signed variants as <image>.<file> (remappr.zephyr.signed.bin,
mcuboot.zephyr.hex), plus merged*.hex when the build made one. Scenarios that
made no flashable file (native_sim) are left out. Last, SHA256SUMS over the
zips. Exit 1 when nothing was packed or two scenarios share a name.
"""

import hashlib
import os
import sys
import zipfile

IMAGE_FILES = ("zephyr.hex", "zephyr.bin", "zephyr.uf2", "zephyr.signed.bin",
               "zephyr.signed.hex", "zephyr.signed.confirmed.bin",
               "zephyr.signed.confirmed.hex")
SCENARIO_PREFIX = "app."


def scenario_dirs(root):
    """Each twister scenario build dir under root (named after its scenario)."""
    for dirpath, dirs, _files in os.walk(root):
        if os.path.basename(dirpath).startswith(SCENARIO_PREFIX):
            dirs.clear()
            yield dirpath


def images(scenario_dir):
    """(name in the zip, path) for each flashable file of one scenario build."""
    out = []
    for dirpath, _dirs, files in os.walk(scenario_dir):
        if os.path.basename(dirpath) == "zephyr":
            rel = os.path.relpath(os.path.dirname(dirpath), scenario_dir)
            image = "app" if rel == "." else rel.replace(os.sep, ".")
            out += [(f"{image}.{f}", os.path.join(dirpath, f)) for f in files if f in IMAGE_FILES]
        elif dirpath == scenario_dir:
            out += [(f, os.path.join(dirpath, f)) for f in files
                    if f.startswith("merged") and f.endswith(".hex")]
    return sorted(out)


def collect(root, prefix, dest):
    """Write the zips and SHA256SUMS into dest; returns the zip names."""
    os.makedirs(dest, exist_ok=True)
    written = []
    for sdir in sorted(scenario_dirs(root)):
        files = images(sdir)
        if not files:
            continue
        name = f"{prefix}-{os.path.basename(sdir).removeprefix('app.remappr.')}.zip"
        if name in written:
            raise ValueError(f"two scenarios pack to {name}: name them apart in sample.yaml")
        with zipfile.ZipFile(os.path.join(dest, name), "w", zipfile.ZIP_DEFLATED) as z:
            for arcname, path in files:
                z.write(path, arcname)
        written.append(name)
    if not written:
        raise ValueError(f"no flashable image under {root}")
    with open(os.path.join(dest, "SHA256SUMS"), "w") as f:
        for name in written:
            with open(os.path.join(dest, name), "rb") as z:
                f.write(f"{hashlib.sha256(z.read()).hexdigest()}  {name}\n")
    return written


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    try:
        written = collect(*sys.argv[1:])
    except ValueError as e:
        sys.exit(f"collect_images: {e}")
    print("\n".join(written))


if __name__ == "__main__":
    main()
