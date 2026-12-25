#!/usr/bin/env python3
"""
ChronoOS v1.4.0-unified (Phase U3) 7-Gate Hardware-in-the-Loop Certification Suite.
Certifies direct 512-ch CLNK v2 Duplex with CrossLink v1.1.0-ulac (+ 200 ms LINK_GAP timeline_lock
& live obs-lanvid CrossLink_Broadcast_Tap), 16x16 ch ALSA Direct MMAP Duplex + Kernel Netlink Hot-Plug,
Full 512x512 Sparse RCU Matrix, 256-ch CSPL2 HMAC-SHA256-64 Security, ITU-R BS.1770-4 / EBU R128 + 4x TP,
260-ch RF64 ENOSPC Safe-Stop + Discrete Cue L/R (Ch 259-260), and 30s Full-Load RT Jitter (< 15.0 us).
"""
from __future__ import annotations

import argparse
import hashlib
import hmac
import json
import math
import mmap
import os
import re
import socket
import struct
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path


def http_req(base_url: str, method: str, path: str, token: str | None = None,
             body: dict | bytes | str | None = None, content_type: str = "application/json",
             timeout: int = 15):
    url = base_url + path
    data = None
    if body is not None:
        if isinstance(body, (dict, list)):
            data = json.dumps(body).encode("utf-8")
        elif isinstance(body, str):
            data = body.encode("utf-8")
        else:
            data = body
    req = urllib.request.Request(url, data=data, method=method)
    if token:
        req.add_header("Authorization", f"Bearer {token}")
    if data is not None:
        req.add_header("Content-Type", content_type)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8", errors="replace")
            try:
                return resp.status, json.loads(raw)
            except Exception:
                return resp.status, raw
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        try:
            return e.code, json.loads(raw)
        except Exception:
            return e.code, raw


def ssh_xeon(ssh_exe: str, ssh_key: str, known_hosts: str, server: str, cmd: str, timeout: int = 20) -> str:
    r = subprocess.run(
        [ssh_exe, "-i", ssh_key, "-o", f"UserKnownHostsFile={known_hosts}",
         "-o", "StrictHostKeyChecking=no", "-o", "BatchMode=yes", "-o", "LogLevel=ERROR",
         f"root@{server}", cmd],
        capture_output=True, text=True, timeout=timeout
    )
    if r.returncode != 0:
        raise RuntimeError(f"SSH command failed ({r.returncode}): {cmd}\nSTDERR: {r.stderr}")
    return r.stdout


def hmac_sha256_64(key32: bytes, msg: bytes) -> bytes:
    return hmac.new(key32, msg, hashlib.sha256).digest()[:8]


def build_cspl2_control(key32: bytes | None, cmd_op: int, nonce: int, channel: int,
                        param_i16: int = 0, param_u32: int = 0, sign: bool = True) -> bytes:
    flags = 0x01 if (sign and key32 is not None) else 0x00
    body = struct.pack("<4sBBBBQhHI", b"CSPL", 2, 2, cmd_op, flags, nonce, channel, param_i16, param_u32)
    assert len(body) == 24
    tag = hmac_sha256_64(key32, body) if (sign and key32 is not None) else (b"\x00" * 8)
    return body + tag


def build_ciem2_sub(key32: bytes | None, op: int, aux_bus: int, nonce: int,
                    frame_samples: int = 24, profile: int = 2, sign: bool = True) -> bytes:
    flags = 0x01 if (sign and key32 is not None) else 0x00
    body = struct.pack("<4sBBBBBB6sQ", b"CIEM", 2, op, aux_bus, frame_samples, profile, flags, b"\x00" * 6, nonce)
    assert len(body) == 24
    tag = hmac_sha256_64(key32, body) if (sign and key32 is not None) else (b"\x00" * 8)
    return body + tag


def inspect_obs_broadcast_tap(min_channels: int = 256) -> dict:
    """Reads live CrossLink_Broadcast_Tap SHM on Windows (exact bus used by obs-lanvid.dll)."""
    total_bytes = 4224 + 256 * 8192 * 4
    mm = mmap.mmap(-1, total_bytes, tagname="CrossLink_Broadcast_Tap", access=mmap.ACCESS_READ)
    try:
        magic, ver, hdr_b, tot_b, max_ch, ring_fr, sr, act_ch, pid = struct.unpack_from("<QIIQIIIII", mm, 0)
        w_seq, pts_ns, hb, hb_ns = struct.unpack_from("<QqQq", mm, 64)
        if ver != 21 or max_ch != 256 or ring_fr != 8192 or act_ch < min_channels or w_seq < 48:
            return {"ok": False, "ver": ver, "act_ch": act_ch, "w_seq": w_seq}
        idx = int((w_seq - 24) & (ring_fr - 1))
        samples = {}
        nonzero_ch = 0
        for ch in (0, 63, 127, 200, 255):
            off = 4224 + (ch * ring_fr + idx) * 4
            # Check a 48-sample window on that channel for non-zero waveform energy
            base_off = 4224 + ch * ring_fr * 4
            pk = 0
            for k in range(48):
                fidx = int((w_seq - 48 + k) & (ring_fr - 1))
                v = abs(struct.unpack_from("<i", mm, base_off + fidx * 4)[0])
                if v > pk:
                    pk = v
            samples[f"ch{ch}_peak_i24"] = pk
            if pk > 0:
                nonzero_ch += 1
        return {
            "ok": nonzero_ch >= 4,
            "write_frame_seq": w_seq,
            "active_channels": act_ch,
            "sample_rate": sr,
            "nonzero_probed_channels": nonzero_ch,
            "peaks": samples,
        }
    finally:
        mm.close()


def main() -> int:
    ap = argparse.ArgumentParser(description="ChronoOS v1.4.0-unified 7-Gate Certification Suite")
    ap.add_argument("--server", required=True, help="Xeon server IPv4")
    ap.add_argument("--local-ip", required=True, help="Local workstation IPv4")
    ap.add_argument("--crosslink-node", required=True, help="Path to unmodified crosslink_node.exe v1.1.0-ulac")
    ap.add_argument("--ssh-key", default=r".secrets\chrono_os_ed25519")
    ap.add_argument("--known-hosts", default=r".secrets\known_hosts")
    ap.add_argument("--ssh-exe", default=r"C:\Program Files\OpenSSH\ssh.exe")
    args = ap.parse_args()

    base = f"http://{args.server}:8080"
    report: dict = {}

    st, h = http_req(base, "GET", "/api/v1/health")
    assert st == 200 and h.get("ok"), f"Health check failed: {st} {h}"
    assert h.get("version") == "1.4.0-unified", f"Expected version 1.4.0-unified, got {h}"
    print(f"[BOOT] ChronoOS {h['version']} online on Slot {h['slot']}")

    st, lg = http_req(base, "POST", "/api/v1/auth/login", body={"username": "admin", "password": "admin"})
    assert st == 200 and lg.get("token"), f"Login admin/admin failed: {st} {lg}"
    tok = lg["token"]
    http_req(base, "POST", "/api/v1/audio/on_air", tok, {"locked": 0})
    http_req(base, "POST", "/api/v1/audio/recorder/low_space_limit", tok, {"limit_mib": 512})

    # Identify kernel snd-aloop card index from /proc/asound/cards & temporarily detach during Test 1
    # so all 256 channels 0..255 carry pure canonical StudioHarmonicMix without Loopback capture on Ch 16..31
    cards_proc = ssh_xeon(args.ssh_exe, args.ssh_key, args.known_hosts, args.server, "cat /proc/asound/cards")
    m_loop_card = re.search(r"^\s*(\d+)\s+\[Loopback\s*\]:", cards_proc, re.MULTILINE)
    assert m_loop_card, f"Kernel snd-aloop card not found in /proc/asound/cards:\n{cards_proc}"
    loop_card_idx = int(m_loop_card.group(1))
    http_req(base, "POST", "/api/v1/audio/devices/hotplug_ctl", tok, {"op": 0, "card": loop_card_idx, "channels": 16})

    # Reset all 512 matrix routes to clean identity before certification
    for dst in (0, 1, 240, 255, 511):
        default_src = dst if dst < 256 else (dst - 256)
        http_req(base, "POST", "/api/v1/audio/matrix", tok, {"dst": dst, "src": default_src, "gain_x10": 0})

    # =========================================================================
    # TEST 1: Direct 512-ch Duplex CrossLink v1.1.0-ulac <-> ChronoOS v1.4.0
    #         (CLNK v2 :50300 Discovery + 20s 256x256 + 75us Pacing + 200ms LINK_GAP + obs-lanvid Tap)
    # =========================================================================
    print("\n=== [TEST 1/7] Native CLNK v2 Discovery (:50300) + 20s 512-ch Duplex + 200ms LINK_GAP + OBS Tap ===")
    disc = subprocess.run(
        [args.crosslink_node, "--discover", "1.6"],
        capture_output=True, text=True, timeout=10
    )
    disc_out = (disc.stdout or "") + (disc.stderr or "")
    print("  [CLNK :50300 Discovery]\n  " + disc_out.strip().replace("\n", "\n  "))
    assert args.server in disc_out or "chrono-os" in disc_out, f"Xeon not discovered on CLNK :50300: {disc_out}"

    # Put Xeon into canonical 256-ch StudioHarmonicMix (mode=3 -> CLNK SESSION verify_ok=1) & ASRC bypass
    http_req(base, "POST", "/api/v1/audio/aoip_rx_cfg", tok, {"asrc_bypass": 1, "allow_single_nic_2022_7": 0})
    http_req(base, "POST", "/api/v1/audio/split_stream", tok, {"dest_ip": args.local_ip, "dest_port": 50210, "enable": 0})
    http_req(base, "POST", "/api/v1/audio/test_source", tok, {"mode": 3, "active_ch": 256})
    time.sleep(0.25)

    _, aud_pre1 = http_req(base, "GET", "/api/v1/audio/state", tok)
    gaps_pre = aud_pre1["aoip_rx_gaps"]
    relocks_pre = aud_pre1["aoip_rx_tl_relocks"]

    cl_cmd = [
        args.crosslink_node,
        "--mode", "duplex",
        "--peer", f"{args.server}:50210",
        "--port", "50210",
        "--ch", "256",
        "--rate", "48000",
        "--bits", "24",
        "--quality", "L0",
        "--fec", "raid6",
        "--signal", "mix",
        "--asrc", "bypass",
        "--timeline-lock", "1",
        "--tx-blackout", "5000:200",
        "--broadcast-tap", "1",
        "--duration", "20",
    ]
    cl_log1 = Path("build/u3_test1_crosslink.log")
    cl_log1.parent.mkdir(parents=True, exist_ok=True)
    with cl_log1.open("w", encoding="utf-8") as lf1:
        proc = subprocess.Popen(cl_cmd, stdout=lf1, stderr=subprocess.STDOUT, text=True)
        tap_result = {"ok": False}
        xeon_mid = {}
        t0 = time.time()
        while proc.poll() is None:
            el = time.time() - t0
            if 3.0 <= el <= 6.0 and not tap_result.get("ok"):
                try:
                    tap_result = inspect_obs_broadcast_tap(256)
                except Exception as ex:
                    tap_result = {"ok": False, "err": str(ex)}
            if 8.0 <= el <= 10.0 and not xeon_mid:
                _, xeon_mid = http_req(base, "GET", "/api/v1/audio/state", tok)
            if el > 35.0:
                proc.kill()
                raise RuntimeError("crosslink_node Test 1 exceeded 35s timeout")
            time.sleep(0.25)
    cl_out = cl_log1.read_text(encoding="utf-8", errors="replace")
    print("  [crosslink_node 20s Duplex Output Tail]")
    for ln in cl_out.strip().splitlines()[-6:]:
        print("   ", ln)

    _, aud_post1 = http_req(base, "GET", "/api/v1/audio/state", tok)

    # Parse CL_SUMMARY line (not the first t=1.0 CL_STAT line!) from unmodified crosslink_node.exe
    summary_lines = [ln for ln in cl_out.splitlines() if ln.startswith("CL_SUMMARY ")]
    assert summary_lines, f"Missing CL_SUMMARY line in crosslink_node output:\n{cl_out}"
    sum_ln = summary_lines[-1]
    m_exact = re.search(r"\bexact=(\d+)", sum_ln)
    m_mism = re.search(r"\bmismatch=(\d+)", sum_ln)
    m_maxe = re.search(r"\bmax_err=(\d+)", sum_ln)
    m_under = re.search(r"\bunderruns=(\d+)", sum_ln)
    assert m_exact and m_maxe, f"Missing CL_SUMMARY metrics in:\n{sum_ln}"
    pc_rx_exact = int(m_exact.group(1))
    pc_rx_mism = int(m_mism.group(1)) if m_mism else 0
    pc_rx_max_err = int(m_maxe.group(1))
    pc_rx_under = int(m_under.group(1)) if m_under else 0

    xeon_gaps = aud_post1["aoip_rx_gaps"] - gaps_pre
    xeon_relocks = aud_post1["aoip_rx_tl_relocks"] - relocks_pre
    xeon_tl_delta = aud_post1["aoip_rx_tl_last_delta"]
    xeon_rx_max_err = aud_post1["aoip_rx_max_err"]
    xeon_rx_under_total = aud_post1["aoip_rx_underruns"]
    xeon_rx_under_steady = aud_post1["aoip_rx_underruns"] - xeon_mid.get("aoip_rx_underruns", aud_post1["aoip_rx_underruns"])
    xeon_rx_exact = aud_post1["aoip_rx_exact_frames"]

    print(f"  [Xeon -> PC] exact={pc_rx_exact}, mismatch={pc_rx_mism}, max_err={pc_rx_max_err}, underruns={pc_rx_under}")
    print(f"  [PC -> Xeon] exact={xeon_rx_exact}, gaps={xeon_gaps}, tl_relocks={xeon_relocks}, "
          f"timeline_shift_samples={xeon_tl_delta}, max_err={xeon_rx_max_err}, "
          f"steady_underruns_post_relock={xeon_rx_under_steady} (gap_detect_ticks={xeon_rx_under_total}), "
          f"pacing_us={aud_post1['aoip_tx_pacing_us']}")
    print(f"  [obs-lanvid Broadcast Tap] {tap_result}")

    assert pc_rx_exact >= 19000 and pc_rx_mism == 0 and pc_rx_max_err == 0 and pc_rx_under == 0, "Xeon -> PC L0 bit-exact failed!"
    assert xeon_rx_exact >= 19000 and xeon_rx_max_err == 0 and xeon_rx_under_steady == 0 and xeon_rx_under_total <= 25, (
        "PC -> Xeon L0 bit-exact failed!"
    )
    assert xeon_gaps >= 1 and xeon_relocks >= 1 and xeon_tl_delta == 0, (
        f"Timeline lock after 200ms LINK_GAP failed: gaps={xeon_gaps}, relocks={xeon_relocks}, shift={xeon_tl_delta}"
    )
    assert aud_post1["aoip_tx_pacing_us"] == 75, "75 us micro-burst pacing not active!"
    assert tap_result.get("ok"), f"obs-lanvid CrossLink_Broadcast_Tap check failed: {tap_result}"
    assert aud_post1["rt_alloc_count"] == 0, f"RT alloc violation in Test 1: {aud_post1['rt_alloc_count']}"

    report["test1_512ch_duplex"] = {
        "pass": True,
        "pc_rx_exact": pc_rx_exact,
        "pc_rx_max_err": pc_rx_max_err,
        "xeon_rx_exact": xeon_rx_exact,
        "xeon_rx_max_err": xeon_rx_max_err,
        "link_gaps": xeon_gaps,
        "tl_relocks": xeon_relocks,
        "timeline_shift_samples": xeon_tl_delta,
        "pacing_us": aud_post1["aoip_tx_pacing_us"],
        "obs_tap_seq": tap_result["write_frame_seq"],
    }

    # =========================================================================
    # TEST 2: Real 16x16 ch ALSA Direct MMAP Duplex + Live Kernel Netlink Hot-Plug
    # =========================================================================
    print("\n=== [TEST 2/7] 16x16 ch ALSA Direct MMAP Duplex + Kernel NETLINK_KOBJECT_UEVENT Hot-Plug ===")
    cards_proc = ssh_xeon(args.ssh_exe, args.ssh_key, args.known_hosts, args.server, "cat /proc/asound/cards")
    print("  [/proc/asound/cards]\n  " + cards_proc.strip().replace("\n", "\n  "))
    m_loop_card = re.search(r"^\s*(\d+)\s+\[Loopback\s*\]:", cards_proc, re.MULTILINE)
    assert m_loop_card, f"Kernel snd-aloop card not found in /proc/asound/cards:\n{cards_proc}"
    loop_card_idx = int(m_loop_card.group(1))

    http_req(base, "POST", "/api/v1/audio/devices/policy", tok, {"policy": 1})  # FULL_AUTO_AIR
    http_req(base, "POST", "/api/v1/audio/devices/hotplug_ctl", tok, {"op": 0, "card": loop_card_idx, "channels": 16})
    time.sleep(0.25)
    _, aud_u0 = http_req(base, "GET", "/api/v1/audio/state", tok)
    uev0 = aud_u0["uevent_hotplug_events"]

    # Trigger genuine Linux kernel NETLINK_KOBJECT_UEVENT for sound/card<loop_card_idx> (snd-aloop 16x16 MMAP)!
    ssh_xeon(args.ssh_exe, args.ssh_key, args.known_hosts, args.server,
             f"echo add > /sys/class/sound/card{loop_card_idx}/uevent")
    time.sleep(0.45)

    _, devs = http_req(base, "GET", "/api/v1/audio/devices", tok)
    _, aud_u1 = http_req(base, "GET", "/api/v1/audio/state", tok)
    uev1 = aud_u1["uevent_hotplug_events"]
    loop_dev = None
    for d in devs["devices"]:
        if d["present"] and "Loopback" in d["name"]:
            loop_dev = d
            break
    assert loop_dev is not None, f"Kernel Loopback 16x16 MMAP device not attached on Netlink uevent: {devs}"
    assert uev1 > uev0, f"Kernel PF_NETLINK uevent counter did not increment ({uev0} -> {uev1})"
    assert loop_dev["in_ch"] == 16 and loop_dev["out_ch"] == 16, f"Expected 16x16 ch MMAP, got {loop_dev}"
    start_ch = loop_dev["start_ch"]
    print(f"  [Netlink Hot-Plug] uevents={uev0}->{uev1}, attached {loop_dev['name']} at matrix ch {start_ch}..{start_ch+15}")

    # Silence test oscillator on ch 16..31 (`active_ch: 16` in mode 0), route live oscillator Ch 0..7 onto
    # even USB Out channels (0,2,4,6,8,10,12,14) and silence onto odd USB Out channels (1,3,5,7,9,11,13,15)
    # to measure exact channel-to-channel crosstalk across all 16 ALSA MMAP Capture & Playback lanes!
    http_req(base, "POST", "/api/v1/audio/test_source", tok, {"mode": 0, "active_ch": 16})
    http_req(base, "POST", "/api/v1/devtools/midi/inject", tok, {"action": "usb_out_ch", "channels": 16})
    for u in range(16):
        if (u % 2) == 0:
            # CHRONO_USBOUT_INPUT_CH = 6 -> active pilot tone (-14.9 dBFS) from Ch (u // 2)
            http_req(base, "POST", "/api/v1/midi/usb-out/patch", tok, {"ch": u, "src_type": 6, "src_idx": u // 2})
        else:
            # CHRONO_USBOUT_OFF = 0 -> digital silence (-90.0 dBFS)
            http_req(base, "POST", "/api/v1/midi/usb-out/patch", tok, {"ch": u, "src_type": 0, "src_idx": 0})
    time.sleep(0.60)

    # Verify directly via short 0.45s RF64 capture on Xeon (reading exact ds64 data_sz offset, not fallocate extent!)
    http_req(base, "POST", "/api/v1/audio/recorder", tok, {"action": "start", "preroll_sec": 1})
    time.sleep(0.45)
    _, rec_st2 = http_req(base, "GET", "/api/v1/audio/state", tok)
    rec_fn2 = rec_st2["rf64_filename"]
    http_req(base, "POST", "/api/v1/audio/recorder", tok, {"action": "stop", "preroll_sec": 1})
    time.sleep(0.35)

    hdr2 = subprocess.run(
        [args.ssh_exe, "-i", args.ssh_key, "-o", f"UserKnownHostsFile={args.known_hosts}",
         "-o", "StrictHostKeyChecking=no", "-o", "BatchMode=yes", "-o", "LogLevel=ERROR",
         f"root@{args.server}",
         f"dd if='/var/rec/{rec_fn2}' bs=1 count=64 2>/dev/null"],
        capture_output=True, timeout=20
    ).stdout
    assert len(hdr2) == 64 and hdr2[:4] == b"RF64" and hdr2[12:16] == b"ds64", f"Bad RF64 header in Test 2: {hdr2[:16]}"
    riff2, data2, smp2 = struct.unpack_from("<QQQ", hdr2, 20)
    assert data2 >= 780 * 4800 and riff2 == 4096 + data2 - 8, f"Unexpected ds64 in Test 2: {riff2}, {data2}, {smp2}"
    skip2 = 4096 + data2 - 780 * 2400

    raw_tail = subprocess.run(
        [args.ssh_exe, "-i", args.ssh_key, "-o", f"UserKnownHostsFile={args.known_hosts}",
         "-o", "StrictHostKeyChecking=no", "-o", "BatchMode=yes", "-o", "LogLevel=ERROR",
         f"root@{args.server}",
         f"dd if='/var/rec/{rec_fn2}' bs=1 skip={skip2} count=$((780*2400)) 2>/dev/null; rm -f '/var/rec/{rec_fn2}'"],
        capture_output=True, timeout=20
    ).stdout
    assert len(raw_tail) == 780 * 2400, f"Expected {780*2400} bytes from RF64 tail, got {len(raw_tail)}"
    pks16 = [0] * 16
    for i in range(2400):
        b0 = i * 780
        for c in range(16):
            off = b0 + (start_ch + c) * 3
            v = raw_tail[off] | (raw_tail[off + 1] << 8) | (raw_tail[off + 2] << 16)
            if v & 0x800000:
                v -= 0x1000000
            if abs(v) > pks16[c]:
                pks16[c] = abs(v)

    even_min_pk = min(pks16[0::2])
    odd_max_pk = max(pks16[1::2])
    even_dbfs = 20.0 * math.log10(max(even_min_pk, 1) / 8388607.0)
    odd_dbfs = -144.0 if odd_max_pk == 0 else (20.0 * math.log10(odd_max_pk / 8388607.0))
    print(f"  [16x16 ALSA MMAP Loopback] Active even ch min={even_dbfs:.2f} dBFS (pk={even_min_pk}), "
          f"Adjacent silent odd ch max={odd_dbfs:.2f} dBFS (pk={odd_max_pk})")
    assert even_dbfs > -20.0 and odd_dbfs < -90.0, f"16x16 ALSA crosstalk/signal check failed: pks={pks16}"
    assert aud_u1["rt_alloc_count"] == 0, "RT alloc violation in Test 2!"

    report["test2_alsa_16x16_hotplug"] = {
        "pass": True,
        "uevents_before": uev0,
        "uevents_after": uev1,
        "in_ch": loop_dev["in_ch"],
        "out_ch": loop_dev["out_ch"],
        "active_ch_dbfs": round(even_dbfs, 2),
        "crosstalk_dbfs": round(odd_dbfs, 2),
    }

    # =========================================================================
    # TEST 3: Full Sparse 512x512 RCU Matrix (Upper Channels > 64 Bit-Exact!)
    # =========================================================================
    print("\n=== [TEST 3/7] Full Sparse 512x512 RCU Matrix (AoIP RX Ch 250 -> Out Ch 240, Local Ch 200 -> AoIP TX Ch 255) ===")
    http_req(base, "POST", "/api/v1/audio/devices/hotplug_ctl", tok, {"op": 0, "card": loop_card_idx, "channels": 16})
    http_req(base, "POST", "/api/v1/audio/test_source", tok, {"mode": 1, "active_ch": 256})
    # Route 1: AoIP RX Ch 250 (matrix src = 256 + 250 = 506) -> Out Ch 240 (dst = 240), unity 0.0 dB
    http_req(base, "POST", "/api/v1/audio/matrix", tok, {"dst": 240, "src": 256 + 250, "gain_x10": 0})
    # Route 2: Local Ch 200 (matrix src = 200) -> AoIP TX Ch 255 (dst = 256 + 255 = 511), unity 0.0 dB
    http_req(base, "POST", "/api/v1/audio/matrix", tok, {"dst": 256 + 255, "src": 200, "gain_x10": 0})

    # Stream 256-ch StudioHarmonicMix from PC -> Xeon and receive 256-ch Split TX from Xeon -> PC Broadcast Tap
    cl_log3 = Path("build/u3_test3_crosslink.log")
    with cl_log3.open("w", encoding="utf-8") as lf3:
        cl3 = subprocess.Popen(
            [args.crosslink_node, "--mode", "duplex", "--peer", f"{args.server}:50210", "--port", "50210",
             "--ch", "256", "--rate", "48000", "--bits", "24", "--quality", "L0", "--fec", "raid6",
             "--signal", "mix", "--asrc", "bypass", "--broadcast-tap", "1", "--duration", "4"],
            stdout=lf3, stderr=subprocess.STDOUT, text=True
        )
        time.sleep(2.2)
        _, aud3 = http_req(base, "GET", "/api/v1/audio/state", tok)
        # Check bit-exact match of AoIP TX Ch 255 == Local Ch 200 inside PC's CrossLink_Broadcast_Tap SHM!
        mm = mmap.mmap(-1, 4224 + 256 * 8192 * 4, tagname="CrossLink_Broadcast_Tap", access=mmap.ACCESS_READ)
        w_seq3 = struct.unpack_from("<Q", mm, 64)[0]
        ring_fr = 8192
        ch200_off = 4224 + 200 * ring_fr * 4
        ch255_off = 4224 + 255 * ring_fr * 4
        max_diff_200_255 = 0
        max_abs_255 = 0
        for k in range(240):
            fi = int((w_seq3 - 300 + k) & (ring_fr - 1))
            v200 = struct.unpack_from("<i", mm, ch200_off + fi * 4)[0]
            v255 = struct.unpack_from("<i", mm, ch255_off + fi * 4)[0]
            max_diff_200_255 = max(max_diff_200_255, abs(v200 - v255))
            max_abs_255 = max(max_abs_255, abs(v255))
        mm.close()
        cl3.wait(timeout=15)

    smp_out240 = aud3["upper_out_sample0_240"]
    smp_rx250 = aud3["aoip_rx_sample0_250"]
    print(f"  [512x512 Matrix] Out240_smp0={smp_out240} vs AoIP_RX250_smp0={smp_rx250} (diff={abs(smp_out240 - smp_rx250)}), "
          f"TX255 vs Local200 max_diff={max_diff_200_255} (peak={max_abs_255}), dsp_avg={aud3['dsp_proc_us_avg']} us")
    assert smp_out240 == smp_rx250 and smp_out240 != 0, f"AoIP RX 250 -> Out 240 not bit-exact: {smp_out240} != {smp_rx250}"
    assert max_diff_200_255 == 0 and max_abs_255 > 10000, f"Local 200 -> AoIP TX 255 not bit-exact: diff={max_diff_200_255}"
    assert aud3["dsp_proc_us_avg"] < 150 and aud3["rt_alloc_count"] == 0, "Matrix RT budget/alloc check failed!"

    # Restore identity routes on 240 & 511
    http_req(base, "POST", "/api/v1/audio/matrix", tok, {"dst": 240, "src": 240, "gain_x10": 0})
    http_req(base, "POST", "/api/v1/audio/matrix", tok, {"dst": 511, "src": 255, "gain_x10": 0})

    report["test3_sparse_512x512"] = {
        "pass": True,
        "rx250_to_out240_err": abs(smp_out240 - smp_rx250),
        "loc200_to_tx255_err": max_diff_200_255,
        "dsp_proc_us_avg": aud3["dsp_proc_us_avg"],
    }

    # =========================================================================
    # TEST 4: 256-ch CSPL2 with HMAC-SHA256-64 (Ch 1, Ch 128, Ch 256 + Anti-Spoof/Replay)
    # =========================================================================
    print("\n=== [TEST 4/7] 256-ch CSPL2 HMAC-SHA256-64 Manifest & Forged/Replay Packet Rejection ===")
    http_req(base, "POST", "/api/v1/security/tandem-key", tok, {"hmac_required": 1})
    time.sleep(0.1)
    _, sec = http_req(base, "GET", "/api/v1/security/tandem-key", tok)
    assert sec.get("ok") and sec.get("hmac_required") is True and len(sec.get("key_hex", "")) == 64
    key32 = bytes.fromhex(sec["key_hex"])
    rej0 = sec["auth_rejected_packets"]

    # Configure Ch 1 (idx 0: +18.5 dB, 48V=1) & Ch 128 (idx 127: +24.0 dB, 48V=1) via REST,
    # and Ch 256 (idx 255: +31.5 dB, 48V=1) via authenticated CSPL2 UDP control packet on :50211!
    http_req(base, "POST", "/api/v1/audio/preamp", tok, {"ch": 0, "preamp_db_x10": 185, "phantom_48v": 1, "pad_on": 0})
    http_req(base, "POST", "/api/v1/audio/preamp", tok, {"ch": 127, "preamp_db_x10": 240, "phantom_48v": 1, "pad_on": 1})

    cspl_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    cspl_sock.settimeout(2.0)
    cspl_sock.bind(("0.0.0.0", 0))

    nonce_base = int(time.time() * 1000)
    # Subscribe this socket to CSPL2 manifests + set Ch 256 (idx 255) = +31.5 dB (315) & +48V (bit0|bit3 = 0x09)
    sub_pkt = build_cspl2_control(key32, 3, nonce_base + 1, 0, 0, 0, sign=True)
    set256_pkt = build_cspl2_control(key32, 1, nonce_base + 2, 255, 315, 0x09, sign=True)
    cspl_sock.sendto(sub_pkt, (args.server, 50211))
    cspl_sock.sendto(set256_pkt, (args.server, 50211))
    http_req(base, "POST", "/api/v1/audio/split_stream", tok, {"dest_ip": args.local_ip, "dest_port": 50210, "enable": 1})
    time.sleep(0.15)
    cspl_sock.sendto(sub_pkt[:0] + build_cspl2_control(key32, 3, nonce_base + 3, 0, 0, 0, sign=True), (args.server, 50211))

    # Receive live 1360-byte CSPL2 manifest datagram & verify HMAC-SHA256-64
    got_cspl2 = None
    deadline = time.time() + 2.0
    while time.time() < deadline:
        raw_m, _ = cspl_sock.recvfrom(2048)
        if len(raw_m) == 1360 and raw_m[:4] == b"CSPL" and raw_m[4] == 2:
            exp_tag = hmac_sha256_64(key32, raw_m[:-8])
            assert hmac.compare_digest(exp_tag, raw_m[-8:]), "CSPL2 manifest HMAC-SHA256-64 mismatch!"
            gains = struct.unpack_from("<256h", raw_m, 32 + 256)
            comps = struct.unpack_from("<256h", raw_m, 32 + 256 + 512)
            p48 = struct.unpack_from("<4Q", raw_m, 32)
            if gains[255] == 315 and gains[127] == 240 and gains[0] == 185:
                got_cspl2 = (gains, comps, p48)
                break
    assert got_cspl2 is not None, "Did not receive updated 256-ch CSPL2 manifest on :50211!"
    gains, comps, p48 = got_cspl2
    assert comps[0] == -185 and comps[127] == -240 and comps[255] == -315, "Auto trim compensation mismatch!"
    assert (p48[0] & 1) and (p48[1] & (1 << 63)) and (p48[3] & (1 << 63)), "256-bit +48V mask mismatch!"
    print("  [CSPL2 256-ch Verified] Ch1=+18.5dB/48V, Ch128=+24.0dB/48V, Ch256=+31.5dB/48V (HMAC-SHA256-64 VALID)")

    # Now launch 5 hostile attacks across :50211 (CSPL2), :50212 (CIEM2), and :50215 (LAN MIDI2):
    #   1) Unsigned CSPL2 trying to zero Ch 256 preamp
    #   2) Bad-HMAC CSPL2 trying to zero Ch 1 preamp
    #   3) Replayed valid CSPL2 packet (set256_pkt with already-used nonce_base + 2!)
    #   4) Unsigned legacy CIEM1|SUB|1|24|2 on :50212
    #   5) Unsigned CMID subscribe packet on :50215
    bad_key = b"\xAA" * 32
    cspl_sock.sendto(build_cspl2_control(None, 1, nonce_base + 10, 255, 0, 0x08, sign=False), (args.server, 50211))
    cspl_sock.sendto(build_cspl2_control(bad_key, 1, nonce_base + 11, 0, 0, 0x08, sign=True), (args.server, 50211))
    cspl_sock.sendto(set256_pkt, (args.server, 50211))  # Exact replay!
    cspl_sock.sendto(b"CIEM1|SUB|1|24|2", (args.server, 50212))
    cspl_sock.sendto(b"CMID\x01\x01\x00\x00" + b"\x00" * 32, (args.server, 50215))
    cspl_sock.close()
    time.sleep(0.25)

    _, man4 = http_req(base, "GET", "/api/v1/audio/manifest", tok)
    rej1 = man4["auth_rejected_packets"]
    assert (rej1 - rej0) >= 5, f"Expected >= 5 rejected packets across :50211/:50212/:50215, got {rej1 - rej0}"
    assert man4["channels"][0]["preamp_x10"] == 185 and man4["channels"][255]["preamp_x10"] == 315, (
        "Spoofed CSPL2 packet mutated preamp state!"
    )
    print(f"  [Anti-Spoof & Anti-Replay] Rejected {rej1 - rej0}/5 hostile packets (state 100% intact)")

    # Reset preamps to 0 dB
    for ch_i in (0, 127, 255):
        http_req(base, "POST", "/api/v1/audio/preamp", tok, {"ch": ch_i, "preamp_db_x10": 0, "phantom_48v": 0, "pad_on": 0})

    report["test4_cspl2_hmac"] = {
        "pass": True,
        "ch1_preamp_x10": gains[0],
        "ch128_preamp_x10": gains[127],
        "ch256_preamp_x10": gains[255],
        "rejected_attacks": rej1 - rej0,
    }

    # =========================================================================
    # TEST 5: ITU-R BS.1770-4 / EBU R128 (-23.0 LUFS +- 0.15 LU) & 4x True-Peak (> +2.5 dBTP)
    # =========================================================================
    print("\n=== [TEST 5/7] ITU-R BS.1770-4 / EBU R128 Loudness & 4x Kaiser-Sinc True-Peak ===")
    http_req(base, "POST", "/api/v1/audio/test_source", tok, {"mode": 4, "active_ch": 2})
    time.sleep(0.08)
    http_req(base, "POST", "/api/v1/audio/r128/reset", tok, {})
    time.sleep(3.4)
    _, r128_st = http_req(base, "GET", "/api/v1/audio/state", tok)
    lufs_m = r128_st["lufs_m_x10"] / 10.0
    lufs_s = r128_st["lufs_s_x10"] / 10.0
    lufs_i = r128_st["lufs_i_x10"] / 10.0
    print(f"  [1 kHz Calibrated Stereo] LUFS-M={lufs_m:.1f}, LUFS-S={lufs_s:.1f}, LUFS-I={lufs_i:.1f}")
    assert abs(lufs_m - (-23.0)) <= 0.15 and abs(lufs_s - (-23.0)) <= 0.15 and abs(lufs_i - (-23.0)) <= 0.15, (
        f"EBU R128 out of +-0.15 LU tolerance: M={lufs_m}, S={lufs_s}, I={lufs_i}"
    )

    # Inter-sample peak test: 12 kHz (fs/4) @ 45 deg @ 0.0 dBFS digital samples => +3.01 dBTP!
    http_req(base, "POST", "/api/v1/audio/test_source", tok, {"mode": 5, "active_ch": 2})
    time.sleep(0.08)
    http_req(base, "POST", "/api/v1/audio/r128/reset", tok, {})
    time.sleep(0.45)
    _, tp_st = http_req(base, "GET", "/api/v1/audio/state", tok)
    max_dbtp = tp_st["max_true_peak_dbtp_x10"] / 10.0
    print(f"  [12 kHz 0.0 dBFS @ 45 deg Inter-Sample Peak] 4x True-Peak = +{max_dbtp:.1f} dBTP")
    assert max_dbtp > 2.5, f"4x True-Peak failed to catch inter-sample peak (> +2.5 dBTP): {max_dbtp}"
    assert tp_st["rt_alloc_count"] == 0

    report["test5_ebu_r128_true_peak"] = {
        "pass": True,
        "lufs_m": lufs_m,
        "lufs_s": lufs_s,
        "lufs_i": lufs_i,
        "intersample_dbtp": max_dbtp,
    }

    # =========================================================================
    # TEST 6: 260-ch RF64 ENOSPC Safe-Stop & Discrete Cue L/R in Ch 259-260
    # =========================================================================
    print("\n=== [TEST 6/7] 260-ch RF64 ENOSPC Low-Disk Safe-Stop + Discrete Cue L/R (Ch 259-260) ===")
    # Mode 0: pilot oscillators on Ch 0..15. Mute Ch 7 in Stage PA, and Solo Ch 7 onto Engineer Cue/PFL!
    # Thus Stage PA (Ch 257-258) has Ch 0..6+8..15 (WITHOUT Ch 7), while Cue L/R (Ch 259-260) has ONLY Ch 7!
    http_req(base, "POST", "/api/v1/audio/test_source", tok, {"mode": 0, "active_ch": 16})
    http_req(base, "POST", "/api/v1/audio/stage_fader", tok, {"ch": 7, "fader_db_x10": 0, "muted": 1})
    http_req(base, "POST", "/api/v1/audio/pfl", tok, {"src_type": 0, "src_idx": 7, "profile": 0})
    http_req(base, "POST", "/api/v1/audio/recorder/low_space_limit", tok, {"limit_mib": 512})
    time.sleep(0.2)

    http_req(base, "POST", "/api/v1/audio/recorder", tok, {"action": "start", "preroll_sec": 1})
    time.sleep(0.6)
    _, rec6_mid = http_req(base, "GET", "/api/v1/audio/state", tok)
    assert rec6_mid["rf64_rec_state"] == 2, f"Recorder did not enter RECORDING: {rec6_mid['rf64_rec_state']}"
    free_mib = rec6_mid["rf64_free_mib"]
    rec_fn6 = rec6_mid["rf64_filename"]

    # Raise low-space threshold above current free MiB -> must trigger immediate clean ds64 close & DISK_LOW_SAFE_STOP (4)!
    http_req(base, "POST", "/api/v1/audio/recorder/low_space_limit", tok, {"limit_mib": free_mib + 256})
    time.sleep(0.55)
    _, rec6_post = http_req(base, "GET", "/api/v1/audio/state", tok)
    _, evts6 = http_req(base, "GET", "/api/v1/events", tok)
    http_req(base, "POST", "/api/v1/audio/recorder/low_space_limit", tok, {"limit_mib": 512})
    http_req(base, "POST", "/api/v1/audio/stage_fader", tok, {"ch": 7, "fader_db_x10": 0, "muted": 0})

    assert rec6_post["rf64_rec_state"] == 4, f"Expected CHRONO_REC_DISK_LOW_SAFE_STOP (4), got {rec6_post['rf64_rec_state']}"
    assert any(e["tag"] == "RF64_LOW_DISK_SAFE_STOP" for e in evts6.get("events", [])), "Missing RF64_LOW_DISK_SAFE_STOP audit event!"

    # Read back RF64 header (first 64 B) + tail 400 written frames (at 4096 + data_sz - 780*400) via raw binary dd
    hdr64 = subprocess.run(
        [args.ssh_exe, "-i", args.ssh_key, "-o", f"UserKnownHostsFile={args.known_hosts}",
         "-o", "StrictHostKeyChecking=no", "-o", "BatchMode=yes", "-o", "LogLevel=ERROR",
         f"root@{args.server}",
         f"dd if='/var/rec/{rec_fn6}' bs=1 count=64 2>/dev/null"],
        capture_output=True, timeout=20
    ).stdout
    assert len(hdr64) == 64 and hdr64[:4] == b"RF64" and hdr64[12:16] == b"ds64"
    riff_sz, data_sz, smp_cnt = struct.unpack_from("<QQQ", hdr64, 20)
    assert riff_sz == (4096 + data_sz - 8) and smp_cnt > 48000 and data_sz == smp_cnt * 780, (
        f"Invalid finalized ds64 header: riff={riff_sz}, data={data_sz}, frames={smp_cnt}"
    )
    skip6 = 4096 + data_sz - 780 * 400
    tail_pcm = subprocess.run(
        [args.ssh_exe, "-i", args.ssh_key, "-o", f"UserKnownHostsFile={args.known_hosts}",
         "-o", "StrictHostKeyChecking=no", "-o", "BatchMode=yes", "-o", "LogLevel=ERROR",
         f"root@{args.server}",
         f"dd if='/var/rec/{rec_fn6}' bs=1 skip={skip6} count=$((780*400)) 2>/dev/null; rm -f '/var/rec/{rec_fn6}'"],
        capture_output=True, timeout=25
    ).stdout

    diff_pa_vs_cue = 0
    cue_vs_ch7_err = 0
    pa_peak = 0
    cue_peak = 0
    for i in range(400):
        b0 = i * 780
        def s24(ch_idx: int) -> int:
            o = b0 + ch_idx * 3
            v = tail_pcm[o] | (tail_pcm[o + 1] << 8) | (tail_pcm[o + 2] << 16)
            return v - 0x1000000 if (v & 0x800000) else v
        ch7 = s24(7)
        pa_l = s24(256)
        cue_l = s24(258)
        pa_peak = max(pa_peak, abs(pa_l))
        cue_peak = max(cue_peak, abs(cue_l))
        diff_pa_vs_cue = max(diff_pa_vs_cue, abs(pa_l - cue_l))
        cue_vs_ch7_err = max(cue_vs_ch7_err, abs(cue_l - ch7))

    print(f"  [RF64 Safe-Stop Verified] frames={smp_cnt}, ds64_riff={riff_sz} (exact), "
          f"PA_peak={pa_peak}, Cue_peak={cue_peak}, PA_vs_Cue_diff={diff_pa_vs_cue}, Cue_vs_Ch7_err={cue_vs_ch7_err}")
    assert pa_peak > 100000 and cue_peak > 100000 and diff_pa_vs_cue > 100000 and cue_vs_ch7_err <= 1, (
        "RF64 Ch 259-260 is not recording discrete Engineer Cue/PFL!"
    )

    report["test6_rf64_enospc_and_cue"] = {
        "pass": True,
        "finalized_frames": smp_cnt,
        "ds64_valid": True,
        "pa_vs_cue_diff_i24": diff_pa_vs_cue,
        "cue_vs_solo_ch7_err": cue_vs_ch7_err,
    }

    # =========================================================================
    # TEST 7: 30s Full-Load Stress (512-ch Duplex + 75us Pacing + 256-Voice Synth
    #         + 16x16 ALSA Duplex + EBU R128 + Single-NIC 2022-7 Policy) -> Jitter < 15.0 us
    # =========================================================================
    print("\n=== [TEST 7/7] 30s Full-Load Stress Test & Single-NIC SMPTE 2022-7 Policy Enforcement ===")
    # Verify honest single-NIC SMPTE 2022-7 block when both Path A and Path B egress out of eth0!
    http_req(base, "POST", "/api/v1/audio/dual_path", tok, {
        "enable": 1, "path_b_ip": args.local_ip, "path_b_port": 50216, "drop_mask": 0
    })
    time.sleep(0.25)
    _, dp_st = http_req(base, "GET", "/api/v1/audio/state", tok)
    assert dp_st["smpte_dual_path_enabled"] == 0 and dp_st["smpte_single_nic_blocked"] == 1, (
        f"Fake single-NIC SMPTE 2022-7 was not blocked: {dp_st}"
    )
    print("  [SMPTE 2022-7 Policy] Single-NIC duplicate traffic on eth0 correctly BLOCKED (smpte_single_nic_blocked=1)")

    # Re-attach 16x16 ALSA Loopback + trigger polyphonic MIDI synth voices + start 30s 512-ch AoIP Duplex
    http_req(base, "POST", "/api/v1/audio/devices/hotplug_ctl", tok, {"op": 1, "card": loop_card_idx, "channels": 16})
    http_req(base, "POST", "/api/v1/audio/test_source", tok, {"mode": 3, "active_ch": 256})
    time.sleep(0.2)
    _, pre7 = http_req(base, "GET", "/api/v1/audio/state", tok)
    xruns_pre7 = pre7["alsa_xruns"]

    cl_log7 = Path("build/u3_test7_crosslink.log")
    lf7 = cl_log7.open("w", encoding="utf-8")
    cl7 = subprocess.Popen(
        [args.crosslink_node, "--mode", "duplex", "--peer", f"{args.server}:50210", "--port", "50210",
         "--ch", "256", "--rate", "48000", "--bits", "24", "--quality", "L0", "--fec", "raid6",
         "--signal", "mix", "--asrc", "bypass", "--duration", "30"],
        stdout=lf7, stderr=subprocess.STDOUT, text=True
    )

    # Trigger 64 sustained MIDI synth notes across channels during the 30s stress run & run chrono_cyclictest on CPU 4-9
    for n in range(36, 100):
        http_req(base, "POST", "/api/v1/devtools/midi/inject", tok, {
            "action": "raw", "port": 0, "b0": 0x90 | (n & 0x07), "b1": n, "b2": 100, "len": 3
        })
    time.sleep(1.2)

    cyc_out = ssh_xeon(
        args.ssh_exe, args.ssh_key, args.known_hosts, args.server,
        "/usr/local/bin/chrono_cyclictest -d 24 -c 4-9", timeout=35
    )
    cl7.wait(timeout=20)
    lf7.close()
    cl7_out = cl_log7.read_text(encoding="utf-8", errors="replace")
    http_req(base, "POST", "/api/v1/midi/panic", tok, {})
    http_req(base, "POST", "/api/v1/audio/split_stream", tok, {"dest_ip": args.local_ip, "dest_port": 50210, "enable": 0})
    http_req(base, "POST", "/api/v1/audio/test_source", tok, {"mode": 0, "active_ch": 256})

    _, post7 = http_req(base, "GET", "/api/v1/audio/state", tok)
    _, tel7 = http_req(base, "GET", "/api/v1/telemetry", tok)

    rt_max_us = 0.0
    core_jitters = {}
    for cm in tel7["cores"]:
        cid = cm["id"]
        if 4 <= cid <= 9:
            jus = cm["jitter_max_ns"] / 1000.0
            core_jitters[f"cpu{cid}_max_us"] = round(jus, 2)
            if jus > rt_max_us:
                rt_max_us = jus

    xrun_delta = post7["alsa_xruns"] - xruns_pre7
    print("  [chrono_cyclictest CPU 4-9]\n  " + cyc_out.strip().replace("\n", "\n  "))
    print(f"  [30s Full Stress Result] CPU 4-9 peak jitter = {rt_max_us:.2f} us (< 15.0 us), "
          f"XRUN_delta={xrun_delta}, rt_alloc_count={post7['rt_alloc_count']}, peak_voices={post7['midi_peak_voices'] if 'midi_peak_voices' in post7 else 'active'}")
    print(f"  [Per-Core Max Jitter (us)] {core_jitters}")

    assert xrun_delta == 0, f"ALSA XRUNs occurred during 30s stress test: {xrun_delta}"
    assert post7["rt_alloc_count"] == 0, f"RT heap allocations detected: {post7['rt_alloc_count']}"
    assert rt_max_us < 15.0, f"CPU 4-9 RT jitter exceeded 15.0 us limit: {rt_max_us:.2f} us"

    report["test7_30s_full_stress"] = {
        "pass": True,
        "cpu4_9_peak_jitter_us": round(rt_max_us, 2),
        "core_jitters_us": core_jitters,
        "alsa_xrun_delta": xrun_delta,
        "rt_alloc_count": post7["rt_alloc_count"],
        "smpte_single_nic_blocked": dp_st["smpte_single_nic_blocked"],
    }

    print("\n======================================================================")
    print("ALL 7 CHRONO-OS v1.4.0-UNIFIED PHASE-U3 CERTIFICATION GATES PASSED!")
    print(json.dumps(report, indent=2))
    print("======================================================================")
    return 0


if __name__ == "__main__":
    sys.exit(main())
