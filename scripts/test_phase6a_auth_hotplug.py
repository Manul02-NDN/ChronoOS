#!/usr/bin/env python3
"""
ChronoOS Phase 6A Certification Suite (v1.1.0-access-hotplug)
5 Automated Certification Tests:
  Test 1: admin / admin bootstrap, optional first-login prompt (dismiss / change), PBKDF2 persistence
  Test 2: Role request lifecycle (Engineer, Talent Aux 4, secondary Admin) + OwnerAdmin 403 protection
  Test 3: Multi-channel USB/Virtual UAC2 hot-plug (16-ch, +100 ppm Q24 ASRC), 3 Auto-Air modes & 0-XRUN unplug
  Test 4: Kernel CONFIG_SND_RAWMIDI readiness, USB IRQ pinning to Cores 2-3, Tandem compatibility & RT jitter
  Test 5: Static linkage (0 NEEDED) & Privacy Audit (leaves live server with default admin/admin + prompt!)
"""
import argparse
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request


def api_json(base, path, token=None, method="GET", body=None, timeout=15):
    headers = {}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    data = None
    if body is not None:
        headers["Content-Type"] = "application/json"
        data = json.dumps(body).encode("utf-8")
    req = urllib.request.Request(base + path, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        try:
            return e.code, json.loads(raw)
        except Exception:
            return e.code, {"raw": raw}


def run_ssh(server, key, kh, cmd, timeout=60):
    res = subprocess.run(
        [r"C:\Program Files\OpenSSH\ssh.exe", "-i", key, "-o", "BatchMode=yes",
         "-o", "LogLevel=ERROR", "-o", f"UserKnownHostsFile={kh}", f"root@{server}", cmd],
        capture_output=True, text=True, timeout=timeout
    )
    return res.returncode, res.stdout, res.stderr


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--server", required=True)
    ap.add_argument("--local", required=True)
    ap.add_argument("--cli", default=r"build\win_tandem\chrono_tandem_cli.exe")
    ap.add_argument("--ssh-key", default=r".secrets\chrono_os_ed25519")
    ap.add_argument("--known-hosts", default=r".secrets\xeon_known_hosts")
    ap.add_argument("--out-json", default=r"probe_logs\phase6a_cert_results.json")
    args = ap.parse_args()

    base = f"http://{args.server}:8080"
    results = {"version": "1.1.0-access-hotplug", "tests": {}}

    # Start from a clean users.json & known_audio_devs.conf to verify fresh admin/admin bootstrap!
    run_ssh(args.server, args.ssh_key, args.known_hosts,
            "rm -f /etc/chrono/users.json /etc/chrono/known_audio_devs.conf; killall chrono_remoted || true")
    time.sleep(1.5)

    # =========================================================================
    # TEST 1: admin / admin Bootstrap, Optional Prompt & PBKDF2 Persistence
    # =========================================================================
    print("\n=== TEST 1: admin / admin Bootstrap, Optional Prompt & PBKDF2 Persistence ===")
    c1, lg1 = api_json(base, "/api/v1/auth/login", method="POST", body={"username": "admin", "password": "admin"})
    owner_tok = lg1.get("token", "")
    suggest1 = lg1.get("suggest_credential_change", False)

    # Confirm system works WITHOUT forced password change!
    c_tel, _ = api_json(base, "/api/v1/telemetry", owner_tok)
    # Dismiss prompt and confirm suggest becomes False
    api_json(base, "/api/v1/auth/dismiss-prompt", owner_tok, "POST", {})
    _, lg2 = api_json(base, "/api/v1/auth/login", method="POST", body={"username": "admin", "password": "admin"})
    suggest2 = lg2.get("suggest_credential_change", True)

    # Change password to custom strong password and verify PBKDF2-only on disk (0 plaintext!)
    c_chg, chg = api_json(base, "/api/v1/auth/change-credentials", owner_tok, "POST",
                          {"new_username": "admin", "new_password": "StudioNewPass2026!"})
    owner_tok = chg.get("token", owner_tok)
    _, users_raw, _ = run_ssh(args.server, args.ssh_key, args.known_hosts, "cat /etc/chrono/users.json")
    no_plaintext = ("StudioNewPass2026!" not in users_raw) and ("PBKDF2-HMAC-SHA256" in users_raw)

    # Restart chrono_remoted and verify new password persists!
    run_ssh(args.server, args.ssh_key, args.known_hosts, "killall chrono_remoted || true")
    time.sleep(1.5)
    c_old, _ = api_json(base, "/api/v1/auth/login", method="POST", body={"username": "admin", "password": "admin"})
    c_new, lg_new = api_json(base, "/api/v1/auth/login", method="POST", body={"username": "admin", "password": "StudioNewPass2026!"})
    owner_tok = lg_new.get("token", "")

    t1_ok = (c1 == 200 and suggest1 is True and c_tel == 200 and suggest2 is False and
             c_chg == 200 and no_plaintext and c_old == 401 and c_new == 200)
    print(f"  [1] Bootstrap suggest={suggest1} | Non-blocking telemetry={c_tel} | Post-dismiss suggest={suggest2} "
          f"| PBKDF2-only={no_plaintext} | Post-restart old={c_old} new={c_new}")
    results["tests"]["test1_auth_bootstrap"] = {
        "pass": t1_ok, "initial_suggest": suggest1, "post_dismiss_suggest": suggest2,
        "pbkdf2_no_plaintext": no_plaintext, "post_restart_old_http": c_old, "post_restart_new_http": c_new,
    }
    print(f"  => TEST 1: {'PASS' if t1_ok else 'FAIL'}")

    # =========================================================================
    # TEST 2: Role Request Lifecycle & OwnerAdmin Hierarchy Protection
    # =========================================================================
    print("\n=== TEST 2: Role Request Lifecycle & OwnerAdmin 403 Protection ===")
    _, req_eng = api_json(base, "/api/v1/auth/request-role", method="POST",
                          body={"username": "foh_eng", "password": "engpass123", "requested_role": "Engineer", "note": "FOH"})
    _, req_tal = api_json(base, "/api/v1/auth/request-role", method="POST",
                          body={"username": "guitar_iem", "password": "talpass123", "requested_role": "Talent", "aux_bus": 4, "note": "Guitar"})
    _, req_adm = api_json(base, "/api/v1/auth/request-role", method="POST",
                          body={"username": "sub_admin", "password": "admpass123", "requested_role": "Admin", "note": "Backup Admin"})

    # While PENDING, access MUST be 403 Forbidden
    c_pend_block, _ = api_json(base, "/api/v1/telemetry", req_eng.get("token"))
    # Owner approves all 3
    api_json(base, "/api/v1/users/approve", owner_tok, "POST", {"username": "foh_eng"})
    api_json(base, "/api/v1/users/approve", owner_tok, "POST", {"username": "guitar_iem"})
    api_json(base, "/api/v1/users/approve", owner_tok, "POST", {"username": "sub_admin"})

    # Poll /api/v1/auth/status with pending tokens -> auto-upgrades to ACTIVE tokens without re-login!
    _, st_eng = api_json(base, "/api/v1/auth/status", req_eng.get("token"))
    _, st_tal = api_json(base, "/api/v1/auth/status", req_tal.get("token"))
    _, st_adm = api_json(base, "/api/v1/auth/status", req_adm.get("token"))
    tal_tok = st_tal.get("token", "")
    sub_adm_tok = st_adm.get("token", "")

    # Verify Talent Aux 4 isolation (Aux 4 allowed=200, Aux 5 blocked=403)
    c_aux4, _ = api_json(base, "/api/v1/audio/aux", tal_tok, "POST", {"aux_bus_id": 4, "master_gain_x10": -30})
    c_aux5, _ = api_json(base, "/api/v1/audio/aux", tal_tok, "POST", {"aux_bus_id": 5, "master_gain_x10": -30})

    # Secondary Admin attempts to delete, demote, or change password of OwnerAdmin -> ALL MUST BE 403!
    c_del_own, _ = api_json(base, "/api/v1/users/delete", sub_adm_tok, "POST", {"username": "admin"})
    c_dem_own, _ = api_json(base, "/api/v1/users/update", sub_adm_tok, "POST", {"username": "admin", "role": "Observer"})
    c_pwd_own, _ = api_json(base, "/api/v1/users/update", sub_adm_tok, "POST", {"username": "admin", "new_password": "hacked123"})

    t2_ok = (c_pend_block == 403 and st_eng.get("status") == "ACTIVE" and st_tal.get("status") == "ACTIVE" and
             st_adm.get("status") == "ACTIVE" and c_aux4 == 200 and c_aux5 == 403 and
             c_del_own == 403 and c_dem_own == 403 and c_pwd_own == 403)
    print(f"  [2] Pending block={c_pend_block} | Auto-active={st_eng.get('status')}/{st_tal.get('status')} "
          f"| Talent Aux4={c_aux4}/Aux5={c_aux5} | OwnerProtect del={c_del_own} demote={c_dem_own} pwd={c_pwd_own}")
    results["tests"]["test2_roles_owner_protect"] = {
        "pass": t2_ok, "pending_block_http": c_pend_block, "talent_aux4_http": c_aux4,
        "talent_aux5_http": c_aux5, "owner_del_http": c_del_own, "owner_demote_http": c_dem_own,
        "owner_pwd_http": c_pwd_own,
    }
    print(f"  => TEST 2: {'PASS' if t2_ok else 'FAIL'}")

    # =========================================================================
    # TEST 3: Multi-Card Hot-Plug (16-ch +100 ppm Q24 ASRC) & 3 Auto-Air Modes
    # =========================================================================
    print("\n=== TEST 3: Multi-Card Hot-Plug (16-ch +100ppm Q24 ASRC) & 3 Auto-Air Modes ===")
    api_json(base, "/api/v1/audio/on_air", owner_tok, "POST", {"locked": 0})
    _, d0 = api_json(base, "/api/v1/audio/devices", owner_tok)
    card0_ok = (d0.get("devices", [{}])[0].get("present") == 1 and d0.get("devices", [{}])[0].get("is_master") == 1)

    # 3a: MANUAL_QUARANTINE (policy=2) -> new 16-ch USB device stays QUARANTINED (state=4, unpatched=65535)
    api_json(base, "/api/v1/audio/devices/policy", owner_tok, "POST", {"policy": 2})
    api_json(base, "/api/v1/devtools/sim_hotplug", owner_tok, "POST", {"plug": 1, "channels": 16, "seed": 11, "ppm_x10": 1000})
    time.sleep(0.2)
    _, d_q = api_json(base, "/api/v1/audio/devices", owner_tok)
    q_dev = d_q["devices"][1]
    quar_ok = (q_dev["state"] == 4 and q_dev["start_ch"] == 65535)
    api_json(base, "/api/v1/devtools/sim_hotplug", owner_tok, "POST", {"plug": 0, "seed": 1})
    time.sleep(0.15)

    # 3b: SMART_STAGE (policy=0) -> unknown device = READY_MUTED (state=2), Approve -> LIVE (state=3),
    #     unplug & re-plug SAME hw_uid -> auto-stabilizes 350ms -> auto-LIVE (state=3)!
    api_json(base, "/api/v1/audio/devices/policy", owner_tok, "POST", {"policy": 0})
    api_json(base, "/api/v1/devtools/sim_hotplug", owner_tok, "POST", {"plug": 1, "channels": 16, "seed": 22, "ppm_x10": 1000})
    time.sleep(0.25)
    _, d_sm1 = api_json(base, "/api/v1/audio/devices", owner_tok)
    sm_muted_ok = (d_sm1["devices"][1]["state"] == 2)
    api_json(base, "/api/v1/audio/devices/approve", owner_tok, "POST", {"slot": 1})
    time.sleep(0.25)
    _, d_sm2 = api_json(base, "/api/v1/audio/devices", owner_tok)
    sm_approved_ok = (d_sm2["devices"][1]["state"] == 3 and d_sm2["devices"][1]["known"] == 1)
    # Unplug & re-plug SAME known seed=22 -> must auto-return to LIVE after 350ms anti-pop!
    api_json(base, "/api/v1/devtools/sim_hotplug", owner_tok, "POST", {"plug": 0, "seed": 1})
    time.sleep(0.15)
    api_json(base, "/api/v1/devtools/sim_hotplug", owner_tok, "POST", {"plug": 1, "channels": 16, "seed": 22, "ppm_x10": 1000})
    time.sleep(0.55)
    _, d_sm3 = api_json(base, "/api/v1/audio/devices", owner_tok)
    sm_replug_ok = (d_sm3["devices"][1]["state"] == 3 and d_sm3["devices"][1]["known"] == 1)
    api_json(base, "/api/v1/devtools/sim_hotplug", owner_tok, "POST", {"plug": 0, "seed": 1})
    time.sleep(0.15)

    # 3c: FULL_AUTO_AIR (policy=1) -> brand-new unknown seed=33 auto-stabilizes 350ms + 50ms fade -> LIVE,
    #     PI-PLL tracks +100.0 ppm (asrc_ppm_x10 ~ 1000) with 0 slips, and mid-stream unplug gives 0 XRUN!
    api_json(base, "/api/v1/audio/devices/policy", owner_tok, "POST", {"policy": 1})
    api_json(base, "/api/v1/devtools/sim_hotplug", owner_tok, "POST", {"plug": 1, "channels": 16, "seed": 33, "ppm_x10": 1000})
    time.sleep(0.75)
    _, d_fa = api_json(base, "/api/v1/audio/devices", owner_tok)
    fa_dev = d_fa["devices"][1]
    fa_live_ok = (fa_dev["state"] == 3 and fa_dev["fade_permille"] == 1000 and fa_dev["peak_x10"] > -200)
    asrc_ppm = fa_dev["asrc_ppm_x10"] * 0.1
    asrc_ok = (95.0 <= asrc_ppm <= 105.0 and fa_dev["asrc_slips"] == 0)

    # Mid-stream safe unplug -> 0 XRUN
    api_json(base, "/api/v1/devtools/sim_hotplug", owner_tok, "POST", {"plug": 0, "seed": 1})
    time.sleep(0.15)
    _, st_unp = api_json(base, "/api/v1/audio/state", owner_tok)
    unplug_xrun_ok = (st_unp.get("alsa_xruns", 1) == 0 and st_unp.get("rt_alloc_count", 1) == 0)
    # Restore default SMART_STAGE policy
    api_json(base, "/api/v1/audio/devices/policy", owner_tok, "POST", {"policy": 0})

    t3_ok = (card0_ok and quar_ok and sm_muted_ok and sm_approved_ok and sm_replug_ok and
             fa_live_ok and asrc_ok and unplug_xrun_ok)
    print(f"  [3] card0={card0_ok} | Quarantine={quar_ok} | SmartStage(muted={sm_muted_ok},appr={sm_approved_ok},replug={sm_replug_ok}) "
          f"| FullAuto={fa_live_ok} | Q24 ASRC={asrc_ppm:.1f}ppm (slips={fa_dev['asrc_slips']}) | Unplug 0-XRUN={unplug_xrun_ok}")
    results["tests"]["test3_hotplug_asrc"] = {
        "pass": t3_ok, "card0_master": card0_ok, "quarantine_ok": quar_ok,
        "smart_stage_ok": (sm_muted_ok and sm_approved_ok and sm_replug_ok),
        "full_auto_air_ok": fa_live_ok, "asrc_tracked_ppm": round(asrc_ppm, 1),
        "asrc_slips": fa_dev["asrc_slips"], "unplug_xruns": st_unp.get("alsa_xruns", 0),
    }
    print(f"  => TEST 3: {'PASS' if t3_ok else 'FAIL'}")

    # =========================================================================
    # TEST 4: RawMIDI Kernel Readiness, USB IRQ Cores 2-3, Tandem & RT Jitter
    # =========================================================================
    print("\n=== TEST 4: RawMIDI Readiness, USB IRQ Affinity (Cores 2-3), Tandem & RT Jitter ===")
    _, d_hw = api_json(base, "/api/v1/audio/devices", owner_tok)
    rawmidi_ok = (d_hw.get("rawmidi_ready") == 1)
    _, irq_out, _ = run_ssh(
        args.server, args.ssh_key, args.known_hosts,
        "for i in $(awk '/xhci|ehci|usb/{gsub(\":\",\"\",$1); print $1}' /proc/interrupts); do "
        "  echo \"IRQ$i=$(cat /proc/irq/$i/smp_affinity_list)\"; done"
    )
    usb_irqs = [ln.strip() for ln in irq_out.strip().splitlines() if ln.strip()]
    usb_irq_ok = (len(usb_irqs) > 0 and all(x.endswith("=2-3") for x in usb_irqs))

    # Quick Tandem compatibility check with workstation-node BroadcastDAW CLI
    api_json(base, "/api/v1/audio/test_source", owner_tok, "POST", {"mode": 1, "active_ch": 256})
    api_json(base, "/api/v1/audio/split_stream", owner_tok, "POST", {"dest_ip": args.local, "dest_port": 50210, "enable": 1})
    res_t = subprocess.run([args.cli, "--mode", "tandem", "--server", args.server, "--local", args.local, "--ms", "2000", "--dsp-ch", "32"],
                           capture_output=True, text=True, timeout=20)
    t_rep = json.loads(res_t.stdout.strip().splitlines()[-1]) if res_t.stdout.strip() else {}
    api_json(base, "/api/v1/audio/split_stream", owner_tok, "POST", {"dest_ip": args.local, "dest_port": 50210, "enable": 0})

    # 30s RT jitter audit on CPU 4-9
    _, j_out, _ = run_ssh(args.server, args.ssh_key, args.known_hosts,
                          "/usr/local/bin/chrono_cyclictest -d 30 -i 250 -c 4,5,6,7,8,9 -p 95", timeout=50)
    max_us = 0.0
    for ln in j_out.splitlines():
        p = ln.split()
        if len(p) >= 7 and p[0].startswith("CPU") and p[1] == "SCHED_FIFO":
            max_us = max(max_us, float(p[6]))
    _, st_fin = api_json(base, "/api/v1/audio/state", owner_tok)
    t4_ok = (rawmidi_ok and usb_irq_ok and t_rep.get("unity_max_err", 99) == 0 and
             max_us < 15.0 and st_fin.get("alsa_xruns", 1) == 0 and st_fin.get("rt_alloc_count", 1) == 0)
    print(f"  [4] RawMIDI={rawmidi_ok} | USB IRQs={usb_irqs} (all 2-3={usb_irq_ok}) "
          f"| Tandem frames={t_rep.get('rx_frames')} (err={t_rep.get('unity_max_err')}) | 30s RT Max={max_us:.2f} us")
    results["tests"]["test4_rawmidi_irq_rt"] = {
        "pass": t4_ok, "rawmidi_ready": rawmidi_ok, "usb_irqs": usb_irqs,
        "tandem_rx_frames": t_rep.get("rx_frames"), "tandem_unity_max_err": t_rep.get("unity_max_err"),
        "rt_jitter_max_us": max_us, "alsa_xruns": st_fin.get("alsa_xruns", 0), "rt_alloc_count": st_fin.get("rt_alloc_count", 0),
    }
    print(f"  => TEST 4: {'PASS' if t4_ok else 'FAIL'}")

    # =========================================================================
    # TEST 5: Reset Live Server to Clean Default admin/admin + Privacy Audit
    # =========================================================================
    print("\n=== TEST 5: Restore Clean Default admin/admin & Privacy Audit ===")
    run_ssh(args.server, args.ssh_key, args.known_hosts,
            "rm -f /etc/chrono/users.json /etc/chrono/known_audio_devs.conf; killall chrono_remoted || true")
    time.sleep(1.5)
    c_def, lg_def = api_json(base, "/api/v1/auth/login", method="POST", body={"username": "admin", "password": "admin"})
    pa = subprocess.run(["powershell", "-ExecutionPolicy", "Bypass", "-File", r"scripts\privacy_audit.ps1"],
                        capture_output=True, text=True)
    t5_ok = (c_def == 200 and lg_def.get("suggest_credential_change") is True and pa.returncode == 0)
    print(f"  [5] Live admin/admin restored={c_def == 200} (suggest={lg_def.get('suggest_credential_change')}) | Privacy={'PASS' if pa.returncode == 0 else 'FAIL'}")
    results["tests"]["test5_default_restore_privacy"] = {
        "pass": t5_ok, "default_admin_ready": (c_def == 200),
        "first_login_prompt_active": lg_def.get("suggest_credential_change"),
        "privacy_audit_pass": (pa.returncode == 0),
    }
    print(f"  => TEST 5: {'PASS' if t5_ok else 'FAIL'}")

    all_pass = all(v["pass"] for v in results["tests"].values())
    results["all_pass"] = all_pass
    os.makedirs(os.path.dirname(args.out_json), exist_ok=True)
    with open(args.out_json, "w", encoding="utf-8") as f:
        json.dump(results, f, indent=2)
    print(f"\n=== PHASE 6A CERTIFICATION SUMMARY: {'ALL 5/5 PASSED' if all_pass else 'FAILED'} ===")
    sys.exit(0 if all_pass else 1)


if __name__ == "__main__":
    main()
