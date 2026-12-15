# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Identity block parsing and the control-interface usage pages."""

from __future__ import annotations

import remappr_link as rl
from remappr_proto import CONTROL_USAGE_PAGES, crc16_kermit, parse_identity


def block(fields: bytes, major: int = 2, minor: int = 0) -> bytes:
    """An identity block as lib/identity encodes it."""
    body = b"RMPR" + bytes((major, minor, len(fields))) + fields
    return body + crc16_kermit(body).to_bytes(2, "little")


def test_crc_matches_firmware_check_value():
    assert crc16_kermit(b"123456789") == 0x2189  # lib/crc test vector


def test_parse_known_fields():
    fields = (bytes((0x01, 1, 4))                       # personality dongle
              + bytes((0x02, 2, 0x10, 0x01))            # factory-config + dev-usb-ids
              + bytes((0x04, 8)) + bytes(range(1, 9))   # uid
              + bytes((0x08, 4, 0xD4, 0xC3, 0xB2, 0xA1)))  # config version
    got = parse_identity(block(fields) + bytes(20))     # zero padding after the CRC
    assert got == {"proto": (2, 0), "personality": 4, "flags": 0x0110,
                   "uid": bytes(range(1, 9)), "config_version": 0xA1B2C3D4}


def test_unknown_field_kept_by_number():
    got = parse_identity(block(bytes((0x01, 1, 1, 0x7E, 2, 9, 9))))
    assert got["personality"] == 1 and got[0x7E] == b"\x09\x09"


def test_rejects_foreign_or_damaged():
    good = block(bytes((0x01, 1, 1)))
    assert parse_identity(good) is not None
    assert parse_identity(b"XMPR" + good[4:]) is None      # not Remappr
    assert parse_identity(good[:-1] + b"\x00") is None      # bad CRC
    assert parse_identity(good[:8]) is None                 # truncated
    assert parse_identity(block(bytes((0x01, 5, 1)))) is None  # field overruns


def test_scan_accepts_new_and_legacy_page():
    assert CONTROL_USAGE_PAGES == (0xFF52, 0xFF00)
    assert rl.VENDOR_PAGE_DESCS == (b"\x06\x52\xff", b"\x06\x00\xff")
