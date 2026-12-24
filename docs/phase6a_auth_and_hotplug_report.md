# ChronoOS Phase 6A Certification Report — `v1.1.0-access-hotplug`

**Directive:** `CHRONO-OS-6` (Phase 6A: Account & Role Request System `admin / admin`, Multi-Channel USB/PCIe Hot-Plug `2..64 ch` + `Q24 SIMD ASRC` + 3 Auto-Air Modes & Kernel `RawMIDI` / USB IRQ Preparation)  
**Release Tag:** `v1.1.0-access-hotplug` (local annotated tag on `main`)  
**Target Appliance:** Intel Xeon E5-2670 v3 (12 physical cores, `nosmt`, 64 GiB ECC-REG, Huananzhi X99-QD4, NVMe A/B `toram`)  
**Kernel:** `Linux 6.12.123-chrono-rt` (`SMP PREEMPT_RT`, monolithic `CONFIG_SND_RAWMIDI=y`, `CONFIG_SND_USB_AUDIO=y`)  
**Certification Verdict:** **ALL 5 / 5 TESTS PASSED (`rt_alloc == 0`, `XRUN == 0`, `Max RT Jitter = 9.28 µs`)**

---

## 1. Delivered Capabilities (`v1.1.0-access-hotplug`)

1. **Sovereign User Account & Role Request System (`src/remoted/user_store.hpp`, `crypto_primitives.cpp`):**
   - Clean-room **`PBKDF2-HMAC-SHA256`** (`16-byte` random salt from `/dev/urandom`, `15,000` iterations, constant-time verification, RFC 6070 self-test) with atomic persistence to `/etc/chrono/users.json` (`0` plaintext passwords on disk).
   - Default **`OwnerAdmin`** account **`admin` / `admin`** (`is_owner = true`) auto-bootstrapped on first boot with a **non-blocking** optional first-login modal offering 3 equal actions: *Change username & password*, *Remind me next time*, or *Keep as is (don't ask again)*.
   - Full role request lifecycle (`POST /api/v1/auth/request-role`, max `64` pending + IP rate-limit): `PENDING` users see an auto-polling waiting screen (`GET /api/v1/auth/status`) that seamlessly opens the console without re-login upon approval.
   - **Owner Hierarchy Invariant:** secondary `Admin` accounts can approve `Engineer / Talent / Observer`, but are strictly blocked (`HTTP 403 Forbidden`) from deleting, demoting, or changing the password of `is_owner == true`, and only `OwnerAdmin` can approve/create new `Admin` accounts.
2. **Multi-Card Hot-Plug Audio Manager (`src/audiod/audio_hotplug.hpp`):**
   - Pre-allocated pool of up to **`8` simultaneous audio interfaces** (`2..64 ch`, `0` RT heap allocations via startup `PolyphaseAsrc` warm-up), `NETLINK_KOBJECT_UEVENT` + `/sys/class/sound/cardX` stable `hw_uid` (`USB VID:PID:Serial` / PCI address).
   - Secondary devices automatically track crystal clock drift via **`PI-PLL + 32-tap Q24 SIMD ASRC`** (`libulac256`, `0` FP in ASRC), with safe mid-air unplug handling (`0` XRUN on `256-ch L0` AoIP).
   - Three persistent **Auto-Air Policies** (`SMART_STAGE` default, `FULL_AUTO_AIR` with `350 ms` anti-pop + auto `HPF 80 Hz / Automixer / VCA Limiter -3 dBFS` + `50 ms` fade-in, `MANUAL_QUARANTINE`) plus `ON AIR`-guarded Virtual UAC2 Simulator (`POST /api/v1/devtools/sim_hotplug`).
3. **Kernel `RawMIDI` & USB IRQ Isolation (`src/initd/chrono_initd.c`):**
   - Verified `CONFIG_SND_RAWMIDI=y` & `CONFIG_SND_USB_AUDIO=y` built monolithically into `6.12.123-chrono-rt`.
   - `chrono_initd` pins all USB host controller IRQs (`xhci_hcd` / `ehci_hcd`: `IRQ 18, 19, 45`) strictly to **`CPU 2–3`** (Real-Time I/O Plane, isolated from `CPU 0–1` web/crypto and `CPU 4–9` Hard-RT Audio).

---

## 2. Certification Results (`scripts/test_phase6a_auth_hotplug.py`)

| Test | Description | Measured Result | Verdict |
| :--- | :--- | :--- | :---: |
| **Test 1** | `admin / admin` Bootstrap, Optional Prompt & `PBKDF2` | Initial `suggest = True`, non-blocking telemetry `200`, post-dismiss `suggest = False`, `PBKDF2-HMAC-SHA256` only (`0` plaintext), survives `chrono_remoted` restart (`old = 401`, `new = 200`) | **PASS** |
| **Test 2** | Role Requests (`Engineer`, `Talent Aux 4`, `Admin`) & `OwnerAdmin` Guard | `PENDING` blocked (`403`), auto-upgrade to `ACTIVE` without re-login, `Talent Aux 4 = 200 / Aux 5 = 403`, secondary `Admin` blocked from Owner delete/demote/password (`403 / 403 / 403`) | **PASS** |
| **Test 3** | Multi-Card `16-ch +100 ppm Q24 ASRC` & 3 Auto-Air Modes | `card0` Master OK, `MANUAL_QUARANTINE` unpatched, `SMART_STAGE` (`READY_MUTED` -> `Approve` -> `re-plug 350ms auto-LIVE`), `FULL_AUTO_AIR` live, `Q24 ASRC = 100.6 ppm (0 slips)`, mid-stream unplug **`0` XRUN / `0` `rt_alloc`** | **PASS** |
| **Test 4** | Kernel `RawMIDI`, USB IRQ `CPU 2–3`, Tandem & 30s RT Jitter | `RawMIDI = True`, `USB IRQs = ['IRQ18=2-3', 'IRQ19=2-3', 'IRQ45=2-3']`, Tandem `2001` frames (`unity_max_err = 0`), **30s `CPU 4–9` RT Max = `9.28 µs`** (`< 15.0 µs`), `XRUN = 0`, `rt_alloc = 0` | **PASS** |
| **Test 5** | Static Linkage (`0` `NEEDED`), Live Default Restore & Privacy | `0` dynamic deps across all 5 daemons, live Xeon reset to clean `admin / admin` (`suggest = True`), `privacy_audit.ps1 = 0` violations | **PASS** |
