# `ChronoOS v1.3.0-installer` — Immutable Diskless Hard Real-Time Broadcast Server OS

`ChronoOS` — спеціалізована серверна операційна система жорсткого реального часу (**Immutable Diskless RAM-OS** на базі монолітного ядра `Linux 6.12.123-chrono-rt PREEMPT_RT`, `musl libc` та суверенних статичних C++20/C99 демонів із **`0` `GPL/LGPL` залежностей**), створена для виділеного 256-канального аудіосервера трансляцій та сценічного `Stage MixRack` з повним дистанційним керуванням через **LAN** та **Інтернет (WAN `WireGuard`)**.

## Сертифікаційні звіти (Фази 0–5)
- [`docs/chrono_os_architecture.md`](docs/chrono_os_architecture.md) — системна архітектура `ChronoOS`.
- [`docs/phase0_xeon_hardware_passport.md`](docs/phase0_xeon_hardware_passport.md) — Read-Only апаратний паспорт `Huananzhi X99-QD4` + `Xeon E5-2670 v3`.
- [`docs/phase1_chrono_os_core_report.md`](docs/phase1_chrono_os_core_report.md) — **`v0.1.0`** (`Linux 6.12.123-chrono-rt`, 12-ядерна ізоляція, `toram`, відкат `Slot B -> Slot A` через `iTCO_wdt`).
- [`docs/phase2_remote_control_report.md`](docs/phase2_remote_control_report.md) — **`v0.2.0-remote-plane`** (`chrono_remoted`, `WireGuard wg0` + STUN/NAT, `RBAC` + `ON AIR 423`, 60-с `Dead-Man's Rollback`, підписані `Ed25519` A/B OTA, Single-Binary Web Console).
- [`docs/phase3_stagebox_audio_report.md`](docs/phase3_stagebox_audio_report.md) — **`v0.3.0-stagebox-rt`** (`chrono_audiod` на Ядрах `2–11`, `0 ms` lookahead `Stage MixRack`, Двопультовий Цифровий Спліт, `ALSA Direct MMAP`, `260-ch RF64 + 30s RAM Pre-Roll`, браузерний `Remote PFL` `ulac256.wasm`).
- [`docs/phase4_tandem_hub_report.md`](docs/phase4_tandem_hub_report.md) — **`v0.4.0-tandem-hub`** (`512×512` RCU AoIP-хаб, `SMPTE 2022-7` Dual-Path `lost=0`, `16× ULAC-IEM` `0.50 ms Twin-Tail`, `64` Сцени з морфінгом + `Recall Safe`, `RF64 Vault` `25 MiB/s` на `CPU 11`, живий тандем `BroadcastDAW <-> ChronoOS` з автокомпенсацією преампа `0.0005 dB`).
- [`docs/phase5_v1_certification_report.md`](docs/phase5_v1_certification_report.md) — **`v1.0.0-certified`** (Crash-Safe `RF64` Auto-Salvage після знеструмлення, `100 ms` `SIGKILL` самозцілення, WAN-флуд/Slowloris-захист `0` FD-витоків, `2^32` wraparound, 10-хвилинний Full-Stack Burn-In `ΔRSS = 0 KiB` / `ECC 0/0`, холодне перезавантаження `33.1 s` із автоперезахопленням `max_err = 0`, Фабричний UEFI/Ventoy інсталятор).
- [`docs/phase6a_auth_and_hotplug_report.md`](docs/phase6a_auth_and_hotplug_report.md) — **`v1.1.0-access-hotplug`** (авторизація `admin / admin` із `PBKDF2-HMAC-SHA256`, ненав'язливою зміною при першому вході, заявками на ролі та захистом `OwnerAdmin`, гаряче автопідключення багатоканальних USB-інтерфейсів `2..64 ch` + `Q24 SIMD ASRC` + 3 режими `Auto-Air`, підготовка `CONFIG_SND_RAWMIDI=y` та прив'язка USB IRQ до `CPU 2–3`, **`9.28 µs`** RT Max, `rt_alloc = 0`).
- [`docs/phase6b_midi_stage_report.md`](docs/phase6b_midi_stage_report.md) — **`v1.2.0-midi-stage`** (прямий безбібліотечний `RawMIDI` до 16 USB-портів, двосторонній `LAN MIDI Hub` `LVSP v1 MIDI2 0x8` `:50215` із Multicast `239.255.50.215` + 16 Unicast клієнтів + 16-event redundancy ring, віртуальний MIDI-міст `chrono_lan_midi_bridge.exe`, 256-голосний `ECC RAM` `.sfz + .wav` мультисемплер / `PolyBLEP VA + 4-Op FM` синтезатор із `RCU`-заміною банків і Hi-Hat choke, поканальний вивід `2..64 ch` у USB-аудіоінтерфейс, **`9.37 µs`** RT Max, `rt_alloc = 0`, 7/7 сертифікаційних гейтів PASS).
- [`docs/phase7_visual_live_iso_installer_report.md`](docs/phase7_visual_live_iso_installer_report.md) — **`v1.3.0-installer`** (завантажувальний Hybrid UEFI+MBR Live-ISO `chrono_os_v1.3.0_installer.iso` `77.0 MiB`, попередній аналіз заліза ПК + індивідуальні рекомендації на всіх 6 кроках, локальний графічний GUI `DRM/FB + evdev` з українською кирилицею, синхронний LAN вебінсталятор `:8080` із PIN-захистом і UDP-маяком `:50209`, транзакційна GPT-розмітка `Slot A/B + XFS + PBKDF2 OwnerAdmin + system_profile.json`, **`8.82 µs`** RT Max, 6/6 сертифікаційних гейтів PASS).

> [!CAUTION]
> **Критичне правило BIOS `Huananzhi X99-QD4`:** НІКОЛИ не вмикайте штатний пункт `UEFI Network Stack (PXE)` у BIOS цієї материнської плати — дефект заводської прошивки викликає зависання POST до фізичного скидання `CLR_CMOS`. Для мережевого завантаження використовується виключно локальний `iPXE` (`\EFI\BOOT\ipxe.efi`) із розділу `CHRONO_EFI` або фабричної флешки.

---

## Інструкція з експлуатації `ChronoOS v1.0.0-certified`

### 1. Доступ у локальній мережі (LAN) та Вебконсоль
- Після ввімкнення живлення сервер за `~33 с` завантажує `rootfs.squashfs` у `64 ГБ ECC RAM`, відмонтовує завантажувальний слот NVMe (`toram`), проходить `iTCO_wdt` Health-Gate та відкриває вбудовану Вебконсоль (`0` CDN) на порту **`:8080`**:
  - Відкрийте `http://<SERVER_LAN_IP>:8080` у браузері та натисніть **`Sign In / Request Role`**: початковий вхід Головного адміністратора — **`admin` / `admin`** (із необов'язковою пропозицією змінити нік і пароль при першому вході). Також підтримуються сервісні Bearer-токени з `/etc/chrono/rbac.json` для `BroadcastDAW`.
  - Перед початком ефіру натисніть **`ON AIR: LOCKED`** — це апаратно блокує (`HTTP 423 Locked`) OTA-оновлення, зміну мережі, `HiL NetEm` та перезавантаження.

### 2. Дистанційне керування через Інтернет (`WireGuard` WAN + CGNAT Traversal)
- Інтерфейс **`wg0`** піднімається автоматично на сервісних Ядрах `0–1` (оверлейна адреса `<WG_OVERLAY_IP>/24`, UDP `:51820`), а вебконсоль та API доступні за адресою `http://<WG_OVERLAY_IP>:8080` (включно з `Remote PFL` `L2/L3` у браузері).
- Для роботи за CGNAT / Starlink / 4G-модемом без «білого» IP запустіть легкий координатор [`tools/chrono_wan_coord.py`](tools/chrono_wan_coord.py) на VPS і вкажіть його адресу в полі `WAN Coordinator Endpoint`. При підключенні USB-модема смартфона (`usb0`) Multi-WAN Watchdog автоматично переводить маршрут керування без впливу на студійний AoIP.

### 3. Двопультовий тандем зі студією (`BroadcastDAW` на Windows <-> `ChronoOS` на Xeon)
- Збірка ізольованого Windows-комплекту (`BroadcastDAW.exe` + `chrono_tandem_cli.exe` під `MSVC 19.50 /arch:AVX2`):
  ```powershell
  powershell -ExecutionPolicy Bypass -File scripts\build_win_tandem.ps1
  ```
- Запуск повнодуплексного 256-канального тандему (`32` канали студійного DSP + `224` канали `Unity Direct`, `SMPTE 2022-7`, `CSPL1` автокомпенсація преампа):
  ```powershell
  build\win_tandem\chrono_tandem_cli.exe --mode tandem --server <SERVER_IP> --local <STUDIO_IP> --dsp-ch 32 --dual --ms 60000
  ```
- Запуск 24-годинного нічного burn-in тесту:
  ```powershell
  python scripts\run_24h_soak.py --server <SERVER_IP> --local <STUDIO_IP> --hours 24
  ```

### 4. Завантажувальний Live-ISO Візуальний Інсталятор (`v1.3.0-installer`) та A/B OTA
- **Встановлення з Live-ISO (`chrono_os_v1.3.0_installer.iso`, `77.0 MiB`):**
  1. Скопіюйте `build/release_v1.3.0/chrono_os_v1.3.0_installer.iso` на флешку **Ventoy** (або запишіть на USB через Rufus / BalenaEtcher / `dd`, чи підключіть у IPMI / QEMU / Proxmox).
  2. Завантажте ПК із ISO — через 5 с автоматично запуститься **`ChronoOS v1.3.0 — Visual Installer (Local GUI + LAN Web :8080)`** (або оберіть `Live RAM Stagebox Trial` без змін диска).
  3. Пройдіть 7 кроків майстра локально на моніторі ПК (клавіатура/миша) **або** дистанційно з браузера на будь-якому ПК у локальній мережі (`http://<LAN_IP>:8080` + 4-значний `PIN` із верхньої панелі екрана; пошук у мережі: `python scripts/find_live_installer.py`).
  4. Інсталятор проаналізує залізо, запропонує індивідуальний розподіл ядер CPU, бюджет ОЗП, диск `Slot A/B + XFS`, створить Головного адміністратора (`OwnerAdmin`, `PBKDF2-HMAC-SHA256`) та запише верифіковану `ChronoOS` в обидва слоти `A` і `B`.
- **Мережеве OTA-оновлення (LAN або `WireGuard`):** завантажте підписану `Ed25519` капсулу `chrono_os_v1.3.0.ota` через вкладку `System A/B OTA` у Вебконсолі або через `POST /api/v1/system/ota?activate=1`. Якщо новий слот не пройде самоперевірку за `25 с`, апаратний `iTCO_wdt` автоматично поверне сервер у попередній робочий слот.

### 5. Аудит приватності перед будь-яким локальним комітом
```powershell
powershell -ExecutionPolicy Bypass -File scripts\privacy_audit.ps1
```
