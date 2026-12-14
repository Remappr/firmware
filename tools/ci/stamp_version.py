# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Make a release build report the version its tag names.

Usage: stamp_version.py <version> <VERSION file>
       stamp_version.py --check [<version>] <VERSION file>

<version> is the tag without the v: X.Y.Z or X.Y.Z-beta.N / X.Y.Z-rc.N.
Stable: VERSION must already say X.Y.Z (release-please wrote it) with an empty
EXTRAVERSION, else exit 1, so a tag and an image that disagree never ship.
Pre-release: VERSION is rewritten in place (CI checkout only) to X.Y.Z with
EXTRAVERSION = beta.N, which Zephyr reports as X.Y.Z-beta.N.
--check writes nothing: VERSION must be a stable X.Y.Z (equal to <version>
when given), else exit 1. tools/ci/release.sh runs it before a release.
"""

import re
import sys

TAG = re.compile(r"^(\d+)\.(\d+)\.(\d+)(?:-((?:beta|rc)\.\d+))?$")
FIELDS = ("VERSION_MAJOR", "VERSION_MINOR", "PATCHLEVEL")


def parse(version):
    m = TAG.match(version)
    if not m:
        raise ValueError(f"version must be X.Y.Z or X.Y.Z-beta.N / -rc.N, got {version!r}")
    numbers = [int(n) for n in m.group(1, 2, 3)]
    if max(numbers) > 255:
        raise ValueError(f"{version}: Zephyr VERSION fields stop at 255")
    return numbers, m.group(4) or ""


def read_field(text, field):
    m = re.search(rf"^{field} = ([0-9a-z.\-]*)", text, re.M)
    return m.group(1) if m else ""


def stamp(text, version):
    """The VERSION text for <version>; raises ValueError on a stable mismatch."""
    numbers, extra = parse(version)
    if not extra:
        have = ".".join(read_field(text, f) for f in FIELDS)
        have_extra = read_field(text, "EXTRAVERSION")
        if have != ".".join(map(str, numbers)) or have_extra:
            raise ValueError(f"tag {version} but VERSION says {have} (EXTRAVERSION '{have_extra}')")
        return text
    for field, n in zip(FIELDS, numbers):
        text = re.sub(rf"^({field} = )\d+", rf"\g<1>{n}", text, flags=re.M)
    return re.sub(r"^EXTRAVERSION =.*$", f"EXTRAVERSION = {extra}", text, flags=re.M)


def main():
    args = sys.argv[1:]
    check = args[:1] == ["--check"]
    if check:
        args = args[1:]
    if len(args) != 2 and not (check and len(args) == 1):
        sys.exit(__doc__)
    path = args[-1]
    with open(path) as f:
        text = f.read()
    version = args[0] if len(args) == 2 else ".".join(read_field(text, f) for f in FIELDS)
    try:
        out = stamp(text, version)
    except ValueError as e:
        sys.exit(f"stamp_version: {e}")
    if check:
        print(f"{path}: {version} ok")
        return
    with open(path, "w") as f:
        f.write(out)
    print(f"{path}: {version}")


if __name__ == "__main__":
    main()
