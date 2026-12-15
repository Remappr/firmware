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

No board facts are built in. The coordinator's positions and their keys, the
follower's keys and geometry, and the follower's UID are all arguments, e.g.:

    make_cluster_blob.py --coord-keys a,b,c,d --follower-keys 9 \
        --follower-uid 5b8478793fc990f6

The follower's UID is the `uid` line `control_cli.py info` prints for it (its
HELLO bytes). A follower built without CONFIG_REMAPPR_CLUSTER sends the old
synthetic UID instead: node-id LE, then AA 55 (e.g. 0100aa55).
"""
from __future__ import annotations

import argparse
import struct
import zlib
from dataclasses import dataclass, field

# ── constants (mirror lib/config_blob/include/remappr/config_blob.h + behavior_table.h) ──────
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
TBL_PART = 29                    # was TBL_SENSOR (docs/protocols/part-wire-v1.md)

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

# HID keyboard-page names (HID Usage Tables §10) for legible keymaps. No board
# facts live here: how many positions a node has, and which key each one types,
# come from the command line (the board's JSON keymap, or `control_cli.py
# get-layout` on the device).
HID = {chr(ord("a") + i): 0x04 + i for i in range(26)}
HID.update({str(d): 0x1E + d - 1 for d in range(1, 10)})
HID.update({"0": 0x27, "enter": 0x28, "esc": 0x29, "bspc": 0x2A, "tab": 0x2B,
            "space": 0x2C})


def usage(name: str) -> int:
    """A key name from HID, or a raw usage (`0x87`)."""
    if name.lower() in HID:
        return HID[name.lower()]
    try:
        v = int(name, 0)
    except ValueError:
        raise ValueError(f"unknown key {name!r}: use one of {sorted(HID)} "
                         "or a usage like 0x87") from None
    if not 0x04 <= v <= 0xE7:
        raise ValueError(f"usage {name} outside 0x04..0xE7")
    return v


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

    def personality(self, personality: int, role_flags: int, fwd_mode: int,
                    cluster_mode: int | None = None,
                    cluster_power: int | None = None) -> None:
        """cluster_mode (byte 3, §5.4) and cluster_power (byte 4, §5.8): None
        leaves a byte off (an older, shorter table); a cluster_power alone
        writes cluster_mode AUTO before it."""
        self.table_begin(TBL_PERSONALITY, 1)
        self.u8(personality)
        self.u8(role_flags)
        self.u8(fwd_mode)
        if cluster_mode is not None or cluster_power is not None:
            self.u8(cluster_mode or 0)
        if cluster_power is not None:
            self.u8(cluster_power)
        self.table_end()

    def cluster(self, nodes: list, flags: int = 0, sides: list | None = None) -> None:
        """nodes: [{uid: bytes, position_base, rows, cols, encoder_base,
        pointer_base}]. 25-byte stride, UID zero-padded to 16. With `sides`
        ([(side, rows, cols, encoders, sliders)], ascending side), a v2 table
        that carries the §5.3 side map after the node entries."""
        self.table_begin(TBL_CLUSTER, 1 if sides is None else 2)
        self.u8(len(nodes))
        self.u8(flags)
        if sides is not None:
            self.u8(len(sides))
            self.u8(0)
        for n in nodes:
            uid = n["uid"]
            self.u8(len(uid))
            self.buf += bytes(uid) + bytes(CLUSTER_UID_MAX - len(uid))
            self.u16(n["position_base"])
            self.u8(n["rows"])
            self.u8(n["cols"])
            self.u16(n.get("encoder_base", 0))
            self.u16(n.get("pointer_base", 0))
        for side in sides or ():
            for v in side:
                self.u8(v)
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
        than 0 (lib/config_blob/include/remappr/config_blob.h), so older firmware still reads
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


# pattern-check: skip bench blob builders, plain functions over a parameter dataclass
@dataclass
class Cluster:
    """The cluster a coordinator blob describes. Positions and keys are inputs:
    the coordinator's own positions are `coord` (one usage each, 0 =
    transparent, in the board's position order), then the follower's block at
    position_base = len(coord)."""
    coord: list
    follower: list = field(default_factory=list)   # usage per follower position
    follower_uid: bytes = b""                      # as advertised in its HELLO
    rows: int = 1                                  # follower matrix geometry

    @property
    def base(self) -> int:
        return len(self.coord)

    @property
    def cols(self) -> int:
        return len(self.follower) // self.rows

    def check(self) -> None:
        if not self.coord:
            raise ValueError("the coordinator needs at least one position")
        if not self.follower or len(self.follower) % self.rows:
            raise ValueError(f"{len(self.follower)} follower keys do not fill "
                             f"{self.rows} row(s)")
        if not 1 <= len(self.follower_uid) <= CLUSTER_UID_MAX:
            raise ValueError(f"follower UID must be 1..{CLUSTER_UID_MAX} bytes")

    def entry(self) -> dict:
        return {"uid": self.follower_uid, "position_base": self.base,
                "rows": self.rows, "cols": self.cols,
                "encoder_base": 0, "pointer_base": 0}


def build_coordinator(c: Cluster, config_ver: int) -> bytes:
    """One-layer whole-cluster keymap plus TBL_CLUSTER for the follower."""
    c.check()
    pos_usage = c.coord + c.follower
    records, idx_of = build_key_behaviors([u for u in pos_usage if u])
    binding = [idx_of[u] if u else 0 for u in pos_usage]  # 0 = BH_TRANS

    b = BlobBuilder()
    b.layer(num_layers=1, num_positions=len(pos_usage))
    b.behaviors(records)
    b.bindings(binding)                                 # 1 layer -> num_positions
    # fwd_mode PHYSICAL on the coordinator: a MAIN never emits raw positions
    # (position_mode_active() gates on !is_main), but nb_send_hello() advertises
    # CAP_POSITION downstream only when this node's fwd_mode is PHYSICAL — that
    # advertisement is what lets each follower negotiate mode-A onto this link.
    b.personality(0, ROLE_VALID | ROLE_COORD, FWD_PHYSICAL)
    b.cluster([c.entry()])
    return b.finalize(config_ver=config_ver)


def build_layer_combo(c: Cluster, layer1_key: int, combo_key: int,
                      config_ver: int) -> bytes:
    """Cross-node LAYER + COMBO proof.

      * the follower's first position (position_base) = MO(layer 1): held, it
        raises layer 1 on the coordinator's engine.
      * the coordinator's last position types its own key on L0 and
        `layer1_key` on L1 -> hold the follower key + press it (CROSS-NODE LAYER).
      * combo {follower's first position, coordinator position 0} ->
        `combo_key`. It spans both nodes (CROSS-NODE COMBO), and is matched on
        raw positions before layers, so ANY_LAYER.
    """
    c.check()
    probe = c.base - 1
    num_positions = c.base + len(c.follower)
    layer0 = c.coord + [0] + c.follower[1:]               # [base] becomes MO
    records, idx_of = build_key_behaviors([u for u in layer0 if u] +
                                          [layer1_key, combo_key])
    mo_idx = len(records)
    records.append((BH_MOMENTARY, 0, 0, 0, 1, 0, 0, 0))   # hold = layer 1

    bind0 = [idx_of[u] if u else 0 for u in layer0]       # 0 = BH_TRANS
    bind0[c.base] = mo_idx
    bind1 = [0] * num_positions                           # all TRANS...
    bind1[probe] = idx_of[layer1_key]                     # ...but the probe

    b = BlobBuilder()
    b.layer(num_layers=2, num_positions=num_positions)
    b.behaviors(records)
    b.bindings(bind0 + bind1)                             # layer-major
    b.combos([{"positions": [c.base, 0], "timeout": 500,
               "layer": COMBO_ANY_LAYER, "out": idx_of[combo_key]}])
    b.personality(0, ROLE_VALID | ROLE_COORD, FWD_PHYSICAL)
    b.cluster([c.entry()])
    return b.finalize(config_ver=config_ver)


def build_hotplug(c: Cluster, num_positions: int, config_ver: int,
                  encoder_keys: tuple | None = None) -> bytes:
    """§N4c self-describing join: whole-cluster keymap with free headroom and
    NO TBL_CLUSTER. The coordinator activates the map EMPTY (kb_apply_cluster)
    and places a joining follower from its HELLO geometry, first-fit above the
    coordinator's own positions — so every headroom position binds the same key
    (`c.follower[0]`): wherever the follower lands, its key types it.

    With `encoder_keys` (CW, CCW usages), also carry a §4a TBL_ENCODER covering
    cluster encoder indices 0..3: a follower's encoder is placed from index 0 up
    when the coordinator owns none, so bind a span of indices so a detent types
    wherever it lands. Any layer."""
    if not c.coord or not c.follower:
        raise ValueError("hotplug needs coordinator keys and a follower key")
    if num_positions <= c.base:
        raise ValueError(f"--positions {num_positions} leaves no headroom above "
                         f"the coordinator's {c.base}")
    pos_usage = c.coord + [c.follower[0]] * (num_positions - c.base)
    used = [u for u in pos_usage if u] + list(encoder_keys or ())
    records, idx_of = build_key_behaviors(used)
    binding = [idx_of[u] if u else 0 for u in pos_usage]

    b = BlobBuilder()
    b.layer(num_layers=1, num_positions=num_positions)
    b.behaviors(records)
    b.bindings(binding)
    if encoder_keys:
        cw, ccw = encoder_keys
        b.encoders([{"index": i, "layer": ENC_ANY_LAYER,
                     "cw": idx_of[cw], "ccw": idx_of[ccw]} for i in range(4)])
    b.personality(0, ROLE_VALID | ROLE_COORD, FWD_PHYSICAL)
    # deliberately NO b.cluster(): the empty-map activation is the test
    return b.finalize(config_ver=config_ver)


def build_sides(c: Cluster, config_ver: int, role_flags: int = 0,
                cluster_mode: int | None = None,
                cluster_power: int | None = None) -> bytes:
    """§5.3 side-stable numbering: one whole-board blob for BOTH halves. Left
    (side 0) is `coord`, right (side 1) is the follower block; TBL_CLUSTER v2
    carries only the side map, so whoever coordinates places the other half at
    its side's base and offsets its own keys by its own. With no `role_flags`
    the election (or the build) picks the coordinator."""
    if not c.coord or not c.follower or len(c.follower) % c.rows:
        raise ValueError("sides needs left keys and right keys that fill its rows")
    if len(c.coord) > 255:
        raise ValueError("the left side is one row of at most 255 positions")
    pos_usage = c.coord + c.follower
    records, idx_of = build_key_behaviors([u for u in pos_usage if u])

    b = BlobBuilder()
    b.layer(num_layers=1, num_positions=len(pos_usage))
    b.behaviors(records)
    b.bindings([idx_of[u] if u else 0 for u in pos_usage])
    b.personality(0, role_flags, FWD_PHYSICAL, cluster_mode, cluster_power)
    # shortcut: sides carry no encoders or sliders; add counts when a bench half has them.
    b.cluster([], sides=[(0, 1, len(c.coord), 0, 0), (1, c.rows, c.cols, 0, 0)])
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


def key_list(text: str) -> list:
    """argparse type: comma-separated key names or usages; `-` = transparent."""
    try:
        return [0 if k == "-" else usage(k) for k in text.split(",") if k]
    except ValueError as e:
        raise argparse.ArgumentTypeError(str(e)) from None


def key_arg(text: str) -> int:
    """argparse type: one key name or usage."""
    try:
        return usage(text)
    except ValueError as e:
        raise argparse.ArgumentTypeError(str(e)) from None


def uid_arg(text: str) -> bytes:
    """argparse type: a hex UID (`0100aa55`)."""
    try:
        return bytes.fromhex(text)
    except ValueError:
        raise argparse.ArgumentTypeError(f"bad hex UID {text!r}") from None


def parse_args() -> argparse.Namespace:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out-coord", default="coord_modea.blob",
                    help="coordinator blob path")
    ap.add_argument("--out-follower", default=None,
                    help="also emit a follower mode-A blob at this path")
    ap.add_argument("--coord-keys", type=key_list, required=True,
                    help="the key each coordinator position types, in position "
                         "order, comma-separated (`-` = transparent). Take the "
                         "positions from the board's JSON keymap or "
                         "`control_cli.py get-layout`")
    ap.add_argument("--follower-keys", type=key_list, default=[usage("9")],
                    help="the key each follower position types (default: one "
                         "position, '9'). hotplug binds the first to all headroom")
    ap.add_argument("--follower-rows", type=int, default=1,
                    help="follower matrix rows; columns = keys / rows (default 1)")
    ap.add_argument("--follower-uid", type=uid_arg,
                    help="hex UID the follower advertises in its node-bus HELLO "
                         "(node_bus.c nb_send_hello). Needed except in hotplug")
    ap.add_argument("--config-ver", type=int, default=1,
                    help="§19 monotonic config_version (must exceed stored)")
    ap.add_argument("--mode", choices=["single", "layer-combo", "hotplug", "sides"],
                    default="single",
                    help="single: one-layer cross-node keymap. layer-combo: 2-layer "
                         "+ TBL_COMBO cross-node layer/combo proof. hotplug: NO "
                         "TBL_CLUSTER, headroom keymap — §N4c self-describing join "
                         "places the follower at runtime. sides: one whole-board "
                         "blob for both halves with a TBL_CLUSTER v2 side map "
                         "(left = coord keys, right = follower keys; §5.3)")
    ap.add_argument("--role", choices=["coordinator", "follower"], default=None,
                    help="sides: declare this node's role (applied at boot)")
    ap.add_argument("--cluster-mode", choices=["auto", "alone"], default=None,
                    help="sides: TBL_PERSONALITY cluster_mode byte (§5.4)")
    ap.add_argument("--cluster-power", choices=["auto", "follow", "own"], default=None,
                    help="sides: TBL_PERSONALITY cluster_power byte (§5.8)")
    ap.add_argument("--layer1-key", type=key_arg, default=usage("5"),
                    help="layer-combo: the coordinator's last position on layer 1")
    ap.add_argument("--combo-key", type=key_arg, default=usage("x"),
                    help="layer-combo: output of the cross-node combo")
    ap.add_argument("--positions", type=int, default=40,
                    help="hotplug: whole-cluster positions incl. headroom")
    ap.add_argument("--encoder-keys", type=key_list, default=None,
                    help="hotplug: also carry a §4a TBL_ENCODER, cluster encoders "
                         "0..3 -> CW,CCW (e.g. 4,5)")
    args = ap.parse_args()
    if args.mode not in ("hotplug", "sides") and args.follower_uid is None:
        ap.error(f"--mode {args.mode} needs --follower-uid")
    if args.encoder_keys is not None and len(args.encoder_keys) != 2:
        ap.error("--encoder-keys takes two keys: CW,CCW")
    return args


def build(args: argparse.Namespace) -> bytes:
    c = Cluster(coord=args.coord_keys, follower=args.follower_keys,
                follower_uid=args.follower_uid or b"", rows=args.follower_rows)
    if args.mode == "layer-combo":
        return build_layer_combo(c, args.layer1_key, args.combo_key,
                                 args.config_ver)
    if args.mode == "hotplug":
        enc = tuple(args.encoder_keys) if args.encoder_keys else None
        return build_hotplug(c, args.positions, args.config_ver, enc)
    if args.mode == "sides":
        role = {None: 0, "follower": ROLE_VALID,
                "coordinator": ROLE_VALID | ROLE_COORD}[args.role]
        mode = {None: None, "auto": 0, "alone": 1}[args.cluster_mode]
        power = {None: None, "auto": 0, "follow": 1, "own": 2}[args.cluster_power]
        return build_sides(c, args.config_ver, role, mode, power)
    return build_coordinator(c, args.config_ver)


def main() -> None:
    args = parse_args()
    try:
        coord = build(args)
    except ValueError as e:
        raise SystemExit(f"make_cluster_blob: {e}") from None
    info = verify(coord)
    with open(args.out_coord, "wb") as f:
        f.write(coord)
    base = len(args.coord_keys)
    print(f"coordinator blob: {args.out_coord}  ({len(coord)} B)  mode={args.mode}")
    print(f"  tables: {sorted(info['tables'])}  config_ver={info['config_ver']}")
    if args.mode == "hotplug":
        print(f"  NO TBL_CLUSTER; positions {base}..{args.positions - 1} free "
              "for runtime placement")
    elif args.mode == "sides":
        print(f"  side map: left 0..{base - 1}, right {base}.."
              f"{base + len(args.follower_keys) - 1}; push the same blob to both")
    else:
        print(f"  follower UID {args.follower_uid.hex()} -> position {base}")
    if args.mode == "layer-combo":
        print(f"  LAYER: hold follower pos {base} + press coord pos {base - 1} "
              f"-> 0x{args.layer1_key:02x} on L1")
        print(f"  COMBO: follower pos {base} + coord pos 0 -> 0x{args.combo_key:02x}")

    if args.out_follower:
        fol = build_follower(args.config_ver)
        verify(fol)
        with open(args.out_follower, "wb") as f:
            f.write(fol)
        print(f"follower blob:    {args.out_follower}  ({len(fol)} B) "
              f"[fwd_mode=PHYSICAL]")


if __name__ == "__main__":
    main()
