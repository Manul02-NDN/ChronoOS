#!/usr/bin/env python3
"""
ChronoOS v1.2.0-midi-stage (Phase 6B) 7-Gate Certification Suite
Runs dual-machine HIL tests between workstation-node (Windows) and ChronoOS Xeon Server.
"""
import argparse
import json
import math
import os
import struct
import subprocess
import sys
import time
import urllib.error
import urllib.request

def http_req(base_url, method, path, token=None, body=None, content_type="application/json", timeout=15):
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

def make_24bit_wav_bytes(freq_hz=110.0, duration_s=0.15, sr=48000):
    n = int(sr * duration_s)
    pcm = bytearray(n * 3)
    for i in range(n):
        t = i / float(sr)
        val = math.sin(2.0 * math.pi * freq_hz * t) * math.exp(-t * 8.0) * 0.85
        iv = max(-8388607, min(8388607, int(val * 8388607.0)))
        if iv < 0:
            iv += (1 << 24)
        pcm[i * 3 + 0] = iv & 0xFF
        pcm[i * 3 + 1] = (iv >> 8) & 0xFF
        pcm[i * 3 + 2] = (iv >> 16) & 0xFF
    data_sz = len(pcm)
    hdr = struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF", 36 + data_sz, b"WAVE",
        b"fmt ", 16, 1, 1, sr, sr * 3, 3, 24,
        b"data", data_sz
    )
    return hdr + bytes(pcm)

def inject_raw(base, tok, b0, b1=0, b2=0, length=3, port=0, offset_ns=0):
    return http_req(base, "POST", "/api/v1/devtools/midi/inject", tok, {
        "action": "raw", "port": port, "b0": b0, "b1": b1, "b2": b2, "len": length, "offset_ns": offset_ns
    })

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--server", required=True, help="ChronoOS server IP")
    ap.add_argument("--local-ip", required=True, help="workstation-node local LAN IP")
    ap.add_argument("--bridge", default=r"build\win_tandem\chrono_lan_midi_bridge.exe")
    ap.add_argument("--ssh-key", default=r".secrets\chrono_os_ed25519")
    ap.add_argument("--known-hosts", default=r".secrets\xeon_known_hosts")
    args = ap.parse_args()

    base = f"http://{args.server}:8080"
    results = {}

    # Login with default admin / admin
    st, j = http_req(base, "POST", "/api/v1/auth/login", body={"username": "admin", "password": "admin"})
    assert st == 200 and j.get("token"), f"Login failed: {st} {j}"
    tok = j["token"]
    print(f"[LOGIN] OK (role={j.get('role')}, suggest_change={j.get('suggest_credential_change')})")

    # Clean any previous cert_kit so FactoryDrums is active for Test 2 (and clean after Test 7)
    ssh_exe = r"C:\Program Files\OpenSSH\ssh.exe"
    subprocess.run(
        [ssh_exe, "-i", args.ssh_key, "-o", "BatchMode=yes", "-o", "LogLevel=ERROR",
         "-o", f"UserKnownHostsFile={args.known_hosts}", f"root@{args.server}",
         "rm -rf /var/rec/instruments/cert_kit"],
        capture_output=True, timeout=5
    )

    # Make sure ON AIR is off during devtools tests
    http_req(base, "POST", "/api/v1/on_air", tok, {"locked": False})
    http_req(base, "POST", "/api/v1/midi/panic", tok, {})
    time.sleep(0.1)

    # =========================================================================
    # TEST 1: RawMIDI byte-stream, Running Status, SysEx skip, Sub-Block & MIDI Learn
    # =========================================================================
    print("\n=== TEST 1: RawMIDI Running Status, SysEx, Sub-Block Offset & MIDI Learn ===")
    http_req(base, "POST", "/api/v1/midi/learn", tok, {"mode": 1, "target_type": 1, "target_idx": 0})
    time.sleep(0.05)
    # 1) SysEx start + payload + interleaved Real-Time Clock 0xF8 + SysEx end
    inject_raw(base, tok, 0xF0, 0x7E, 0x7F, 3, port=0)
    inject_raw(base, tok, 0xF8, 0x01, 0xF7, 3, port=0)
    # 2) Note On Ch 1 (Note 60 vel 110) with sub-block offset 500 us (24 samples)
    inject_raw(base, tok, 0x90, 60, 110, 3, port=0, offset_ns=500000)
    # 3) Running Status Note On (Note 64 vel 105, NO status byte!)
    inject_raw(base, tok, 64, 105, 0, 2, port=0, offset_ns=250000)
    # 4) MIDI CC 7 = 100 on Ch 1 -> captured by MIDI Learn & updates Stage Fader Ch 0!
    inject_raw(base, tok, 0xB0, 7, 100, 3, port=0)
    time.sleep(0.12)
    _, ms1 = http_req(base, "GET", "/api/v1/midi/state", tok)
    t1_pass = (
        ms1["learn_active"] == 0 and
        ms1["learn_last_cc"] == 7 and
        ms1["active_voices"] >= 2 and
        abs(ms1["last_onset_err_samples"]) <= 1 and
        ms1["rt_alloc_count"] == 0
    )
    print(f"  learn_active={ms1['learn_active']} learn_last_cc={ms1['learn_last_cc']} "
          f"active_voices={ms1['active_voices']} onset_err={ms1['last_onset_err_samples']} "
          f"fader_ch0={ms1['stage_fader_ch0']} rt_alloc={ms1['rt_alloc_count']} -> {'PASS' if t1_pass else 'FAIL'}")
    results["test1_rawmidi_learn"] = t1_pass
    http_req(base, "POST", "/api/v1/midi/panic", tok, {})
    time.sleep(0.1)

    # =========================================================================
    # TEST 2: Discrete 16-ch USB Multi-Out (0.0 crosstalk), Foldback & Hi-Hat Choke
    # =========================================================================
    print("\n=== TEST 2: Discrete 16-ch USB Multi-Out, 2-ch Foldback & Hi-Hat Choke (46->42) ===")
    http_req(base, "POST", "/api/v1/devtools/midi/inject", tok, {"action": "usb_out_ch", "channels": 16})
    http_req(base, "POST", "/api/v1/midi/click", tok, {"enable": 1, "bpm_x10": 1800, "stem": 13, "gain_x10": 0})
    # Trigger Kick (Ch10 N36 -> Out 1), Snare (Ch10 N38 -> Out 2), FM EP (Ch1 N60 -> Out 8-9), Bass (Ch2 N36 -> Out 10)
    inject_raw(base, tok, 0x99, 36, 120, 3, port=0)
    inject_raw(base, tok, 0x99, 38, 120, 3, port=0)
    inject_raw(base, tok, 0x90, 60, 115, 3, port=0)
    inject_raw(base, tok, 0x91, 36, 115, 3, port=0)
    time.sleep(0.06)
    _, ms2 = http_req(base, "GET", "/api/v1/midi/state", tok)
    peaks = ms2["usb_out_peaks_x10"]
    # Out 1 (idx 0), Out 2 (idx 1), Out 8-9 (idx 7-8), Out 10 (idx 9) active; Out 7 (idx 6) & Out 13 (idx 12) silent (-900 = -90.0 dBFS digital zero floor)
    discrete_ok = (peaks[0] > -400 and peaks[1] > -400 and peaks[7] > -400 and peaks[8] > -400 and
                   peaks[9] > -400 and peaks[6] <= -895 and peaks[12] <= -895)

    # Test Hi-Hat Choke: Open HH (46) then Closed HH (42) on Ch 10
    http_req(base, "POST", "/api/v1/midi/click", tok, {"enable": 0})
    http_req(base, "POST", "/api/v1/midi/panic", tok, {})
    time.sleep(0.06)
    inject_raw(base, tok, 0x99, 46, 120, 3, port=0) # Open Hi-Hat (900 ms decay)
    time.sleep(0.05)
    _, hh_open = http_req(base, "GET", "/api/v1/midi/state", tok)
    open_pk = hh_open["usb_out_peaks_x10"][2]
    inject_raw(base, tok, 0x99, 42, 120, 3, port=0) # Closed Hi-Hat chokes Open Hi-Hat in 2 ms!
    time.sleep(0.15)
    _, hh_choked = http_req(base, "GET", "/api/v1/midi/state", tok)
    choke_ok = (open_pk > -350 and hh_choked["active_voices"] == 0)

    # Test 2-ch Auto Stereo Foldback toggle
    http_req(base, "POST", "/api/v1/devtools/midi/inject", tok, {"action": "usb_out_ch", "channels": 2})
    time.sleep(0.05)
    _, fb_st = http_req(base, "GET", "/api/v1/midi/state", tok)
    fb_ok = (fb_st["usb_out_foldback"] == 1 and fb_st["usb_out_patch"][13]["fb_excl"] == 1)
    http_req(base, "POST", "/api/v1/devtools/midi/inject", tok, {"action": "usb_out_ch", "channels": 16})

    t2_pass = discrete_ok and choke_ok and fb_ok
    print(f"  Out1={peaks[0]/10:.1f} Out2={peaks[1]/10:.1f} Out8={peaks[7]/10:.1f} Out10={peaks[9]/10:.1f} "
          f"Crosstalk(Out7)={peaks[6]/10:.1f}dB | HH_Open={open_pk/10:.1f}dB ChokedVoices={hh_choked['active_voices']} "
          f"| Foldback={fb_ok} -> {'PASS' if t2_pass else 'FAIL'}")
    results["test2_multiout_choke"] = t2_pass

    # =========================================================================
    # TEST 3: Live Hot-Load .sfz + 24-bit WAV into ECC RAM (RCU Swap, rt_alloc == 0)
    # =========================================================================
    print("\n=== TEST 3: Live Hot-Load .sfz + 24-bit WAV into ECC RAM (Atomic RCU Swap) ===")
    _, before_sfz = http_req(base, "GET", "/api/v1/midi/state", tok)
    gen_before = before_sfz["sfz_rcu_gen"]
    wav_bytes = make_24bit_wav_bytes(95.0, 0.20, 48000)
    sfz_text = (
        "<group> output=1\n"
        "<region> key=36 sample=custom_kick.wav\n"
        "<region> key=38 output=2 sample=custom_kick.wav\n"
    ).encode("utf-8")
    st_w, jw = http_req(base, "POST", "/api/v1/midi/instruments/upload?bank=cert_kit&file=custom_kick.wav",
                        tok, body=wav_bytes, content_type="application/octet-stream")
    st_s, js = http_req(base, "POST", "/api/v1/midi/instruments/upload?bank=cert_kit&file=kit.sfz&reload=1",
                        tok, body=sfz_text, content_type="application/octet-stream")
    time.sleep(0.25)
    inject_raw(base, tok, 0x99, 36, 127, 3, port=0)
    time.sleep(0.05)
    _, after_sfz = http_req(base, "GET", "/api/v1/midi/state", tok)
    t3_pass = (
        st_w == 200 and st_s == 200 and
        after_sfz["sfz_rcu_gen"] > gen_before and
        after_sfz["sfz_regions"] >= 2 and
        after_sfz["usb_out_peaks_x10"][0] > -300 and
        after_sfz["rt_alloc_count"] == 0
    )
    print(f"  gen {gen_before}->{after_sfz['sfz_rcu_gen']} regions={after_sfz['sfz_regions']} "
          f"bytes={after_sfz['sfz_bytes']} bank={after_sfz['instruments'][0]['bank']} "
          f"Out1={after_sfz['usb_out_peaks_x10'][0]/10:.1f}dB rt_alloc={after_sfz['rt_alloc_count']} -> {'PASS' if t3_pass else 'FAIL'}")
    results["test3_sfz_rcu_hotload"] = t3_pass
    http_req(base, "POST", "/api/v1/midi/panic", tok, {})
    time.sleep(0.1)

    # =========================================================================
    # TEST 4: USB-MIDI Cable Unplug Mid-Chord (6 Notes + CC64=127 -> 0 Stuck Notes!)
    # =========================================================================
    print("\n=== TEST 4: USB-MIDI Cable Unplug Mid-Chord + CC64=127 -> 0 Stuck Notes (Xeon & LAN) ===")
    p_unplug = subprocess.Popen(
        [args.bridge, "--server", args.server, "--local-ip", args.local_ip, "--mode", "direct", "--verify-sec", "2.0", "--json"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True
    )
    time.sleep(0.25)
    # Hold Sustain CC64=127 + 6-note chord on Port 0 Ch 1
    inject_raw(base, tok, 0xB0, 64, 127, 3, port=0)
    for n in [60, 64, 67, 71, 74, 79]:
        inject_raw(base, tok, 0x90, n, 110, 3, port=0)
    time.sleep(0.10)
    _, mid_chord = http_req(base, "GET", "/api/v1/midi/state", tok)
    held_voices = mid_chord["active_voices"]
    # Yank USB cable on Port 0!
    http_req(base, "POST", "/api/v1/devtools/midi/inject", tok, {"action": "unplug", "port": 0})
    time.sleep(0.35)
    _, after_unplug = http_req(base, "GET", "/api/v1/midi/state", tok)
    out_u, _ = p_unplug.communicate(timeout=5)
    ju = json.loads(out_u.strip().splitlines()[-1]) if out_u.strip() else {}
    t4_pass = (
        held_voices >= 6 and
        after_unplug["active_voices"] == 0 and
        after_unplug["unplug_panics"] >= 1 and
        ju.get("rx_events", 0) >= 6 and
        ju.get("stuck_notes", 99) == 0
    )
    print(f"  held={held_voices} -> after_unplug={after_unplug['active_voices']} panics={after_unplug['unplug_panics']} "
          f"| LAN_rx_ev={ju.get('rx_events')} LAN_stuck={ju.get('stuck_notes')} -> {'PASS' if t4_pass else 'FAIL'}")
    results["test4_unplug_zero_stuck"] = t4_pass

    # =========================================================================
    # TEST 5: Dual-Machine Live LAN MIDI Hub (Multicast + 2 Unicast Peers + 5% Loss + Reverse TX)
    # =========================================================================
    print("\n=== TEST 5: Dual-Machine LAN MIDI Hub (Multicast + 2 Unicast + 5% Loss + Reverse LAN->Xeon) ===")
    http_req(base, "POST", "/api/v1/midi/lan/config", tok, {"multicast": 1, "fwd_mask": 65535, "tx_clock": 1, "sim_loss_pct": 5})
    p_mcast = subprocess.Popen(
        [args.bridge, "--server", args.server, "--local-ip", args.local_ip, "--multicast", "--no-sub", "--mode", "direct", "--verify-sec", "3.0", "--json"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True
    )
    p_uni1 = subprocess.Popen(
        [args.bridge, "--server", args.server, "--local-ip", args.local_ip, "--mode", "direct", "--name", "WinPeer-Direct", "--verify-sec", "3.0", "--json"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True
    )
    p_uni2 = subprocess.Popen(
        [args.bridge, "--server", args.server, "--local-ip", args.local_ip, "--mode", "audio-synced", "--name", "WinPeer-Sync", "--verify-sec", "3.0", "--json"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True
    )
    time.sleep(0.35)
    # Inject 16 Note On/Off pairs across Port 0 and Port 1 (32 events) under 5% UDP loss
    for k in range(16):
        note = 48 + k
        pidx = k % 2
        inject_raw(base, tok, 0x90, note, 100, 3, port=pidx)
        time.sleep(0.02)
        inject_raw(base, tok, 0x80, note, 0, 3, port=pidx)
        time.sleep(0.02)

    jm = json.loads(p_mcast.communicate(timeout=6)[0].strip().splitlines()[-1])
    j1 = json.loads(p_uni1.communicate(timeout=6)[0].strip().splitlines()[-1])
    j2 = json.loads(p_uni2.communicate(timeout=6)[0].strip().splitlines()[-1])
    http_req(base, "POST", "/api/v1/midi/lan/config", tok, {"multicast": 1, "fwd_mask": 65535, "tx_clock": 1, "sim_loss_pct": 0})

    # Reverse direction: workstation-node -> Xeon :50215 triggers FM EP on Xeon!
    _, pre_rev = http_req(base, "GET", "/api/v1/midi/state", tok)
    rev_res = subprocess.run(
        [args.bridge, "--server", args.server, "--local-ip", args.local_ip, "--send-note", "0", "64", "120", "--verify-sec", "0.35", "--json"],
        capture_output=True, text=True, timeout=5
    )
    time.sleep(0.06)
    _, post_rev = http_req(base, "GET", "/api/v1/midi/state", tok)
    rev_ok = (post_rev["lan_midi_rx_events"] > pre_rev["lan_midi_rx_events"] and post_rev["usb_out_peaks_x10"][7] > -400)

    t5_pass = (
        j1["rx_events"] >= 30 and j1["stuck_notes"] == 0 and j1["deduped"] > 0 and (j1["port_mask_seen"] & 0x3) == 0x3 and
        j2["rx_events"] >= 30 and j2["stuck_notes"] == 0 and j2["deduped"] > 0 and
        jm["rx_events"] >= 30 and jm["stuck_notes"] == 0 and
        rev_ok
    )
    print(f"  Mcast: rx={jm['rx_events']} dedup={jm['deduped']} stuck={jm['stuck_notes']} ports={bin(jm['port_mask_seen'])}")
    print(f"  Uni1(Direct): rx={j1['rx_events']} dedup={j1['deduped']} stuck={j1['stuck_notes']} jitter={j1['max_dejitter_ms']:.2f}ms")
    print(f"  Uni2(AudioSync): rx={j2['rx_events']} dedup={j2['deduped']} stuck={j2['stuck_notes']} jitter={j2['max_dejitter_ms']:.2f}ms")
    print(f"  Reverse LAN->Xeon: rx_ev {pre_rev['lan_midi_rx_events']}->{post_rev['lan_midi_rx_events']} FM_EP_Out8={post_rev['usb_out_peaks_x10'][7]/10:.1f}dB -> {'PASS' if t5_pass else 'FAIL'}")
    results["test5_lan_midi_hub"] = t5_pass
    http_req(base, "POST", "/api/v1/midi/panic", tok, {})

    # =========================================================================
    # TEST 6: 30s 256-Voice Polyphony + 64-ch Stage DSP + 16-ch USB Out + CPU 4-9 RT Jitter
    # =========================================================================
    print("\n=== TEST 6: 30s 256-Voice Polyphony + 64-ch Stage DSP + CPU 4-9 RT Jitter (<15.0 us) ===")
    # Pre-load 256-voice polyphony before starting the 30s jitter capture, then sustain via UDP :50215
    for ch in range(5):
        for n in range(36, 92):
            inject_raw(base, tok, 0x90 | ch, n, 105, 3, port=0)
    time.sleep(0.25)
    _, pre6 = http_req(base, "GET", "/api/v1/midi/state", tok)
    pre6_xruns = pre6["alsa_xruns"]
    p_cyc = subprocess.Popen(
        [ssh_exe, "-i", args.ssh_key, "-o", "BatchMode=yes", "-o", "LogLevel=ERROR",
         "-o", f"UserKnownHostsFile={args.known_hosts}", f"root@{args.server}",
         "/usr/local/bin/chrono_cyclictest -d 30 -i 250 -c 4-9"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True
    )
    # Sustain dense polyphony via native LAN MIDI UDP bridge (real LVSP 0x8 traffic!)
    t_end = time.time() + 28.0
    step = 0
    while time.time() < t_end:
        subprocess.run(
            [args.bridge, "--server", args.server, "--local-ip", args.local_ip,
             "--send-note", str(step % 5), str(40 + ((step * 7) % 44)), "110",
             "--no-sub", "--verify-sec", "0.05", "--json"],
            capture_output=True, text=True, timeout=3
        )
        step += 1
        time.sleep(0.25)

    cyc_out, _ = p_cyc.communicate(timeout=20)
    max_jit_us = 0.0
    for line in cyc_out.splitlines():
        if line.startswith("CPU") or "WORST_CASE_MAX_JITTER_US" in line:
            print("  " + line.strip())
        if "WORST_CASE_MAX_JITTER_US:" in line:
            try:
                max_jit_us = float(line.split("WORST_CASE_MAX_JITTER_US:")[1].split("us")[0].strip())
            except Exception:
                pass

    _, ms6 = http_req(base, "GET", "/api/v1/midi/state", tok)
    http_req(base, "POST", "/api/v1/midi/panic", tok, {})
    delta_xruns = ms6["alsa_xruns"] - pre6_xruns
    t6_pass = (
        ms6["peak_voices"] >= 128 and
        ms6["dsp_proc_us_avg"] < 1000 and
        delta_xruns == 0 and
        ms6["rt_alloc_count"] == 0 and
        0.1 < max_jit_us < 15.0
    )
    print(f"  peak_voices={ms6['peak_voices']} stolen={ms6['voices_stolen']} dsp_avg={ms6['dsp_proc_us_avg']}us "
          f"delta_xruns={delta_xruns} (total={ms6['alsa_xruns']}) rt_alloc={ms6['rt_alloc_count']} max_jitter={max_jit_us:.2f}us -> {'PASS' if t6_pass else 'FAIL'}")
    results["test6_256v_rt_jitter"] = t6_pass

    # =========================================================================
    # TEST 7: Factory Image v1.2.0 + Clean Default admin/admin Check
    # =========================================================================
    print("\n=== TEST 7: Factory Image v1.2.0 & Clean Default admin/admin Verification ===")
    fimg = os.path.join("build", "release_v1.2.0", "chrono_os_v1.2.0_factory.img")
    fimg_ok = os.path.isfile(fimg) and os.path.getsize(fimg) > 30 * 1024 * 1024
    st_adm, j_adm = http_req(base, "POST", "/api/v1/auth/login", body={"username": "admin", "password": "admin"})
    adm_ok = (st_adm == 200 and j_adm.get("suggest_credential_change") is True)
    t7_pass = fimg_ok and adm_ok
    print(f"  factory_img={fimg_ok} ({os.path.getsize(fimg) if fimg_ok else 0} bytes) admin_default={adm_ok} -> {'PASS' if t7_pass else 'FAIL'}")
    results["test7_factory_and_admin"] = t7_pass

    all_pass = all(results.values())
    print("\n============================================================")
    print(f"PHASE 6B CERTIFICATION SUMMARY: {'7/7 PASS' if all_pass else 'FAILED'}")
    print(json.dumps(results, indent=2))
    print("============================================================")
    sys.exit(0 if all_pass else 1)

if __name__ == "__main__":
    main()
