#!/usr/bin/env python3
"""
ChronoOS WAN Signaling Coordinator, RFC 5389 STUN Server & UDP WireGuard Relay
Copyright (c) 2026 ChronoOS Project. Zero external dependencies (Python 3.10+).

Designed to run on any lightweight cloud VPS (or local engineering host during
certification tests) to provide CGNAT / Starlink / 4G-5G NAT traversal for
ChronoOS WireGuard management tunnels:
  1. RFC 5389 STUN Binding Responder (0x0001 -> 0x0101 XOR-MAPPED-ADDRESS 0x0020)
  2. HMAC-SHA256 Authenticated Peer Rendezvous (CWAN1|<json>|<hmac_hex>) for
     direct P2P WireGuard UDP Hole-Punching
  3. Symmetric-NAT Fallback Encrypted WireGuard UDP Relay (--relay-port)
"""

from __future__ import annotations

import argparse
import hashlib
import hmac
import ipaddress
import json
import selectors
import socket
import struct
import sys
import time
from dataclasses import dataclass

STUN_MAGIC_COOKIE = 0x2112A442


@dataclass
class PeerRecord:
    role: str
    node: str
    wg_pub: str
    wg_port: int
    overlay_ip: str
    observed_ip: str
    observed_ctrl_port: int
    updated_ts: float


class ChronoWanCoordinator:
    def __init__(self, bind_host: str, ctrl_port: int, relay_port: int,
                 shared_secret: str, mode: str, public_host: str) -> None:
        self.bind_host = bind_host
        self.ctrl_port = ctrl_port
        self.relay_port = relay_port
        self.secret = shared_secret.encode("utf-8")
        self.mode = mode  # "p2p" or "relay"
        self.public_host = public_host
        self.peers: dict[str, PeerRecord] = {}  # keyed by role ("server" / "client")
        self.relay_client_addr: tuple[str, int] | None = None
        self.relay_server_addr: tuple[str, int] | None = None
        self.relayed_packets = 0
        self.relayed_bytes = 0
        self.stun_requests = 0
        self.cwan_pulses = 0

        self.ctrl_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.ctrl_sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.ctrl_sock.bind((self.bind_host, self.ctrl_port))
        self.ctrl_sock.setblocking(False)

        self.relay_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.relay_sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.relay_sock.bind((self.bind_host, self.relay_port))
        self.relay_sock.setblocking(False)

        self.sel = selectors.DefaultSelector()
        self.sel.register(self.ctrl_sock, selectors.EVENT_READ, self._on_ctrl)
        self.sel.register(self.relay_sock, selectors.EVENT_READ, self._on_relay)

    def _sign_cwan(self, obj: dict) -> bytes:
        js = json.dumps(obj, separators=(",", ":"))
        sig = hmac.new(self.secret, js.encode("utf-8"), hashlib.sha256).hexdigest()
        return f"CWAN1|{js}|{sig}".encode("utf-8")

    def _handle_stun(self, data: bytes, addr: tuple[str, int]) -> bool:
        if len(data) < 20:
            return False
        msg_type, _msg_len, cookie = struct.unpack("!HHI", data[:8])
        if msg_type != 0x0001 or cookie != STUN_MAGIC_COOKIE:
            return False
        tx_id = data[8:20]
        ip_int = int(ipaddress.IPv4Address(addr[0]))
        xport = (addr[1] ^ (STUN_MAGIC_COOKIE >> 16)) & 0xFFFF
        xip = (ip_int ^ STUN_MAGIC_COOKIE) & 0xFFFFFFFF
        # XOR-MAPPED-ADDRESS (0x0020), len 8, reserved 0x00, family 0x01 (IPv4)
        attr = struct.pack("!HHBBHI", 0x0020, 8, 0x00, 0x01, xport, xip)
        resp_hdr = struct.pack("!HHI", 0x0101, len(attr), STUN_MAGIC_COOKIE) + tx_id
        self.ctrl_sock.sendto(resp_hdr + attr, addr)
        self.stun_requests += 1
        return True

    def _on_ctrl(self) -> None:
        try:
            data, addr = self.ctrl_sock.recvfrom(4096)
        except OSError:
            return

        if self._handle_stun(data, addr):
            return

        try:
            txt = data.decode("utf-8", errors="strict")
        except UnicodeDecodeError:
            return
        if not txt.startswith("CWAN1|"):
            return
        parts = txt.split("|")
        if len(parts) != 3:
            return
        _, js_str, rx_hmac = parts
        exp_hmac = hmac.new(self.secret, js_str.encode("utf-8"), hashlib.sha256).hexdigest()
        if not hmac.compare_digest(rx_hmac.strip().lower(), exp_hmac.lower()):
            return

        try:
            msg = json.loads(js_str)
        except json.JSONDecodeError:
            return

        msg_type = msg.get("type", "register")
        if msg_type == "stats":
            resp = {
                "ok": True,
                "stun_requests": self.stun_requests,
                "cwan_pulses": self.cwan_pulses,
                "relayed_packets": self.relayed_packets,
                "relayed_bytes": self.relayed_bytes,
                "peers": {
                    k: {
                        "node": v.node,
                        "wg_pub": v.wg_pub,
                        "wg_ep": f"{v.observed_ip}:{v.wg_port}",
                        "overlay_ip": v.overlay_ip,
                    }
                    for k, v in self.peers.items()
                },
            }
            self.ctrl_sock.sendto(self._sign_cwan(resp), addr)
            return

        role = msg.get("role", "server")
        wg_port = int(msg.get("wg_port", 51820))
        rec = PeerRecord(
            role=role,
            node=str(msg.get("node", role)),
            wg_pub=str(msg.get("wg_pub", "")),
            wg_port=wg_port,
            overlay_ip=str(msg.get("overlay_ip", "")),
            observed_ip=addr[0],
            observed_ctrl_port=addr[1],
            updated_ts=time.time(),
        )
        self.peers[role] = rec
        self.cwan_pulses += 1

        if role == "server":
            self.relay_server_addr = (addr[0], wg_port)
        elif role == "client":
            self.relay_client_addr = (addr[0], wg_port)

        other_role = "client" if role == "server" else "server"
        other = self.peers.get(other_role)

        resp: dict[str, object] = {
            "ok": True,
            "your_ep": f"{addr[0]}:{wg_port}",
            "mode": self.mode,
            "relay_port": self.relay_port,
        }
        if other and (time.time() - other.updated_ts) < 120.0:
            resp["peer_pub"] = other.wg_pub
            resp["peer_overlay"] = other.overlay_ip
            if self.mode == "relay":
                adv_host = self.public_host or self.ctrl_sock.getsockname()[0]
                if adv_host == "0.0.0.0":
                    adv_host = addr[0]
                resp["peer_ep"] = f"{adv_host}:{self.relay_port}"
            else:
                resp["peer_ep"] = f"{other.observed_ip}:{other.wg_port}"

        self.ctrl_sock.sendto(self._sign_cwan(resp), addr)

    def _on_relay(self) -> None:
        try:
            pkt, src = self.relay_sock.recvfrom(4096)
        except OSError:
            return

        # Encrypted WireGuard message types begin with byte 0x01..0x04 followed by 3 zero bytes
        if len(pkt) < 32:
            return

        if self.relay_server_addr and src == self.relay_server_addr:
            if self.relay_client_addr:
                self.relay_sock.sendto(pkt, self.relay_client_addr)
                self.relayed_packets += 1
                self.relayed_bytes += len(pkt)
        else:
            # Update dynamic NAT client source port on first WireGuard handshake initiation
            self.relay_client_addr = src
            if self.relay_server_addr:
                self.relay_sock.sendto(pkt, self.relay_server_addr)
                self.relayed_packets += 1
                self.relayed_bytes += len(pkt)

    def serve_forever(self) -> None:
        print(
            f"[chrono_wan_coord] Listening UDP STUN/Control on {self.bind_host}:{self.ctrl_port} | "
            f"WG Relay on {self.bind_host}:{self.relay_port} (mode={self.mode})",
            flush=True,
        )
        while True:
            for key, _ in self.sel.select(timeout=0.5):
                cb = key.data
                cb()


def main() -> int:
    ap = argparse.ArgumentParser(description="ChronoOS WAN STUN & WireGuard NAT Coordinator")
    ap.add_argument("--bind", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=51880)
    ap.add_argument("--relay-port", type=int, default=51881)
    ap.add_argument("--secret", required=True, help="Shared HMAC secret matching /etc/chrono/rbac.json wan_coord_secret")
    ap.add_argument("--mode", choices=["p2p", "relay"], default="p2p")
    ap.add_argument("--public-host", default="", help="Advertised coordinator IP/hostname when --mode relay is active")
    args = ap.parse_args()

    coord = ChronoWanCoordinator(
        bind_host=args.bind,
        ctrl_port=args.port,
        relay_port=args.relay_port,
        shared_secret=args.secret,
        mode=args.mode,
        public_host=args.public_host,
    )
    try:
        coord.serve_forever()
    except KeyboardInterrupt:
        return 0
    return 0


if __name__ == "__main__":
    sys.exit(main())
