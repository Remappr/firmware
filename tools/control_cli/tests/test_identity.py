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


def test_dongle_nodes():
    fields = (bytes((0x01, 1, 4))
              + bytes((0x09, 10)) + bytes(range(1, 9)) + bytes((1, 0b11))  # keyboard, secured
              + bytes((0x09, 10)) + bytes(8) + bytes((2, 0)))              # mouse, asleep
    got = parse_identity(block(fields))
    assert got["nodes"] == [
        {"uid": bytes(range(1, 9)), "personality": 1, "state": {"online", "secured"}},
        {"uid": bytes(8), "personality": 2, "state": set()},
    ]


def test_dongle_node_short_id():
    fields = (bytes((0x09, 12)) + bytes(range(1, 9)) + bytes((1, 0b11, 0x02, 0x01)))
    got = parse_identity(block(fields))
    assert got["nodes"] == [{"uid": bytes(range(1, 9)), "personality": 1,
                             "state": {"online", "secured"}, "short_id": 0x0102}]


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


IDENT = block(bytes((0x01, 1, 1)))
NEW_DESC = bytes((0x06, 0x52, 0xFF, 0x09, 0x52, 0xA1, 0x01, 0xB1, 0x02, 0xC0))
LEGACY_DESC = bytes((0x06, 0x00, 0xFF, 0x09, 0x01, 0xA1, 0x01, 0xC0))


def never_read():
    raise AssertionError("must not touch this device")


def test_pages():
    assert CONTROL_USAGE_PAGES == (0xFF52, 0xFF00)


def test_accepts_new_pair_on_any_vid_by_identity():
    ok, ident = rl._accept(0xABCD, NEW_DESC, None, lambda: b"\x00" + IDENT)
    assert ok and ident["personality"] == 1


def test_identity_without_report_id_byte():
    ok, _ = rl._accept(0xABCD, None, 0xFF52, lambda: IDENT)
    assert ok


def test_rejects_new_pair_with_bad_identity():
    assert rl._accept(0xABCD, NEW_DESC, None, lambda: b"\x00" + b"junk" * 8) == (False, None)
    assert rl._accept(0xABCD, NEW_DESC, None, lambda: (_ for _ in ()).throw(OSError())) \
        == (False, None)


def test_rejects_new_pair_without_feature_report():
    no_feature = NEW_DESC.replace(b"\xb1\x02", b"")
    assert rl._accept(0xABCD, no_feature, None, never_read) == (False, None)


def test_legacy_only_on_dev_vid_and_never_read():
    assert rl._accept(0x1209, LEGACY_DESC, None, never_read) == (True, None)
    assert rl._accept(0x046D, LEGACY_DESC, None, never_read) == (False, None)
    assert rl._accept(0x046D, None, 0xFF00, never_read) == (False, None)


def test_foreign_page_never_read():
    assert rl._accept(0x1209, bytes((0x06, 0x60, 0xFF)), None, never_read) == (False, None)
    assert rl._accept(0x1209, None, 0x0001, never_read) == (False, None)
