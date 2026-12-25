# ChronoOS — Hard Real-Time Diskless RAM Broadcast Audio, AoIP Tandem & MIDI Server OS

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![Kernel](https://img.shields.io/badge/Linux-6.12%20LTS%20PREEMPT__RT-green.svg)](kernel/chrono_x99_rt.config)
[![CI Build & Test](https://github.com/Manul02-NDN/ChronoOS/actions/workflows/ci.yml/badge.svg)](https://github.com/Manul02-NDN/ChronoOS/actions/workflows/ci.yml)
[![Cloud ISO Release](https://github.com/Manul02-NDN/ChronoOS/actions/workflows/release.yml/badge.svg)](https://github.com/Manul02-NDN/ChronoOS/releases)

**ChronoOS** — повністю відкрита (`MIT License`) спеціалізована серверна ОС жорсткого реального часу (**Immutable Diskless RAM-OS** на базі монолітного ядра `Linux 6.12 LTS PREEMPT_RT`, статичних `musl` C++20/C99 демонів із **`0` `GPL/LGPL` бібліотек** та `0` RT-алокацій) для 256-канального ефірного аудіосервера, сценічного `Stage MixRack` (`0 ms` lookahead), 256-голосного `ECC RAM` MIDI-семплера/синтезатора, двостороннього `LAN MIDI Hub` та дистанційного керування через **LAN / WAN `WireGuard`**.

**ChronoOS** is a 100% open-source (`MIT`) immutable diskless Hard Real-Time server operating system (`Linux 6.12 LTS PREEMPT_RT`, zero-dependency static `musl` C++20/C99 daemons, `< 10 µs` peak RT wakeup jitter) designed for 256-channel AoIP broadcast stageboxes, zero-latency live mixing, 256-voice ECC RAM MIDI multi-sampling/synthesis, and remote LAN/WAN management.

---

## Завантажити образ / Download Bootable Live-ISO

| Artifact | Direct Download (`Latest Release`) | Purpose |
|---|---|---|
| **Hybrid Bootable Live-ISO (UEFI + Legacy BIOS)** | **[`chrono_os_installer.iso`](https://github.com/Manul02-NDN/ChronoOS/releases/latest/download/chrono_os_installer.iso)** | Visual OS Installer (Fresh Install & Non-Destructive A/B Upgrade + GitHub Cloud Pull, DRM/FB GUI + LAN Web `:8080`) |
| **Signed OTA Capsule & Manifest (`Ed25519`)** | **[`chrono_os.ota`](https://github.com/Manul02-NDN/ChronoOS/releases/latest/download/chrono_os.ota)** / **[`chrono_release.manifest`](https://github.com/Manul02-NDN/ChronoOS/releases/latest/download/chrono_release.manifest)** | One-click Web Console or 3-click Power Button cloud/USB A/B updates |
| **SHA-256 Checksums** | **[`SHA256SUMS.txt`](https://github.com/Manul02-NDN/ChronoOS/releases/latest/download/SHA256SUMS.txt)** | Verify integrity of `.iso`, `.img`, `.ota`, and Windows Studio Tools |
| **All Releases & Windows Tools** | **[GitHub Releases](https://github.com/Manul02-NDN/ChronoOS/releases)** | Versioned `.iso`, `.ota`, `.img`, and `ChronoOS-Windows-Studio-Tools.zip` |
| **Windows Client Suite Installer (`v3.5.0`)** | **[`LanVid-Suite-v3.5.0-Windows-x64-Setup.exe`](https://github.com/Manul02-NDN/lanvid/releases/download/suite-v3.5.0/LanVid-Suite-v3.5.0-Windows-x64-Setup.exe)** | One-Click Windows Installer: `CrossLink Studio v1.3.0` (LAN Fabric + Auth), `CrossLink ASIO (ULAC-256)`, `BroadcastDAW v4.4.0`, `obs-lanvid` & `ULLC-HE Video Suite` |
| **macOS Client Suite Installer (`v3.5.0`, arm64)** | **[`LanVid-Suite-v3.5.0-macOS.pkg`](https://github.com/Manul02-NDN/lanvid/releases/download/suite-v3.5.0/LanVid-Suite-v3.5.0-macOS.pkg)** / **[`.dmg`](https://github.com/Manul02-NDN/lanvid/releases/download/suite-v3.5.0/LanVid-Suite-v3.5.0-macOS.dmg)** | Modular macOS Installer: `CrossLink Studio v1.3.0` (LAN Fabric + Auth), `CrossLinkAudio.driver` (256×256 CoreAudio HAL), `BroadcastDAW v4.4.0`, `obs-lanvid.plugin`, Monitor & Intercom |
| **Linux Client Suite Installer (`v3.5.0`, x86_64)** | **[`lanvid-suite_3.5.0_amd64.deb`](https://github.com/Manul02-NDN/lanvid/releases/download/suite-v3.5.0/lanvid-suite_3.5.0_amd64.deb)** / **[`.run`](https://github.com/Manul02-NDN/lanvid/releases/download/suite-v3.5.0/LanVid-Suite-v3.5.0-Linux-x86_64.run)** | Debian `.deb` & self-extracting `.run`: `crosslink_node v1.3.0`, `broadcastdaw_cli v4.4.0`, `obs-lanvid.so`, Monitor & Intercom, RT limits & firewall |

---

## Швидкий старт / Quick Start

### 1. Запис Live-ISO на USB або Ventoy
- **Ventoy (рекомендовано):** просто скопіюйте `chrono_os_installer.iso` у корінь розділу Ventoy — форматувати флешку не потрібно.
- **Rufus / BalenaEtcher / `dd`:** запишіть `chrono_os_installer.iso` напряму на USB-флешку (`dd if=chrono_os_installer.iso of=/dev/sdX bs=4M status=progress oflag=sync`).
- **VM / IPMI:** підключіть `chrono_os_installer.iso` як віртуальний CD/DVD у QEMU, Proxmox, VMware або серверний IPMI.

### 2. Візуальне встановлення (Локальний монітор + Браузер по LAN)
1. Завантажте ПК із ISO — через 5 секунд автоматично запуститься **`ChronoOS Visual Installer`**.
2. Інсталятор автоматично проаналізує залізо (CPU, SMT/P+E ядра, RAM/ECC, диски, NIC, аудіо/MIDI, Watchdog, експрес RT-джиттер) і сформує індивідуальні рекомендації на кожному кроці.
3. Проходьте майстер **локально на екрані ПК** (клавіатура + миша) **або дистанційно у браузері** з будь-якого комп'ютера в локальній мережі:
   - Відкрийте `http://<LAN-IP>:8080` та введіть 4-значний `PIN` із верхньої панелі локального екрана (знайти сервер у мережі: `python scripts/find_live_installer.py`).
4. Налаштуйте розподіл ядер CPU, бюджет ОЗП (`toram`, `RF64 Pre-Roll`, `MIDI SFZ`), цільовий диск (`Slot A/B + XFS`), мережу, політику `Auto-Air` та акаунт Головного адміністратора (`OwnerAdmin`, `PBKDF2-HMAC-SHA256`).

### 3. Керування кнопкою живлення (`PWR_SW`) та хмарні/USB оновлення (`v1.5.1`)
- **1 короткий клік** → ігнорується після `750 ms` (захист від випадкового дотику).
- **2 короткі кліки** → **Безпечне вимкнення**: `15 ms` pop-free fade-out звуку, `CLNK v2 BYE`, коректне закриття `RF64/ds64`, `iTCO_wdt` Magic Close та вимкнення живлення.
- **3 короткі кліки** → **Розумне оновлення (Smart Update Cascade)**:
  1. Спочатку шукає підписане `Ed25519` оновлення на USB-флешці (`*.ota`, прошита Live-ISO флешка або `chrono_os*.iso` на **Ventoy** `exFAT/NTFS/FAT32`).
  2. Якщо USB не підключено — перевіряє останній реліз на **GitHub Releases (`Manul02-NDN/ChronoOS/releases/latest`)** по HTTPS TLS, перевіряє підпис `Ed25519` + `SHA-256` і прошиває неактивний слот `A/B` (під час `ON AIR: LOCKED` переводить оновлення у `UPDATE_STAGED_FOR_REBOOT` без переривання ефіру).
- **4 короткі кліки + 5-й утримати `1.0 с`** → **Скидання до заводських налаштувань (`/etc/chrono` → `admin / admin`, `DHCP`, матриця `1:1`)** із 100% збереженням записів у `/var/rec` та автоматичним перезавантаженням.
- **Live-ISO Інсталятор (`v1.5.1`):** підтримує як чисте встановлення, так і **Недеструктивне A/B-оновлення існуючої `ChronoOS`** (зберігає `CHRONO_CFG` і `CHRONO_REC`) та режим **`Pull Latest Release from GitHub`** просто під час інсталяції.

### 4. Вхід у встановлену ChronoOS
- Відкрийте Вебконсоль (`0` CDN) за адресою `http://<SERVER_LAN_IP>:8080`.
- Початковий вхід (якщо не змінено в інсталяторі): **`admin` / `admin`** (із необов'язковою пропозицією змінити нік і пароль при першому вході + системою заявок на ролі `Admin / Engineer / Talent IEM / Observer`).
- Перед ефіром активуйте **`ON AIR: LOCKED`** (`HTTP 423 Locked` на OTA, зміни мережі та devtools).

### 5. Аудіо, Мультитреки (`Virtual Soundcheck`), MIDI / LAN Hub, DAW та OBS Studio
- **Browser Multitrack Upload & Hard-RT Virtual Soundcheck (`v1.5.0-unified`):** завантаження окремих стемів `.wav` / `.rf64` / `.bw64` / `.tar` (`16/24/32-bit PCM`, `32-bit Float`, `44.1 / 48 / 88.2 / 96 kHz` з авто-ресемплінгом `PolyphaseAsrc` на `CPU 11`), генератор `32/64-ch` демо-гурту, імпорт із `RF64 Vault`, відтворення у режимах **`XFS Linear Stream`** або **`Pin to ECC RAM`** із 5-мс micro-fade (`A–B Loop`, `Seek`) та захистом `ON AIR` (`HTTP 423 Locked`).
- **Підключення сторонніх DAW та OBS Studio:** у будь-якій DAW (**REAPER / Cubase / Ableton / Logic**) оберіть драйвер **`CrossLink ASIO (ULAC-256)`** (Windows) або **`CrossLinkAudio`** (macOS) разом із `CrossLink v1.2.0+` — усі 256 каналів і живі назви доріжок (`CSPL2`) з'являться автоматично! Для відеоефіру в **OBS Studio** використовуйте плагін `obs-lanvid` (`CrossLink_Broadcast_Tap` та `BroadcastDAW_ChronoAV_v1` Auto Lip-Sync).
- **USB Audio Hot-Plug (`2..64 ch`):** автоматичне виявлення карт + `PI-PLL + 32-tap Q24 SIMD ASRC` + 3 режими `Auto-Air` (`SMART_STAGE`, `FULL_AUTO_AIR`, `MANUAL_QUARANTINE`).
- **USB RawMIDI + LAN MIDI Hub (`LVSP v1 MIDI2`, UDP `:50215`):** Multicast `239.255.50.215:50215` + 16 Unicast клієнтів + 16-event redundancy ring + `HMAC-SHA256-64` + вбудований віртуальний порт для DAW у `CrossLink v1.2.0+` (WinMM / CoreMIDI).
- **256-голосний `ECC RAM` Мультисемплер / Синтезатор:** `.sfz + 16/24/32-bit WAV` з атомарною `RCU`-заміною, `Hi-Hat Choke`, `PolyBLEP VA + 4-Op FM` та поканальний вивід `MidiStem 1..32 -> USB Out 1..64`.
- **Двопультовий 256-канальний тандем (`SMPTE 2022-7` + `CSPL2 HMAC-SHA256-64`):** `Stage MixRack (0 ms)` ↔ `Studio BroadcastDAW v4.4.0+` з автокомпенсацією преампа (`0.0000 dB`), синхронізацією 256 імен каналів і персональним `0.50 ms` моніторингом `CIEM2 (:50212)` (відкритий C++20 SDK-приклад: `src/tandem_client/chrono_tandem_sdk_example.cpp`).

> [!CAUTION]
> **Примітка для плат `Huananzhi X99-QD4`:** не вмикайте штатний пункт `UEFI Network Stack (PXE)` у заводському BIOS (викликає зависання POST до `CLR_CMOS`). Для мережевого завантаження використовуйте вбудований безпечний `iPXE` із `CHRONO_EFI`.

---

## Сертифікаційні звіти / Engineering Reports
- [`docs/chrono_os_architecture.md`](docs/chrono_os_architecture.md) — системна архітектура `ChronoOS`.
- [`docs/phase0_xeon_hardware_passport.md`](docs/phase0_xeon_hardware_passport.md) — апаратний паспорт референтного стенда `Xeon E5-2670 v3`.
- [`docs/phase1_chrono_os_core_report.md`](docs/phase1_chrono_os_core_report.md) — `v0.1.0` (`Linux 6.12 PREEMPT_RT`, `toram`, `iTCO_wdt` A/B відкат).
- [`docs/phase2_remote_control_report.md`](docs/phase2_remote_control_report.md) — `v0.2.0` (`chrono_remoted`, `WireGuard`, `RBAC`, `Ed25519` OTA, 60-с network rollback).
- [`docs/phase3_stagebox_audio_report.md`](docs/phase3_stagebox_audio_report.md) — `v0.3.0` (`chrono_audiod`, `ALSA Direct MMAP`, `260-ch RF64 + RAM Pre-Roll`, `ulac256.wasm` Remote PFL).
- [`docs/phase4_tandem_hub_report.md`](docs/phase4_tandem_hub_report.md) — `v0.4.0` (`512×512` RCU, `SMPTE 2022-7`, `16× ULAC-IEM`, `64` сцени, `RF64 Vault`, живий тандем).
- [`docs/phase5_v1_certification_report.md`](docs/phase5_v1_certification_report.md) — `v1.0.0-certified` (`RF64` crash salvage, `100 ms` self-healing, WAN flood defense, 10-хв burn-in).
- [`docs/phase6a_auth_and_hotplug_report.md`](docs/phase6a_auth_and_hotplug_report.md) — `v1.1.0-access-hotplug` (`admin / admin` `PBKDF2`, заявки на ролі, USB `Q24 ASRC`, `Auto-Air`).
- [`docs/phase6b_midi_stage_report.md`](docs/phase6b_midi_stage_report.md) — `v1.2.0-midi-stage` (`RawMIDI`, `LAN MIDI Hub`, 256-голосний `ECC RAM` семплер/синтезатор, `USB Out 2..64 ch`).
- [`docs/phase7_visual_live_iso_installer_report.md`](docs/phase7_visual_live_iso_installer_report.md) — `v1.3.0-installer` (Hybrid Live-ISO, DRM/FB GUI + LAN Web інсталятор, аналізатор заліза, `system_profile.json`, **`8.82 µs`** RT Max).
- [`docs/ulac_crosslink_ecosystem_audit.md`](docs/ulac_crosslink_ecosystem_audit.md) — **Фази `U1 -> U5` (`v1.5.0-unified`)**: уніфікація екосистеми (`libulac256 v1.9.0` + `CrossLink v1.2.0` + `BroadcastDAW v4.4.0` + `obs-lanvid` + `ChronoOS v1.5.0`), вебзавантаження мультитреків `Virtual Soundcheck`, NVMe RT-згладжування (**`3.81 µs`** RT Max під 30-с тримашинним ефірним іспитом).
- **Реліз `v1.5.1` (`PowerButtonFsm` + USB/ISO/GitHub Updater + Live-ISO A/B Upgrade):** верифіковано 5/5 апаратних воріт на `Xeon E5-2670 v3` (`scripts/test_phase_v151_pwrbtn_iso_github.py`, `15/15` unit-тестів `tests/test_power_button_fsm.cpp`, `0 NEEDED` у всіх 6 статичних `musl`-демонах).
- **Реліз `v1.6.0-fabric` (Централізована LAN-матриця `ChronoFabric` + Проста авторизація та керування сервером із `CrossLink Studio v1.3.0`):** єдина міжкомп'ютерна матриця пристроїв усіх ПК у LAN (`CFAB1` + `HMAC-SHA256-64`), маршрути `Same-PC / Stagebox / PC A -> Xeon -> PC B` з авто-звільненням транків у `Silent-Skip`, браузерна та нативна авторизація `admin / admin` із заявками на ролі (`OwnerAdmin / Admin / Engineer / Talent / Observer`) і верифікацією 3 фізичних машин (`scripts/test_phase_v160_lan_fabric.py`).

## Самостійна збірка / Building from Source
Див. [`CONTRIBUTING.md`](CONTRIBUTING.md) та [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).
```bash
python3 scripts/init_dev_keys.py --out-dir .secrets
bash scripts/build_cloud_iso.sh
```
