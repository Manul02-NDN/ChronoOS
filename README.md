# `ChronoOS` — Immutable Diskless Hard Real-Time Broadcast Server OS

`ChronoOS` — спеціалізована серверна операційна система жорсткого реального часу (**Immutable Diskless RAM-OS** на базі `Linux 6.12+ LTS PREEMPT_RT`, `musl libc`, `0BSD toybox` та суверенних статичних C++20 демонів без `GPL/LGPL` бібліотек у просторі користувача), створена для виділеного 256-канального аудіосервера трансляцій з повним дистанційним керуванням через **LAN** та **WAN (`WireGuard`)**.

Детальна архітектурна специфікація (усі 5 фаз, таблиця асиметричного розподілу 12 фізичних ядер `Xeon E5-2670 v3`, `Slot A/B` + `iTCO_wdt`, `chrono_remoted`, вебконсоль із `ulac256.wasm` PFL та `60s Dead-Man's Rollback`):
- [`docs/chrono_os_architecture.md`](docs/chrono_os_architecture.md)

> [!CAUTION]
> **Критичне правило BIOS `Huananzhi X99-QD4`:** НІКОЛИ не вмикайте штатний пункт `UEFI Network Stack (PXE)` у BIOS цієї материнської плати — дефект заводської прошивки викликає мертве зависання POST до фізичного скидання `CLR_CMOS`. Для мережевого завантаження використовується виключно локальний `iPXE` (`ipxe.efi`) з EFI-розділу SSD або USB.

---

## Структура репозиторію

- `docs/chrono_os_architecture.md` — повна системна архітектура `ChronoOS` (Фази 0–5).
- `scripts/build_phase0_usb.ps1` (`+ build_phase0_usb.py`) — автоматизований генератор автономного безмоніторного UEFI RAM-зонда (`Phase 0 RAM-Probe`) у `build/usb_root/` та FAT32-образу `build/chrono_phase0_probe.img`.
- `scripts/copy_to_usb.ps1` — безпечний записувач UEFI RAM-зонда на FAT32 USB-флешку у Windows із багаторівневим захистом від запису на внутрішні диски (`DriveType == Removable` та `BusType == USB`).
- `scripts/listen_xeon_beacon.ps1` — слухач широкомовного UDP-маяка `:50305` (`CHRONO_OS_PROBE_ONLINE`) з автоматичною перевіркою безпарольного SSH-входу по ключу Ed25519 та опційним автозапуском збору апаратного паспорта (`-AutoProbe`).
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
