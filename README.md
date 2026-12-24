# `ChronoOS` — Immutable Diskless Hard Real-Time Broadcast Server OS

`ChronoOS` — спеціалізована серверна операційна система жорсткого реального часу (**Immutable Diskless RAM-OS** на базі `Linux 6.12+ LTS PREEMPT_RT`, `musl libc`, `0BSD toybox` та суверенних статичних C++20 демонів без `GPL/LGPL` бібліотек у просторі користувача), створена для виділеного 256-канального аудіосервера трансляцій з повним дистанційним керуванням через **LAN** та **WAN (`WireGuard`)**.

Детальна архітектурна специфікація та сертифікаційні звіти:
- [`docs/chrono_os_architecture.md`](docs/chrono_os_architecture.md) — системна архітектура `ChronoOS` (Фази 0–5).
- [`docs/phase0_xeon_hardware_passport.md`](docs/phase0_xeon_hardware_passport.md) — Read-Only апаратний паспорт `Huananzhi X99-QD4` + `Xeon E5-2670 v3`.
- [`docs/phase1_chrono_os_core_report.md`](docs/phase1_chrono_os_core_report.md) — звіт про збірку та сертифікацію **`ChronoOS Core v0.1.0`** (`Linux 6.12.123-chrono-rt PREEMPT_RT`, 12-ядерна ізоляція, `toram`, відкат `Slot B -> Slot A`).

> [!CAUTION]
> **Критичне правило BIOS `Huananzhi X99-QD4`:** НІКОЛИ не вмикайте штатний пункт `UEFI Network Stack (PXE)` у BIOS цієї материнської плати — дефект заводської прошивки викликає мертве зависання POST до фізичного скидання `CLR_CMOS`. Для мережевого завантаження використовується виключно локальний `iPXE` (`\EFI\BOOT\ipxe.efi`) з EFI-розділу SSD або USB.

---

## Структура репозиторію

- `kernel/chrono_x99_rt.config` + `kernel/build_kernel_rt.sh` — конфігурація та нативний RAM-генератор монолітного ядра **`Linux 6.12.y LTS PREEMPT_RT`** під `Huananzhi X99-QD4`.
- `src/initd/chrono_initd.c` — суверенний статичний C99 системний супервізор (`PID 1`, `0` GPL/LGPL бібліотек): ізоляція Control Plane на Ядрах `0–1`, `iTCO_wdt` A/B Health-Gate (`boot_ok=1`), тюнінг `performance` губернатора та IRQ.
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
