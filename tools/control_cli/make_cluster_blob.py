#!/usr/bin/env python3
"""Author an RMBC config blob for the N4c mode-A cluster HW bring-up.

Recreates the (lost) make_role_blob.py. Emits a coordinator blob carrying a
whole-cluster keymap + TBL_CLUSTER (§5.2) + TBL_PERSONALITY, and optionally a
follower blob that only selects mode-A (fwd_mode=PHYSICAL). Wire layout is the
Python mirror of tests/config_blob/src/blob_builder.h and the decoders in
lib/config_blob/ (ground truth). Little-endian throughout.

Push with:  control_cli.py push <blob>   (erase the node's stored config first —
§19 config_version is monotonic; a flashed-then-erased node accepts version 1).

The blob is self-validated by round-tripping through the reader below before it
is written, so a malformed table is caught here, not on the device.
"""
from __future__ import annotations

import argparse
import struct
import zlib

# ── constants (mirror include/remappr/config_blob.h + behavior_table.h) ──────
BLOB_MAGIC = 0x43424D52          # "RMBC"
HEADER_LEN = 20
TABLE_HDR_LEN = 8

TBL_LAYER = 1
TBL_BINDING = 3
TBL_BEHAVIOR = 4
TBL_COMBO = 5
TBL_PERSONALITY = 16
TBL_ENCODER = 20
TBL_CLUSTER = 21
TBL_PART = 29                    # was TBL_SENSOR (docs/part-wire-v1.md)

# §4a encoder table sentinels (behavior_table.h).
ENC_ANY_LAYER = 0xFF
ENC_BH_NONE = 0xFFFF

BH_NONE = 0
BH_TRANS = 1
BH_KEY = 2
BH_MOMENTARY = 5          # momentary layer `hold` while held (MO)

COMBO_ANY_LAYER = 0xFF    # combo active regardless of the active layer

# TBL_PERSONALITY payload bytes: [0]=personality, [1]=role_flags, [2]=fwd_mode.
ROLE_VALID = 0x01
ROLE_COORD = 0x02
FWD_RESOLVED = 0                 # mode B (resolved HID)
FWD_PHYSICAL = 1                 # mode A (raw position)

CLUSTER_UID_MAX = 16

# HID usages for a legible bench keymap (bench14 shield labels 1 2 3 / Q W E /
# A S D F / Z X C V), plus two off-matrix bench buttons.
HID = {
    "1": 0x1E, "2": 0x1F, "3": 0x20,
    "q": 0x14, "w": 0x1A, "e": 0x08,
    "a": 0x04, "s": 0x16, "d": 0x07, "f": 0x09,
    "z": 0x1D, "x": 0x1B, "c": 0x06, "v": 0x19,
    "0": 0x27, "4": 0x21, "5": 0x22, "9": 0x26, "enter": 0x28,
}
BENCH14_LABELS = ["1", "2", "3", "q", "w", "e", "a", "s", "d", "f",
                  "z", "x", "c", "v"]


class BlobBuilder:
    """Staged RMBC encoder — the Builder counterpart of blob_builder.h's bb_*.

    Reserves the 20-byte header, appends length-framed tables, then patches the
    header (magic/versions/body_len/CRC32) in finalize().
    """

    def __init__(self) -> None:
        self.buf = bytearray(HEADER_LEN)   # header reserved, patched last
        self._tlen_off = 0

    # -- primitives: range-checked, so a bad value fails here, not after a push --
    def _put(self, fmt: str, v: int, lo: int, hi: int) -> None:
        if not lo <= v <= hi:
            raise ValueError(f"{v} does not fit {fmt[-1]} ({lo}..{hi})")
        self.buf += struct.pack(fmt, v)

    def u8(self, v: int) -> None:
        self._put("<B", v, 0, 0xFF)

    def u16(self, v: int) -> None:
        self._put("<H", v, 0, 0xFFFF)

    def u32(self, v: int) -> None:
        self._put("<I", v, 0, 0xFFFFFFFF)

    def i16(self, v: int) -> None:
        self._put("<h", v, -0x8000, 0x7FFF)

    def i32(self, v: int) -> None:
        self._put("<i", v, -0x80000000, 0x7FFFFFFF)

    def table_begin(self, table_id: int, ver: int) -> None:
        self.u16(table_id)
        self.u16(ver)
        self._tlen_off = len(self.buf)
        self.u32(0)                        # payload length, patched in table_end

    def table_end(self) -> None:
        plen = len(self.buf) - (self._tlen_off + 4)
        struct.pack_into("<I", self.buf, self._tlen_off, plen)

    # -- tables --
    def layer(self, num_layers: int, num_positions: int,
              default_term_ms: int = 200, release_debounce_ms: int = 0) -> None:
        self.table_begin(TBL_LAYER, 1)
        self.u16(num_layers)
        self.u16(num_positions)
        self.u16(default_term_ms)
        self.u16(release_debounce_ms)
        self.table_end()

    def behaviors(self, records: list) -> None:
        """records: list of (type, flavor, flags, tap, hold, term, quick, prior)."""
        self.table_begin(TBL_BEHAVIOR, 1)
        self.u16(len(records))
        for (typ, flavor, flags, tap, hold, term, quick, prior) in records:
            self.u8(typ)
            self.u8(flavor)
            self.u8(flags)
            self.u8(0)                     # sub_count (non-composite)
            self.u16(tap)
            self.u16(hold)
            self.u16(term)
            self.u16(quick)
            self.u16(prior)
            self.u16(0)                    # sub_index
        self.table_end()

    def bindings(self, idx: list) -> None:
        """Layer-major behavior indices, length = num_layers * num_positions."""
        self.table_begin(TBL_BINDING, 1)
        for i in idx:
            self.u16(i)
        self.table_end()

    def personality(self, personality: int, role_flags: int, fwd_mode: int) -> None:
        self.table_begin(TBL_PERSONALITY, 1)
        self.u8(personality)
        self.u8(role_flags)
        self.u8(fwd_mode)
        self.table_end()

    def cluster(self, nodes: list, flags: int = 0) -> None:
        """nodes: [{uid: bytes, position_base, rows, cols, encoder_base,
        pointer_base}]. 25-byte stride, UID zero-padded to 16."""
        self.table_begin(TBL_CLUSTER, 1)
        self.u8(len(nodes))
        self.u8(flags)
        for n in nodes:
            uid = n["uid"]
            self.u8(len(uid))
            self.buf += bytes(uid) + bytes(CLUSTER_UID_MAX - len(uid))
            self.u16(n["position_base"])
            self.u8(n["rows"])
            self.u8(n["cols"])
            self.u16(n.get("encoder_base", 0))
            self.u16(n.get("pointer_base", 0))
        self.table_end()

    def encoders(self, enc_list: list) -> None:
        """§4a TBL_ENCODER. enc_list: [{index, layer, cw, ccw, press}] where the
        three behavior fields index TBL_BEHAVIOR and ENC_BH_NONE binds nothing.
        Per encoder (8 B): u8 index, u8 layer, u16 cw, u16 ccw, u16 press
        (decode_encoders.c layout)."""
        self.table_begin(TBL_ENCODER, 1)
        self.u16(len(enc_list))
        for e in enc_list:
            self.u8(e["index"])
            self.u8(e.get("layer", ENC_ANY_LAYER))
            self.u16(e.get("cw", ENC_BH_NONE))
            self.u16(e.get("ccw", ENC_BH_NONE))
            self.u16(e.get("press", ENC_BH_NONE))
        self.table_end()

    def combos(self, combo_list: list) -> None:
        """combo_list: [{positions:[int], timeout, layer, out}]. out indexes
        TBL_BEHAVIOR. Per combo: num_positions u16, timeout u16, layer u8, pad u8,
        out_behavior_index u16, positions×u16 (decode_combos.c layout)."""
        self.table_begin(TBL_COMBO, 1)
        self.u16(len(combo_list))
        for c in combo_list:
            pos = c["positions"]
            self.u16(len(pos))
            self.u16(c["timeout"])
            self.u8(c["layer"])
            self.u8(0)                     # pad
            self.u16(c["out"])
            for p in pos:
                self.u16(p)
        self.table_end()

    def part(self, entries: list) -> None:
        """TBL_PART (id 29, was TBL_SENSOR): entries of (part, setting id,
        channel, i32 value). Version 1 unless an entry names a channel other
        than 0 (include/remappr/config_blob.h), so older firmware still reads
        a single-channel table."""
        if not entries:
            return
        self.table_begin(TBL_PART, 2 if any(ch for _p, _i, ch, _v in entries) else 1)
        self.u16(len(entries))
        for part, sid, ch, value in entries:
            self.u8(part)
            self.u8(sid)
            self.u8(ch)
            self.u8(0)
            self.i32(value)
        self.table_end()

    def finalize(self, schema_ver: int = 1, min_reader: int = 1,
                 config_ver: int = 1) -> bytes:
        body = self.buf[HEADER_LEN:]
        struct.pack_into("<I", self.buf, 0, BLOB_MAGIC)
        struct.pack_into("<H", self.buf, 4, schema_ver)
        struct.pack_into("<H", self.buf, 6, min_reader)
        struct.pack_into("<I", self.buf, 8, config_ver)
        struct.pack_into("<I", self.buf, 12, len(body))
        struct.pack_into("<I", self.buf, 16, zlib.crc32(bytes(body)) & 0xFFFFFFFF)
        return bytes(self.buf)


def int_in(lo: int, hi: int):
    """argparse type: an int (0x.. allowed) within lo..hi — the range the
    firmware's decoder accepts, so a bad value fails before the push."""
    def parse(text: str) -> int:
        v = int(text, 0)
        if not lo <= v <= hi:
            raise argparse.ArgumentTypeError(f"{v} not in {lo}..{hi}")
        return v
    return parse


def follower_uid(node_id: int) -> bytes:
    """The 4-byte HELLO UID a follower advertises — node_bus.c nb_send_hello()."""
    return bytes([node_id & 0xFF, (node_id >> 8) & 0xFF, 0xAA, 0x55])


def build_key_behaviors(usages: list):
    """One BH_TRANS (index 0) + one BH_KEY per distinct usage. Returns the record
    list and a usage->index map."""
    records = [(BH_TRANS, 0, 0, 0, 0, 0, 0, 0)]
    idx_of = {}
    for u in usages:
        if u not in idx_of:
            idx_of[u] = len(records)
            records.append((BH_KEY, 0, 0, u, 0, 0, 0, 0))
    return records, idx_of


def build_coordinator(master_bench_b1: bool, follower_id: int,
                      follower_key: int, config_ver: int) -> bytes:
    """Whole-cluster keymap: master matrix (0..13), the optional master USER
    button (14, the remappr-onboard-btn snippet's extra-input node), then the
    follower key at position_base = master_positions.
    """
    master_positions = 15 if master_bench_b1 else 14   # +1 onboard-button position
    follower_base = master_positions
    num_positions = follower_base + 1                   # 1x1 follower

    # position -> HID usage (0 = transparent/no key)
    pos_usage = [0] * num_positions
    for p, label in enumerate(BENCH14_LABELS):
        pos_usage[p] = HID[label]
    if master_bench_b1:
        pos_usage[14] = HID["0"]                        # onboard USER button (B1)
    pos_usage[follower_base] = follower_key             # cross-node key

    used = [u for u in pos_usage if u]
    records, idx_of = build_key_behaviors(used)
    binding = [idx_of[u] if u else 0 for u in pos_usage]  # 0 = BH_TRANS

    b = BlobBuilder()
    b.layer(num_layers=1, num_positions=num_positions)
    b.behaviors(records)
    b.bindings(binding)                                 # 1 layer -> num_positions
    # fwd_mode PHYSICAL on the coordinator: a MAIN never emits raw positions
    # (position_mode_active() gates on !is_main), but nb_send_hello() advertises
    # CAP_POSITION downstream only when this node's fwd_mode is PHYSICAL — that
    # advertisement is what lets each follower negotiate mode-A onto this link.
    b.personality(0, ROLE_VALID | ROLE_COORD, FWD_PHYSICAL)
    b.cluster([{
        "uid": follower_uid(follower_id),
        "position_base": follower_base,
        "rows": 1, "cols": 1,
        "encoder_base": 0, "pointer_base": 0,
    }])
    return b.finalize(config_ver=config_ver)


def build_layer_combo(follower_id: int, config_ver: int) -> bytes:
    """Cross-node LAYER + COMBO proof (only the two B1 buttons).

    Layout (master B1 present -> 15 master positions, follower at 15):
      * follower B1 (pos 15) = MO(layer 1): held, it raises layer 1 on the
        coordinator's engine -> the coordinator's own keys resolve on layer 1.
      * coord B1 (pos 14) = '0' on L0, '5' on L1 -> hold follower B1 + press
        coord B1 types '5' (CROSS-NODE LAYER: the follower shifts the coord map).
      * combo {follower B1 (15), coord matrix key 0 ('1')} -> 'x'. A combo needs
        >=2 keys and the follower has one button, so the chord spans both nodes
        (CROSS-NODE COMBO). Matched on raw positions before layers, so ANY_LAYER.
    """
    master_positions = 15                      # 14 matrix + onboard B1 at 14
    follower_base = master_positions           # 15
    num_positions = follower_base + 1          # 16
    num_layers = 2

    records = [(BH_TRANS, 0, 0, 0, 0, 0, 0, 0)]
    idx = {}

    def key(usage):
        if usage not in idx:
            idx[usage] = len(records)
            records.append((BH_KEY, 0, 0, usage, 0, 0, 0, 0))
        return idx[usage]

    for label in BENCH14_LABELS:               # matrix letters (also combo pos 0)
        key(HID[label])
    for label in ("0", "5", "x"):
        key(HID[label])
    mo_idx = len(records)
    records.append((BH_MOMENTARY, 0, 0, 0, 1, 0, 0, 0))   # hold = layer 1

    layer0 = [0] * num_positions               # 0 = BH_TRANS
    for p, label in enumerate(BENCH14_LABELS):
        layer0[p] = idx[HID[label]]
    layer0[14] = idx[HID["0"]]                 # coord B1 -> '0'
    layer0[15] = mo_idx                        # follower B1 -> MO(L1)

    layer1 = [0] * num_positions               # all TRANS (fall through)...
    layer1[14] = idx[HID["5"]]                 # ...except coord B1 -> '5'

    b = BlobBuilder()
    b.layer(num_layers=num_layers, num_positions=num_positions)
    b.behaviors(records)
    b.bindings(layer0 + layer1)                # layer-major
    b.combos([{"positions": [follower_base, 0], "timeout": 500,
               "layer": COMBO_ANY_LAYER, "out": idx[HID["x"]]}])
    b.personality(0, ROLE_VALID | ROLE_COORD, FWD_PHYSICAL)
    b.cluster([{
        "uid": follower_uid(follower_id),
        "position_base": follower_base,
        "rows": 1, "cols": 1,
        "encoder_base": 0, "pointer_base": 0,
    }])
    return b.finalize(config_ver=config_ver)


# pattern-check: skip bench blob variant, reuses existing BlobBuilder inline
def build_hotplug(follower_key: int, config_ver: int,
                  num_positions: int = 40, encoders: bool = False) -> bytes:
    """§N4c self-describing join: whole-cluster keymap with free headroom and
    NO TBL_CLUSTER. The coordinator activates the map EMPTY (kb_apply_cluster)
    and places a joining follower from its HELLO geometry, first-fit above the
    coordinator's own 15 positions — so every headroom position (15..N-1) binds
    the same key: wherever the follower lands, its B1 types it.

    With `encoders`, also carry a §4a TBL_ENCODER covering the whole cluster
    encoder index space: the coordinator owns no encoder (no gpio-qdec in its
    devicetree), so a follower's is placed from index 0 up — bind a span of
    indices so a detent types regardless of where it lands. CW -> '4',
    CCW -> '5', any layer."""
    master_positions = 15                      # 14 matrix + onboard B1 at 14
    assert num_positions > master_positions

    pos_usage = [0] * num_positions
    for p, label in enumerate(BENCH14_LABELS):
        pos_usage[p] = HID[label]
    pos_usage[14] = HID["0"]                   # coord B1
    for p in range(master_positions, num_positions):
        pos_usage[p] = follower_key            # anywhere a follower is placed

    used = [u for u in pos_usage if u]
    if encoders:
        used += [HID["4"], HID["5"]]
    records, idx_of = build_key_behaviors(used)
    binding = [idx_of[u] if u else 0 for u in pos_usage]

    b = BlobBuilder()
    b.layer(num_layers=1, num_positions=num_positions)
    b.behaviors(records)
    b.bindings(binding)
    if encoders:
        b.encoders([{"index": i, "layer": ENC_ANY_LAYER,
                     "cw": idx_of[HID["4"]], "ccw": idx_of[HID["5"]]}
                    for i in range(4)])
    b.personality(0, ROLE_VALID | ROLE_COORD, FWD_PHYSICAL)
    # deliberately NO b.cluster(): the empty-map activation is the test
    return b.finalize(config_ver=config_ver)


def build_follower(config_ver: int) -> bytes:
    """Minimal blob that only selects mode-A. NOTE: pushing this REPLACES the
    follower's DT keymap (losing extra-input-codes), so the forwarded button
    position becomes DT+BENCH-dependent — discover it from the coordinator log.
    The bench Kconfig fwd-physical-at-boot path avoids this entirely."""
    b = BlobBuilder()
    b.layer(num_layers=1, num_positions=1)
    b.behaviors([(BH_TRANS, 0, 0, 0, 0, 0, 0, 0)])
    b.bindings([0])
    b.personality(0, ROLE_VALID, FWD_PHYSICAL)
    return b.finalize(config_ver=config_ver)


# ── self-check: re-parse the blob through a mirror reader ────────────────────
def verify(blob: bytes) -> dict:
    magic, schema, minr, cver, blen, crc = struct.unpack("<IHHIII", blob[:HEADER_LEN])
    assert magic == BLOB_MAGIC, f"magic {magic:#x}"
    body = blob[HEADER_LEN:]
    assert len(body) == blen, f"body_len {blen} != {len(body)}"
    assert zlib.crc32(body) & 0xFFFFFFFF == crc, "crc mismatch"
    tables, off = {}, 0
    while off + TABLE_HDR_LEN <= len(body):
        tid, tver, plen = struct.unpack("<HHI", body[off:off + TABLE_HDR_LEN])
        off += TABLE_HDR_LEN
        assert off + plen <= len(body), f"table {tid} overruns body"
        tables[tid] = (tver, body[off:off + plen])
        off += plen
    assert off == len(body), "trailing bytes after last table"
    return {"schema": schema, "min_reader": minr, "config_ver": cver, "tables": tables}


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out-coord", default="coord_modea.blob",
                    help="coordinator blob path")
    ap.add_argument("--out-follower", default=None,
                    help="also emit a follower mode-A blob at this path")
    ap.add_argument("--master-b1", action="store_true",
                    help="master carries the onboard B1 button (position 14, remappr-onboard-btn)")
    ap.add_argument("--follower-id", type=int, default=1,
                    help="follower CONFIG_REMAPPR_NODE_BUS_NODE_ID (default 1)")
    ap.add_argument("--follower-key", default="9",
                    help="key the follower's B1 resolves to on the coordinator")
    ap.add_argument("--config-ver", type=int, default=1,
                    help="§19 monotonic config_version (must exceed stored)")
    ap.add_argument("--mode", choices=["single", "layer-combo", "hotplug"],
                    default="single",
                    help="single: one-layer cross-node key. layer-combo: 2-layer "
                         "+ TBL_COMBO cross-node layer/combo proof (implies master "
                         "B1). hotplug: NO TBL_CLUSTER, headroom keymap — §N4c "
                         "self-describing join places the follower at runtime")
    ap.add_argument("--encoder", action="store_true",
                    help="hotplug mode: also carry a §4a TBL_ENCODER "
                         "(cluster encoders 0..3 -> CW '4' / CCW '5')")
    args = ap.parse_args()

    fkey = HID.get(args.follower_key)
    if fkey is None:
        ap.error(f"unknown --follower-key {args.follower_key!r}; "
                 f"choose from {sorted(HID)}")

    if args.mode == "layer-combo":
        coord = build_layer_combo(args.follower_id, args.config_ver)
    elif args.mode == "hotplug":
        coord = build_hotplug(fkey, args.config_ver, encoders=args.encoder)
    else:
        coord = build_coordinator(args.master_b1, args.follower_id, fkey,
                                  args.config_ver)
    info = verify(coord)
    with open(args.out_coord, "wb") as f:
        f.write(coord)
    fbase = 15 if (args.master_b1 or args.mode != "single") else 14
    print(f"coordinator blob: {args.out_coord}  ({len(coord)} B)  mode={args.mode}")
    print(f"  tables: {sorted(info['tables'])}  config_ver={info['config_ver']}")
    if args.mode == "hotplug":
        print(f"  NO TBL_CLUSTER; positions {fbase}.. free for runtime placement")
        print(f"  KEY:   placed follower B1 -> {args.follower_key!r} (0x{fkey:02x})")
        if args.encoder:
            print("  ENC:   cluster encoders 0..3 -> CW '4' / CCW '5' (§4a)")
    else:
        print(f"  follower UID {follower_uid(args.follower_id).hex()} "
              f"-> position {fbase}")
    if args.mode == "layer-combo":
        print("  LAYER: hold follower B1 + press coord B1 -> '5' (vs '0' on L0)")
        print("  COMBO: follower B1 + coord matrix key '1' (pos 0) -> 'x'")
    elif args.mode == "single":
        print(f"  KEY:   follower B1 -> {args.follower_key!r} (0x{fkey:02x})")

    if args.out_follower:
        fol = build_follower(args.config_ver)
        verify(fol)
        with open(args.out_follower, "wb") as f:
            f.write(fol)
        print(f"follower blob:    {args.out_follower}  ({len(fol)} B) "
              f"[fwd_mode=PHYSICAL]")


if __name__ == "__main__":
    main()
