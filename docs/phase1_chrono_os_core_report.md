# Звіт про збірку та сертифікацію `ChronoOS Core v0.1.0` (`DIRECTIVE CHRONO-OS-1`)

> **Статус документа:** Сертифікаційний інженерний звіт Фази 1 (`CHRONO-OS-1`)  
> **Версія ядра ОС:** `Linux 6.12.123-chrono-rt #1 SMP PREEMPT_RT x86_64` (монолітна збірка в `64 GiB ECC RAM` самого сервера Xeon)  
> **Системний супервізор (`PID 1`):** `chrono_initd` (`77.9 KiB`, чистий статичний C99 поверх `musl libc`, `0` GPL/LGPL залежностей)  
> **Режим експлуатації:** 100% Immutable Diskless `toram` (`rootfs.squashfs` `8.3 MiB` у RAM, обидва завантажувальні розділи `CHRONO_A` та `CHRONO_B` повністю відмонтовані під час роботи)

---

## 1. Нативна збірка монолітного ядра `Linux 6.12.123-chrono-rt` (`PREEMPT_RT`)

Компіляцію виконано безпосередньо в `44 GiB tmpfs` оперативної пам'яті `DDR4 ECC-REG` цільового сервера `Xeon E5-2670 v3` на всіх `24` апаратних потоках (`make -j24`) за **`311 секунд`** без жодного залучення WSL2/гіпервізорів на робочій станції інженера.

### Ключові верифіковані інваріанти ядра (`kernel/chrono_x99_rt.config`)
- **Жорсткий реальний час та ізоляція:** `CONFIG_EXPERT=y`, **`CONFIG_PREEMPT_RT=y`** (статичний `PREEMPT_RT`, `PREEMPT_DYNAMIC=n`), `CONFIG_HZ_1000=y`, `CONFIG_NO_HZ_FULL=y`, `CONFIG_RCU_NOCB_CPU=y`, `CONFIG_HIGH_RES_TIMERS=y`, `CONFIG_IRQ_FORCED_THREADING=y`.
- **Платформа Haswell-EP, RAS ECC та Watchdog (`=y`):** `CONFIG_MICROCODE=y`, `CONFIG_X86_X2APIC=y`, `CONFIG_INTEL_IOMMU=y`, `CONFIG_IRQ_REMAP=y`, `CONFIG_EDAC=y`, `CONFIG_EDAC_SBRIDGE=y` (`sb_edac`), `CONFIG_SENSORS_CORETEMP=y`, `CONFIG_SENSORS_NCT6775=y` (`NCT6793D`), `CONFIG_LPC_ICH=y`, **`CONFIG_ITCO_WDT=y`**, `CONFIG_ITCO_VENDOR_SUPPORT=y`.
- **Монолітний стек сховища та `toram` (`=y`):** `CONFIG_BLK_DEV_NVME=y`, `CONFIG_SQUASHFS=y`, `CONFIG_SQUASHFS_ZSTD=y`, `CONFIG_OVERLAY_FS=y`, `CONFIG_TMPFS=y`, `CONFIG_BLK_DEV_LOOP=y`, `CONFIG_EXT4_FS=y`, `CONFIG_XFS_FS=y`, `CONFIG_VFAT_FS=y`, `CONFIG_EFI_STUB=y`.
- **Пасивний відеобуфер (`0` GPU IRQ):** `CONFIG_SYSFB_SIMPLEFB=y`, `CONFIG_DRM_SIMPLEDRM=y`, `CONFIG_FB_EFI=y`, **`CONFIG_DRM_NOUVEAU=n`**.
- **Мережева площина (WAN Control + AoIP Ready, `=y`):** `CONFIG_R8169=y` із вбудованою безпосередньо в образ ядра прошивкою **`CONFIG_EXTRA_FIRMWARE="rtl_nic/rtl8168h-2.fw"`**, драйвери Intel `CONFIG_E1000E=y`, `CONFIG_IGB=y`, `CONFIG_IGC=y`, `CONFIG_IXGBE=y`, ядерний тунель **`CONFIG_WIREGUARD=y`**, `CONFIG_PTP_1588_CLOCK=y`, дисципліни черг `CONFIG_NET_SCH_ETF=y` (`SO_TXTIME`), `CONFIG_NET_SCH_FQ=y`, `CONFIG_NET_SCH_NETEM=y`.
- **Аудіопідсистема ALSA Direct MMAP (`=y`):** `CONFIG_SOUND=y`, `CONFIG_SND=y`, `CONFIG_SND_HRTIMER=y`, `CONFIG_SND_USB_AUDIO=y`, `CONFIG_SND_HDA_INTEL=y`, `CONFIG_SND_HDA_CODEC_REALTEK=y`, **`CONFIG_SND_HDA_CODEC_HDMI=n`** + параметр `snd_hda_intel.enable=1,0` (повна ліквідація `card1` NVIDIA HDMI та вектора переривання `IRQ 55`).

---

## 2. Склад релізу `ChronoOS Core v0.1.0` та архітектура `toram`

Усі артефакти релізу збережено в обох слотах сервера та заархівовано локально у `build/phase1_slot/`:

| Артефакт | Розмір | Хеш `SHA-256` | Призначення |
| :--- | :---: | :--- | :--- |
| `vmlinuz-chrono-rt` | `12.9 MiB` | `b3de43261a20cb4e...` | Монолітне ядро `Linux 6.12.123-chrono-rt` (`PREEMPT_RT`) + `rtl8168h-2.fw` |
| `initramfs-chrono.img` | `16.6 MiB` | `e9cec44ce1137292...` | Ранній мікрокод `intel-ucode` (`0x3d -> 0x49`) + `SHA-256` верифікатор та завантажувач `toram` |
| `rootfs.squashfs` | `8.3 MiB` | `8858d34e3044b76e...` | Стиснутий (`Zstd L15`) простір користувача: `chrono_initd` (`PID 1`), `musl`, `sshd`, `wg`, `ip`/`tc`, `ethtool`, `chrono_beacon`, `chrono_cyclictest` |
| `BOOTX64.EFI` | `844 KiB` | `a8bf4b23824e2b30...` | Автономний UEFI GRUB2 завантажувач із транзакційним лічильником `Slot A/B` (`grubenv`) |
| `ipxe.efi` | `1.11 MiB` | `b5c1a56104a72b6b...` | Безпечний локальний UEFI `iPXE` завантажувач в обхід фатального багу штатного PXE `X99-QD4` |

### Життєвий цикл `initramfs-chrono.img` -> `chrono_initd` (`PID 1`)
1. На нульовому такті старту ядро оновлює мікрокод усіх ядер `Xeon E5-2670 v3` з заводського `0x3d` до актуального **`0x49`** (`vulnerabilities/old_microcode = N/A`).
2. `initramfs` монтує обраний слот (`CHRONO_A` або `CHRONO_B`) у режимі `ro`, звіряє криптографічний `SHA-256` образу `rootfs.squashfs` за `manifest.sha256`, копіює весь `rootfs.squashfs` (`8.3 MiB`) у `tmpfs` (`/.chrono_toram`) і **негайно відмонтовує завантажувальний розділ NVMe**.
3. Монтуються постійні томи `/etc/chrono` (`CHRONO_CFG`, `ext4`) та `/var/rec` (`CHRONO_REC`, `471.2 GiB XFS`), після чого `switch_root` передає керування суверенному супервізору `/sbin/chrono_initd` (`PID 1`).
4. `chrono_initd` приковує власну маску `CPU Affinity` (та всіх дочірніх сервісів керування) суворо до **Ядер `0–1`**, переводить усі 12 фізичних ядер `cpu0..cpu11` у режим `performance` (`3100 MHz` на ізольованих ядрах), вимикає `sched_rt_runtime_us` тротлінг (`-1`), прив'язує MSI-X переривання `eth0` до Ядер `0–1`, озброює апаратний сторожовий таймер **`iTCO_wdt` (`25 с`)** і за **`0.5 секунди`** проходить самоперевірку `Health-Gate` (мережа + `sshd :22`), фіксуючи `boot_ok=1` у `grubenv`.

---

## 3. Схема розділів NVMe `WALRAM 512G` (Автономний режим)

| Розділ | Розмір | Тип ФС | Мітка (`LABEL`) | Точка монтування в ефірі | Стан під час роботи ОС |
| :--- | :---: | :---: | :--- | :--- | :--- |
| `/dev/nvme0n1p1` | `512 MiB` | `FAT32` | `CHRONO_EFI` | *(відмонтовано)* | Містить `BOOTX64.EFI`, `ipxe.efi`, `grub.cfg`, `grubenv`; монтується лише на `50 мс` для запису `boot_ok=1` |
| `/dev/nvme0n1p2` | `2048 MiB` | `ext4` | `CHRONO_A` | *(відмонтовано)* | Основний робочий слот `Slot A` (`toram` — 100% захищений від втрати живлення) |
| `/dev/nvme0n1p3` | `2048 MiB` | `ext4` | `CHRONO_B` | *(відмонтовано)* | Резервний слот `Slot B` для атомарних OTA-оновлень через LAN/WAN |
| `/dev/nvme0n1p4` | `1024 MiB` | `ext4` | `CHRONO_CFG` | `/etc/chrono` (`rw,noatime`) | Постійні ключі `SSH`, майбутні ключі `WireGuard`, конфігурації сцен і мережі |
| `/dev/nvme0n1p5` | `471.4 GiB` | `XFS` (`4K`) | `CHRONO_REC` | `/var/rec` (`rw,noatime`) | Високошвидкісне сховище багатоканального рекордера `RF64 Poly-WAV` |

---

## 4. Підтвердження системних інваріантів та сертифікація RT-джиттера

### 4.1. Перевірка інваріантів на живому сервері `6.12.123-chrono-rt`
- **Ядро:** `Linux chrono-os 6.12.123-chrono-rt #1 SMP PREEMPT_RT x86_64`
- **Фізичні ядра та SMT:** активні рівно **`12` фізичних ядер (`cpu0..cpu11`)**, `Thread(s) per core: 1`, `smt/active = 0`, `smt/control = off`, `isolated = 2-11`, `nohz_full = 2-11`.
- **Частота та C-States:** губернатор `performance` на всіх `cpu0..cpu11` (`3100.0 MHz` стабільно на ізольованих ядрах `2..11`); активні стани сну обмежені виключно `POLL (0 µs)` та `C1 (1 µs)` — глибокий сон `C6 (133 µs)` повністю вимкнений.
- **Шина PCIe, x2APIC та ECC:** у `dmesg` **`0` помилок PCIe AER** (навіть після запису гігабайтних потоків `fsync` на NVMe завдяки `pcie_aspm=off`); активовано `cluster x2apic` (`intremap=no_x2apic_optout`); працюють обидва контролери Chipkill ECC `sb_edac` (`mc0` + `mc1`, `ce=0`, `ue=0`), сторожовий таймер `iTCO_wdt` (`25 с`) та вбудований у ядро **`WireGuard 1.0.0`**.
- **Аудіокарти (`/proc/asound/cards`):** присутня лише `0 [PCH]: HDA-Intel (ALC897)`; зайва `card1 [NVidia]` повністю відсутня.

### 4.2. Результати 60-секундного сертифікаційного стрес-тесту (`1,440,000` циклів)
Тестування проведено на ізольованих аудіоядрах **`CPU4..CPU9`** (`SCHED_FIFO 95`, `mlockall`, `TIMER_ABSTIME`, крок `250 µs`) під час одночасного важкого навантаження:
- на сервісних **Ядрах `0–1`**: 4 потоки 100% CPU `SHA-256` + високочастотний мережевий флуд;
- на **Ядрах `10–11`**: безперервний потоковий запис блоків `4 MiB` із `fsync` на розділ `XFS /var/rec` (`CHRONO_REC`).

| Аудіоядро (`nohz_full`) | Вибірок (`60 с`) | `Min (µs)` | `Avg (µs)` | `P99 (µs)` | `Max (µs)` | Статус (`Ціль < 15 µs`) |
| :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **`CPU 4`** | `239,999` | `2.55` | `3.26` | **`3.80`** | **`6.34`** | **PASS** |
| **`CPU 5`** | `239,999` | `2.37` | `3.05` | **`3.50`** | **`5.49`** | **PASS** |
| **`CPU 6`** | `239,999` | `2.56` | `3.37` | **`4.10`** | **`9.88`** | **PASS** |
| **`CPU 7`** | `239,999` | `2.48` | `3.14` | **`3.60`** | **`5.25`** | **PASS** |
| **`CPU 8`** | `239,999` | `2.64` | `3.31` | **`3.90`** | **`9.63`** | **PASS** |
| **`CPU 9`** | `239,999` | `2.58` | `3.18` | **`3.60`** | **`9.36`** | **PASS** |

### Порівняльна таблиця «До» vs «Після» (`Phase 0` -> `Phase 1 ChronoOS PREEMPT_RT`)

| Конфігурація системи | Ядро / Ізоляція | `Min (µs)` | `Avg (µs)` | `P99 (µs)` | `Worst-Case Max (µs)` | Покращення Max Jitter |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: |
| **До (`Phase 0 Stock Alpine`)** | `7.3.9-0-lts` (`PREEMPT_DYNAMIC`, 24 потоки SMT ON, `C6 133 µs` ON, `schedutil`) | `2.17 µs` | `3.09 – 5.10 µs` | `~12–16 µs` | **`38.95 µs`** *(на ядрах 4–9: `25.03 µs`)* | Базовий референс (`1.00×`) |
| **Після (`Phase 1 ChronoOS Core v0.1.0`)** | **`6.12.123-chrono-rt` (`PREEMPT_RT`, 12 фіз. ядер `nosmt`, `nohz_full=2-11`, `C0/C1`, `3.1 GHz performance`)** | **`2.37 µs`** | **`3.05 – 3.37 µs`** | **`4.10 µs`** | **`9.88 µs`** *(на 3 з 6 ядер `< 6.35 µs`!)* | **`3.94×` нижчий піковий джиттер** (`< 15 µs` виконано із запасом `34%`!) |

*(Додатково виявлено й застосовано параметр `nvme_core.io_queues=2`, який обмежує MSI-X черги DRAM-less контролера `SM2263XT` так, що під час інтенсивного `1 GiB conv=fsync` скидання кешу на `XFS /var/rec` ядра `CPU5..CPU9` утримують піковий джиттер **`4.66 – 6.24 µs`** та `P99 = 3.70 µs`!).*

---

## 5. Бойове випробування аварійного відкату `Slot B -> Slot A`

Виконано повний натурний тест відмовостійкості A/B OTA-оновлення без підключення монітора чи клавіатури:
1. У `grubenv` на `CHRONO_EFI` виставлено одноразову транзакцію випробування `Slot B` із симуляцією критичного зависання демона керування:
   `active_slot=A`, `try_slot=B`, `boot_tries=1`, `boot_ok=0`, `simulate_fault=1`.
2. **Перше перезавантаження (`Slot B`):** UEFI GRUB декрементував `boot_tries=0` (`save_env`) і завантажив `Slot B` із параметрами `chrono.slot=B chrono.trial=1 chrono.simulate_fault=1`. Супервізор `chrono_initd` озброїв апаратний таймер `iTCO_wdt` (`15 с`) і заблокував підтвердження `boot_ok=1` та `keepalive`, імітуючи аварію оновлення.
3. **Апаратне скидання та автоматичний відкат (`Slot B -> Slot A`):** після спрацювання сторожового скидання UEFI GRUB на старті виявив `try_slot=B` при вичерпаному лічильнику `boot_tries=0`, автоматично очистив аварійну спробу, записав діагностичну мітку **`last_rollback_from=B`** і підняв робочий **`Slot A` (`CHRONO_A`)**.
4. **Підтвердження після відновлення (`79 секунд` повного подвійного циклу POST -> Fault -> Reset -> Recovery):** сервер автоматично повернувся в мережу по SSH зі станом `grubenv`:
   ```text
   active_slot=A
   boot_ok=1
   boot_tries=0
   last_rollback_from=B
   ```
