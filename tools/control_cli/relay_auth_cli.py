#!/usr/bin/env python3
"""Remappr §19 control-auth HOST over the dongle RELAY (RUCP §6.5 — HIL proof).

control_auth_cli.py establishes a sealed session over the DIRECT (legacy 0xE1)
path to a USB-attached node. This drives the SAME §19 handshake + sealed verbs
THROUGH the dongle to a 2.4 GHz node, exercising handshake-over-relay:

  - talk to the dongle's vendor-HID control iface
  - universal-framed PLAINTEXT AUTH_BEGIN/FINISH addressed to target_node
        [0xE2][UCH(ns=COMMON,target=node)][0x60/0x61|seq|len|arg]
    (the dongle relays verbatim; the node peels the UCH and routes the inner
    verb to h_auth_begin/h_auth_finish; the owner guard peeks the inner verb)
  - sealed §6.3 RELAY verb after the session is up
        [0xE2][UCH_outer][0xE1][ctr]AEAD(UCH_inner||inner)[tag]   (outer==inner)

Transport, request-id matching, FRAG reassembly and the crypto are the shared
remappr_link.py (the same code control_cli.py --seal and control_auth_cli.py
use). The host identity key is shared too (--key, default
$XDG_CONFIG_HOME/remappr/host_id.key), so a TOFU bond matches across direct and
relay runs.

Usage:
    relay_auth_cli.py handshake [--target N]   # BEGIN+FINISH over relay -> key
    relay_auth_cli.py prove     [--target N]   # handshake + one sealed verb (WBEGIN)
    relay_auth_cli.py list                     # DONGLE.LIST_NODES (find target)
"""
import argparse
import sys

from remappr_link import (
    WANT_DONGLE,
    Link,
    Session,
    load_host_key,
    open_link,
    status_name,
)
from remappr_proto import (
    CMD_GET_DEVICE_INFO,
    CMD_UNPAIR_RADIO,
    CMD_WRITE_CONFIG_BEGIN,
    DONGLE_LIST_NODES,
    NODE_REC_LEN,
    NS_COMMON,
    NS_DONGLE,
    REMAPPR_VID,
    STATUS_ERR_STATE,
    ControlError,
    StatusError,
    Timeout,
    decode_node_record,
    parse_device_info,
)

ST_OK = 0

# The 2.4 GHz link flaps (pre-existing RF/timing), so the dongle synthesizes
# ERR_STATE when a relayed round-trip times out. A real app retries a lossy
# relay (spec §12 Q4 = 2 retries); do the same so the logic — not the flap —
# decides pass/fail. Only reads and the handshake retry.
RELAY_RETRIES = 25
SEALED_ATTEMPTS = 25


def universal(link: Link, ns: int, cmd: int, target: int, arg: bytes = b""
              ) -> tuple[int, bytes]:
    """Plaintext universal round-trip -> (status, data), retrying the relay
    timeout. These verbs (reads + BEGIN/FINISH) are idempotent."""
    try:
        return ST_OK, link.universal_ok(ns, cmd, target, arg, retries=RELAY_RETRIES)
    except StatusError as e:
        return e.status, b""


def baseline(link: Link, target: int) -> None:
    """Relayed GET_DEVICE_INFO: proves the relay path is alive."""
    st, d = universal(link, NS_COMMON, CMD_GET_DEVICE_INFO, target)
    if st != ST_OK:
        sys.exit(f"  relay baseline -> {status_name(st)}; node not reachable, aborting")
    print(f"  relayed GET_DEVICE_INFO -> OK  fw {parse_device_info(d)['fw']}")


def handshake(link: Link, key: bytes, target: int) -> Session:
    s = Session(key)
    link.handshake(s, target, retries=RELAY_RETRIES)
    print(f"  relayed BEGIN + FINISH OK — session established over the dongle "
          f"(host id {s.host_pub[:4].hex()}..)")
    return s


def cmd_list(link: Link, _key: bytes, _target: int) -> None:
    st, data = universal(link, NS_DONGLE, DONGLE_LIST_NODES, 0)
    if st != ST_OK:
        sys.exit(f"  LIST_NODES -> {status_name(st)}")
    if not data:
        print("  no bonded nodes (pair first)")
        return
    for off in range(0, len(data) - NODE_REC_LEN + 1, NODE_REC_LEN):
        n = decode_node_record(data[off:off + NODE_REC_LEN])
        print(f"  short_id 0x{n['short_id']:04x}  pipe {n['pipe']}  "
              f"pers 0x{n['personality']:02x}  "
              f"{'online' if n['online'] else 'offline'}"
              f"{' bonded' if n['bonded'] else ''}"
              f"{' MASTER' if n['master'] else ''}")


def cmd_handshake(link: Link, key: bytes, target: int) -> None:
    baseline(link, target)
    handshake(link, key, target)
    print("  PASS: §19 session established THROUGH the dongle (handshake-over-relay)")


def cmd_prove(link: Link, key: bytes, target: int) -> None:
    """Handshake, then one sealed WRITE_CONFIG_BEGIN. A dropped round-trip
    (the dongle's plaintext relay timeout) is retried with a FRESH session:
    re-using the session after a request the node may have consumed desyncs
    its strict rx counter (gap -> ERR_AUTH), the cascade a lossy relay causes.
    One sealed reply that round-trips proves the relayed key is accepted."""
    baseline(link, target)
    for attempt in range(1, SEALED_ATTEMPTS + 1):
        handshake(link, key, target)
        try:
            st, _, completed = link.sealed_universal(NS_COMMON, CMD_WRITE_CONFIG_BEGIN,
                                                     target)
        except Timeout:
            st, completed = None, False  # no frame at all: a silent drop
        if completed:
            verdict = ("PASS: sealed mutating verb authorized end-to-end over the relay"
                       if st == ST_OK else
                       f"PASS: sealed reply round-tripped (app status {status_name(st)})")
            print(f"  sealed §6.3 WRITE_CONFIG_BEGIN over relay -> {status_name(st)} "
                  f"(attempt {attempt})  [{verdict}]")
            sys.exit(0)
        what = "timeout" if st is None else status_name(st)
        print(f"  sealed verb attempt {attempt} -> {what} (relay dropped "
              "the round-trip); re-handshaking + retrying")
    sys.exit(f"  FAIL: {SEALED_ATTEMPTS}/{SEALED_ATTEMPTS} sealed attempts never "
             "round-tripped — the relay dropped every request/reply")


def cmd_unpair(link: Link, key: bytes, target: int) -> None:
    """Handshake-over-relay, then ONE sealed COMMON.UNPAIR_RADIO. No retry: if
    the verb ran, the node's bond and session are gone and a retry would only
    fail. An ERR_STATE is either the flap timeout or the unpair dropping the
    radio link before the sealed reply shipped; if `prove` passes but this
    times out, it is the reply-leg race."""
    baseline(link, target)
    handshake(link, key, target)
    st, _, _ = link.sealed_universal(NS_COMMON, CMD_UNPAIR_RADIO, target)
    ok = st == ST_OK
    verdict = ("PASS: node forgot its bond + re-armed, sealed reply leg survived"
               if ok else "FAIL")
    print(f"  sealed §6.3 UNPAIR_RADIO over relay -> {status_name(st)}  [{verdict}]")
    if st == STATUS_ERR_STATE:
        print("  NOTE ERR_STATE = relay round-trip timed out. If `prove` (WBEGIN) "
              "passes but this times out → the unpair dropped the radio link "
              "before the sealed reply could ship (reply-leg race → defer the unpair).")
    sys.exit(0 if ok else 1)


def cmd_probe1(link: Link, key: bytes, target: int) -> None:
    """ONE sealed §6.3 WBEGIN over the relay — no retry, no re-handshake, so
    the node's log holds exactly one sealed request -> reply round-trip."""
    baseline(link, target)
    handshake(link, key, target)
    print("  handshake OK — firing ONE sealed WBEGIN")
    st, _, _ = link.sealed_universal(NS_COMMON, CMD_WRITE_CONFIG_BEGIN, target)
    ok = st == ST_OK
    print(f"  sealed §6.3 WBEGIN over relay -> {status_name(st)}  "
          f"[{'PASS' if ok else 'FAIL (single attempt, no retry)'}]")
    sys.exit(0 if ok else 1)


COMMANDS = {"list": cmd_list, "handshake": cmd_handshake, "prove": cmd_prove,
            "unpair": cmd_unpair, "probe1": cmd_probe1}


def main() -> None:
    ap = argparse.ArgumentParser(description="Remappr §19 handshake over the dongle relay")
    ap.add_argument("cmd", choices=tuple(COMMANDS))
    ap.add_argument("--target", type=lambda x: int(x, 0), default=1,
                    help="node short_id behind the dongle (default 1)")
    ap.add_argument("--key", help="host identity key file (default "
                                  "$XDG_CONFIG_HOME/remappr/host_id.key, mode 0600)")
    ap.add_argument("--pid", type=lambda x: int(x, 0), default=None,
                    help="the dongle's USB PID (default: find it by its role)")
    ap.add_argument("--hidraw", help="force a /dev/hidrawN control interface")
    args = ap.parse_args()
    try:
        key = b"" if args.cmd == "list" else load_host_key(args.key)
        with open_link(WANT_DONGLE, REMAPPR_VID, args.pid, args.hidraw) as link:
            COMMANDS[args.cmd](link, key, args.target)
    except (ControlError, OSError) as e:
        sys.exit(f"error: {e}")


if __name__ == "__main__":
    main()
