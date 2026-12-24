#!/usr/bin/env python3
"""
ChronoOS Live-ISO Visual Installer LAN Discovery Tool (UDP :50209)
Listens for CHRONO_INSTALLER_LIVE beacons on the local network.
"""
import argparse
import socket
import sys
import time

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--timeout", type=float, default=10.0)
    args = ap.parse_args()

    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("", 50209))
    s.settimeout(1.0)
    print(f"[ChronoOS] Listening for Live-ISO Visual Installer beacons on UDP :50209 ({args.timeout:.0f}s)...")
    deadline = time.time() + args.timeout
    seen = set()
    while time.time() < deadline:
        try:
            data, addr = s.recvfrom(2048)
            txt = data.decode("utf-8", errors="replace").strip()
            if txt.startswith("CHRONO_INSTALLER_LIVE"):
                key = (addr[0], txt)
                if key not in seen:
                    seen.add(key)
                    print(f"  [FOUND] {addr[0]} -> {txt}")
        except socket.timeout:
            pass
    s.close()
    sys.exit(0 if seen else 1)

if __name__ == "__main__":
    main()
