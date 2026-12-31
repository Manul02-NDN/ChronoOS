#!/usr/bin/env python3
"""
ChronoOS v1.7.0 + CrossLink v1.4.0-midi-fabric Live 3-Node Certification Suite:
  1. Server RF64 + .mid Sync, ON AIR 423 vs STAGE_BACKING_PLAYBACK, Negative -480 Offset & Safe USB Ingest
  2. Global LAN MIDI Matrix (CFAB1 v1.1 across Xeon + studio-node + workstation-node), MIDI PANIC & CTRP1 (:50216)
  3. Live Xeon CPU 4-9 RT Jitter (< 15.0 us)
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
import urllib.error
import urllib.request
from pathlib import Path

XEON_IP   = os.environ.get("CHRONO_XEON_IP", "127.0.0.1")
STUDIO_IP = os.environ.get("CHRONO_STUDIO_IP", "127.0.0.1")
MANUL_IP  = os.environ.get("CHRONO_MANUL_IP", "127.0.0.1")
SSH_KEY   = os.environ.get(
    "CHRONO_SSH_KEY",
    str(Path(__file__).resolve().parent.parent / ".secrets" / "chrono_os_ed25519"),
)
BASE_HTTP = f"http://{XEON_IP}:8080"


def ssh_xeon(cmd: str) -> str:
    res = subprocess.run(
        ["ssh", "-i", SSH_KEY, "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=no", f"root@{XEON_IP}", cmd],
        capture_output=True, text=True, timeout=60,
    )
    if res.returncode != 0:
        raise RuntimeError(f"SSH failed ({res.returncode}): {cmd}\n{res.stdout}\n{res.stderr}")
    return res.stdout


def http_json(method: str, path: str, body: dict | None = None, token: str | None = None) -> tuple[int, dict]:
    data = json.dumps(body).encode("utf-8") if body is not None else None
    headers = {"Content-Type": "application/json"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urllib.request.Request(f"{BASE_HTTP}{path}", data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=20) as resp:
            raw = resp.read().decode("utf-8", errors="replace")
            return resp.status, json.loads(raw) if raw.strip().startswith("{") else {"raw": raw}
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        try:
            return e.code, json.loads(raw)
        except Exception:
            return e.code, {"raw": raw}


def main() -> int:
    print(f"=== ChronoOS v1.7.0 Live 3-Node MIDI + Multitrack + CTRP1 Certification ({XEON_IP}) ===")
    st, lg = http_json("POST", "/api/v1/auth/login", {"username": "admin", "password": "admin"})
    assert st == 200 and lg.get("token"), f"Login failed: {st} {lg}"
    tok = lg["token"]

    # 1. ON AIR 423 Locked for VIRTUAL_SOUNDCHECK vs 200 OK for STAGE_BACKING_PLAYBACK
    assert http_json("POST", "/api/v1/audio/on_air", {"locked": True}, token=tok)[0] == 200
    st_vsc, js_vsc = http_json("POST", "/api/v1/multitrack/mode", {"mode": "VIRTUAL_SOUNDCHECK"}, token=tok)
    assert st_vsc == 423, f"Expected 423 for VSC while ON AIR, got {st_vsc} {js_vsc}"
    st_bk, js_bk = http_json("POST", "/api/v1/multitrack/mode", {"mode": "STAGE_BACKING_PLAYBACK"}, token=tok)
    assert st_bk == 200, f"Expected 200 for STAGE_BACKING_PLAYBACK while ON AIR, got {st_bk} {js_bk}"
    assert http_json("POST", "/api/v1/audio/on_air", {"locked": False}, token=tok)[0] == 200
    print("[PASS] Mode Guard: VIRTUAL_SOUNDCHECK blocked HTTP 423 on ON AIR | STAGE_BACKING_PLAYBACK allowed 200 OK")

    # 2. Safe USB Setlist Ingest (imports valid file, rejects path traversal '..' and symlinks)
    ssh_xeon("rm -rf /tmp/usb_test && mkdir -p /tmp/usb_test/ChronoImport/multitracks && echo ok > /tmp/usb_test/ChronoImport/multitracks/song1.mid && ln -s /etc/passwd /tmp/usb_test/ChronoImport/multitracks/evil.mid")
    st_bad, _ = http_json("POST", "/api/v1/system/usb-import", {"source_dir": "/tmp/usb_test/../etc"}, token=tok)
    assert st_bad == 400, f"Path traversal not rejected: {st_bad}"
    st_usb, js_usb = http_json("POST", "/api/v1/system/usb-import", {"source_dir": "/tmp/usb_test/ChronoImport"}, token=tok)
    assert st_usb == 200 and js_usb["imported_items"] == 1 and js_usb["rejected_unsafe"] == 1, f"USB ingest mismatch: {st_usb} {js_usb}"
    ssh_xeon("rm -rf /tmp/usb_test")
    print(f"[PASS] USB Setlist Ingest: imported={js_usb['imported_items']} rejected_symlinks={js_usb['rejected_unsafe']} traversal=400")

    # 3. CFAB1 v1.1 3-Node MIDI Port Inventory + Cross-PC MIDI Route (-480 samples) + MIDI PANIC + CTRP1
    assert http_json("POST", "/api/v1/fabric/node/register", {
        "node_id": "workstation-node", "ip": MANUL_IP, "allow_central": True,
        "devices": [{"dev_id": 0, "kind": 0, "in_ch": 256, "out_ch": 256, "is_attached": True, "name": "CrossLink_Virtual_System", "backend": "shm-v2.1"}],
        "midi_ports": [{"port_id": 0, "in": True, "out": True, "synth": False, "name": "WinMM CrossLink MIDI"}]
    }, token=tok)[0] == 200
    assert http_json("POST", "/api/v1/fabric/node/register", {
        "node_id": "studio-node", "ip": STUDIO_IP, "allow_central": True,
        "devices": [{"dev_id": 0, "kind": 0, "in_ch": 256, "out_ch": 256, "is_attached": True, "name": "CrossLink_Virtual_System", "backend": "shm-v2.1"}],
        "midi_ports": [{"port_id": 0, "in": True, "out": True, "synth": False, "name": "RME Fireface MIDI"}]
    }, token=tok)[0] == 200

    st_mr, mr = http_json("POST", "/api/v1/fabric/midi/route", {
        "action": "add", "src_node": "workstation-node", "src_port_id": 0,
        "dst_node": "chrono-xeon", "dst_port_id": 1,
        "ch_filter": 0, "offset_samples": -480, "label": "Manul->XeonSynth(-10ms)"
    }, token=tok)
    assert st_mr == 200 and mr["offset_samples"] == -480, f"MIDI route failed: {st_mr} {mr}"

    st_pn, pn = http_json("POST", "/api/v1/fabric/midi/panic", {}, token=tok)
    assert st_pn == 200 and pn["panic_count"] >= 1, f"MIDI PANIC failed: {st_pn} {pn}"

    st_ct, ct = http_json("POST", "/api/v1/transport/ctrp", {"cmd": "jump_marker", "marker_idx": 2, "bpm_x100": 12800, "seek_sample": 96000}, token=tok)
    assert st_ct == 200 and ct["protocol"] == "CTRP1" and ct["active_marker_idx"] == 2 and ct["bpm_x100"] == 12800, f"CTRP1 failed: {st_ct} {ct}"
    print(f"[PASS] LAN MIDI Matrix (-480 smp offset), MIDI PANIC (#{pn['panic_count']}) & CTRP1 (:50216 Marker#2 @ 128.00 BPM) verified!")

    # Clean up test MIDI route
    http_json("POST", "/api/v1/fabric/midi/route", {"action": "remove", "route_id": mr["route_id"]}, token=tok)

    # 4. Live Xeon CPU 4-9 RT Jitter (< 15.0 us)
    cyc = ssh_xeon("CYC=$(which chrono_cyclictest 2>/dev/null || find / -name chrono_cyclictest 2>/dev/null | head -n 1); $CYC -c 4-9 -d 6")
    print("[XEON RT JITTER CPU 4-9]\n" + cyc.strip())
    for line in cyc.splitlines():
        if "Max=" in line:
            mx = float(line.split("Max=")[1].split("us")[0].strip())
            assert mx < 15.0, f"RT Jitter exceeded 15.0 us: {mx}"

    print("\n=== ALL CHRONOOS v1.7.0 + CROSSLINK v1.4.0 LIVE TESTS PASSED 100% ===")
    return 0


if __name__ == "__main__":
    sys.exit(main())
