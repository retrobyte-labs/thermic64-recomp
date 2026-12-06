#!/usr/bin/env python3
"""
Thermic64: Recompiled - Internet Online Multiplayer UDP Relay & Signaling Server.

Zero external dependencies (Python 3.8+ standard library only).
Supports 6-character lobby codes (unambiguous alphabet: A-Z without I/O, 2-9)
so players behind home routers, CGNAT, or Steam Deck can play over the Internet
without any port forwarding.

Protocol (big-endian or little-endian fixed header, 8 bytes):
  magic[4] = b"PW64"
  version  = u8 (1)
  pkt_type = u8
  flags    = u8
  reserved = u8

Packet types:
  0x01 PKT_CREATE      C->S : [hdr] (optional: [code6] if requested_code != 0)
  0x02 PKT_CREATED     S->C : [hdr] [code6] [role=1] [pad]
  0x03 PKT_JOIN        C->S : [hdr] [code6]
  0x04 PKT_MATCHED     S->C : [hdr] [code6] [role: 1=host,2=guest] [peer_connected=1] [peer_ipv4:4] [peer_port:u16_le]
  0x05 PKT_LEAVE       C->S : [hdr] [code6]
  0x06 PKT_PING        C->S : [hdr] [code6] [timestamp_ms:u32_le]
  0x07 PKT_PONG        S->C : [hdr] [code6] [timestamp_ms:u32_le] [peer_connected:u8] [pad:u8]
  0x08 PKT_ERROR       S->C : [hdr] [err_code:u8] [msg...]
  0x09 PKT_PEER_LEFT   S->C : [hdr] [code6]
  0x10 PKT_LOBBY_SYNC  C<->C (relayed via S): [hdr] [code6] [payload...]
  0x11 PKT_STATE       C<->C (relayed via S): [hdr] [code6] [payload...]
  0x12 PKT_EVENT       C<->C (relayed via S): [hdr] [code6] [payload...]
"""

import argparse
import secrets
import socket
import struct
import sys
import time
from dataclasses import dataclass, field
from typing import Dict, Optional, Tuple

MAGIC = b"PW64"
PROTO_VERSION = 1

PKT_CREATE = 0x01
PKT_CREATED = 0x02
PKT_JOIN = 0x03
PKT_MATCHED = 0x04
PKT_LEAVE = 0x05
PKT_PING = 0x06
PKT_PONG = 0x07
PKT_ERROR = 0x08
PKT_PEER_LEFT = 0x09

PKT_LOBBY_SYNC = 0x10
PKT_STATE = 0x11
PKT_EVENT = 0x12

ERR_BAD_PACKET = 1
ERR_ROOM_NOT_FOUND = 2
ERR_ROOM_FULL = 3
ERR_SERVER_FULL = 4

# 32 unambiguous uppercase alphanumeric characters (no 0/O/1/I)
ALPHABET = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"
CODE_LEN = 6
ROOM_TTL_SEC = 300.0
PEER_TIMEOUT_SEC = 25.0
MAX_ROOMS = 4096

Addr = Tuple[str, int]


@dataclass
class Room:
    code: str
    host: Addr
    guest: Optional[Addr] = None
    created_at: float = field(default_factory=time.monotonic)
    host_seen: float = field(default_factory=time.monotonic)
    guest_seen: float = 0.0


def pack_header(pkt_type: int, flags: int = 0) -> bytes:
    return struct.pack("<4sBBBB", MAGIC, PROTO_VERSION, pkt_type, flags, 0)


def normalize_code(raw: bytes) -> str:
    try:
        s = raw.decode("ascii").strip().upper()
    except UnicodeDecodeError:
        return ""
    if len(s) != CODE_LEN:
        return ""
    if any(ch not in ALPHABET for ch in s):
        return ""
    return s


def ipv4_bytes(addr: Addr) -> bytes:
    try:
        return socket.inet_aton(addr[0])
    except OSError:
        return b"\x00\x00\x00\x00"


class RelayServer:
    def __init__(self, bind_host: str, bind_port: int, verbose: bool = False):
        self.bind_host = bind_host
        self.bind_port = bind_port
        self.verbose = verbose
        self.rooms: Dict[str, Room] = {}
        self.addr_to_code: Dict[Addr, str] = {}
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind((bind_host, bind_port))
        self.sock.settimeout(1.0)
        self.last_gc = time.monotonic()

    def log(self, msg: str) -> None:
        ts = time.strftime("%H:%M:%S")
        print(f"[{ts}] {msg}", flush=True)

    def send(self, data: bytes, addr: Addr) -> None:
        try:
            self.sock.sendto(data, addr)
        except OSError:
            pass

    def send_error(self, addr: Addr, err_code: int, text: str) -> None:
        payload = pack_header(PKT_ERROR) + bytes([err_code]) + text.encode("ascii", "ignore")[:48]
        self.send(payload, addr)

    def send_matched(self, room: Room) -> None:
        if room.guest is None:
            return
        code_b = room.code.encode("ascii")
        # Tell host about guest
        pkt_host = (
            pack_header(PKT_MATCHED)
            + code_b
            + struct.pack("<BB4sH", 1, 1, ipv4_bytes(room.guest), room.guest[1])
        )
        # Tell guest about host
        pkt_guest = (
            pack_header(PKT_MATCHED)
            + code_b
            + struct.pack("<BB4sH", 2, 1, ipv4_bytes(room.host), room.host[1])
        )
        self.send(pkt_host, room.host)
        self.send(pkt_guest, room.guest)

    def generate_code(self) -> str:
        for _ in range(64):
            code = "".join(secrets.choice(ALPHABET) for _ in range(CODE_LEN))
            if code not in self.rooms:
                return code
        return ""

    def remove_addr(self, addr: Addr, notify_peer: bool = True) -> None:
        code = self.addr_to_code.pop(addr, None)
        if not code:
            return
        room = self.rooms.get(code)
        if not room:
            return
        code_b = code.encode("ascii")
        if room.host == addr:
            if room.guest is not None:
                if notify_peer:
                    self.send(pack_header(PKT_PEER_LEFT) + code_b, room.guest)
                self.addr_to_code.pop(room.guest, None)
            self.rooms.pop(code, None)
            self.log(f"room {code} closed (host left)")
        elif room.guest == addr:
            room.guest = None
            room.guest_seen = 0.0
            if notify_peer:
                self.send(pack_header(PKT_PEER_LEFT) + code_b, room.host)
            self.log(f"room {code}: guest left (host still waiting)")

    def handle_create(self, data: bytes, addr: Addr) -> None:
        existing_code = self.addr_to_code.get(addr)
        if existing_code and existing_code in self.rooms and self.rooms[existing_code].host == addr:
            # Idempotent retry of PKT_CREATE from same host
            resp = pack_header(PKT_CREATED) + existing_code.encode("ascii") + bytes([1, 0])
            self.send(resp, addr)
            return
        self.remove_addr(addr, notify_peer=True)
        if len(self.rooms) >= MAX_ROOMS:
            self.send_error(addr, ERR_SERVER_FULL, "SERVER FULL")
            return

        requested = ""
        if len(data) >= 8 + CODE_LEN:
            requested = normalize_code(data[8 : 8 + CODE_LEN])

        if requested and requested not in self.rooms:
            code = requested
        else:
            code = self.generate_code()

        if not code:
            self.send_error(addr, ERR_SERVER_FULL, "NO CODE AVAILABLE")
            return

        room = Room(code=code, host=addr)
        self.rooms[code] = room
        self.addr_to_code[addr] = code
        resp = pack_header(PKT_CREATED) + code.encode("ascii") + bytes([1, 0])
        self.send(resp, addr)
        self.log(f"room {code} created by {addr[0]}:{addr[1]} (active rooms: {len(self.rooms)})")

    def handle_join(self, data: bytes, addr: Addr) -> None:
        if len(data) < 8 + CODE_LEN:
            self.send_error(addr, ERR_BAD_PACKET, "BAD JOIN")
            return
        code = normalize_code(data[8 : 8 + CODE_LEN])
        if not code:
            self.send_error(addr, ERR_ROOM_NOT_FOUND, "INVALID CODE")
            return
        room = self.rooms.get(code)
        if room is None:
            self.send_error(addr, ERR_ROOM_NOT_FOUND, "ROOM NOT FOUND")
            return
        if room.host == addr:
            # Host re-sent; ignore or re-ack
            resp = pack_header(PKT_CREATED) + code.encode("ascii") + bytes([1, 0])
            self.send(resp, addr)
            return
        if room.guest is not None and room.guest != addr:
            self.send_error(addr, ERR_ROOM_FULL, "ROOM FULL")
            return

        if self.addr_to_code.get(addr) != code:
            self.remove_addr(addr, notify_peer=True)

        now = time.monotonic()
        room.guest = addr
        room.guest_seen = now
        self.addr_to_code[addr] = code
        self.send_matched(room)
        self.log(f"room {code} matched: host {room.host[0]}:{room.host[1]} <-> guest {addr[0]}:{addr[1]}")

    def handle_ping(self, data: bytes, addr: Addr) -> None:
        if len(data) < 8 + CODE_LEN + 4:
            return
        code = normalize_code(data[8 : 8 + CODE_LEN])
        ts_bytes = data[8 + CODE_LEN : 8 + CODE_LEN + 4]
        room = self.rooms.get(code)
        now = time.monotonic()
        peer_ok = 0
        if room is not None:
            if room.host == addr:
                room.host_seen = now
                peer_ok = 1 if room.guest is not None else 0
            elif room.guest == addr:
                room.guest_seen = now
                peer_ok = 1
        resp = pack_header(PKT_PONG) + data[8 : 8 + CODE_LEN] + ts_bytes + bytes([peer_ok, 0])
        self.send(resp, addr)

    def handle_relay(self, data: bytes, addr: Addr) -> None:
        if len(data) < 8 + CODE_LEN:
            return
        code = normalize_code(data[8 : 8 + CODE_LEN])
        room = self.rooms.get(code)
        if room is None:
            return
        now = time.monotonic()
        if room.host == addr:
            room.host_seen = now
            if room.guest is not None:
                self.send(data, room.guest)
        elif room.guest == addr:
            room.guest_seen = now
            self.send(data, room.host)

    def gc_rooms(self) -> None:
        now = time.monotonic()
        if now - self.last_gc < 5.0:
            return
        self.last_gc = now
        stale = []
        for code, room in self.rooms.items():
            if (now - room.host_seen) > PEER_TIMEOUT_SEC and (now - room.created_at) > PEER_TIMEOUT_SEC:
                stale.append(code)
            elif (now - room.created_at) > ROOM_TTL_SEC and room.guest is None:
                stale.append(code)
            elif room.guest is not None and (now - room.guest_seen) > PEER_TIMEOUT_SEC:
                self.addr_to_code.pop(room.guest, None)
                room.guest = None
                room.guest_seen = 0.0
                self.send(pack_header(PKT_PEER_LEFT) + code.encode("ascii"), room.host)
                self.log(f"room {code}: guest timed out")
        for code in stale:
            room = self.rooms.pop(code, None)
            if room:
                self.addr_to_code.pop(room.host, None)
                if room.guest:
                    self.addr_to_code.pop(room.guest, None)
                    self.send(pack_header(PKT_PEER_LEFT) + code.encode("ascii"), room.guest)
                self.log(f"room {code} expired")

    def serve_forever(self) -> None:
        self.log(f"Thermic64 Online Relay listening on udp://{self.bind_host}:{self.bind_port}")
        while True:
            self.gc_rooms()
            try:
                data, addr = self.sock.recvfrom(2048)
            except socket.timeout:
                continue
            except OSError:
                continue

            if len(data) < 8:
                continue
            magic, ver, pkt_type, _flags, _res = struct.unpack("<4sBBBB", data[:8])
            if magic != MAGIC or ver != PROTO_VERSION:
                continue

            if pkt_type == PKT_CREATE:
                self.handle_create(data, addr)
            elif pkt_type == PKT_JOIN:
                self.handle_join(data, addr)
            elif pkt_type == PKT_LEAVE:
                self.remove_addr(addr, notify_peer=True)
            elif pkt_type == PKT_PING:
                self.handle_ping(data, addr)
            elif pkt_type in (PKT_LOBBY_SYNC, PKT_STATE, PKT_EVENT):
                self.handle_relay(data, addr)


def main() -> int:
    parser = argparse.ArgumentParser(description="Thermic64 Online Multiplayer UDP Relay")
    parser.add_argument("--host", default="0.0.0.0", help="Bind IP (default: 0.0.0.0)")
    parser.add_argument("--port", type=int, default=46464, help="Bind UDP port (default: 46464)")
    parser.add_argument("-v", "--verbose", action="store_true", help="Verbose logging")
    args = parser.parse_args()

    srv = RelayServer(args.host, args.port, verbose=args.verbose)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        srv.log("shutting down")
    return 0


if __name__ == "__main__":
    sys.exit(main())
