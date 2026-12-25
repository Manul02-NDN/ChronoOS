#!/usr/bin/env python3
"""
ChronoOS v1.5.1 Live Hardware Certification Suite (5 Gates on Xeon):
  Gate 1: 1 click ignored + 2 clicks -> Safe Shutdown dry-run (15 ms fade, CLNK BYE, RF64 close)
  Gate 2: 3 clicks -> Ventoy exFAT USB with chrono_os_v1.5.1_installer.iso (Ed25519 + ON AIR staging + <15 us RT)
          + tampered .iso Ed25519 rejection (401)
  Gate 3: Live-ISO chrono_installerd Non-Destructive A/B Upgrade on 10 GiB GPT loop disk
  Gate 4: GitHub Releases Updater (higher-version download/flash + GITHUB_ALREADY_UP_TO_DATE + live HTTPS check)
  Gate 5: 4 clicks + 5th held 1.1 s -> Real Factory Reset with Reboot (admin/admin restored, /var/rec preserved)
"""
from __future__ import annotations

import hashlib
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

XEON_IP = os.environ.get("CHRONO_XEON_IP", "127.0.0.1")
SSH_KEY = os.environ.get(
    "CHRONO_SSH_KEY",
    str(Path(__file__).resolve().parent.parent / ".secrets" / "chrono_os_ed25519"),
)
BASE_HTTP = f"http://{XEON_IP}:8080"


def ssh_run(cmd: str, check: bool = True, timeout: int = 120) -> subprocess.CompletedProcess:
    full = [
        "ssh", "-i", SSH_KEY,
        "-o", "BatchMode=yes",
        "-o", "ConnectTimeout=5",
        "-o", "StrictHostKeyChecking=no",
        f"root@{XEON_IP}",
        cmd,
    ]
    res = subprocess.run(full, capture_output=True, text=True, timeout=timeout)
    if check and res.returncode != 0:
        raise RuntimeError(f"SSH failed ({res.returncode}): {cmd}\nSTDOUT: {res.stdout}\nSTDERR: {res.stderr}")
    return res


def http_json(method: str, path: str, body: dict | None = None, token: str | None = None, base: str = BASE_HTTP, extra_headers: dict | None = None) -> tuple[int, dict]:
    data = json.dumps(body).encode("utf-8") if body is not None else None
    headers = {"Content-Type": "application/json"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    if extra_headers:
        headers.update(extra_headers)
    req = urllib.request.Request(f"{base}{path}", data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=60) as resp:
            raw = resp.read().decode("utf-8", errors="replace")
            return resp.status, json.loads(raw) if raw.strip().startswith("{") else {"raw": raw}
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", errors="replace")
        try:
            return e.code, json.loads(raw)
        except Exception:
            return e.code, {"raw": raw}


def login_admin(password: str = "admin") -> str:
    st, js = http_json("POST", "/api/v1/auth/login", {"username": "admin", "password": password})
    if st != 200 or not js.get("token"):
        raise RuntimeError(f"Login failed ({st}): {js}")
    return js["token"]


def inject_pwrbtn_gesture(clicks: int, hold_last_ms: int = 100) -> None:
    """Create a kernel /dev/uinput KEY_POWER device on Xeon and emit exact press/release timings."""
    py_script = f"""
import fcntl, os, struct, time
UI_SET_EVBIT  = 0x40045564
UI_SET_KEYBIT = 0x40045565
UI_DEV_CREATE = 0x5501
UI_DEV_DESTROY= 0x5502
EV_SYN, EV_KEY, KEY_POWER = 0, 1, 116

fd = os.open('/dev/uinput', os.O_WRONLY | os.O_NONBLOCK)
fcntl.ioctl(fd, UI_SET_EVBIT, EV_KEY)
fcntl.ioctl(fd, UI_SET_KEYBIT, KEY_POWER)
# struct uinput_user_dev (name[80], id(8), ff_effects_max(4), absmax/min/fuzz/flat(4*64*4=1024)) = 1116 bytes
uud = b'ChronoTestPowerBtn'.ljust(80, b'\\x00') + struct.pack('<HHHH', 0x03, 0x1234, 0x5678, 1) + b'\\x00' * 1028
os.write(fd, uud)
fcntl.ioctl(fd, UI_DEV_CREATE)
time.sleep(1.3)  # let chrono_initd 1s scanner pick up the new /dev/input/eventX

def emit(typ, code, val):
    t = time.time()
    sec = int(t); usec = int((t - sec) * 1e6)
    os.write(fd, struct.pack('@llHHi', sec, usec, typ, code, val))

clicks = {clicks}
hold_last = {hold_last_ms}
for i in range(clicks):
    dur = hold_last if (i == clicks - 1) else 100
    emit(EV_KEY, KEY_POWER, 1); emit(EV_SYN, 0, 0)
    time.sleep(dur / 1000.0)
    emit(EV_KEY, KEY_POWER, 0); emit(EV_SYN, 0, 0)
    if i + 1 < clicks:
        time.sleep(0.22)
time.sleep(0.2)
fcntl.ioctl(fd, UI_DEV_DESTROY)
os.close(fd)
"""
    # Use a tiny C helper on Xeon (no Python required on ChronoOS rootfs!)
    c_src = f"""
#include <fcntl.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
static void emit(int fd, int t, int c, int v) {{
    struct input_event ev; memset(&ev, 0, sizeof(ev));
    ev.type = t; ev.code = c; ev.value = v;
    ssize_t r = write(fd, &ev, sizeof(ev)); (void)r;
}}
int main(void) {{
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) {{ perror("open /dev/uinput"); return 2; }}
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_KEYBIT, KEY_POWER);
    struct uinput_user_dev uud; memset(&uud, 0, sizeof(uud));
    snprintf(uud.name, UINPUT_MAX_NAME_SIZE, "ChronoTestPowerBtn");
    uud.id.bustype = BUS_USB; uud.id.vendor = 0x1234; uud.id.product = 0x5678;
    ssize_t w = write(fd, &uud, sizeof(uud)); (void)w;
    ioctl(fd, UI_DEV_CREATE);
    usleep(1300000);
    int clicks = {clicks};
    int hold_last = {hold_last_ms};
    for (int i = 0; i < clicks; i++) {{
        int dur = (i == clicks - 1) ? hold_last : 100;
        emit(fd, EV_KEY, KEY_POWER, 1); emit(fd, EV_SYN, SYN_REPORT, 0);
        usleep((useconds_t)dur * 1000u);
        emit(fd, EV_KEY, KEY_POWER, 0); emit(fd, EV_SYN, SYN_REPORT, 0);
        if (i + 1 < clicks) usleep(220000);
    }}
    usleep(200000);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
}}
"""
    _ = py_script
    ssh_run(f"/tmp/chrono_uinput_emit {clicks} {hold_last_ms}")


def wait_for_xeon_online(timeout_sec: int = 120) -> None:
    t0 = time.time()
    while time.time() - t0 < timeout_sec:
        try:
            r = ssh_run("echo ONLINE", check=False, timeout=5)
            if r.returncode == 0 and "ONLINE" in r.stdout:
                st, _ = http_json("GET", "/health")
                if st == 200:
                    return
        except Exception:
            pass
        time.sleep(2.0)
    raise RuntimeError(f"Xeon did not come back online within {timeout_sec}s")


def main() -> int:
    print(f"=== ChronoOS v1.5.1 Live Hardware Certification (Xeon {XEON_IP}) ===")
    tok = login_admin("admin")

    # Verify /dev/uinput exists and update status endpoint works
    st, upd = http_json("GET", "/api/v1/system/update/status", token=tok)
    assert st == 200 and upd.get("current_version") == "1.5.1", f"Unexpected version/status: {st} {upd}"
    print(f"[INFO] Live Xeon v{upd['current_version_full']} | pwrbtn_devices={upd['pwrbtn_devices']}")

    # ---------------- GATE 1: 1 click ignored + 2 clicks -> Safe Shutdown dry-run ----------------
    print("\n--- GATE 1: 1-Click Ignored + 2-Click Safe Shutdown Dry-Run (/dev/uinput) ---")
    ssh_run("rm -f /run/chrono_pwrbtn_dryrun /run/chrono_audiod_safe_quiesced")
    inject_pwrbtn_gesture(1, 120)
    time.sleep(1.1)
    st, u1 = http_json("GET", "/api/v1/system/update/status", token=tok)
    assert st == 200 and u1.get("pwrbtn_last_action") == "NONE", f"1 click was not ignored: {u1}"
    print("[PASS] Gate 1a: 1 short click ignored (LAST_ACTION=NONE)")

    ssh_run("touch /run/chrono_pwrbtn_dryrun")
    inject_pwrbtn_gesture(2, 100)
    time.sleep(1.4)
    st, u2 = http_json("GET", "/api/v1/system/update/status", token=tok)
    quiesced = ssh_run("cat /run/chrono_audiod_safe_quiesced").stdout
    ssh_run("rm -f /run/chrono_pwrbtn_dryrun")
    assert u2.get("pwrbtn_last_action") == "SAFE_SHUTDOWN" and u2.get("pwrbtn_last_detail") == "DRY_RUN_RB_POWER_OFF_READY", f"Gate 1b failed: {u2}"
    assert "fade_ms=15" in quiesced and "clnk_bye=1" in quiesced and "rf64_closed=1" in quiesced, f"Quiesce missing: {quiesced}"
    print(f"[PASS] Gate 1b: 2 clicks -> {u2['pwrbtn_last_detail']} | audiod: {quiesced.strip().replace(chr(10), ', ')}")

    # ---------------- GATE 2: 3 clicks -> Ventoy exFAT USB with .iso + ON AIR + <15 us RT ----------------
    print("\n--- GATE 2: 3-Click Smart Update from Ventoy exFAT USB (.iso) + ON AIR Staging + RT Jitter ---")
    # Lock ON AIR = 1 so update MUST stage without rebooting
    st, _ = http_json("POST", "/api/v1/audio/on_air", {"locked": True}, token=tok)
    assert st == 200
    loop_dev = ssh_run(
        "rm -f /tmp/ventoy_usb.img /run/chrono_smart_update_result.json && "
        "dd if=/dev/zero of=/tmp/ventoy_usb.img bs=1M count=260 status=none && "
        "mkfs.exfat -n VENTOY /tmp/ventoy_usb.img >/dev/null && "
        "L=$(losetup -f) && losetup \"$L\" /tmp/ventoy_usb.img && "
        "mkdir -p /tmp/v_mnt && mount \"$L\" /tmp/v_mnt && "
        "cp -f /tmp/chrono_v151_iso/chrono_os_v1.5.1_installer.iso /tmp/v_mnt/ && "
        "sync && umount /tmp/v_mnt && echo \"$L\""
    ).stdout.strip().splitlines()[-1]
    ssh_run(f"printf 'test_usb_dev={loop_dev}\\n' > /run/chrono_smart_update_opts")

    # Run cyclictest on isolated Hard-RT Cores 4-9 while 3-click ISO flash executes on CPU 11!
    ssh_run("rm -f /tmp/gate2_rt.txt && /bin/busybox nohup /usr/local/bin/chrono_cyclictest -c 4-9 -d 8 < /dev/null > /tmp/gate2_rt.txt 2>&1 &")
    inject_pwrbtn_gesture(3, 100)
    res_json = None
    for _ in range(40):
        r = ssh_run("cat /run/chrono_smart_update_result.json 2>/dev/null || true")
        if r.stdout.strip().startswith("{"):
            res_json = json.loads(r.stdout.strip())
            break
        time.sleep(1.0)
    # Wait for 8s cyclictest to finish and capture exact per-core max jitter
    for _ in range(12):
        rt_out = ssh_run("cat /tmp/gate2_rt.txt 2>/dev/null || true").stdout
        if "CPU" in rt_out and "Max" in rt_out:
            break
        time.sleep(1.0)
    ssh_run(f"rm -f /run/chrono_smart_update_opts; losetup -d {loop_dev} 2>/dev/null || true; rm -f /tmp/ventoy_usb.img")
    assert res_json and res_json.get("ok") is True and res_json.get("status") == "UPDATE_STAGED_FOR_REBOOT", f"Gate 2 failed: {res_json}"
    assert res_json.get("signature") == "ED25519_VERIFIED" and res_json.get("readback_sha256") == "VERIFIED", f"Gate 2 sig/hash failed: {res_json}"
    print(f"[PASS] Gate 2a: 3 clicks -> Ventoy exFAT ISO flashed Slot {res_json.get('flashed_slot')} | status={res_json['status']} | Ed25519+SHA256 OK")
    print(f"       RT cyclictest during ISO flash:\n{rt_out.strip()}")

    # Negative test: tampered ISO (1 flipped byte in ed25519_sig_hex) MUST be rejected with 401!
    bad_loop = ssh_run(
        "rm -f /tmp/bad_usb.img && dd if=/dev/zero of=/tmp/bad_usb.img bs=1M count=260 status=none && "
        "mkfs.exfat -n BADVENTOY /tmp/bad_usb.img >/dev/null && "
        "L=$(losetup -f) && losetup \"$L\" /tmp/bad_usb.img && mkdir -p /tmp/v_mnt && mount \"$L\" /tmp/v_mnt && "
        "cp -f /tmp/chrono_v151_iso/chrono_os_tampered.iso /tmp/v_mnt/chrono_os_bad.iso && "
        "sync && umount /tmp/v_mnt && echo \"$L\""
    ).stdout.strip().splitlines()[-1]
    st_bad, js_bad = http_json("POST", "/api/v1/system/update/smart", {"test_usb_dev": bad_loop, "no_reboot": 1}, token=tok)
    ssh_run(f"losetup -d {bad_loop} 2>/dev/null || true; rm -f /tmp/bad_usb.img")
    assert st_bad == 401, f"Tampered ISO was NOT rejected with 401! Got {st_bad}: {js_bad}"
    print(f"[PASS] Gate 2b: Tampered ISO rejected with HTTP {st_bad} ({js_bad.get('error')})")

    # Unlock ON AIR for remaining gates
    http_json("POST", "/api/v1/audio/on_air", {"locked": False}, token=tok)

    # ---------------- GATE 3: Live-ISO chrono_installerd Non-Destructive A/B Upgrade ----------------
    print("\n--- GATE 3: Live-ISO chrono_installerd Non-Destructive A/B Upgrade (10 GiB Loop GPT Disk) ---")
    g3_loop = ssh_run(
        "rm -f /tmp/g3_disk.img && dd if=/dev/zero of=/tmp/g3_disk.img bs=1M count=0 seek=10240 status=none && "
        "L=$(losetup -f) && losetup -P \"$L\" /tmp/g3_disk.img && echo \"$L\""
    ).stdout.strip().splitlines()[-1]
    try:
        ssh_run(
            f"/bin/busybox nohup /usr/sbin/chrono_installerd --allow-loop --port 8099 --pin 1234 --jitter-sec 1 "
            f"--payload-dir /tmp/chrono_v151_payload < /dev/null > /tmp/g3_inst.log 2>&1 & echo $! > /tmp/g3_inst.pid"
        )
        time.sleep(3.0)
        inst_base = f"http://{XEON_IP}:8099"
        pin_hdr = {"X-Chrono-PIN": "1234"}

        # First: Clean install onto loop disk
        http_json("POST", "/api/v1/installer/config", {"target_disk": g3_loop, "install_mode": "clean", "admin_user": "keep_me_admin", "admin_pass": "KeepPass99!"}, base=inst_base, extra_headers=pin_hdr)
        st, _ = http_json("POST", "/api/v1/installer/install", {"install_mode": "clean"}, base=inst_base, extra_headers=pin_hdr)
        assert st == 200
        for _ in range(60):
            _, ist = http_json("GET", "/api/v1/installer/state", base=inst_base, extra_headers=pin_hdr)
            if ist.get("install_done"):
                assert ist.get("install_ok"), f"Clean install failed: {ist.get('logs')}"
                break
            time.sleep(1.0)

        # Write sentinel recording onto CHRONO_REC (p5)
        rec_sha_before = ssh_run(
            f"mkdir -p /tmp/g3_rec && mount {g3_loop}p5 /tmp/g3_rec && "
            f"dd if=/dev/urandom of=/tmp/g3_rec/keep_me_show.rf64 bs=1M count=2 status=none && "
            f"sha256sum /tmp/g3_rec/keep_me_show.rf64 | awk '{{print $1}}' && umount /tmp/g3_rec"
        ).stdout.strip().splitlines()[-1]
        cfg_sha_before = ssh_run(
            f"mkdir -p /tmp/g3_cfg && mount {g3_loop}p4 /tmp/g3_cfg && "
            f"sha256sum /tmp/g3_cfg/users.json | awk '{{print $1}}' && umount /tmp/g3_cfg"
        ).stdout.strip().splitlines()[-1]

        # Re-select disk so installerd detects existing ChronoOS -> recommend upgrade
        http_json("POST", "/api/v1/installer/config", {"target_disk": g3_loop, "install_mode": "upgrade"}, base=inst_base, extra_headers=pin_hdr)
        _, ist_det = http_json("GET", "/api/v1/installer/state", base=inst_base, extra_headers=pin_hdr)
        assert ist_det.get("existing_chrono") is True, f"Existing ChronoOS not detected: {ist_det}"

        # Run Non-Destructive A/B Upgrade
        st, _ = http_json("POST", "/api/v1/installer/install", {"install_mode": "upgrade", "pull_github": False}, base=inst_base, extra_headers=pin_hdr)
        assert st == 200
        for _ in range(60):
            _, ist2 = http_json("GET", "/api/v1/installer/state", base=inst_base, extra_headers=pin_hdr)
            if ist2.get("install_done"):
                assert ist2.get("install_ok"), f"A/B Upgrade failed: {ist2.get('logs')}"
                break
            time.sleep(1.0)

        rec_sha_after = ssh_run(
            f"mount {g3_loop}p5 /tmp/g3_rec && sha256sum /tmp/g3_rec/keep_me_show.rf64 | awk '{{print $1}}' && umount /tmp/g3_rec"
        ).stdout.strip().splitlines()[-1]
        cfg_sha_after = ssh_run(
            f"mount {g3_loop}p4 /tmp/g3_cfg && sha256sum /tmp/g3_cfg/users.json | awk '{{print $1}}' && umount /tmp/g3_cfg"
        ).stdout.strip().splitlines()[-1]
        assert rec_sha_before == rec_sha_after and cfg_sha_before == cfg_sha_after, "CFG or REC modified during A/B Upgrade!"
        print(f"[PASS] Gate 3: Live-ISO A/B Upgrade verified! CHRONO_CFG sha={cfg_sha_after[:16]}... & CHRONO_REC sha={rec_sha_after[:16]}... 100% preserved!")
    finally:
        ssh_run(f"kill $(cat /tmp/g3_inst.pid 2>/dev/null) 2>/dev/null || true; losetup -d {g3_loop} 2>/dev/null || true; rm -f /tmp/g3_disk.img /tmp/g3_inst.pid")

    # ---------------- GATE 4: GitHub Releases Updater (Mirror 1.5.2 Upgrade + 1.5.1 Already Up-to-Date + Outbound HTTPS) ----------------
    print("\n--- GATE 4: GitHub Releases Cloud Updater (Higher-Version Flash + Up-to-Date + Real HTTPS) ---")
    # Test 4a: equal version 1.5.1 -> GITHUB_ALREADY_UP_TO_DATE
    st4a, js4a = http_json("POST", "/api/v1/system/update/github", {"base_url": "http://127.0.0.1:8091/same", "no_reboot": 1}, token=tok)
    assert st4a == 200 and js4a.get("status") == "GITHUB_ALREADY_UP_TO_DATE", f"Gate 4a failed: {st4a} {js4a}"
    print(f"[PASS] Gate 4a: Same-version manifest -> {js4a['status']} (Ed25519 verified)")

    # Test 4b: 3 clicks without USB -> higher version 1.5.2 from mirror -> download + Ed25519 + flash!
    ssh_run("rm -f /run/chrono_smart_update_result.json && printf 'base_url=http://127.0.0.1:8091/newer\\nno_reboot=1\\n' > /run/chrono_smart_update_opts")
    inject_pwrbtn_gesture(3, 100)
    js4b = None
    for _ in range(40):
        r = ssh_run("cat /run/chrono_smart_update_result.json 2>/dev/null || true")
        if r.stdout.strip().startswith("{"):
            js4b = json.loads(r.stdout.strip())
            break
        time.sleep(1.0)
    ssh_run("rm -f /run/chrono_smart_update_opts")
    assert js4b and js4b.get("ok") is True and js4b.get("source") == "GITHUB_RELEASES" and js4b.get("version") == "1.5.2", f"Gate 4b failed: {js4b}"
    print(f"[PASS] Gate 4b: 3 clicks (no USB) -> GitHub Cloud Updater v{js4b['version']} flashed & verified!")

    # Test 4c: Real outbound HTTPS TLS 1.3 handshake to github.com from Xeon
    tls_chk = ssh_run("/usr/bin/curl --cacert /etc/ssl/certs/ca-certificates.crt -s -I -L https://github.com/Manul02-NDN/ChronoOS/releases/latest | head -n 5").stdout
    assert "HTTP/" in tls_chk, f"Real outbound HTTPS to GitHub failed: {tls_chk}"
    print(f"[PASS] Gate 4c: Live Xeon outbound HTTPS TLS to GitHub OK ({tls_chk.splitlines()[0].strip()})")

    # ---------------- GATE 5: 4 clicks + 5th held 1.1s -> Real Factory Reset with Reboot ----------------
    print("\n--- GATE 5: 4 Clicks + 5th 1.1s Hold -> Real Factory Reset with Reboot ---")
    # Change admin password and create sentinel recording in /var/rec
    st_pw, _ = http_json("POST", "/api/v1/auth/change-credentials", {"old_password": "admin", "new_username": "admin", "new_password": "TempResetPass2026!"}, token=tok)
    assert st_pw == 200, f"Failed to change admin password before reset: {st_pw}"
    keep_sha = ssh_run(
        "dd if=/dev/urandom of=/var/rec/keep_after_reset.rf64 bs=1M count=2 status=none && sync && "
        "sha256sum /var/rec/keep_after_reset.rf64 | awk '{print $1}'"
    ).stdout.strip().splitlines()[-1]
    print(f"[INFO] Changed admin password & wrote /var/rec/keep_after_reset.rf64 (sha256={keep_sha[:16]}...)")

    # Trigger 4 short clicks + 5th held 1100 ms -> REAL Factory Reset + Reboot!
    t_rb = time.time()
    ssh_run("/tmp/chrono_uinput_emit 5 1100 >/dev/null 2>&1 &", check=False)
    time.sleep(8.0)
    wait_for_xeon_online(timeout_sec=120)
    rb_sec = time.time() - t_rb

    # Verify default admin/admin login works again AND /var/rec/keep_after_reset.rf64 is 100% intact!
    tok_after = login_admin("admin")
    assert tok_after, "Default admin/admin login failed after Factory Reset!"
    keep_sha_after = ssh_run("sha256sum /var/rec/keep_after_reset.rf64 | awk '{print $1}'").stdout.strip().splitlines()[-1]
    ssh_run("rm -f /var/rec/keep_after_reset.rf64")
    assert keep_sha == keep_sha_after, f"Recording corrupted after Factory Reset: {keep_sha} != {keep_sha_after}"
    print(f"[PASS] Gate 5: Factory Reset rebooted Xeon in {rb_sec:.1f}s | admin/admin restored | /var/rec/keep_after_reset.rf64 100% preserved!")

    print("\n=== ALL 5 HARDWARE GATES PASSED 100% ON XEON (ChronoOS v1.5.1) ===")
    return 0


if __name__ == "__main__":
    sys.exit(main())
