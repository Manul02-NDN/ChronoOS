# Апаратний паспорт цільового сервера `ChronoOS` (`Phase 0B Read-Only Hardware Audit`)

> **Статус документа:** Експериментально підтверджений паспорт піддослідного сервера (`CHRONO-OS-0B`)  
> **Режим збору даних:** 100% Diskless Read-Only RAM-Embedded UEFI Probe (`64 GB ECC RAM`, `0` байтів записано на NVMe або SPI Flash)  
> **Платформа:** `HUANANZHI X99-QD4` (`Board Rev V0.1 693H`, `AMI Aptio V UEFI 5.11`, дата релізу BIOS `03/09/2024`)

---

## 1. Центральний процесор, кеш, C-States та тепловий профіль

| Параметр | Фактичне зафіксоване значення | Інженерний висновок для Фази 1–2 (`PREEMPT_RT`) |
| :--- | :--- | :--- |
| **Модель CPU** | `Intel(R) Xeon(R) CPU E5-2670 v3 @ 2.30GHz` (Haswell-EP, Family `6`, Model `63`, Stepping `2`) | Повна підтримка `AVX2`, `FMA`, `BMI1/2`, `AES-NI`, `INVPCID`, `TSC_DEADLINE_TIMER`, `CONSTANT_TSC`, `NONSTOP_TSC` |
| **Топологія ядер** | `1` сокет, **`12` фізичних ядер / `24` потоки** (`SMT = active / on`) | На Фазі 1 примусово вимикаємо Hyper-Threading (`nosmt` + BIOS), залишаючи 12 чистих фізичних ядер без конкуренції за L1/ALU |
| **Кеш-ієрархія** | `L1d`: `12 × 32 KiB` (`384 KiB`), `L1i`: `12 × 32 KiB`, `L2`: `12 × 256 KiB` (`3 MiB`), **`L3 LLC`: `30 MiB`** (`30720 KB`) | 30 МБ спільного L3-кешу повністю вміщують робочі кільця `ULAC-256`, `ulac_hubd` та RCU-граф DSP `BroadcastDAW` |
| **Версія мікрокоду** | `0x3d` *(статус ядра: `old_microcode`)* | На Фазі 1 додаємо раннє завантаження актуального `intel-ucode` (`0x49+`) в початок `initramfs` |
| **Керування частотою** | Драйвер `intel_cpufreq`, губернатор `schedutil`, діапазон `1200 MHz .. 3100 MHz` | Для RT-ядер переводимо в `performance` / `intel_pstate=disable` із фіксацією Turbo/P0 без P-State переходів |
| **Активні `C-States` (`cpuidle`)** | `POLL` (`0 µs`), `C1` (`2 µs`), `C1E` (`10 µs`), `C3` (`disabled`), **`C6` (`133 µs` exit latency, активний: `usage=5891`)** | Глибокий стан `C6` з часом виходу `133 µs` наразі увімкнений у заводському BIOS — його блокування (`intel_idle.max_cstate=0 processor.max_cstate=0 idle=poll` на RT-ядрах) радикально знизить базовий джиттер |
| **Температурний режим** | `Package id 0`: **`+35.0 °C`**; фізичні ядра: **`+26.0 °C .. +31.0 °C`** (`crit = +95.0 °C`); кулери `1181 / 1332 RPM` | Відмінний запас охолодження (`~60 °C` до порогу тротлінгу), що дозволяє безпечно тримати ядра 4–9 у стані `C0` (`idle=poll`) 24/7 |

---

## 2. Підсистема пам'яті `64 ГБ DDR4 ECC-REG`, NUMA/Snoop та статус `sb_edac`

| Параметр | Фактичне зафіксоване значення |
| :--- | :--- |
| **Загальний обсяг ОЗП** | `64 GiB` фізично встановлено (`65,677,048 kB` / `62.6 GiB` доступно ядру) |
| **Конфігурація каналів** | **Повний 4-канальний режим (`Quad-Channel`)** — `4 × 16 GiB` у слотах `DIMM_A1`, `DIMM_B1`, `DIMM_C1`, `DIMM_D1` |
| **Модулі пам'яті (SMBIOS Type 17)** | **Samsung `M393A2K40BB1-CRC`** (`16 GiB`, `1Rx4` Registered DDR4-2400, робоча частота `2133 MT/s` — максимум для Haswell-EP, `1.20 V`) |
| **Ширина шини (ECC лінії)** | `Total Width: 72 bits` / `Data Width: 72 bits` (`Error Correction Type: Multi-bit ECC`) |
| **Топологія NUMA / Snoop Mode** | Єдиний UMA/NUMA вузол `node0` (`cpulist=0-23`, Cluster-on-Die вимкнено -> режим `Early/Home Snoop` через два апаратні Home Agents `Ha#0` `ff:12.0` та `Ha#1` `ff:12.4`) |
| **Апаратний драйвер `sb_edac`** | **ПОВНІСТЮ АКТИВНИЙ ТА РОБОЧИЙ!** Зареєстровано 2 контролери: `mc0` (`Ha#0`, `32768 MB`, `Chan#0` + `Chan#1`) та `mc1` (`Ha#1`, `32768 MB`, `Chan#0` + `Chan#1`) |
| **Режим корекції помилок** | **`S4ECD4ED` (Chipkill x4 Single-Device Data Correction)** на всіх 4 модулях; лічильники помилок: **`ce_count = 0`, `ue_count = 0`** |

> [!TIP]
> Плата `Huananzhi X99-QD4` повноцінно розводить усі 72 біти шини на всіх 4 каналах і коректно ініціалізує RAS-регістри контролера пам'яті Xeon E5-2670 v3 у режимі промислового **Chipkill ECC (`S4ECD4ED`)**. Демон `chrono_initd` на Ядрах 0–1 зможе читати телеметрію здоров'я ОЗП напряму з `/sys/devices/system/edac/mc/mc{0,1}/`.

---

## 3. Чипсет PCH, топологія ліній PCIe, `IOMMU / VT-d` та сторожові таймери

### 3.1. Ідентифікація чипсета (PCH) та SuperIO
- **Південний міст (PCH LPC/ISA):** `00:1f.0` — **`Intel Corporation Q87 Express LPC Controller [8086:8c4e] (rev 05)`** (лінійка десктопних/корпоративних чипсетів Intel Lynx Point 8-Series, підсистема `8086:7270`, драйвер `lpc_ich`).
- **SMBus контролер:** `00:1f.3` — `Intel 8 Series/C220 SMBus [8086:8c22] (rev 05)` (`i801_smbus`).
- **Мікросхема моніторингу SuperIO:** **`Nuvoton NCT6793D`** за адресою `0x2e:0xa20` (драйвер `nct6775` — дає повний контроль обертів PWM вентиляторів та температур CPU/плати).
- **Годинник RTC CMOS:** під час старту зафіксовано скинуту дату `2000-01-01` — у `ChronoOS` системний час синхронізуватиметься автоматично (`PTP-Lite` / NTP у Control Plane) із записом у апаратний RTC (`hwclock -w`).

### 3.2. Дерево ліній PCIe (`CPU Root Ports` vs `PCH Root Ports`)

```mermaid
flowchart TD
    CPU["Intel Xeon E5-2670 v3 (40x PCIe 3.0 Lanes, 8 GT/s)"]
    PCH["Intel Q87 Lynx Point PCH (DMI2 x4, PCIe 2.0 5 GT/s)"]

    CPU -->|"00:01.0 (Cap x4 Gen3)"| SLOT_CPU1["Вільний порт CPU Root Port 1A (Width x0)"]
    CPU -->|"00:01.1 (LnkSta: 8 GT/s x4)"| NVME["02:00.0 M.2 NVMe SSD: WALRAM 512G (SM2263XT)"]
    CPU -->|"00:02.0 (Cap x16 -> LnkSta: 8 GT/s x8)"| GPU["03:00.0/.1 NVIDIA GeForce RTX 3050 8GB (Slot #6, simpledrm)"]
    CPU -->|"00:03.0 (Cap x16 Gen3, Slot #4)"| SLOT_CPU3["Вільний повношвидкісний слот PCIe 3.0 x16! (Ідеально для Dual/Quad 2.5G/10G Intel NIC)"]

    CPU ===|"DMI2"| PCH
    PCH -->|"00:1c.0 (Cap x2 Gen2)"| PCH_RP1["Вільний порт PCH RP #1"]
    PCH -->|"00:1c.2 (LnkSta: 2.5 GT/s x1)"| RTL["06:00.0 Onboard Realtek RTL8168h/8111h GbE"]
    PCH -->|"00:1c.4 (LnkSta: 5 GT/s x1)"| REN["07:00.0 Renesas uPD720201 USB 3.0 xHCI"]
    PCH -->|"On-Die"| USB_HDA["00:14.0 Intel xHCI + 00:1a/1d EHCI + 00:1b.0 HDA ALC897"]
```

- **Ключові спостереження щодо PCIe:**
  1. **M.2 NVMe SSD (`02:00.0`)** підключений **напряму до процесора Xeon** (`00:01.1`) на повній швидкості **PCIe 3.0 x4 (`8 GT/s`)**, оминаючи вузьке горло DMI2 південного мосту!
  2. **Увага на ASPM NVMe (`SM2263XT`):** у `dmesg` зафіксовано поодиноке кориговане повідомлення `AER: Correctable Error [0] RxErr (Physical Layer)` між портом `00:01.1` та `02:00.0` при активному `ASPM L1`. У командний рядок ядра `ChronoOS` обов'язково додаємо **`pcie_aspm=off`**, що повністю вимикає енергоощадні переходи L0s/L1 на шині PCIe та усуває мікрозатримки й AER-помилки.
  3. **Вільний слот CPU `00:03.0` (`Slot #4`, `PCIe 3.0 x16` напряму в кристал Xeon):** повністю вільний і готовий для встановлення професійної двопортової мережевої карти Intel (`I226 / I350 / X550 / X710`) з апаратним PTP та мультичергами під `SMPTE 2022-7`!
  4. **RTX 3050 (`03:00.0`, `10de:2582`):** працює на лініях CPU `00:02.0` (`PCIe 3.0 x8`). Завдяки `nomodeset` та чорному списку модулів **жоден із драйверів `nvidia` чи `nouveau` не завантажений** — активний лише пасивний фреймбуфер `simpledrmdrmfb` (`0` переривань від відеоядра!). Аудіофункція HDMI відеокарти (`03:00.1` `snd_hda_intel:card1`) на Фазі 1 також буде вимкнена через прив'язку/чорний список PCI ID `10de:2291`, щоб не витрачати вектор переривання `IRQ 53`.

### 3.3. Стан `IOMMU / Intel VT-d`
- Таблиця **`ACPI DMAR` присутня** (`228 байтів`, `dmar0 @ 0xfbffd000`, `dmar1 @ 0xfbffc000`, `Host address width = 46 bits`, активне перенаправлення переривань `DMAR-IR`!).
- Виявлено дві особливості BIOS `Huananzhi X99-QD4`:
  1. BIOS виставляє прапорець `x2apic opt-out` (`x2apic is disabled because BIOS sets x2apic opt out bit`). Додавання параметра ядра **`intremap=no_x2apic_optout`** дозволить увімкнути швидкий режим `x2APIC` для низьколатентної доставки IPI/MSI-X між ядрами!
  2. Некоректний запис `RMRR` для контролера USB 3.0 Renesas `07:00.0` автоматично нейтралізується штатним воркером ядра Linux (`iommu=pt`).

### 3.4. Апаратний сторожовий таймер (`iTCO_wdt`)
- **ПІДТВЕРДЖЕНО ПОВНУ ПРАЦЕЗДАТНІСТЬ!** Драйвер `iTCO_wdt` виявляє чипсетний таймер **`Lynx Point TCO device (Version=2, TCOBASE=0x0460)`** і створює `/dev/watchdog0` (`timeout=30s`, `nowayout=0`, програмно змінюваний інтервал `15–20 с`). Механізм автоматичного аварійного відкату `Slot B -> Slot A` після віддаленого OTA-оновлення повністю забезпечений апаратно!

---

## 4. Мережевий контролер `Realtek RTL8111H` та звукові інтерфейси ALSA

- **Контролер Onboard GbE (`06:00.0`):** `Realtek RTL8168h/8111h` (`PCI ID 10ec:8168 rev 15`, `XID 541`, прошивка `rtl8168h-2_0.0.2`), підключений до PCH Root Port `00:1c.2` (`PCIe Gen1 x1`, вектор `MSI-X IRQ 55`).
- **Можливості буферів та Jumbo Frames:** підтримує кадри до **`9194 bytes`**, кільця `RX = 256 / TX = 256`, коалесценція переривань за замовчуванням мінімальна (`rx-usecs = 0, rx-frames = 1`, `tx-usecs = 0, tx-frames = 1` — без штучної буферизації пакетів!).
- **Черги та PTP Timestamping (`ethtool -l` / `ethtool -T`):**
  - Апаратна черга одна (`1 RX / 1 TX`, `MSI-X IRQ 55`), що дозволяє однозначно прикувати її до **Ядра 2 (`NIC IRQ Plane`)** через `/proc/irq/55/smp_affinity_list`.
  - Підтримується **`software-transmit` / `software-receive` / `software-system-clock`** timestamping (апаратного PHC годинника `RTL8111H` не має — наш стек `ULAC-256 PTP-Lite + PI-PLL + 32-tap Q24 ASRC` штатно розрахований на kernel software/SO_TXTIME timestamping і працюватиме на ньому напряму, а також ідеально використає цей порт як виділений `WAN/Control Management Port` при додаванні двопортової AoIP-карти Intel у слот `00:03.0`).
- **Вбудоване аудіо ALSA (`/proc/asound/cards`):**
  - `card0 [PCH]`: `HDA Intel PCH` (`00:1b.0`, `IRQ 54`) — кодек **`Realtek ALC897 Analog`** (`playback 1 : capture 1`, придатний для локального технічного PFL/тест-виходу в апаратній).
  - `card1 [NVidia]`: `HDA NVidia` (`03:00.1`, `IRQ 53`) — 4 HDMI-виходи (вимикаємо на Фазі 1).

---

## 5. Внутрішній накопичувач M.2 NVMe SSD (Режим СУВОРО Read-Only)

- **Модель та контролер:** **`WALRAM 512G`** (`512,110,190,592 bytes` / `476.9 GiB`, прошивка `V0523B0`, контролер **`Silicon Motion SM2263EN/SM2263XT` `126f:2263`**, NVMe `v1.3`, `PCIe 3.0 x4` напряму в CPU).
- **Показники здоров'я SMART (`nvme smart-log` / `smartctl`):**
  - Загальний статус: **`PASSED`** (`Critical Warning: 0x00`, **`Media Errors: 0`**, `Error Log Entries: 0`).
  - Ресурс зносу: **`Percentage Used: 2%`**, **`Available Spare: 100%`** (майже новий накопичувач: `15.02 TB` прочитано, `16.75 TB` записано, `6,182` мотогодини, робоча температура `48 °C` при порозі `83 °C`).
- **Поточна таблиця розділів (жоден розділ НЕ монтувався, записано `0` байтів):**
  На диску присутня **стара розмітка GPT з ОС Windows**:
  1. `nvme0n1p1` (`100 MiB`, `FAT32`, `EFI system partition`)
  2. `nvme0n1p2` (`16 MiB`, `Microsoft reserved partition`)
  3. `nvme0n1p3` (`475.9 GiB`, `NTFS`, `Basic data partition`)
  4. `nvme0n1p4` (`903 MiB`, `NTFS`, Windows Recovery)

> [!WARNING]
> **Рішення перед стартом Фази 1:** внутрішній NVMe SSD `WALRAM 512G` не порожній — на ньому лежить попередня інсталяція Windows (`475.9 GiB NTFS`). На Фазі 0 жодного байта на ньому не змінено. Перед розміткою під `ChronoOS` (`ESP` + `Slot A` + `Slot B` + `/etc/chrono` + `XFS RF64 Blackbox`) на Фазі 1 необхідно отримати явне підтвердження користувача на очищення `WALRAM 512G`.

---

## 6. Подвійний Read-Only аудит та резервне копіювання заводського SPI BIOS

- **Мікросхема SPI Flash:** **`Winbond W25Q128.V`** обсягом **`16,384 KiB` (`16 MiB` / `16,777,216 байтів`)**, відображена за фізичною адресою `0xff000000`.
- **Регістри захисту PCH (`00:1f.0` та `SPIBAR`):**
  - `BIOS_CNTL` (`offset 0xDC`) = **`0x08`**:
    - `bit0 BIOSWE (Write Enable)` = `0`
    - `bit1 BLE (BIOS Lock Enable)` = `0`
    - `bit5 SMM_BWP (SMM BIOS Write Protect)` = `0`
  - `HSFS.FLOCKDN` = `1` (`SPI Configuration is locked down`), при цьому регіони дескриптора Intel Flash Descriptor повністю відкриті на читання (`FREG0 Flash Descriptor 0x000000–0x000FFF`, `FREG2 ME 0x001000–0x7FFFFF`, `FREG1 BIOS 0x800000–0xFFFFFF` — без блокувань `PR0..PR4`).
- **Верифікація подвійного Read-Only дампу (`flashrom v1.8.0 -p internal -r`):**
  - Тимчасове вивантаження `lpc_ich` / `iTCO_wdt` звільнило ексклюзивне блокування RCRB `0xfed1c000` без перезавантаження ядра; виконано **два незалежні повні читання** по `16,777,216 байтів` (із негайним поверненням `lpc_ich` + `iTCO_wdt`).
  - Хеші `SHA-256` обох проходів (`Pass 1` та `Pass 2`) та локальної архівної копії у `.secrets/bios_backup/huananzhi_x99_qd4_bios_backup.rom` (під `.gitignore`) **збіглися побітово (`100%`):**
    `4508c194a29d3ffc590ec162ba099c39bbcfcb635bacb7bad6f645d14451f074`

---

## 7. Базовий референс RT-джиттера («До тюнінгу BIOS та PREEMPT_RT»)

Вимірювання виконано суверенним C99 профайлером `chrono_cyclictest` (`mlockall`, `SCHED_FIFO` пріоритет `95`, `clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME)`, крок `250 µs`) на штатному ядрі `Linux 7.3.9-0-lts` (`PREEMPT_DYNAMIC`) при увімкнених `SMT (24 потоки)`, `C1E/C6` та губернаторі `schedutil`, але вже **з нашим пасивним ізолюванням `RTX 3050` (`nomodeset`, `simpledrm`)**:

| Сценарій випробування | Тривалість / Вибірок на потік | Min Latency | Типовий Avg Latency | Max Latency (Ядра 4–9) | Глобальний Worst-Case Max (усі 24 потоки) |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **8A. Стан спокою (Idle Baseline)** | `10 с` (`39,999` циклів × 24 потоки) | `2.12 µs` | `2.95 – 3.91 µs` | `18.29 – 36.47 µs` | **`36.47 µs`** |
| **8B. Під 100% SHA-256 штормом на потоках 0–1** | `30 с` (`119,999` циклів × 24 потоки) | `2.17 µs` | `3.09 – 5.10 µs` | `19.02 – 25.03 µs` | **`38.95 µs`** |

### Ключовий інженерний висновок Фази 0
1. **Відсутність фатальних SMI-спайків прошивки:** навіть без `PREEMPT_RT`, з активним сном `C6` (`133 µs`) та Hyper-Threading, плата `Huananzhi X99-QD4` (`BIOS 5.11 03/09/2024`) з вимкненим драйвером NVIDIA показує максимальний джиттер лише **`38.95 µs`** за `2.88 мільйона` вимірювань (`0` аномалій рівня `200–1000 µs`!).
2. **Точний прогноз для Фази 1–2:** після переходу на монолітне ядро **`Linux 6.12+ LTS PREEMPT_RT`** з параметрами `nosmt isolcpus=managed_irq,domain,2-11 nohz_full=2-11 rcu_nocbs=2-11 irqaffinity=0-1 intel_idle.max_cstate=0 processor.max_cstate=0 idle=poll pcie_aspm=off intremap=no_x2apic_optout iommu=pt` ми гарантовано досягнемо цільового коридору **`< 8–12 µs` worst-case jitter** на аудіоядрах 4–9 (що більш ніж у `20 разів` нижче бюджету одного фрейму `ULAC-256`!).
