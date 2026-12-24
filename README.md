# `ChronoOS` — Immutable Diskless Hard Real-Time Broadcast Server OS

`ChronoOS` — спеціалізована серверна операційна система жорсткого реального часу (**Immutable Diskless RAM-OS** на базі `Linux 6.12+ LTS PREEMPT_RT`, `musl libc`, `0BSD toybox` та суверенних статичних C++20 демонів без `GPL/LGPL` бібліотек у просторі користувача), створена для виділеного 256-канального аудіосервера трансляцій з повним дистанційним керуванням через **LAN** та **WAN (`WireGuard`)**.

Детальна архітектурна специфікація та сертифікаційні звіти:
- [`docs/chrono_os_architecture.md`](docs/chrono_os_architecture.md) — системна архітектура `ChronoOS` (Фази 0–5).
- [`docs/phase0_xeon_hardware_passport.md`](docs/phase0_xeon_hardware_passport.md) — Read-Only апаратний паспорт `Huananzhi X99-QD4` + `Xeon E5-2670 v3`.
- [`docs/phase1_chrono_os_core_report.md`](docs/phase1_chrono_os_core_report.md) — звіт про збірку та сертифікацію **`ChronoOS Core v0.1.0`** (`Linux 6.12.123-chrono-rt PREEMPT_RT`, 12-ядерна ізоляція, `toram`, відкат `Slot B -> Slot A`).
- [`docs/phase2_remote_control_report.md`](docs/phase2_remote_control_report.md) — звіт про розробку та сертифікацію **`ChronoOS v0.2.0-remote-plane`** (`chrono_remoted`, `SeqLock` IPC, `WireGuard` WAN + STUN/NAT-координатор, `RBAC` + `ON AIR 423`, 60-с `Dead-Man's Rollback`, підписані `Ed25519` A/B OTA-оновлення, Single-Binary Web Console, `9.20 µs` Max RT jitter під WAN/WS/XFS-штормом).
- [`docs/phase3_stagebox_audio_report.md`](docs/phase3_stagebox_audio_report.md) — звіт про розробку та сертифікацію **`ChronoOS v0.3.0-stagebox-rt`** (`chrono_audiod` на Ядрах `2–11`, Двопультовий Цифровий Спліт із автокомпенсацією преампа `0.02 dB`, `0 ms` lookahead `Stage MixRack`, `256-ch ULAC-256 v3 + RAID-6`, `ALSA Direct MMAP`, `260-ch RF64 + 30s RAM Pre-Roll`, браузерний `Remote PFL` `ulac256.wasm` через `WireGuard wg0`, **`8.83 µs`** Max RT jitter під повним 60-с навантаженням).
- [`docs/phase4_tandem_hub_report.md`](docs/phase4_tandem_hub_report.md) — звіт про розробку та сертифікацію **`ChronoOS v0.4.0-tandem-hub`** (повнодуплексний AoIP-хаб `512×512` RCU, `SMPTE 2022-7` Dual-Path Hitless Merge `lost=0 / max_err=0`, `16× Stereo ULAC-IEM` `0.50 ms` із `1+1 Twin-Tail`, `64` сцени з морфінгом + `Recall Safe` + автозбереження шоу, Throttled `RF64 Vault` `25 MiB/s` на `CPU 11`, `HiL NetEm` ON AIR `423`, живий нативний тандем **`BroadcastDAW (Windows AVX2) <-> ChronoOS (Xeon)`** з точністю автокомпенсації преампа **`0.0005 dB`** та `60s` RT jitter **`11.12 µs`** Max).

> [!CAUTION]
> **Критичне правило BIOS `Huananzhi X99-QD4`:** НІКОЛИ не вмикайте штатний пункт `UEFI Network Stack (PXE)` у BIOS цієї материнської плати — дефект заводської прошивки викликає мертве зависання POST до фізичного скидання `CLR_CMOS`. Для мережевого завантаження використовується виключно локальний `iPXE` (`\EFI\BOOT\ipxe.efi`) з EFI-розділу SSD або USB.

---

## Структура репозиторію

- `include/chrono/chrono_tandem.h` + `src/tandem_client/` (`chrono_tandem_client.hpp/.cpp`, `chrono_tandem_cli.cpp`) — переносний C++20 клієнтський міст `ChronoTandemLink` (Windows `MSVC 19.50 AVX2` та Linux `musl`), що з'єднує нативну студійну `BroadcastDAW` із сервером `ChronoOS` (`256-ch L0 Split RX`, `SMPTE 2022-7`, `CSPL1` автокомпенсація преампа, `Studio Return TX`, `Engineer Tie-Line`, `0.50 ms ULAC-IEM`).
- `scripts/build_phase4_tandem.sh` + `scripts/build_win_tandem.ps1` + `scripts/test_phase4_tandem.py` — нативний RAM-збирач `ChronoOS v0.4.0-tandem-hub`, ізольований Windows AVX2 збирач `BroadcastDAW + chrono_tandem_cli.exe` (`build/win_tandem/`) та 6-тестовий двомашинний сертифікаційний комплекс Фази 4.
- `src/audiod/` (`chrono_audiod.cpp`, `alsa_mmap_hal.hpp/.cpp`, `show_scenes.hpp`, `chrono_rx_verify.cpp`) — суверенний Hard-RT аудіодемон на Ядрах `2–11` (`0` GPL/LGPL залежностей): повнодуплексна матриця `512×512` RCU, `SMPTE 2022-7` Dual-Path, `16× ULAC-IEM` `0.50 ms Twin-Tail`, `64` сцени з морфінгом + `Recall Safe` + автозбереження шоу, 256-канальний цифровий спліт `ULAC-256 v3 + RAID-6 (34,32)` + `Tandem Split Manifest`, 0-ms lookahead сценічний MixRack, прямий `ALSA Direct MMAP`, `260-ch RF64 Poly-WAV` із `30s RAM Pre-Roll` та `Remote PFL` кодер.
- `scripts/build_phase3_stagebox.sh` + `scripts/test_phase3_audio.py` — нативний RAM-збирач релізу `ChronoOS v0.3.0-stagebox-rt` (з перевіркою `0 FP` + `10/10` SHA-256 `libulac256.a`) та 6-тестовий сертифікаційний комплекс Фази 3.
- `include/chrono/chrono_shm.h` — Lock-Free бінарний контракт спільної пам'яті `/dev/shm/chrono_bus_v1` між Control Plane (Ядра `0–1`) та Hard-RT Audio Plane (Ядра `2–11`): `SeqLock` телеметрія `60 Гц`, `Tandem Split Manifest`, кільце `Remote PFL`, поштові скриньки RT-джиттера `alignas(128)`, MPSC черга команд та кільце аудиту.
- `src/remoted/` (`chrono_remoted.cpp`, `crypto_primitives.hpp/.cpp`, `webui_assets.hpp`) — суверенний статичний C++20 сервер дистанційного керування (`0` GPL/LGPL залежностей): власна реалізація `SHA-256 / HMAC-SHA256 / SHA-512 / Ed25519 (RFC 8032)`, `RBAC` + замок `ON AIR (HTTP 423)`, керування `WireGuard wg0` + STUN/NAT + Multi-WAN USB-tethering, 60-с `Dead-Man's Network Rollback`, атомарне `Ed25519` A/B OTA-оновлення, потоковий `/api/v1/staging/upload` та вбудована темна студійна вебконсоль (`23.6 КБ`, `0` CDN).
- `tools/chrono_wan_coord.py` — легкий сигнальний STUN RFC 5389 та `HMAC-SHA256` координатор/ретранслятор обходу CGNAT для автоматичного встановлення P2P-тунелю `WireGuard`.
- `scripts/build_phase2_core.sh` + `scripts/pack_ota.py` + `scripts/test_phase2_remote.py` — нативний RAM-збирач релізу `ChronoOS v0.2.0-remote-plane`, генератор підписаних `Ed25519` капсул `.chronoos.ota` та автоматизований комплекс 5 сертифікаційних випробувань Фази 2.
- `kernel/chrono_x99_rt.config` + `kernel/build_kernel_rt.sh` — конфігурація та нативний RAM-генератор монолітного ядра **`Linux 6.12.y LTS PREEMPT_RT`** під `Huananzhi X99-QD4` (із патчем ізоляції робочих черг `WireGuard` на сервісних ядрах `0–1` та драйверами USB-модемів).
- `src/initd/chrono_initd.c` — суверенний статичний C99 системний супервізор (`PID 1`, `0` GPL/LGPL бібліотек): ізоляція Control Plane на Ядрах `0–1`, вимкнення `kernel.timer_migration` (`tmigr`), супервізія `chrono_remoted`, `iTCO_wdt` A/B Health-Gate (`boot_ok=1`), тюнінг `performance` губернатора та IRQ.
- `src/phase0_beacon/chrono_beacon.c` + `chrono_cyclictest.c` — C99 демон широкомовного UDP-маяка `:50305` та по-ядерний RT-профайлер джиттера (`Min / Avg / P99 / Max`).
- `scripts/build_phase1_core.sh` — пакувальник релізу `ChronoOS Core v0.1.0` (`rootfs.squashfs`, `initramfs-chrono.img` з раннім `intel-ucode` та SHA-256 `toram` завантажувачем, `BOOTX64.EFI`, `ipxe.efi`).
- `scripts/install_nvme_ab.sh` — інсталятор GPT-схеми `Slot A / Slot B + CHRONO_EFI (iPXE) + CHRONO_CFG + 471 GiB XFS CHRONO_REC` на NVMe SSD.
- `scripts/build_phase0_usb.ps1` (`+ build_phase0_usb.py`) — автоматизований генератор 100% RAM-Embedded автономного безмоніторного UEFI RAM-зонда (`Phase 0B Ventoy & Bare-Metal Edition`) у `build/usb_root/` та FAT32-образу `build/chrono_phase0_probe.img` (із вбудованим `boot/chrono_payload.cpio.gz` та `rdinit=/init_chrono`).
- `scripts/deploy_to_ventoy.ps1` (`+ remove_from_ventoy.ps1`) — неінвазивне розгортання `chrono_phase0_probe.img` на існуючу флешку з **Ventoy** (`exFAT/NTFS/FAT32`) **без форматування чи видалення файлів користувача**, із налаштуванням 3-секундного безмоніторного автостарту у `\ventoy\ventoy.json` (UTF-8 без BOM).
- `scripts/copy_to_usb.ps1` — безпечний записувач UEFI RAM-зонда на окрему чисту FAT32 USB-флешку у Windows із багаторівневим захистом від запису на внутрішні диски (`DriveType == Removable` та `BusType == USB`).
- `scripts/listen_xeon_beacon.ps1` — дворежимний перехоплювач сервера Xeon (одночасний прийом UDP-маяка `:50305` `CHRONO_OS_PROBE_ONLINE` + 4-секундний асинхронний скан нових SSH-портів `:22` у підмережі без зміни правил Windows Firewall) із автозапуском збору апаратного паспорта та подвійного Read-Only бекапу BIOS (`-AutoProbe`).
- `scripts/probe_xeon_hardware.sh` — Read-Only скрипт повного апаратного паспорта сервера `Xeon E5-2670 v3 / Huananzhi X99-QD4` (`PCH`, лінії `PCIe`, групи `IOMMU`, `lsblk -f` NVMe, черги й PTP `RTL8111`, `iTCO_wdt`, `sb_edac` ECC, `flashrom -r` BIOS backup, 30-с `cyclictest`).
- `scripts/privacy_audit.ps1` — обов'язковий передкомітний сканер приватності (блокує витік локальних шляхів облікових записів, приватних IP RFC1918, апаратних MAC-адрес та ключів).

---

## Швидкий старт Фази 0 (`Zero-Touch UEFI RAM-Probe`)

1. **Зібрати дерево UEFI RAM-зонда (та FAT32 образ):**
   ```powershell
   powershell -ExecutionPolicy Bypass -File scripts\build_phase0_usb.ps1
   ```
2. **Безпечно записати зонд на FAT32 USB-флешку:**
   ```powershell
   # Переглянути список доступних USB-флешок:
   powershell -ExecutionPolicy Bypass -File scripts\copy_to_usb.ps1

   # Записати на перевірену літеру USB-флешки (наприклад, E):
   powershell -ExecutionPolicy Bypass -File scripts\copy_to_usb.ps1 -DriveLetter E
   ```
3. **Запустити слухач UDP-маяка на Windows-хості та увімкнути Xeon з USB-флешкою:**
   ```powershell
   powershell -ExecutionPolicy Bypass -File scripts\listen_xeon_beacon.ps1 -AutoProbe
   ```
4. **Перевірити репозиторій перед будь-яким локальним комітом:**
   ```powershell
   powershell -ExecutionPolicy Bypass -File scripts\privacy_audit.ps1
   ```
