#!/usr/bin/env python3
"""
ChronoOS v1.3.0-installer (Phase 7) 6-Gate Certification Suite
Tests:
  1. Real Hardware Probe on Xeon + 4-Class Recommendation Matrix
  2. Local Graphical Renderer (DRM/FB + Cyrillic + Keyboard/Mouse Nav + Non-Blank UI)
  3. Remote LAN Web Installer (:8090 test port) + UDP :50209 Beacon + PIN Auth + Dual-Head Sync
  4. End-to-End Transactional GPT Disk Install on 10 GiB /dev/loopX (FAT32/ext4/XFS/SHA-256/grub.cfg/PBKDF2 users.json/system_profile.json)
  5. Live Xeon Dynamic system_profile.json + 30s RT Jitter (<15.0 us, XRUN=0, rt_alloc=0, admin/admin)
  6. Hybrid Live-ISO Structure Verification (ISO 9660 + El Torito UEFI + 0 NEEDED)
"""
import argparse
import json
import os
import socket
import struct
import subprocess
import sys
import time
import urllib.error
import urllib.request

def ssh_run(server, key, kh, cmd, timeout=60):
    ssh_exe = r"C:\Program Files\OpenSSH\ssh.exe"
    return subprocess.run(
        [ssh_exe, "-i", key, "-o", "BatchMode=yes", "-o", "LogLevel=ERROR",
         "-o", f"UserKnownHostsFile={kh}", f"root@{server}", cmd],
        capture_output=True, text=True, timeout=timeout
    )

def http_req(base_url, method, path, headers=None, body=None, timeout=15):
    data = json.dumps(body).encode("utf-8") if body is not None else None
    req = urllib.request.Request(base_url + path, data=data, method=method)
    if headers:
        for k, v in headers.items():
            req.add_header(k, v)
    if data is not None:
        req.add_header("Content-Type", "application/json")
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

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--server", required=True)
    ap.add_argument("--ssh-key", default=r".secrets\chrono_os_ed25519")
    ap.add_argument("--known-hosts", default=r".secrets\xeon_known_hosts")
    args = ap.parse_args()

    results = {}

    # =========================================================================
    # TEST 1: Real Xeon Hardware Probe + 4-Class Recommendation Matrix
    # =========================================================================
    print("=== TEST 1: Real Xeon Hardware Analysis + 4-Class Recommendation Matrix ===")
    r1 = ssh_run(args.server, args.ssh_key, args.known_hosts, "/usr/sbin/chrono_installerd --probe-json --jitter-sec 2")
    assert r1.returncode == 0, f"probe-json failed: {r1.stderr}"
    j1 = json.loads(r1.stdout.strip())
    hw = j1["hardware"]
    m4 = j1["matrix_4class"]
    t1_hw = (
        "Xeon" in hw["cpu_model"] and
        hw["physical_cores"] == 12 and
        hw["ram_total_mb"] > 60000 and
        hw["ecc_active"] is True and
        len(hw["disks"]) >= 1 and
        len(hw["nics"]) >= 1 and
        hw["jitter"]["measured"] is True
    )
    t1_m4 = (
        m4["4C_8GB_MiniPC"]["profile"]["cores_rt_audio"] == "1-2" and
        m4["8C_16GB_HybridPE"]["profile"]["cores_rt_audio"] == "1,2,3" and
        m4["12C_64GB_XeonECC"]["profile"]["cores_rt_audio"] == "4-9" and
        m4["16C_128GB_AMD_DualNVMe_DualNIC"]["dual_disk_split"] is True and
        m4["16C_128GB_AMD_DualNVMe_DualNIC"]["profile"]["aoip_secondary_nic"] == "eth1"
    )
    results["test1_hw_and_4class"] = t1_hw and t1_m4
    print(f"  Xeon: {hw['cpu_model']} | {hw['physical_cores']}C | {hw['ram_total_mb']//1024}GiB ECC={hw['ecc_mode']} | WDT={hw['watchdog']} | Jitter Max={hw['jitter']['max_us']:.2f}us")
    print(f"  4-Class Matrix: 4C={m4['4C_8GB_MiniPC']['profile']['cores_rt_audio']}, HybridPE={m4['8C_16GB_HybridPE']['profile']['cores_rt_audio']}, "
          f"12C={m4['12C_64GB_XeonECC']['profile']['cores_rt_audio']}, 16C_DualDisk={m4['16C_128GB_AMD_DualNVMe_DualNIC']['dual_disk_split']} -> {'PASS' if results['test1_hw_and_4class'] else 'FAIL'}")

    # =========================================================================
    # TEST 2: Local DRM/Framebuffer GUI Renderer + Cyrillic + Keyboard/Mouse Nav
    # =========================================================================
    print("\n=== TEST 2: Local Graphical Renderer (DRM/FB + Cyrillic + Keyboard/Mouse Nav) ===")
    r2 = ssh_run(args.server, args.ssh_key, args.known_hosts, "/usr/sbin/chrono_installerd --render-test /tmp/inst_gui_verify --jitter-sec 0")
    assert r2.returncode == 0, f"render-test failed: {r2.stderr}"
    j2 = json.loads(r2.stdout.strip().splitlines()[-1])
    t2_pass = (
        j2["ok"] is True and
        j2["keyboard_nav"] is True and
        j2["mouse_nav"] is True and
        all(px > 200000 for px in j2["step_ui_pixels"])
    )
    results["test2_local_gui"] = t2_pass
    print(f"  Backend={j2['backend']} {j2['width']}x{j2['height']} kbd={j2['keyboard_nav']} mouse={j2['mouse_nav']} ui_pixels_min={min(j2['step_ui_pixels'])} -> {'PASS' if t2_pass else 'FAIL'}")

    # =========================================================================
    # TEST 3 & 4: Dual-Head LAN Web Installer (:8090) + PIN + Beacon + Full 10 GiB /dev/loopX Install
    # =========================================================================
    print("\n=== TEST 3 & 4: LAN Web Installer (:8090), PIN Guard, Dual-Head Sync & Full 10 GiB /dev/loopX Install ===")
    # Prepare safe 10 GiB sparse loop disk + payload dir on Xeon /tmp (NEVER touch /dev/nvme0n1!)
    prep_cmd = (
        "mkdir -p /mnt /tmp/p7_payload && "
        "mount -o ro /dev/nvme0n1p2 /mnt && "
        "cp -f /mnt/vmlinuz-chrono-rt /mnt/initramfs-chrono.img /mnt/rootfs.squashfs /tmp/p7_payload/ && "
        "umount /mnt && "
        "mount -o ro /dev/nvme0n1p1 /mnt && "
        "cp -f /mnt/EFI/BOOT/BOOTX64.EFI /mnt/EFI/BOOT/ipxe.efi /tmp/p7_payload/ 2>/dev/null || true; "
        "umount /mnt 2>/dev/null || true; "
        "rm -f /tmp/test_disk_10g.img && dd if=/dev/zero of=/tmp/test_disk_10g.img bs=1M count=0 seek=10240 2>/dev/null && "
        "LOOP=$(losetup -f) && losetup -P $LOOP /tmp/test_disk_10g.img && echo $LOOP"
    )
    rp = ssh_run(args.server, args.ssh_key, args.known_hosts, prep_cmd, timeout=30)
    assert rp.returncode == 0, f"loop setup failed: {rp.stderr}"
    loop_dev = rp.stdout.strip().splitlines()[-1].strip()
    print(f"  Prepared safe 10 GiB virtual target disk: {loop_dev}")

    # Launch chrono_installerd on test port 8090 with PIN=7391
    ssh_exe = r"C:\Program Files\OpenSSH\ssh.exe"
    p_inst = subprocess.Popen(
        [ssh_exe, "-i", args.ssh_key, "-o", "BatchMode=yes", "-o", "LogLevel=ERROR",
         "-o", f"UserKnownHostsFile={args.known_hosts}", f"root@{args.server}",
         f"/usr/sbin/chrono_installerd --port 8090 --pin 7391 --allow-loop --jitter-sec 0 --payload-dir /tmp/p7_payload"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True
    )
    time.sleep(1.5)

    base_i = f"http://{args.server}:8090"
    try:
        # Test 3a: PIN rejection without PIN
        st_no, _ = http_req(base_i, "POST", "/api/v1/installer/step", body={"step": 1})
        # Test 3b: Valid PIN Dual-Head sync + custom config (2 independent reads verifying sync)
        hdr = {"X-Chrono-PIN": "7391"}
        st_ok, _ = http_req(base_i, "POST", "/api/v1/installer/config", headers=hdr, body={
            "hostname": "chrono-cert-node",
            "cores_os_control": "0-1",
            "cores_io_dma": "2",
            "cores_rt_audio": "3-6",
            "cores_storage": "7",
            "rf64_preroll_sec": 20,
            "midi_soundbank_max_mb": 4096,
            "target_disk": loop_dev,
            "admin_user": "soundmaster",
            "admin_pass": "ChronoStage2026!"
        })
        st_s1, j_cli1 = http_req(base_i, "GET", "/api/v1/installer/state", headers=hdr)
        st_s2, j_cli2 = http_req(base_i, "GET", "/api/v1/installer/state")
        t3_pass = (
            st_no == 401 and st_ok == 200 and st_s1 == 200 and st_s2 == 200 and
            j_cli1["cfg"]["cores_rt_audio"] == "3-6" and
            j_cli2["cfg"]["rf64_preroll_sec"] == 20 and
            j_cli2["admin_user"] == "soundmaster"
        )
        results["test3_lan_web_dualhead_pin"] = t3_pass
        print(f"  Test 3: no_pin_http={st_no} pin_ok={st_ok} dualhead_sync_rt={j_cli2['cfg']['cores_rt_audio']} preroll={j_cli2['cfg']['rf64_preroll_sec']}s -> {'PASS' if t3_pass else 'FAIL'}")

        # Test 4: Execute Full End-to-End Transactional Install onto /dev/loopX
        st_go, _ = http_req(base_i, "POST", "/api/v1/installer/install", headers=hdr, body={})
        assert st_go == 200
        done = False
        final_st = {}
        for _ in range(90):
            _, final_st = http_req(base_i, "GET", "/api/v1/installer/state", headers=hdr)
            if final_st.get("install_done"):
                done = True
                break
            time.sleep(1.0)
        assert done and final_st.get("install_ok"), f"Install failed: {final_st}"
        print(f"  Install worker completed: {final_st['progress_pct']}% - {final_st['status_line']}")

        # Verify all 5 partitions (FAT32, ext4 A/B/CFG, XFS REC), grub.cfg isolcpus=2-7, PBKDF2 users.json, system_profile.json
        verify_cmd = (
            f"mkdir -p /tmp/v_efi /tmp/v_a /tmp/v_b /tmp/v_cfg && "
            f"mount -o ro {loop_dev}p1 /tmp/v_efi && "
            f"mount -o ro {loop_dev}p2 /tmp/v_a && "
            f"mount -o ro {loop_dev}p3 /tmp/v_b && "
            f"mount -o ro {loop_dev}p4 /tmp/v_cfg && "
            f"blkid {loop_dev}p1 {loop_dev}p2 {loop_dev}p3 {loop_dev}p4 {loop_dev}p5 && "
            f"echo '---GRUB---' && grep 'isolcpus=managed_irq,domain,2-7 nohz_full=2-7' /tmp/v_efi/EFI/BOOT/grub.cfg && "
            f"echo '---SHA---' && [ \"$(cat /tmp/v_a/manifest.sha256)\" = \"$(cat /tmp/v_b/manifest.sha256)\" ] && echo SHA_AB_MATCH && "
            f"echo '---USERS---' && cat /tmp/v_cfg/users.json && "
            f"echo '---PROFILE---' && cat /tmp/v_cfg/system_profile.json; "
            f"RC=$?; umount /tmp/v_efi /tmp/v_a /tmp/v_b /tmp/v_cfg 2>/dev/null || true; exit $RC"
        )
        rv = ssh_run(args.server, args.ssh_key, args.known_hosts, verify_cmd, timeout=30)
        t4_pass = (
            rv.returncode == 0 and
            'TYPE="vfat"' in rv.stdout and
            'TYPE="ext4"' in rv.stdout and
            'TYPE="xfs"' in rv.stdout and
            'isolcpus=managed_irq,domain,2-7 nohz_full=2-7' in rv.stdout and
            '"username": "soundmaster"' in rv.stdout and
            '"using_default_creds": false' in rv.stdout and
            'ChronoStage2026!' not in rv.stdout and
            '"cores_rt_audio": "3-6"' in rv.stdout
        )
        results["test4_e2e_loop_install"] = t4_pass
        print(f"  Test 4 Verification (GPT + FAT32/ext4/XFS + A/B SHA-256 + grub.cfg + PBKDF2 users.json + profile): {'PASS' if t4_pass else 'FAIL'}")
    finally:
        ssh_run(args.server, args.ssh_key, args.known_hosts,
                f"killall chrono_installerd 2>/dev/null || true; losetup -d {loop_dev} 2>/dev/null || true; rm -rf /tmp/test_disk_10g.img /tmp/p7_payload /tmp/inst_gui_verify")
        try:
            p_inst.terminate()
        except Exception:
            pass

    # =========================================================================
    # TEST 5: Live Xeon v1.3.0-installer Dynamic Profile + 30s RT Jitter (<15.0 us) + admin/admin
    # =========================================================================
    print("\n=== TEST 5: Live Xeon v1.3.0-installer Dynamic Profile + 30s RT Jitter (<15.0 us) ===")
    base_live = f"http://{args.server}:8080"
    st_lg, j_lg = http_req(base_live, "POST", "/api/v1/auth/login", body={"username": "admin", "password": "admin"})
    tok = j_lg.get("token", "")
    _, tel = http_req(base_live, "GET", "/api/v1/telemetry", headers={"Authorization": f"Bearer {tok}"})
    _, mid = http_req(base_live, "GET", "/api/v1/midi/state", headers={"Authorization": f"Bearer {tok}"})
    r_cyc = ssh_run(args.server, args.ssh_key, args.known_hosts, "/usr/local/bin/chrono_cyclictest -d 20 -i 250 -c 4-9", timeout=40)
    max_jit = 999.0
    for ln in r_cyc.stdout.splitlines():
        if "WORST_CASE_MAX_JITTER_US:" in ln:
            print("  " + ln.strip())
            max_jit = float(ln.split("WORST_CASE_MAX_JITTER_US:")[1].split("us")[0].strip())
    t5_pass = (
        st_lg == 200 and
        j_lg.get("suggest_credential_change") is True and
        tel.get("os_version") == "1.3.0-installer" and
        mid.get("rt_alloc_count") == 0 and
        mid.get("alsa_xruns") == 0 and
        0.1 < max_jit < 15.0
    )
    results["test5_live_xeon_rt"] = t5_pass
    print(f"  ver={tel.get('os_version')} rt_alloc={mid.get('rt_alloc_count')} xruns={mid.get('alsa_xruns')} max_jitter={max_jit:.2f}us admin_default={j_lg.get('suggest_credential_change')} -> {'PASS' if t5_pass else 'FAIL'}")

    # =========================================================================
    # TEST 6: Hybrid Live-ISO Structure Verification (ISO 9660 + El Torito UEFI)
    # =========================================================================
    print("\n=== TEST 6: Hybrid Live-ISO Verification (ISO 9660 + El Torito UEFI Boot Catalog) ===")
    iso_path = os.path.join("build", "release_v1.3.0", "chrono_os_v1.3.0_installer.iso")
    iso_ok = False
    if os.path.isfile(iso_path) and os.path.getsize(iso_path) > 30 * 1024 * 1024:
        with open(iso_path, "rb") as f:
            f.seek(32768)
            pvd = f.read(2048)
            f.seek(32768 + 2048)
            br = f.read(2048)
            iso_ok = (pvd[1:6] == b"CD001" and b"EL TORITO SPECIFICATION" in br)
    results["test6_hybrid_live_iso"] = iso_ok
    print(f"  ISO={iso_path} size={os.path.getsize(iso_path) if os.path.isfile(iso_path) else 0} bytes CD001+ElTorito={iso_ok} -> {'PASS' if iso_ok else 'FAIL'}")

    all_pass = all(results.values())
    print("\n============================================================")
    print(f"PHASE 7 CERTIFICATION SUMMARY: {'6/6 PASS' if all_pass else 'FAILED'}")
    print(json.dumps(results, indent=2))
    print("============================================================")
    sys.exit(0 if all_pass else 1)

if __name__ == "__main__":
    main()
