#!/usr/bin/env python3
"""
ChronoOS Phase-4 Dual-Machine Certification Suite (v0.4.0-tandem-hub)
Tests native Windows BroadcastDAW + chrono_tandem_cli.exe against live Xeon ChronoOS.
"""
import argparse
import hashlib
import json
import os
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request


def http_req(base_url, path, token, method="GET", body=None, extra_headers=None, timeout=15):
    headers = {}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    data = None
    if body is not None:
        headers["Content-Type"] = "application/json"
        data = json.dumps(body).encode("utf-8")
    if extra_headers:
        headers.update(extra_headers)
    req = urllib.request.Request(base_url + path, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, resp.read(), dict(resp.headers)
    except urllib.error.HTTPError as e:
        return e.code, e.read(), dict(e.headers)


def api_json(base_url, path, token, method="GET", body=None):
    code, raw, _ = http_req(base_url, path, token, method=method, body=body)
    try:
        return code, json.loads(raw.decode("utf-8"))
    except Exception:
        return code, {"raw": raw.decode("utf-8", errors="replace")}


def run_ssh(server_ip, key_path, known_hosts, cmd, timeout=120):
    ssh_exe = r"C:\Program Files\OpenSSH\ssh.exe"
    args = [
        ssh_exe, "-i", key_path, "-o", "BatchMode=yes", "-o", "LogLevel=ERROR",
        "-o", f"UserKnownHostsFile={known_hosts}", f"root@{server_ip}", cmd,
    ]
    res = subprocess.run(args, capture_output=True, text=True, timeout=timeout)
    return res.returncode, res.stdout, res.stderr


def run_cli(cli_exe, args, timeout=30):
    res = subprocess.run([cli_exe] + args, capture_output=True, text=True, timeout=timeout)
    out = res.stdout.strip().splitlines()
    last = out[-1] if out else "{}"
    try:
        return res.returncode, json.loads(last)
    except Exception:
        return res.returncode, {"raw": res.stdout, "stderr": res.stderr}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--server", required=True)
    ap.add_argument("--local", required=True)
    ap.add_argument("--cli", default=r"build\win_tandem\chrono_tandem_cli.exe")
    ap.add_argument("--ssh-key", default=r".secrets\chrono_os_ed25519")
    ap.add_argument("--known-hosts", default=r".secrets\xeon_known_hosts")
    ap.add_argument("--jitter-sec", type=int, default=60)
    ap.add_argument("--out-json", default=r"probe_logs\phase4_cert_results.json")
    args = ap.parse_args()

    base = f"http://{args.server}:8080"

    # Fetch Admin token from Xeon /etc/chrono/rbac.json via SSH
    rc, out, err = run_ssh(args.server, args.ssh_key, args.known_hosts, "cat /etc/chrono/rbac.json")
    if rc != 0:
        print(f"[FATAL] SSH read rbac.json failed: {err}")
        sys.exit(1)
    rbac = json.loads(out)
    admin_tok = rbac.get("admin_token") or rbac.get("tokens", {}).get("Admin")
    if not admin_tok:
        print(f"[FATAL] Could not locate admin token in rbac.json: {list(rbac.keys())}")
        sys.exit(1)

    results = {"version": "0.4.0-tandem-hub", "tests": {}}

    # Ensure clean baseline: ON AIR off, NetEm off, test_source = 1 (deterministic 256-ch)
    api_json(base, "/api/v1/audio/on_air", admin_tok, "POST", {"locked": 0})
    api_json(base, "/api/v1/devtools/netem", admin_tok, "POST", {"iface": "eth0", "loss_pct": 0, "delay_ms": 0, "duration_sec": 1})
    api_json(base, "/api/v1/audio/preamp", admin_tok, "POST", {"ch": 0, "preamp_db_x10": 0, "polarity": 0})
    api_json(base, "/api/v1/audio/split_tap", admin_tok, "POST", {"ch": 0, "tap_mode": 0})
    api_json(base, "/api/v1/audio/tie_line", admin_tok, "POST", {"dir": 0, "active": 0})
    api_json(base, "/api/v1/audio/dual_path", admin_tok, "POST", {"enable": 0, "path_b_ip": args.local, "path_b_port": 50216, "drop_mask": 0})

    # =========================================================================
    # TEST 1: Live Dual-Console Tandem (Xeon Stage <-> workstation-node BroadcastDAW)
    # =========================================================================
    print("\n=== TEST 1: Live Dual-Console Tandem (Xeon <-> workstation-node BroadcastDAW) ===")
    api_json(base, "/api/v1/audio/test_source", admin_tok, "POST", {"mode": 1, "active_ch": 256})
    api_json(base, "/api/v1/audio/split_stream", admin_tok, "POST", {"dest_ip": args.local, "dest_port": 50210, "enable": 1})
    time.sleep(0.2)

    # 1a: Full-duplex 256-ch (32 Studio BroadcastDAW DSP + 224 Unity Direct) + Return RX to Xeon
    _, st_before = api_json(base, "/api/v1/audio/state", admin_tok)
    rc1a, r1a = run_cli(args.cli, ["--mode", "tandem", "--server", args.server, "--local", args.local,
                                   "--ms", "2500", "--dsp-ch", "32", "--tieline"])
    _, st_after = api_json(base, "/api/v1/audio/state", admin_tok)
    rx_frames_delta = st_after.get("aoip_rx_frames", 0) - st_before.get("aoip_rx_frames", 0)
    print(f"  [1a] Full-duplex: rx_frames={r1a.get('rx_frames')} tx_ret={r1a.get('tx_return_frames')} "
          f"xeon_aoip_rx_delta={rx_frames_delta} unity_max_err={r1a.get('unity_max_err')} manifest_pkts={r1a.get('manifest_packets')}")

    # 1b: Dynamic Stage Preamp Auto-Compensation (0.0 -> -9.0 -> +6.0 dB) with steady-state RMS check (< 0.03 dB)
    api_json(base, "/api/v1/audio/test_source", admin_tok, "POST", {"mode": 2, "active_ch": 16})
    comp_levels = []
    for p_x10 in (0, -90, 60):
        api_json(base, "/api/v1/audio/preamp", admin_tok, "POST", {"ch": 0, "preamp_db_x10": p_x10, "polarity": 0})
        time.sleep(0.15)
        _, rc_step = run_cli(args.cli, ["--mode", "tandem", "--server", args.server, "--local", args.local,
                                        "--ms", "800", "--dsp-ch", "1", "--comp"])
        mid_db = 0.5 * (rc_step.get("comp_rms_min_db", 0.0) + rc_step.get("comp_rms_max_db", 0.0))
        comp_levels.append((p_x10 * 0.1, rc_step.get("last_comp_db", 0.0), mid_db))
        print(f"  [1b] Preamp={p_x10*0.1:+.1f} dB -> CSPL1 Studio Comp={rc_step.get('last_comp_db',0.0):+.1f} dB -> Comp RMS={mid_db:.4f} dBFS")
    rms_vals = [x[2] for x in comp_levels]
    comp_err_db = max(rms_vals) - min(rms_vals)
    api_json(base, "/api/v1/audio/preamp", admin_tok, "POST", {"ch": 0, "preamp_db_x10": 0, "polarity": 0})

    # 1c: Studio requests TAP_POST_CLEAN + Tie-Line PTT -> Cue Dim -20.0 dB, 0.0 dB bleed into Stage PA
    api_json(base, "/api/v1/audio/split_tap", admin_tok, "POST", {"ch": 0, "tap_mode": 1})
    for mch in range(16):
        api_json(base, "/api/v1/audio/stage_fader", admin_tok, "POST", {"ch": mch, "fader_db_x10": 0, "muted": 1})
    time.sleep(0.15)
    _, st_pa_before = api_json(base, "/api/v1/audio/state", admin_tok)
    api_json(base, "/api/v1/audio/tie_line", admin_tok, "POST", {"dir": 1, "active": 1})
    time.sleep(0.2)
    _, st_tl = api_json(base, "/api/v1/audio/state", admin_tok)
    pa_bleed_diff = abs(st_tl["stage_pa_rms_x10"][0] - st_pa_before["stage_pa_rms_x10"][0])
    for mch in range(16):
        api_json(base, "/api/v1/audio/stage_fader", admin_tok, "POST", {"ch": mch, "fader_db_x10": 0, "muted": 0})
    cue_dim_x10 = st_tl.get("cue_dim_db_x10", 0)
    tap_applied = st_tl["channels"][0]["tap"]
    print(f"  [1c] TAP_POST_CLEAN={tap_applied}, Tie-Line Cue Dim={cue_dim_x10*0.1:.1f} dB, Stage PA bleed delta={pa_bleed_diff*0.1:.1f} dB")
    api_json(base, "/api/v1/audio/tie_line", admin_tok, "POST", {"dir": 0, "active": 0})
    api_json(base, "/api/v1/audio/split_tap", admin_tok, "POST", {"ch": 0, "tap_mode": 0})

    t1_ok = (r1a.get("rx_frames", 0) > 1000 and r1a.get("unity_max_err", 99) == 0 and
             rx_frames_delta > 500 and comp_err_db < 0.03 and
             tap_applied == 1 and cue_dim_x10 == -200 and pa_bleed_diff <= 1 and
             st_after.get("alsa_xruns", 1) == 0)
    results["tests"]["test1_tandem"] = {
        "pass": t1_ok, "rx_frames": r1a.get("rx_frames"), "tx_return_frames": r1a.get("tx_return_frames"),
        "xeon_aoip_rx_delta": rx_frames_delta, "unity_max_err": r1a.get("unity_max_err"),
        "manifest_packets": r1a.get("manifest_packets"), "comp_err_db": round(comp_err_db, 4),
        "comp_steps": comp_levels, "cue_dim_db": cue_dim_x10 * 0.1, "pa_bleed_db": pa_bleed_diff * 0.1,
        "alsa_xruns": st_after.get("alsa_xruns", 0),
    }
    print(f"  => TEST 1: {'PASS' if t1_ok else 'FAIL'} (comp_err={comp_err_db:.4f} dB)")

    # =========================================================================
    # TEST 2: SMPTE 2022-7 Dual-Path Hitless Failover + NetEm Guard on ON AIR
    # =========================================================================
    print("\n=== TEST 2: SMPTE 2022-7 Dual-Path Hitless Failover + NetEm ON AIR Guard ===")
    api_json(base, "/api/v1/audio/test_source", admin_tok, "POST", {"mode": 1, "active_ch": 64})
    api_json(base, "/api/v1/audio/dual_path", admin_tok, "POST", {"enable": 1, "path_b_ip": args.local, "path_b_port": 50216, "drop_mask": 0})
    time.sleep(0.15)

    def smpte_fault_injector():
        time.sleep(0.6)
        # 100% Path A drop
        api_json(base, "/api/v1/audio/dual_path", admin_tok, "POST", {"enable": 1, "path_b_ip": args.local, "path_b_port": 50216, "drop_mask": 1})
        time.sleep(0.7)
        # Restore both, then 100% Path B drop
        api_json(base, "/api/v1/audio/dual_path", admin_tok, "POST", {"enable": 1, "path_b_ip": args.local, "path_b_port": 50216, "drop_mask": 0})
        time.sleep(0.2)
        api_json(base, "/api/v1/audio/dual_path", admin_tok, "POST", {"enable": 1, "path_b_ip": args.local, "path_b_port": 50216, "drop_mask": 2})
        time.sleep(0.7)
        # Restore both + apply 10% netem loss on eth0 while dual path + RAID-6 active
        api_json(base, "/api/v1/audio/dual_path", admin_tok, "POST", {"enable": 1, "path_b_ip": args.local, "path_b_port": 50216, "drop_mask": 0})
        api_json(base, "/api/v1/devtools/netem", admin_tok, "POST", {"iface": "eth0", "loss_pct": 10, "delay_ms": 0, "duration_sec": 30})
        time.sleep(0.8)

    th_f = threading.Thread(target=smpte_fault_injector)
    th_f.start()
    _, r2 = run_cli(args.cli, ["--mode", "smpte", "--server", args.server, "--local", args.local, "--ms", "3400", "--dual"])
    th_f.join()

    # Now engage ON AIR = 1 and verify netem is AUTO-CLEARED and subsequent calls return HTTP 423 Locked!
    _, tel_pre_oa = api_json(base, "/api/v1/telemetry", admin_tok)
    api_json(base, "/api/v1/audio/on_air", admin_tok, "POST", {"locked": 1})
    time.sleep(0.2)
    _, tel_post_oa = api_json(base, "/api/v1/telemetry", admin_tok)
    ne_code_locked, ne_body_locked = api_json(base, "/api/v1/devtools/netem", admin_tok, "POST",
                                              {"iface": "eth0", "loss_pct": 5, "delay_ms": 0, "duration_sec": 10})
    api_json(base, "/api/v1/audio/on_air", admin_tok, "POST", {"locked": 0})
    api_json(base, "/api/v1/audio/dual_path", admin_tok, "POST", {"enable": 0, "path_b_ip": args.local, "path_b_port": 50216, "drop_mask": 0})

    print(f"  [2a] SMPTE 2022-7: rxA={r2.get('rx_packets_a')} rxB={r2.get('rx_packets_b')} "
          f"dedup_dropped={r2.get('rx_dedup_dropped')} frames={r2.get('rx_frames')} "
          f"lost={r2.get('lost_frames')} max_err={r2.get('unity_max_err')}")
    print(f"  [2b] NetEm Guard: pre_on_air={tel_pre_oa.get('netem_active')} -> post_on_air={tel_post_oa.get('netem_active')} "
          f"| locked_http={ne_code_locked}")
    t2_ok = (r2.get("rx_packets_a", 0) > 1000 and r2.get("rx_packets_b", 0) > 1000 and
             r2.get("rx_dedup_dropped", 0) > 500 and r2.get("lost_frames", 99) == 0 and
             r2.get("unity_max_err", 99) == 0 and tel_post_oa.get("netem_active", 1) == 0 and
             ne_code_locked == 423)
    results["tests"]["test2_smpte_netem"] = {
        "pass": t2_ok, "rx_packets_a": r2.get("rx_packets_a"), "rx_packets_b": r2.get("rx_packets_b"),
        "dedup_dropped": r2.get("rx_dedup_dropped"), "rx_frames": r2.get("rx_frames"),
        "lost_frames": r2.get("lost_frames"), "max_err": r2.get("unity_max_err"),
        "netem_cleared_on_air": (tel_post_oa.get("netem_active", 1) == 0),
        "netem_locked_http": ne_code_locked,
    }
    print(f"  => TEST 2: {'PASS' if t2_ok else 'FAIL'}")

    # =========================================================================
    # TEST 3: ULAC-IEM 0.50 ms (N=24, Aux 5) + 1+1 Twin-Tail under 5% Loss
    # =========================================================================
    print("\n=== TEST 3: ULAC-IEM 0.50 ms Mobile Stream + 1+1 Twin-Tail (5% Loss) ===")
    _, st_iem_pre = api_json(base, "/api/v1/audio/state", admin_tok)
    _, r3 = run_cli(args.cli, ["--mode", "iem", "--server", args.server, "--aux", "5", "--iem-n", "24",
                               "--ms", "2000", "--loss", "5.0"])
    _, st_iem_post = api_json(base, "/api/v1/audio/state", admin_tok)
    tx_pkts = st_iem_post.get("iem_tx_packets", [0]*16)
    aux5_tx = tx_pkts[4] - st_iem_pre.get("iem_tx_packets", [0]*16)[4]
    other_tx = sum((tx_pkts[i] - st_iem_pre.get("iem_tx_packets", [0]*16)[i]) for i in range(16) if i != 4)
    print(f"  [3] Aux5 0.5ms: rx_pkts={r3.get('iem_rx_packets')} sim_dropped={r3.get('iem_sim_dropped')} "
          f"twintail_recovered={r3.get('iem_twintail_recovered')} unrecovered_gaps={r3.get('iem_unrecovered_gaps')} "
          f"xeon_aux5_tx={aux5_tx} unsubscribed_aux_tx={other_tx}")
    t3_ok = (r3.get("iem_rx_packets", 0) > 1000 and r3.get("iem_sim_dropped", 0) > 20 and
             r3.get("iem_twintail_recovered", 0) >= r3.get("iem_sim_dropped", 0) - 1 and
             r3.get("iem_unrecovered_gaps", 99) == 0 and other_tx == 0)
    results["tests"]["test3_ulac_iem"] = {
        "pass": t3_ok, "rx_packets": r3.get("iem_rx_packets"), "sim_dropped": r3.get("iem_sim_dropped"),
        "twintail_recovered": r3.get("iem_twintail_recovered"), "unrecovered_gaps": r3.get("iem_unrecovered_gaps"),
        "decoded_samples": r3.get("iem_decoded_samples"), "unsubscribed_aux_tx": other_tx,
    }
    print(f"  => TEST 3: {'PASS' if t3_ok else 'FAIL'}")

    # =========================================================================
    # TEST 4: 64 Scenes (500 ms Morph) + Recall Safe + Restart Persistence
    # =========================================================================
    print("\n=== TEST 4: 64 Scenes (500 ms Morph) + Recall Safe + Restart Persistence ===")
    api_json(base, "/api/v1/audio/recall_safe", admin_tok, "POST", {"ch": 0, "safe": 0})
    api_json(base, "/api/v1/audio/stage_fader", admin_tok, "POST", {"ch": 0, "fader_db_x10": 0, "muted": 0})
    api_json(base, "/api/v1/audio/stage_fader", admin_tok, "POST", {"ch": 1, "fader_db_x10": 0, "muted": 0})
    time.sleep(0.1)
    api_json(base, "/api/v1/audio/scene/save", admin_tok, "POST", {"slot": 0})
    time.sleep(0.2)

    api_json(base, "/api/v1/audio/stage_fader", admin_tok, "POST", {"ch": 0, "fader_db_x10": -180, "muted": 0})
    api_json(base, "/api/v1/audio/stage_fader", admin_tok, "POST", {"ch": 1, "fader_db_x10": -240, "muted": 0})
    time.sleep(0.1)
    api_json(base, "/api/v1/audio/scene/save", admin_tok, "POST", {"slot": 1})
    time.sleep(0.2)

    # Restore Scene 0 instantly, arm Recall Safe on ch 0, then morph 500 ms -> Scene 1
    api_json(base, "/api/v1/audio/scene/recall", admin_tok, "POST", {"slot": 0, "morph_ms": 0})
    time.sleep(0.2)
    api_json(base, "/api/v1/audio/recall_safe", admin_tok, "POST", {"ch": 0, "safe": 1})
    time.sleep(0.1)
    api_json(base, "/api/v1/audio/scene/recall", admin_tok, "POST", {"slot": 1, "morph_ms": 500})
    time.sleep(0.25)
    _, st_mid = api_json(base, "/api/v1/audio/state", admin_tok)
    mid_f1 = st_mid["channels"][1]["fader_x10"]
    mid_morph = st_mid.get("morph_active", 0)
    time.sleep(0.45)
    _, st_end = api_json(base, "/api/v1/audio/state", admin_tok)
    end_f0 = st_end["channels"][0]["fader_x10"]
    end_f1 = st_end["channels"][1]["fader_x10"]

    # Force save active_show.chrshow & restart chrono_audiod via killall (PID 1 respawns automatically!)
    api_json(base, "/api/v1/audio/show/save", admin_tok, "POST", {})
    time.sleep(0.3)
    run_ssh(args.server, args.ssh_key, args.known_hosts, "killall chrono_audiod || true")
    time.sleep(2.5)
    _, st_res = api_json(base, "/api/v1/audio/state", admin_tok)
    restored_flag = st_res.get("show_restored_on_boot", 0)
    res_f0 = st_res["channels"][0]["fader_x10"]
    res_f1 = st_res["channels"][1]["fader_x10"]
    res_safe0 = st_res["channels"][0].get("recall_safe", 0)
    print(f"  [4] Mid-morph(250ms): active={mid_morph} ch1={mid_f1*0.1:.1f}dB | "
          f"Post-morph: ch0(RecallSafe)={end_f0*0.1:.1f}dB ch1={end_f1*0.1:.1f}dB | "
          f"Post-restart: restored={restored_flag} ch0={res_f0*0.1:.1f}dB ch1={res_f1*0.1:.1f}dB safe0={res_safe0}")

    # Restore clean 0 dB faders
    api_json(base, "/api/v1/audio/recall_safe", admin_tok, "POST", {"ch": 0, "safe": 0})
    api_json(base, "/api/v1/audio/stage_fader", admin_tok, "POST", {"ch": 1, "fader_db_x10": 0, "muted": 0})
    t4_ok = (mid_f1 < -20 and mid_f1 > -220 and end_f0 == 0 and end_f1 == -240 and
             restored_flag == 1 and res_f0 == 0 and res_f1 == -240 and res_safe0 == 1)
    results["tests"]["test4_scenes_persistence"] = {
        "pass": t4_ok, "mid_morph_ch1_db": mid_f1 * 0.1, "post_morph_ch0_safe_db": end_f0 * 0.1,
        "post_morph_ch1_db": end_f1 * 0.1, "show_restored_on_boot": restored_flag,
        "post_restart_ch1_db": res_f1 * 0.1, "post_restart_ch0_safe": res_safe0,
    }
    print(f"  => TEST 4: {'PASS' if t4_ok else 'FAIL'}")

    # =========================================================================
    # TEST 5: Simultaneous 260-ch RF64 Live Rec (CPU 10) + 25 MiB/s Vault Export (CPU 11)
    # =========================================================================
    print("\n=== TEST 5: Simultaneous 260-ch RF64 Rec (CPU 10) + Throttled Vault Export (CPU 11) ===")
    api_json(base, "/api/v1/audio/recorder", admin_tok, "POST", {"action": "start", "preroll_sec": 1})
    time.sleep(1.5)
    api_json(base, "/api/v1/audio/recorder", admin_tok, "POST", {"action": "stop", "preroll_sec": 1})
    time.sleep(0.5)
    _, vlist = api_json(base, "/api/v1/rec/list", admin_tok)
    wavs = sorted(vlist.get("files", []), key=lambda x: x.get("mtime", 0), reverse=True)
    target_wav = wavs[0]["name"] if wavs else ""
    dl_bytes = 20 * 1024 * 1024  # 20 MiB HTTP 206 Range slice

    # Start a NEW live 260-ch RF64 recording on CPU 10 while downloading 20 MiB from Vault on CPU 11!
    api_json(base, "/api/v1/audio/recorder", admin_tok, "POST", {"action": "start", "preroll_sec": 2})
    time.sleep(0.3)
    t_dl0 = time.monotonic()
    dl_code, dl_raw, dl_hdrs = http_req(
        base, f"/api/v1/rec/download?file={target_wav}", admin_tok,
        extra_headers={"Range": f"bytes=0-{dl_bytes - 1}"}, timeout=30
    )
    t_dl1 = time.monotonic()
    dl_mib_s = (len(dl_raw) / (1024.0 * 1024.0)) / max(0.001, (t_dl1 - t_dl0))
    dl_sha = hashlib.sha256(dl_raw).hexdigest()
    _, st_rec = api_json(base, "/api/v1/audio/state", admin_tok)
    api_json(base, "/api/v1/audio/recorder", admin_tok, "POST", {"action": "stop", "preroll_sec": 2})

    _, ref_sha_out, _ = run_ssh(
        args.server, args.ssh_key, args.known_hosts,
        f"dd if=/var/rec/{target_wav} bs=1048576 count=20 status=none | sha256sum | cut -d' ' -f1"
    )
    ref_sha = ref_sha_out.strip()
    chunk_max_ms = st_rec.get("rf64_chunk_max_us", 999999) / 1000.0
    rec_ov = st_rec.get("rf64_overruns", 99)
    print(f"  [5] Vault HTTP {dl_code} ({len(dl_raw)} B) @ {dl_mib_s:.2f} MiB/s (Core={dl_hdrs.get('X-Chrono-Vault-Core')}) "
          f"| SHA match={dl_sha == ref_sha} | Live RF64 overruns={rec_ov}, chunk_max={chunk_max_ms:.2f} ms")
    t5_ok = (dl_code == 206 and len(dl_raw) == dl_bytes and dl_sha == ref_sha and
             15.0 <= dl_mib_s <= 28.0 and rec_ov == 0 and chunk_max_ms < 5.0)
    results["tests"]["test5_rf64_vault"] = {
        "pass": t5_ok, "file": target_wav, "http_status": dl_code, "bytes": len(dl_raw),
        "rate_mib_s": round(dl_mib_s, 2), "vault_core": dl_hdrs.get("X-Chrono-Vault-Core"),
        "sha256_match": (dl_sha == ref_sha), "rec_overruns": rec_ov, "chunk_max_ms": round(chunk_max_ms, 2),
    }
    print(f"  => TEST 5: {'PASS' if t5_ok else 'FAIL'}")

    # =========================================================================
    # TEST 6: 60-Second Full-Duplex RT Jitter Audit on CPU 4-9 (< 15.0 us)
    # =========================================================================
    print(f"\n=== TEST 6: {args.jitter_sec}s Full-Duplex RT Jitter Audit on CPU 4-9 ===")
    api_json(base, "/api/v1/audio/test_source", admin_tok, "POST", {"mode": 1, "active_ch": 256})
    api_json(base, "/api/v1/audio/split_stream", admin_tok, "POST", {"dest_ip": args.local, "dest_port": 50210, "enable": 1})
    api_json(base, "/api/v1/audio/recorder", admin_tok, "POST", {"action": "start", "preroll_sec": 2})

    # Keep full-duplex workstation-node tandem client running during the RT jitter audit!
    cli_holder = {}
    def run_bg_tandem():
        _, cli_holder["rep"] = run_cli(
            args.cli, ["--mode", "tandem", "--server", args.server, "--local", args.local,
                       "--ms", str(args.jitter_sec * 1000), "--dsp-ch", "32"],
            timeout=args.jitter_sec + 30
        )
    th_t6 = threading.Thread(target=run_bg_tandem)
    th_t6.start()

    rc6, j_out, j_err = run_ssh(
        args.server, args.ssh_key, args.known_hosts,
        f"/usr/local/bin/chrono_cyclictest -d {args.jitter_sec} -i 250 -c 4,5,6,7,8,9 -p 95",
        timeout=args.jitter_sec + 30
    )
    th_t6.join()
    api_json(base, "/api/v1/audio/recorder", admin_tok, "POST", {"action": "stop", "preroll_sec": 2})
    api_json(base, "/api/v1/audio/split_stream", admin_tok, "POST", {"dest_ip": args.local, "dest_port": 50210, "enable": 0})
    _, st_final = api_json(base, "/api/v1/audio/state", admin_tok)

    max_us_all = 0.0
    core_jitter = {}
    for line in j_out.splitlines():
        parts = line.split()
        if len(parts) >= 7 and parts[0].startswith("CPU") and parts[1] == "SCHED_FIFO":
            cid = parts[0]
            kv = {
                "Samples": int(parts[2]),
                "Min": float(parts[3]),
                "Avg": float(parts[4]),
                "P99": float(parts[5]),
                "Max": float(parts[6]),
            }
            core_jitter[cid] = kv
            if kv["Max"] > max_us_all:
                max_us_all = kv["Max"]
    print(j_out.strip())
    t6_ok = (rc6 == 0 and len(core_jitter) == 6 and max_us_all < 15.0 and
             st_final.get("alsa_xruns", 1) == 0 and st_final.get("rt_alloc_count", 1) == 0)
    results["tests"]["test6_rt_jitter"] = {
        "pass": t6_ok, "duration_sec": args.jitter_sec, "max_us_overall": max_us_all,
        "cores": core_jitter, "alsa_xruns": st_final.get("alsa_xruns", 0),
        "rt_alloc_count": st_final.get("rt_alloc_count", 0),
        "tandem_rx_frames": cli_holder.get("rep", {}).get("rx_frames", 0),
        "tandem_unity_max_err": cli_holder.get("rep", {}).get("unity_max_err", -1),
    }
    print(f"  => TEST 6: {'PASS' if t6_ok else 'FAIL'} (Max={max_us_all:.2f} us, XRUN={st_final.get('alsa_xruns')}, rt_alloc={st_final.get('rt_alloc_count')})")

    all_pass = all(v["pass"] for v in results["tests"].values())
    results["all_pass"] = all_pass
    os.makedirs(os.path.dirname(args.out_json), exist_ok=True)
    with open(args.out_json, "w", encoding="utf-8") as f:
        json.dump(results, f, indent=2)
    print(f"\n=== PHASE 4 CERTIFICATION SUMMARY: {'ALL 6/6 PASSED' if all_pass else 'FAILED'} ===")
    sys.exit(0 if all_pass else 1)


if __name__ == "__main__":
    main()
