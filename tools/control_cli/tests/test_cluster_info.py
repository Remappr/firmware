"""GET_CLUSTER_INFO flags decode (device model §7.1)."""
import struct

from remappr_proto import decode_cluster_info


def info(flags: int) -> bytes:
    return struct.pack("<QBBBHBBBBB", 0x1122, 1, 0, 0, 1, 2, 1, 0, flags, 2)


def test_ble_peer_flag_bit3():
    assert decode_cluster_info(info(0x08))["ble_peer"] is True
    assert decode_cluster_info(info(0x04))["ble_peer"] is False
    assert decode_cluster_info(info(0x04))["side_conflict"] is True
