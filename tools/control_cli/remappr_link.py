# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
"""Remappr control transport and §19 auth session, shared by every host tool.

One copy of what control_cli.py, control_auth_cli.py and relay_auth_cli.py
each carried before:

- finding the vendor (usage page 0xFF52, legacy 0xFF00) control interface of a device,
- the legacy and universal (0xE2/UCH) request-response round-trips, with
  request-id matching, stale-frame skipping and §9.2 FRAG reassembly,
- the §19 control-auth session: X25519 + HKDF-SHA256 + AES-128-CCM, byte for
  byte the firmware's (lib/control_auth), and the sealed frame forms.

hidapi and cryptography are imported only when needed: a Linux host reads
/dev/hidraw directly, and plaintext verbs never touch the crypto.
"""

from __future__ import annotations

import os
import re
import select
import struct
import sys
import time
from dataclasses import dataclass, field

from remappr_proto import (
    CLUSTER_RELAY,
    CLUSTER_RELAY_REQ_OVERHEAD,
    CMD_GET_PERSONALITY_MAP,
    CONTROL_USAGE,
    CONTROL_USAGE_PAGE,
    CONTROL_USAGE_PAGE_LEGACY,
    EVENT_TAG,
    FRAG_INTER_TIMEOUT_MS,
    FRAG_REASSEMBLY_CAP,
    NS_CLUSTER,
    NS_COMMON,
    PERSONALITY_NAMES,
    RELAY_READ_RETRIES,
    RELAY_READ_TIMEOUT_MS,
    RELAY_RETRY_BACKOFF_S,
    REMAPPR_VID,
    REPORT_LEN,
    RESP_HDR_LEN,
    ROLE_DONGLE,
    ROLE_NAMES,
    SEALED_TAG,
    STATUS_ERR_STATE,
    STATUS_NAMES,
    UCH_FLAG_EVENT,
    UCH_FLAG_FRAG_FIRST,
    UCH_FLAG_FRAG_MORE,
    UCH_FLAG_RESP,
    UCH_LEN,
    UCH_REQUEST_ID_NONE,
    UCH_VERSION,
    UNIVERSAL_TAG,
    AuthError,
    ControlError,
    FragmentLost,
    StatusError,
    Timeout,
    parse_identity,
)

# §19 handshake verbs (COMMON) and their status.
CMD_CONTROL_AUTH_BEGIN = 0x60   # data: 32-byte device public key
CMD_CONTROL_AUTH_FINISH = 0x61  # arg: 32-byte host public key
STATUS_OK = 0
STATUS_ERR_AUTH = 8

# §19 crypto (lib/control_auth/control_auth.c).
AUTH_INFO = b"remappr-ctrl-auth session v1"
AUTH_PUB_LEN = 32
AUTH_TAG_LEN = 16
AUTH_CTR_LEN = 4
AUTH_KEY_LEN = 16
DIR_HOST_TO_DEVICE = 0
DIR_DEVICE_TO_HOST = 1

# Sealed request plaintext is padded so the ciphertext fills the fixed HID
# report: the device takes the cipher length from the zero-padded report.
SEAL_PLAIN_LEGACY = REPORT_LEN - 1 - AUTH_CTR_LEN - AUTH_TAG_LEN            # 43
SEAL_PLAIN_DIRECT = REPORT_LEN - 2 - AUTH_CTR_LEN - AUTH_TAG_LEN            # 42
SEAL_PLAIN_RELAY = REPORT_LEN - 2 - UCH_LEN - AUTH_CTR_LEN - AUTH_TAG_LEN   # 34

# Frames read while waiting for one reply before giving up (events and stale
# replies are skipped, not counted as the reply).
FRAME_SCAN = 64
LEGACY_TIMEOUT_MS = 1000
UNIVERSAL_TIMEOUT_MS = 1500

# Report descriptor openings: the Remappr usage pair (Usage Page + Usage), and
# the legacy page, trusted only on the dev VID (usb-ids plan §7.6).
CONTROL_DESC = bytes((0x06, CONTROL_USAGE_PAGE & 0xFF, CONTROL_USAGE_PAGE >> 8,
                      0x09, CONTROL_USAGE))
LEGACY_DESC = bytes((0x06, CONTROL_USAGE_PAGE_LEGACY & 0xFF, CONTROL_USAGE_PAGE_LEGACY >> 8))
FEATURE_ITEM = 0xB1      # report descriptor Feature main item (1-byte data)
IDENTITY_READ_LEN = 256  # a dongle's report grows with its nodes (REMAPPR_IDENTITY_MAX_LEN)
_HID_ID = re.compile(r"HID_ID=([0-9A-F]+):([0-9A-F]{8}):([0-9A-F]{8})")

# Where the persistent host identity lived before (world-readable, RAM tmpfs).
LEGACY_KEY_PATH = "/tmp/remappr_hil/host_id.key"


# ---- discovery -------------------------------------------------------------

@dataclass(frozen=True)
class ControlInterface:
    """One vendor control interface: where to open it, its USB ids, and the
    identity block it answered with (None on a legacy interface)."""
    path: str
    vid: int
    pid: int
    backend: str  # "hidraw" or "hidapi"
    identity: dict | None = field(default=None, compare=False, hash=False)


def _identity_of(raw) -> dict | None:
    """The identity in a Feature-report read: hosts put the report id (0)
    first, so try the block after it, then as-is."""
    data = bytes(raw or b"")
    return parse_identity(data[1:]) or parse_identity(data)


def _hidraw_feature(path: str) -> bytes:
    """GET_REPORT(Feature) on /dev/hidrawN: HIDIOCGFEATURE, report id 0. A
    read: nothing is written to the device."""
    import fcntl
    buf = bytearray(IDENTITY_READ_LEN + 1)
    req = (3 << 30) | (len(buf) << 16) | (ord("H") << 8) | 0x07  # _IOWR('H', 7, len)
    fd = os.open(path, os.O_RDWR)
    try:
        n = fcntl.ioctl(fd, req, buf)
    finally:
        os.close(fd)
    return bytes(buf[:n]) if isinstance(n, int) and n > 0 else bytes(buf)


def _accept(vid: int, desc: bytes | None, usage_page: int | None,
            read_feature) -> tuple[bool, dict | None]:
    """Whether an interface is a Remappr control interface, proven by reads
    only: the Remappr usage pair, a Feature report in the descriptor (when it
    is known), and an identity block that parses (magic, CRC). The legacy page
    is accepted on the dev VID only, where nothing else lives."""
    new = desc[:5] == CONTROL_DESC if desc is not None else usage_page == CONTROL_USAGE_PAGE
    if new:
        if desc is not None and FEATURE_ITEM not in desc:
            return False, None
        try:
            ident = _identity_of(read_feature())
        except (OSError, ValueError):
            return False, None
        return ident is not None, ident
    legacy = desc[:3] == LEGACY_DESC if desc is not None \
        else usage_page == CONTROL_USAGE_PAGE_LEGACY
    return legacy and vid == REMAPPR_VID, None


def _hidapi():
    try:
        import hid
    except ImportError:
        return None
    return hid


def _sysfs_hidraw_interfaces(vid: int | None) -> list[ControlInterface]:
    """Every /dev/hidrawN that is a Remappr control interface (_accept), of
    any VID or only @p vid (Linux)."""
    base = "/sys/class/hidraw"
    if not os.path.isdir(base):
        return []
    found = []
    for name in sorted(os.listdir(base)):
        dev = os.path.join(base, name, "device")
        try:
            with open(os.path.join(dev, "uevent")) as f:
                m = _HID_ID.search(f.read().upper())
            with open(os.path.join(dev, "report_descriptor"), "rb") as f:
                desc = f.read()
        except OSError:
            continue
        if m is None:
            continue
        dev_vid, path = int(m.group(2), 16), f"/dev/{name}"
        if vid is not None and dev_vid != vid:
            continue
        ok, ident = _accept(dev_vid, desc, None, lambda p=path: _hidraw_feature(p))
        if ok:
            found.append(ControlInterface(path, dev_vid, int(m.group(3), 16),
                                          "hidraw", ident))
    return found


def _hidapi_feature(hid, path) -> list[int]:
    dev = hid.device()
    dev.open_path(path)
    try:
        return dev.get_feature_report(0, IDENTITY_READ_LEN + 1)
    finally:
        dev.close()


def _hidapi_interfaces(vid: int | None) -> list[ControlInterface]:
    """Every Remappr control interface hidapi sees (_accept; hidapi gives the
    usage page, not the descriptor)."""
    hid = _hidapi()
    if hid is None:
        return []
    found = []
    for d in hid.enumerate(vid or 0, 0):
        ok, ident = _accept(d["vendor_id"], None, d.get("usage_page"),
                            lambda p=d["path"]: _hidapi_feature(hid, p))
        if ok:
            found.append(ControlInterface(d["path"], d["vendor_id"], d["product_id"],
                                          "hidapi", ident))
    return found


def list_control_interfaces(vid: int | None = None) -> list[ControlInterface]:
    """Every Remappr control interface, of any VID (or only @p vid), whatever
    its PID. hidraw first (some hidapi builds report usage page 0 for every
    interface)."""
    return _sysfs_hidraw_interfaces(vid) or _hidapi_interfaces(vid)


def find_control_path(vid: int | None, pid: int):
    """The hidapi path of @p vid:@p pid's control interface, or None."""
    for ci in _hidapi_interfaces(vid):
        if ci.pid == pid:
            return ci.path
    return None


def find_control_hidraw(vid: int | None, pid: int):
    """'/dev/hidrawN' of @p vid:@p pid's control interface, or None. Matches
    the PID too: a node and a dongle can share a VID."""
    for ci in _sysfs_hidraw_interfaces(vid):
        if ci.pid == pid:
            return ci.path
    return None


class RawHid:
    """Minimal /dev/hidraw backend with the hidapi device calls this module
    uses (write, read with a timeout, close)."""

    def __init__(self, path: str):
        self._fd = os.open(path, os.O_RDWR)

    def write(self, data: bytes) -> int:
        return os.write(self._fd, bytes(data))

    def read(self, size: int, timeout_ms: int = 1000) -> bytes:
        r, _, _ = select.select([self._fd], [], [], timeout_ms / 1000.0)
        if not r:
            return b""
        return os.read(self._fd, size)

    def close(self) -> None:
        os.close(self._fd)


def open_interface(ci: ControlInterface):
    if ci.backend == "hidraw":
        return RawHid(ci.path)
    hid = _hidapi()
    dev = hid.device()
    dev.open_path(ci.path)
    return dev


def _ids(vid: int | None, pid: int | None = None) -> str:
    v = "any VID" if vid is None else f"VID 0x{vid:04x}"
    return v if pid is None else f"{v}, PID 0x{pid:04x}"


def open_backend(vid: int | None, pid: int, hidraw: str | None = None):
    """Open the control interface with PID @p pid (of @p vid, or any VID), or
    the forced @p hidraw."""
    if hidraw:
        return RawHid(hidraw)
    for ci in list_control_interfaces(vid):
        if ci.pid == pid:
            return open_interface(ci)
    raise ControlError(
        f"no control interface (usage page 0x{CONTROL_USAGE_PAGE:04x}) on "
        f"{_ids(vid, pid)} — is it plugged in and running "
        "CONFIG_REMAPPR_CONTROL_USB? (try --hidraw /dev/hidrawN)")


@dataclass(frozen=True)
class Want:
    """Which device a command talks to: a role (the dongle) or a personality
    (keyboard, mouse, joystick); neither = any node."""
    label: str
    role: int | None = None
    personality: int | None = None

    def matches(self, role: int, personality: int) -> bool:
        if self.role is not None:
            return role == self.role
        if self.personality is not None:
            return role != ROLE_DONGLE and personality == self.personality
        return role != ROLE_DONGLE


WANT_DONGLE = Want("dongle", role=ROLE_DONGLE)
WANT_NODE = Want("node")


@dataclass(frozen=True)
class Found:
    ci: ControlInterface
    role: int | None
    personality: int | None

    def describe(self) -> str:
        if self.role is None:
            what = "no personality map"
        else:
            what = (f"{ROLE_NAMES.get(self.role, self.role)}/"
                    f"{PERSONALITY_NAMES.get(self.personality, self.personality)}")
        return f"{self.ci.path} (pid 0x{self.ci.pid:04x}, {what})"


PROBE_TIMEOUT_MS = 500


def probe_interface(ci: ControlInterface) -> Found:
    """Open @p ci and read its role + personality (COMMON.GET_PERSONALITY_MAP,
    target 0). A device that does not answer is listed with neither."""
    try:
        with Link(backend=open_interface(ci)) as link:
            status, pm = link.universal_request(NS_COMMON, CMD_GET_PERSONALITY_MAP,
                                                0, b"", PROBE_TIMEOUT_MS)
    except (ControlError, OSError):
        return Found(ci, None, None)
    if status != STATUS_OK or len(pm) < 2:
        return Found(ci, None, None)
    return Found(ci, pm[0], pm[1])


def pick_device(want: Want, vid: int | None = None, probe=probe_interface
                ) -> ControlInterface:
    """The one attached control interface that is @p want. VID and PID are the
    board maker's, so every Remappr interface (of @p vid when given) is asked
    who it is. With
    no match for "any node" and a single device attached, that device is
    used (info on a lone dongle). Several matches are an error: pick one with
    --pid or --hidraw."""
    found = [probe(ci) for ci in list_control_interfaces(vid)]
    if not found:
        raise ControlError(f"no Remappr control interface ({_ids(vid)}, usage "
                           f"page 0x{CONTROL_USAGE_PAGE:04x}) attached — plugged in? "
                           "udev permissions? CONFIG_REMAPPR_CONTROL_USB?")
    match = [f for f in found if f.role is not None and want.matches(f.role, f.personality)]
    if not match and want == WANT_NODE and len(found) == 1:
        match = found
    if len(match) == 1:
        return match[0].ci
    seen = "; ".join(f.describe() for f in found)
    if not match:
        raise ControlError(f"no {want.label} attached (found: {seen})")
    raise ControlError(f"several {want.label}s attached ({seen}): pick one with "
                       "--pid or --hidraw")


def open_link(want: Want, vid: int | None = None, pid: int | None = None,
              hidraw: str | None = None) -> Link:
    """A Link to the forced --hidraw / --pid interface, else to the device
    pick_device() finds for @p want."""
    if hidraw or pid is not None:
        return Link(vid, pid, hidraw)
    return Link(backend=open_interface(pick_device(want, vid)))


# ---- host identity (the §19 owner key) ---------------------------------------

def default_key_path() -> str:
    """$XDG_CONFIG_HOME/remappr/host_id.key (default ~/.config/remappr/...)."""
    base = os.environ.get("XDG_CONFIG_HOME") or os.path.join(
        os.path.expanduser("~"), ".config")
    return os.path.join(base, "remappr", "host_id.key")


def _read_private_key(path: str) -> bytes:
    if os.name == "posix":
        mode = os.stat(path).st_mode & 0o777
        if mode & 0o077:
            raise AuthError(
                f"{path} is readable by other users (mode {mode:03o}): anyone "
                f"who reads it can act as the device's owner. `chmod 600 {path}`, "
                "or delete it and rebind the device.")
    with open(path, "rb") as f:
        key = f.read()
    if len(key) != AUTH_PUB_LEN:
        raise AuthError(f"{path}: {len(key)} B, an X25519 key is {AUTH_PUB_LEN} B")
    return key


def _create_private_key(path: str) -> bytes:
    os.makedirs(os.path.dirname(path) or ".", mode=0o700, exist_ok=True)
    key = os.urandom(AUTH_PUB_LEN)  # X25519 clamps any 32 bytes into a key
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, "wb") as f:
        f.write(key)
    return key


def load_host_key(path: str | None = None) -> bytes:
    """The persistent host identity (32-byte X25519 private key), created with
    mode 0600 on first use. The device bonds to it on the first handshake
    (TOFU), so keep the file: a new key needs a rebind."""
    path = path or default_key_path()
    if os.path.exists(path):
        return _read_private_key(path)
    if path != LEGACY_KEY_PATH and os.path.exists(LEGACY_KEY_PATH):
        print(f"note: not using the old key {LEGACY_KEY_PATH} (world-readable, "
              f"lost on reboot); creating {path}. A device bonded to the old key "
              "needs a rebind, or pass --key with that file after `chmod 600`.",
              file=sys.stderr)
    return _create_private_key(path)


# ---- §19 session -------------------------------------------------------------

def _crypto():
    try:
        from cryptography.exceptions import InvalidTag
        from cryptography.hazmat.primitives.asymmetric.x25519 import (
            X25519PrivateKey,
            X25519PublicKey,
        )
        from cryptography.hazmat.primitives.ciphers.aead import AESCCM
        from cryptography.hazmat.primitives.hashes import SHA256
        from cryptography.hazmat.primitives.kdf.hkdf import HKDF
    except ImportError as e:
        raise ControlError("sealed (§19) verbs need `cryptography` "
                           "(pip install cryptography)") from e
    return InvalidTag, X25519PrivateKey, X25519PublicKey, AESCCM, SHA256, HKDF


def _nonce(direction: int, ctr: int) -> bytes:
    return bytes([direction]) + struct.pack("<I", ctr) + b"\x00" * 8


class Session:
    """One §19 session: the host identity, the derived AES-128-CCM key and
    both direction counters. The device's reply counter must strictly rise
    within the session; a reply at or below the last one is a replay."""

    def __init__(self, private_key: bytes):
        (self._invalid_tag, priv_cls, self._pub_cls, self._ccm, self._sha,
         self._hkdf) = _crypto()
        self._priv = priv_cls.from_private_bytes(private_key)
        self.host_pub = self._priv.public_key().public_bytes_raw()
        self.key: bytes | None = None
        self.tx = 0
        self.rx_last = -1

    def derive(self, dev_pub: bytes) -> None:
        """ECDH with the device's BEGIN key; resets both counters."""
        shared = self._priv.exchange(self._pub_cls.from_public_bytes(dev_pub))
        self.key = self._hkdf(algorithm=self._sha(), length=AUTH_KEY_LEN,
                              salt=dev_pub + self.host_pub,
                              info=AUTH_INFO).derive(shared)
        self.tx = 0
        self.rx_last = -1

    def _aead(self):
        if self.key is None:
            raise AuthError("no §19 session (handshake first)")
        return self._ccm(self.key, tag_length=AUTH_TAG_LEN)

    def seal(self, plain: bytes, plain_len: int) -> bytes:
        """Envelope ctr | ciphertext | tag of @p plain zero-padded to
        @p plain_len."""
        if len(plain) > plain_len:
            raise ControlError(f"sealed frame {len(plain)} B > {plain_len} B room")
        aead = self._aead()
        ctr = self.tx
        self.tx += 1
        aad = struct.pack("<I", ctr)
        return aad + aead.encrypt(_nonce(DIR_HOST_TO_DEVICE, ctr),
                                  plain.ljust(plain_len, b"\x00"), aad)

    def open(self, env: bytes, min_len: int) -> bytes:
        """Authenticate and decrypt a reply envelope read from a zero-padded
        report. The real ciphertext length is not on the wire, so try each
        length from @p min_len up: only the true one passes the tag."""
        aead = self._aead()
        if len(env) < AUTH_CTR_LEN + min_len + AUTH_TAG_LEN:
            raise AuthError(f"sealed reply too short ({len(env)} B)")
        ctr = struct.unpack_from("<I", env)[0]
        if ctr <= self.rx_last:
            raise AuthError(f"replayed sealed reply (counter {ctr}, last {self.rx_last})")
        nonce, aad = _nonce(DIR_DEVICE_TO_HOST, ctr), env[:AUTH_CTR_LEN]
        body = env[AUTH_CTR_LEN:]
        for n in range(min_len, len(body) - AUTH_TAG_LEN + 1):
            try:
                plain = aead.decrypt(nonce, body[:n + AUTH_TAG_LEN], aad)
            except self._invalid_tag:
                continue
            self.rx_last = ctr
            return plain
        raise AuthError("sealed reply does not authenticate (wrong session key?)")


# ---- the link ----------------------------------------------------------------

def _inner(body: bytes) -> tuple[int, bytes]:
    """(status, data) of an inner response."""
    if len(body) < RESP_HDR_LEN:
        raise ControlError(f"short inner response ({len(body)} B)")
    _c, _s, status, _p, dlen = struct.unpack("<BBBBH", body[:RESP_HDR_LEN])
    return status, body[RESP_HDR_LEN:RESP_HDR_LEN + dlen]


def status_name(status: int) -> str:
    return STATUS_NAMES.get(status, str(status))


class Link:
    """One open control interface: legacy, universal and sealed round-trips."""

    def __init__(self, vid: int | None = None, pid: int | None = None,
                 hidraw: str | None = None, *, backend=None):
        self._dev = backend if backend is not None else open_backend(vid, pid, hidraw)
        self._seq = 0
        self._rid = 0  # UCH request_id (universal frames)
        self.session: Session | None = None
        self.session_target = 0
        # §7.3: reach this cluster short-id through the attached node's
        # CLUSTER.RELAY (plaintext reads; a member refuses plaintext writes).
        self.via_member: int | None = None

    def close(self) -> None:
        self._dev.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    # -- framing --
    def _next_seq(self) -> int:
        self._seq = (self._seq + 1) & 0xFF
        return self._seq

    def _next_rid(self) -> int:
        self._rid = (self._rid + 1) % UCH_REQUEST_ID_NONE  # 0..0xFE
        return self._rid

    def _write(self, frame: bytes) -> None:
        if len(frame) > REPORT_LEN:
            raise ControlError(f"frame {len(frame)} B exceeds report {REPORT_LEN} B")
        # Report ID 0 first: the descriptor has none.
        self._dev.write(b"\x00" + frame.ljust(REPORT_LEN, b"\x00"))

    def read_report(self, timeout_ms: int = 1000) -> bytes:
        """One raw HID report (response or event), or b'' on timeout."""
        return bytes(self._dev.read(REPORT_LEN, timeout_ms=timeout_ms))

    # -- legacy (flat) --
    def request(self, cmd: int, arg: bytes = b"") -> tuple[int, bytes]:
        """One legacy command -> (status, data). Events and late replies to an
        earlier request (another cmd/seq) are skipped, not fatal."""
        seq = self._next_seq()
        self._write(struct.pack("<BBH", cmd, seq, len(arg)) + arg)
        for _ in range(FRAME_SCAN):
            resp = self.read_report(LEGACY_TIMEOUT_MS)
            if not resp:
                raise Timeout(f"no response to cmd 0x{cmd:02x} (timeout)")
            if resp[0] in (EVENT_TAG, UNIVERSAL_TAG) or len(resp) < RESP_HDR_LEN:
                continue
            if resp[0] != cmd or resp[1] != seq:
                continue  # a stale reply to a request that timed out earlier
            return _inner(resp)
        raise Timeout(f"no reply among {FRAME_SCAN} frames for cmd 0x{cmd:02x}")

    def expect_ok(self, cmd: int, arg: bytes = b"") -> bytes:
        status, data = self.request(cmd, arg)
        if status != STATUS_OK:
            raise StatusError(f"cmd 0x{cmd:02x} -> {status_name(status)}", status)
        return data

    # -- universal (0xE2/UCH) --
    def _uch(self, ns: int, rid: int, target: int) -> bytes:
        return struct.pack("<BBBBHH", UCH_VERSION, ns, 0, rid, target, 0)

    def universal_request(self, ns: int, cmd: int, target: int = 0,
                          arg: bytes = b"", timeout_ms: int = UNIVERSAL_TIMEOUT_MS
                          ) -> tuple[int, bytes]:
        """One plaintext universal request -> (inner status, inner data). The
        dongle serves target 0 itself and relays target != 0 to that node."""
        inner = struct.pack("<BBH", cmd, self._next_seq(), len(arg)) + arg
        if self.via_member is not None:
            return self._relayed_request(ns, cmd, target, inner, timeout_ms)
        rid = self._next_rid()
        self._write(bytes([UNIVERSAL_TAG]) + self._uch(ns, rid, target) + inner)
        return _inner(self._read_universal_reply(ns, cmd, target, timeout_ms))

    def _relayed_request(self, ns: int, cmd: int, target: int, inner: bytes,
                         timeout_ms: int) -> tuple[int, bytes]:
        """§7.3/§7.4: nest the frame for member self.via_member in a
        CLUSTER.RELAY to the attached node (@p target: 0, or its dongle pipe).
        Each CLUSTER.RELAY reply carries one member reply frame; a fragmented
        member reply arrives as several, reassembled here."""
        member_rid = self._next_rid()
        member = (bytes([UNIVERSAL_TAG]) + self._uch(ns, member_rid, self.via_member) +
                  inner)
        if len(member) > REPORT_LEN - CLUSTER_RELAY_REQ_OVERHEAD:
            raise ControlError(f"frame {len(member)} B too big to relay "
                               f"(max {REPORT_LEN - CLUSTER_RELAY_REQ_OVERHEAD} B)")
        rid = self._next_rid()
        outer = struct.pack("<BBH", CLUSTER_RELAY, self._next_seq(), len(member)) + member
        self._write(bytes([UNIVERSAL_TAG]) + self._uch(NS_CLUSTER, rid, target) + outer)
        chain = _FragChain()
        for _ in range(4 * FRAME_SCAN):
            status, frame = _inner(self._read_universal_reply(NS_CLUSTER, CLUSTER_RELAY,
                                                              target, timeout_ms))
            if status != STATUS_OK:
                return status, b""
            got = _universal_frame(frame, member_rid)
            if got is None:
                raise ControlError("relay reply is not the member's reply")
            done = chain.add(*got)
            if done is not None:
                return _inner(done)
        raise Timeout(f"no complete member reply for ns 0x{ns:02x} cmd 0x{cmd:02x}")

    def _read_universal_reply(self, ns: int, cmd: int, target: int,
                              timeout_ms: int) -> bytes:
        """The (reassembled) inner response to request self._rid. A §9.2 FRAG
        chain concatenates each fragment's post-UCH bytes until FRAG_MORE
        clears; the per-fragment sequence in the UCH reserved word (index, count;
        count 0 = a device without it) exposes a dropped fragment."""
        chain = _FragChain()
        read_to = timeout_ms
        for _ in range(4 * FRAME_SCAN):
            resp = self.read_report(read_to)
            if not resp:
                what = "next fragment" if chain.active else "reply"
                raise Timeout(f"no {what} to ns 0x{ns:02x} cmd 0x{cmd:02x} "
                              f"target {target} (timeout)")
            frame = _universal_frame(resp, self._rid)
            if frame is None:
                continue
            flags, rsvd, chunk = frame
            if os.environ.get("REMAPPR_DBG_FRAMES"):
                sys.stderr.write(f"    frame rid={self._rid} flags=0x{flags:02x} "
                                 f"seq={rsvd & 0xFF}/{rsvd >> 8} chunk={len(chunk)}B\n")
            done = chain.add(flags, rsvd, chunk)
            if done is not None:
                return done
            read_to = max(timeout_ms, FRAG_INTER_TIMEOUT_MS)
        raise Timeout(f"no reply among the frames for ns 0x{ns:02x} cmd 0x{cmd:02x}")

    def universal_ok(self, ns: int, cmd: int, target: int = 0,
                     arg: bytes = b"", retries: int = 0) -> bytes:
        """A universal request that must answer OK -> its data. @p retries
        re-issues it on the transient relay ERR_STATE, a timeout or a lost
        fragment: only for idempotent reads, never a mutation. A relayed read
        with retries fast-fails at RELAY_READ_TIMEOUT_MS instead of waiting the
        dongle's 1 s ERR_STATE; the late reply is dropped by request id."""
        to_ms = RELAY_READ_TIMEOUT_MS if (target and retries > 0) else UNIVERSAL_TIMEOUT_MS
        for attempt in range(retries + 1):
            last = attempt == retries
            try:
                status, data = self.universal_request(ns, cmd, target, arg, to_ms)
            except Timeout:
                if last:
                    raise
                time.sleep(RELAY_RETRY_BACKOFF_S)
                continue
            if status == STATUS_OK:
                return data
            if status != STATUS_ERR_STATE or last:
                raise StatusError(f"ns 0x{ns:02x} cmd 0x{cmd:02x} target {target} "
                                  f"-> {status_name(status)}", status)
            time.sleep(RELAY_RETRY_BACKOFF_S)
        raise ControlError("unreachable")

    def read(self, ns: int, cmd: int, target: int = 0, arg: bytes = b"") -> bytes:
        """An idempotent read: retried when relayed (target != 0)."""
        return self.universal_ok(ns, cmd, target, arg,
                                 retries=RELAY_READ_RETRIES if target else 0)

    def mutate(self, ns: int, cmd: int, target: int = 0, arg: bytes = b"") -> bytes:
        """A mutation: sent once, never retried (it may already have run).
        Sealed when a §19 session to @p target is up, else plaintext (a node
        with auth on then answers ERR_AUTH)."""
        if self.session is not None and self.session_target == target:
            return self.sealed_ok(ns, cmd, target, arg)
        return self.universal_ok(ns, cmd, target, arg)

    # -- §19 auth --
    def handshake(self, session: Session, target: int = 0, retries: int = 0) -> None:
        """AUTH_BEGIN + AUTH_FINISH in plaintext universal frames (direct or
        relayed); afterwards mutate() to @p target is sealed. @p retries
        re-runs the whole BEGIN + FINISH pair on a timeout, a lost fragment or
        the relay's ERR_STATE. FINISH is never re-sent alone: when its reply
        is lost the node may already have committed it, and with no pending
        key left a bare FINISH only earns ERR_STATE. A fresh BEGIN is a rekey
        the node always takes."""
        to_ms = RELAY_READ_TIMEOUT_MS if (target and retries > 0) else UNIVERSAL_TIMEOUT_MS
        for attempt in range(retries + 1):
            try:
                self._handshake_pair(session, target, to_ms)
                break
            except (Timeout, StatusError) as e:
                if attempt == retries or not _transient(e):
                    raise
                time.sleep(RELAY_RETRY_BACKOFF_S)
        self.session, self.session_target = session, target

    def _handshake_pair(self, session: Session, target: int, to_ms: int) -> None:
        """One BEGIN and one FINISH, each sent once."""
        st, dev_pub = self.universal_request(NS_COMMON, CMD_CONTROL_AUTH_BEGIN, target,
                                             b"", to_ms)
        _check_status(st, "AUTH_BEGIN", target)
        if len(dev_pub) < AUTH_PUB_LEN:
            raise AuthError(f"AUTH_BEGIN reply too short ({len(dev_pub)} B)")
        session.derive(dev_pub[:AUTH_PUB_LEN])
        st, _ = self.universal_request(NS_COMMON, CMD_CONTROL_AUTH_FINISH, target,
                                       session.host_pub, to_ms)
        try:
            _check_status(st, "AUTH_FINISH", target)
        except StatusError as e:
            raise _finish_error(e) from e

    def handshake_legacy(self, session: Session) -> None:
        """The same handshake in legacy frames (direct attach only)."""
        dev_pub = self.expect_ok(CMD_CONTROL_AUTH_BEGIN)
        if len(dev_pub) < AUTH_PUB_LEN:
            raise AuthError(f"AUTH_BEGIN reply too short ({len(dev_pub)} B)")
        session.derive(dev_pub[:AUTH_PUB_LEN])
        try:
            self.expect_ok(CMD_CONTROL_AUTH_FINISH, session.host_pub)
        except StatusError as e:
            raise _finish_error(e) from e
        self.session, self.session_target = session, 0

    def _need_session(self) -> Session:
        if self.session is None:
            raise AuthError("no §19 session (handshake first)")
        return self.session

    def sealed_legacy(self, cmd: int, arg: bytes = b"") -> tuple[int, bytes]:
        """Legacy sealed [0xE1][envelope] -> (status, data)."""
        s = self._need_session()
        seq = self._next_seq()
        inner = struct.pack("<BBH", cmd, seq, len(arg)) + arg
        self._write(bytes([SEALED_TAG]) + s.seal(inner, SEAL_PLAIN_LEGACY))
        for _ in range(FRAME_SCAN):
            resp = self.read_report(LEGACY_TIMEOUT_MS)
            if not resp:
                raise Timeout(f"no sealed reply to cmd 0x{cmd:02x} (timeout)")
            if resp[0] == SEALED_TAG:
                plain = s.open(resp[1:], RESP_HDR_LEN)
                if plain[0] == cmd and plain[1] == seq:
                    return _inner(plain)
                continue  # an authentic reply to an earlier request
            bare = _bare_status(resp)
            if bare is not None:
                return bare, b""
        raise Timeout(f"no sealed reply among {FRAME_SCAN} frames")

    def sealed_universal(self, ns: int, cmd: int, target: int = 0,
                         arg: bytes = b"") -> tuple[int, bytes, bool]:
        """A sealed universal request -> (status, data, completed). Direct
        (target 0): [0xE2][0xE1][env]; relayed: [0xE2][UCH][0xE1][env] with the
        cleartext UCH equal to the sealed one (§6.3). `completed` is False when
        the reply is a plaintext error (no session on the node, or the dongle's
        relay timeout), True when a sealed reply came back."""
        s = self._need_session()
        rid = self._next_rid()
        uch = self._uch(ns, rid, target)
        inner = struct.pack("<BBH", cmd, self._next_seq(), len(arg)) + arg
        if target:
            frame = (bytes([UNIVERSAL_TAG]) + uch + bytes([SEALED_TAG]) +
                     s.seal(uch + inner, SEAL_PLAIN_RELAY))
        else:
            frame = bytes([UNIVERSAL_TAG, SEALED_TAG]) + s.seal(uch + inner,
                                                                SEAL_PLAIN_DIRECT)
        self._write(frame)
        for _ in range(FRAME_SCAN):
            resp = self.read_report(UNIVERSAL_TIMEOUT_MS)
            if not resp:
                raise Timeout(f"no sealed reply to ns 0x{ns:02x} cmd 0x{cmd:02x} "
                              f"target {target} (timeout)")
            got = self._sealed_universal_reply(resp, rid)
            if got is not None:
                return got
        raise Timeout(f"no sealed reply among {FRAME_SCAN} frames")

    def _sealed_universal_reply(self, resp: bytes, rid: int):
        """(status, data, completed) if @p resp answers request @p rid, else
        None (an event or a stale frame)."""
        s = self.session
        if resp[0] != UNIVERSAL_TAG:
            st = _bare_status(resp)  # direct: no session / tamper -> bare ERR_AUTH
            return None if st is None else (st, b"", False)
        if resp[1] == SEALED_TAG:  # direct sealed reply: the rid is inside
            plain = s.open(resp[2:], UCH_LEN + RESP_HDR_LEN)
            if plain[3] != rid:
                return None
            return (*_inner(plain[UCH_LEN:]), True)
        frame = _universal_frame(resp, rid)
        if frame is None:
            return None
        _flags, _rsvd, body = frame
        if body[:1] != bytes([SEALED_TAG]):
            return (*_inner(body), False)  # relay timeout / no session: plaintext
        plain = s.open(body[1:], UCH_LEN + RESP_HDR_LEN)
        if plain[:UCH_LEN] != resp[1:1 + UCH_LEN]:
            raise AuthError("sealed reply UCH does not match its cleartext UCH")
        return (*_inner(plain[UCH_LEN:]), True)

    def sealed_ok(self, ns: int, cmd: int, target: int = 0, arg: bytes = b"") -> bytes:
        if self.via_member is not None:
            # shortcut: sealed frames are not nested yet; the app's client does
            # it. Add here when a bench node runs with auth on.
            raise ControlError("--via-member carries plaintext reads only here")
        status, data, _ = self.sealed_universal(ns, cmd, target, arg)
        if status != STATUS_OK:
            raise StatusError(f"sealed ns 0x{ns:02x} cmd 0x{cmd:02x} target {target} "
                              f"-> {status_name(status)}", status)
        return data


def _check_status(status: int, verb: str, target: int) -> None:
    if status != STATUS_OK:
        raise StatusError(f"{verb} target {target} -> {status_name(status)}", status)


def _transient(e: ControlError) -> bool:
    """A failure a handshake retry can clear: no reply, or the relay's
    ERR_STATE (node busy or the round-trip timed out in the dongle)."""
    return isinstance(e, Timeout) or getattr(e, "status", None) == STATUS_ERR_STATE


def _finish_error(e: StatusError) -> ControlError:
    if e.status != STATUS_ERR_AUTH:
        return e
    return AuthError("AUTH_FINISH refused: the device is bonded to another host key. "
                     "Use that key (--key), or open the rebind window (power-cycle "
                     "holding the safe-boot button) or erase its settings.")


def _bare_status(resp: bytes) -> int | None:
    """The status of a bare 6-byte error header (cmd 0, seq 0) the device
    sends where it has no trusted cmd/seq to echo, else None."""
    if len(resp) >= RESP_HDR_LEN and resp[0] == 0 and resp[1] == 0 and resp[2]:
        return resp[2]
    return None


def _universal_frame(resp: bytes, rid: int):
    """(flags, reserved, post-UCH bytes) of a universal response to @p rid,
    or None for anything else (an event, a reply to another request)."""
    if len(resp) < 1 + UCH_LEN or resp[0] != UNIVERSAL_TAG or resp[1] == SEALED_TAG:
        return None
    _v, _ns, flags, r_rid, _t, rsvd = struct.unpack("<BBBBHH", resp[1:1 + UCH_LEN])
    if flags & UCH_FLAG_EVENT or r_rid != rid:
        return None
    if not flags & UCH_FLAG_RESP:
        raise ControlError("reply missing RESP flag")
    return flags, rsvd, resp[1 + UCH_LEN:]


class _FragChain:
    """§9.2 reassembly of one reply. add() returns the whole inner response
    once it is complete, else None."""

    def __init__(self):
        self.active = False
        self.buf = bytearray()
        self.next_idx = 0
        self.count = 0  # captured on FRAG_FIRST; 0 = a device without the seq

    def add(self, flags: int, rsvd: int, chunk: bytes) -> bytes | None:
        idx, cnt = rsvd & 0xFF, rsvd >> 8
        framed = flags & (UCH_FLAG_FRAG_FIRST | UCH_FLAG_FRAG_MORE)
        if not self.active and not framed:
            # A single-frame reply. The last fragment of a chain carries no
            # FRAG flag either, hence the `not active` guard.
            if cnt > 0 and idx != 0:
                raise FragmentLost(f"FRAG chain start lost (got fragment {idx} of {cnt})")
            return _whole(chunk)
        if flags & UCH_FLAG_FRAG_FIRST:
            self.active, self.buf, self.next_idx, self.count = True, bytearray(), 0, cnt
        elif not self.active:
            return None  # a stray FRAG_MORE with no FIRST
        if self.count:
            if idx != self.next_idx:
                raise FragmentLost(f"FRAG gap: expected fragment {self.next_idx}, "
                                   f"got {idx} of {self.count}")
            self.next_idx += 1
        self.buf += chunk
        if len(self.buf) > FRAG_REASSEMBLY_CAP:
            raise ControlError(f"FRAG chain exceeds {FRAG_REASSEMBLY_CAP} B reassembly cap")
        if flags & UCH_FLAG_FRAG_MORE:
            return None
        if self.count and self.next_idx != self.count:
            raise FragmentLost(f"FRAG chain ended early: {self.next_idx} of "
                               f"{self.count} fragments")
        return _whole(bytes(self.buf))


def _whole(body: bytes) -> bytes:
    if len(body) < RESP_HDR_LEN:
        raise ControlError(f"short inner response ({len(body)} B)")
    return body
