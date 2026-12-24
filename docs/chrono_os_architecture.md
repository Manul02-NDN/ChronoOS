# Архітектура серверної RT-ОС `ChronoOS`

> **Статус документа:** Базова архітектурна специфікація (`CHRONO-OS-0`)  
> **Клас системи:** Immutable Diskless Hard Real-Time RAM-OS (`Linux 6.12+ LTS PREEMPT_RT`)  
> **Цільова апаратна платформа:** Виділений 256-канальний ефірний аудіосервер (`Intel Xeon E5-2670 v3` / `Huananzhi X99-QD4` / `64 GB DDR4 ECC-REG` / `NVMe PCIe 3.0 x4`)  
> **Політика ліцензійної чистоти:** Монолітне ядро Linux виступає системною межею ОС (`syscall ABI`); увесь власний код простору користувача (`src/`: `chrono_initd`, `chrono_remoted`, маяки, утиліти, вебконсоль) реалізується чистим суверенним C++20 / C99 поверх `musl libc` без лінкування `GPL/LGPL` бібліотек, а базове оточення командного рядка базується на `toybox` (`0BSD`).

---

## 1. Місце `ChronoOS` у суверенній екосистемі

`ChronoOS` проєктується не як універсальний Linux-дистрибутив, а як детермінований серверний фундамент («аप्लाєнс у ОЗП») для трьох сертифікованих C++20 продуктів екосистеми з нульовими сторонніми залежностями:

1. **`ULAC-256 / ChronoAudio` (`v1.8.1-eth-certified`):**
   - Детермінований багатоканальний аудіокодек та мережевий AoIP/WAN-стек до **256 каналів** (`24-bit`, `48 / 96 kHz`), `0` інструкцій з рухомою комою (`0 FP`) у ядрі `libulac256`, побітова ідентичність (`SHA-256 10/10`) між `x86_64` та `ARM64`.
   - Профілі стиснення від `L0 Bit-Exact Lossless` (`max_err = 0`) до перцептивних `L1..L3` із адаптивним контролем смуги `AIMD`; контейнер `v3` (32-канальні тайли, `~167.5 Mbps` для 256 активних каналів або `1.38 Mbps` у режимі `Silent-Skip` на тиші).
   - Каузальний FEC `4-Lane RAID-6 (34,32)` (час кодування `1.1–1.5 µs`) та віконний `GF(2^8) Cauchy EW-RLC`, безшовне резервування двох фізичних шляхів `Dual-Path (SMPTE 2022-7)`.
   - Синхронізація годинників `PTP-Lite + PI-PLL + 32-tap Q24 SIMD ASRC`, відео-ліпсинк `ChronoAnchor` та 33-кілобайтний декодер `ulac256.wasm` (`SIMD128`) для браузерного моніторингу.
   - Серверний демон-комутатор `ulac_hubd` та вузол `ulac_node` (переживає фізичні обриви лінку у стані `LINK_GAP` із відновленням потоку біт-у-біт).

2. **`CrossLink` (`v1.0.2-ulac`):**
   - Кросплатформний AoIP-рушій, нативний `CrossLink Studio UI` (`Win32 + Direct2D` на Windows / `Cocoa + CoreGraphics` на macOS) та віртуальні звукові драйвери `256×256` (`CrossLinkAsioV2.dll`, `CrossLinkAudio.driver`) на базі спільної пам'яті `CrossLink SHM Ring v2` (`cl_virtual_shm.h`) із точним фазовим зшиванням після обривів `timeline_lock` (`0` семплів фазового зсуву).

3. **`BroadcastDAW` (`v4.2.0-broadcast-dsp`):**
   - Ефірна цифрова звукова станція на 256 каналів (`0` RT-алокацій у звуковому потоці): безшовний граф маршрутизації на базі `RCU` (`Program`, `Clean Feed M&E`, `8 × Mix-Minus N-1`, `PFL/AFL Cue` із замком `ON AIR`, `8 Stems`, `16 Aux/IEM`, `16 DCA Spill`).
   - Однофайловий «чорний ящик» рекордер `RF64 Poly-WAV` із кільцевим буфером `RAM Pre-Roll` та `Dual-Drive Mirror`.
   - Повний ефірний DSP-тракт (`Hot-Spare A/B`, 8-смуговий `float64 ZDF / Dynamic EQ`, `10th-order Elliptic Brickwall`, `Feedback Ring Finder`, `Bark Speech Denoiser <= 1.33 ms`, `De-Hum`, `De-Esser`, `VCA/Opto` динаміка, `64-ch Gain-Sharing Automixer`, `Speech Rider`, `Smart Ducking`) та прямий zero-copy міст `CrossLink_DAW_Direct`.

---

## 2. Цільова апаратна платформа та критичні особливості BIOS/GPU

### 2.1. Специфікація вузла
| Підсистема | Апаратний компонент | Режим експлуатації в `ChronoOS` |
| :--- | :--- | :--- |
| **Материнська плата** | `Huananzhi X99-QD4` (`AMI Aptio V UEFI`, Intel Lynx Point PCH `Q87/Z87/H87`) | Чистий `UEFI Boot` (CSM Disabled), `Above 4G Decoding`, апаратний watchdog `iTCO_wdt` |
| **Процесор (CPU)** | `Intel Xeon E5-2670 v3` (Haswell-EP, 12 фізичних ядер / 24 потоки, `AVX2`, `30 MB L3`, 40 ліній PCIe 3.0) | **SMT/Hyper-Threading вимкнено (`nosmt`)** -> 12 ізольованих фізичних ядер, C-States вимкнено (`C0`), фіксована частота |
| **Оперативна пам'ять** | `64 GB DDR4 ECC-REG` (4-канальний контролер пам'яті CPU) | Повне розміщення rootfs у RAM (`tmpfs`/`SquashFS`), `mlockall()`, контроль ECC через `sb_edac` |
| **Накопичувач** | `M.2 NVMe SSD` (лінії PCIe 3.0 x4 напряму з кристала CPU) | Незмінні слоти `EFI` + `Slot A/B` + `/etc/chrono` + високошвидкісний XFS-розділ `RF64 Blackbox` |
| **Мережа (Onboard)** | `Realtek RTL8111/8168 GbE` (+ слоти PCIe 3.0 для 2.5G/10G Intel NIC під `SMPTE 2022-7`) | Виділені IRQ на Ядрах 2–3, `SO_TXTIME` / `ETF` qdisc, `DSCP EF (46)` та `CS6 (48)` |
| **Відеокарта** | `NVIDIA GeForce RTX 3050 8GB` | **Драйвери `nvidia.ko` та `nouveau` заблоковано**; пасивний фреймбуфер `efifb / simpledrm` |

### 2.2. КРИТИЧНЕ ОБМЕЖЕННЯ BIOS `Huananzhi X99-QD4` (Заборона штатного PXE)
> [!CAUTION]
> У заводській прошивці `AMI Aptio V` материнської плати **`Huananzhi X99-QD4`** міститься критичний дефект ініціалізації мережевого стека: увімкнення пункту **`UEFI Network Stack` (вбудований PXE)** призводить до **мертвого зависання на етапі POST** (плату неможливо розблокувати з клавіатури — допомагає лише фізичне знеструмлення та замикання джампера **`CLR_CMOS`**).
>
> **Правило експлуатації:** пункт `UEFI Network Stack` у BIOS завжди залишається у стані **`Disabled`**. Усі сценарії мережевого завантаження тестових ядер і аварійного Netboot виконуються виключно через наш власний EFI-завантажувач **`iPXE` (`ipxe.efi`)**, розміщений на локальному EFI System Partition (ESP) NVMe-накопичувача або USB-носії.

### 2.3. Нейтралізація SMI/GPU-джиттера від `RTX 3050`
Пропрієтарний драйвер `nvidia.ko` та відкритий `nouveau` виконують періодичні транзакції керування живленням PCIe та обробку переривань у контексті ядра, здатні викликати латентні спайки `> 250–800 µs`. Тому ядро `ChronoOS` завантажується з жорсткими параметрами:
```text
nomodeset modprobe.blacklist=nouveau,nvidia,nvidia_drm,nvidia_modeset video=efifb:auto
```
Відеокарта залишається в ініціалізованому UEFI GOP режимі пасивного лінійного відеобуфера (`efifb` / `simpledrm`) для локальної аварійної консолі на моніторі, генеруючи **нуль переривань** під час ефіру.

---

## 3. Асиметричний розподіл 12 фізичних ядер Xeon (`Hard Core Partitioning`)

Після вимкнення Hyper-Threading (`nosmt`) усі 12 фізичних ядер `Xeon E5-2670 v3` розділяються на чотири ізольовані площини виконання (`Planes`). Жоден мережевий шторм із інтернету чи фоновий запис на NVMe не може витіснити або затримати конвеєр обробки звуку.

```mermaid
flowchart LR
    subgraph P0["Cores 0–1: Control, WAN & OS Plane (SCHED_OTHER)"]
        INIT["chrono_initd + iTCO_wdt"]
        WG["WireGuard (wg-mgmt) + TLS/SSH"]
        REM["chrono_remoted + Web Console"]
        MON["EDAC ECC / NVMe SMART / Thermal"]
    end

    subgraph P1["Cores 2–3: NIC DMA & IRQ Plane (SCHED_FIFO 80–85)"]
        IRQ["NIC RX/TX IRQs + NAPI"]
        UDP["recvmmsg/sendmmsg + SO_TXTIME"]
        PTP["PTP-Lite Timestamping"]
    end

    subgraph P2["Cores 4–9: Hard RT Audio & DSP Plane (SCHED_FIFO 92–98, mlockall)"]
        HUB["ulac_hubd (256x256..512x512)"]
        ALSA["ALSA mmap Gateway + Multi-Card ASRC"]
        DAW["Headless BroadcastDAW RCU & ZDF DSP"]
        IEM["ULAC-IEM Wi-Fi Personal Mixes"]
    end

    subgraph P3["Cores 10–11: Async Blackbox Storage Plane"]
        PREROLL["60s RAM Pre-Roll (~2.2 GB)"]
        RF64["RF64 Poly-WAV Writer -> NVMe XFS"]
        EXPORT["Throttled WAN/LAN Archive Export"]
    end

    REM <-->|"Lock-Free SHM (SeqLock 60 FPS + Cmd Ring)"| HUB
    REM <-->|"Lock-Free SHM"| DAW
    UDP <-->|"Zero-Copy Tile Rings"| HUB
    DAW -->|"Lock-Free Audio Tap"| PREROLL
    PREROLL --> RF64
```

### Таблиця розподілу фізичних ядер (`CPU 0..11`)

| Площина (`Plane`) | Фізичні ядра | Політика планувальника | Параметри ізоляції ядра | Закріплені процеси та IRQ | Інженерні гарантії |
| :--- | :---: | :--- | :--- | :--- | :--- |
| **1. Control, WAN Security & OS Plane** | **Cores 0–1** | `SCHED_OTHER` (nice `0..10`) | `irqaffinity=0-1`, системний `kthreadd`, RCU callbacks (`rcu_nocbs=2-11` вивантажує RCU сюди) | `chrono_initd`, `chrono_remoted`, `WireGuard` (`wg-mgmt`), вбудована HTTPS/WS вебконсоль, `sshd`, `sb_edac` / SMART / сенсори, USB-модем failover | Навіть 100% DoS/шифрувальне навантаження з WAN фізично замкнене в межах Ядер 0–1 |
| **2. NIC DMA & IRQ Plane** | **Cores 2–3** | `SCHED_FIFO` (`prio 80–85`) | `isolcpus=managed_irq,domain,2-11`, `nohz_full=2-11`, ручний піннінг MSI/MSI-X векторів AoIP NIC | Апаратні черги RX/TX мережевих карт, пакетний транспорт `recvmmsg` / `sendmmsg`, `SO_TXTIME`, маркування `DSCP EF/CS6`, опційний стенд `tc netem` | Субмікросекундна детермінована доставка 32-канальних тайлів `ULAC v3` без конкуренції з ОС |
| **3. Hard Real-Time Audio & DSP Plane** | **Cores 4–9** | `SCHED_FIFO` (`prio 92–98`) | Повний `nohz_full` (0 таймерних тіків при 1 активному потоці на ядро), `mlockall(MCL_CURRENT\|MCL_FUTURE)`, L3 cache locality | Центральний комутатор `ulac_hubd` (`256×256..512×512`), прямий `ALSA mmap` шлюз із мультикартовим `32-tap Q24 ASRC`, серверний `BroadcastDAW` DSP, роздача `ULAC-IEM` | `0` системних алокацій, `0` page faults, цільовий worst-case scheduling jitter `< 15 µs` |
| **4. Async Blackbox Storage Plane** | **Cores 10–11** | `SCHED_FIFO` (`prio 40`) / `SCHED_BATCH` | Виділені черги NVMe `blk-mq` прив'язані до Ядер 10–11, ізоляція від RT-ядер 4–9 | Кільцевий буфер `60s RAM Pre-Roll` (`~2.2 ГБ` із 64 ГБ ОЗП), асинхронний записувач `RF64 Poly-WAV` на NVMe та `throttled` мережеве вивантаження архівів | Блокування або повільний `fsync` NVMe ніколи не впливає на аудіографік Ядер 4–9 |

### Цільовий командний рядок ядра `ChronoOS` (Фаза 1–2)
```text
console=tty0 nomodeset modprobe.blacklist=nouveau,nvidia,nvidia_drm,nvidia_modeset
nosmt isolcpus=managed_irq,domain,2-11 nohz_full=2-11 rcu_nocbs=2-11 irqaffinity=0-1
rcu_nocb_poll intel_idle.max_cstate=0 processor.max_cstate=0 intel_pstate=disable idle=poll
tsc=reliable clocksource=tsc nmi_watchdog=0 nosoftlockup skew_tick=1 iommu=pt
```

---

## 4. Незмінна Diskless RAM-OS, схема `Slot A/B` та сторожовий таймер `iTCO_wdt`

### 4.1. Архітектура завантаження в ОЗП
1. На старті UEFI-завантажувач зчитує вибраний слот (`Slot A` або `Slot B`) із NVMe SSD: монолітне ядро `bzImage-chrono-rt` та підписаний стиснутий образ `rootfs.squashfs` (`~130–180 МБ`).
2. `initramfs` перевіряє криптографічний хеш `SHA-256` та підпис `Ed25519` образу `rootfs.squashfs`, повністю копіює його у `tmpfs` в оперативній пам'яті (`toram`) і монтує як незмінний Read-Only корінь (`/`).
3. Після завантаження система взагалі не звертається до системних розділів NVMe (окрім явного атомарного збереження конфігурації в `/etc/chrono` та потокового запису аудіо у розділ `ChronoBlackbox`). Знеструмлення сервера в будь-яку мить фізично не здатне пошкодити кореневу файлову систему ОС.

### 4.2. Таблиця розділів NVMe SSD (GPT)
| № | Мітка GPT | Розмір | ФС / Прапорці | Призначення |
| :-: | :--- | :---: | :--- | :--- |
| 1 | `CHRONO_ESP` | `512 MB` | `FAT32` (`ESP`) | `EFI/BOOT/BOOTX64.EFI`, локальний `ipxe.efi`, стан вибору слота `boot_state.env` |
| 2 | `CHRONO_SLOT_A` | `2048 MB` | `ext4` (`ro`) | Атомарний образ `Slot A` (`vmlinuz-rt`, `rootfs.squashfs`, `manifest.sig`) |
| 3 | `CHRONO_SLOT_B` | `2048 MB` | `ext4` (`ro`) | Атомарний образ `Slot B` для безшовного віддаленого OTA-оновлення |
| 4 | `CHRONO_CFG` | `1024 MB` | `ext4` (`sync,noatime`) | `/etc/chrono`: ключі `WireGuard`/SSH, мережеві профілі, сцени `BroadcastDAW`, RBAC |
| 5 | `CHRONO_BLACKBOX` | Решта NVMe | `XFS` (`noatime,allocsize=64m`) | Високошвидкісне сховище багатоканальних записів `RF64 Poly-WAV` |

### 4.3. Відмовостійке OTA-оновлення через Інтернет (`iTCO_wdt` Hardware Fail-Safe)
Чипсет серії Intel Lynx Point на платі `Huananzhi X99-QD4` містить апаратний сторожовий таймер **`iTCO_wdt`**, інтегрований у TCO-логіку південного мосту:
1. Під час OTA-оновлення новий образ записується у неактивний слот (наприклад, `Slot B`), перевіряється підписом `Ed25519`, а у `boot_state.env` виставляється одноразовий прапорець `try_slot=B`, `fallback_slot=A`.
2. При старті `Slot B` завантажувач та ранній `chrono_initd` активують `/dev/watchdog` (`iTCO_wdt`) із жорстким таймаутом **`18 секунд`**.
3. `chrono_initd` починає періодично скидати таймер (`WDIOC_KEEPALIVE`) і переводить `active_slot=B` у постійний стан **виключно після того**, як:
   - ініціалізовано мережеві інтерфейси та тунель керування `wg-mgmt`;
   - запущено `chrono_remoted` та підтверджено готовність RT-кілець спільної пам'яті.
4. Якщо нове ядро зависло під час завантаження, спричинило `kernel panic` або не змогло підняти драйвер мережі — через 18 секунд `iTCO_wdt` генерує апаратний `SYS_RESET`, а завантажувач автоматично піднімає перевірений робочий **`Slot A`**.

---

## 5. Дистанційне керування через LAN та Інтернет (WAN)

Дистанційне керування закладається в архітектуру `ChronoOS` з першого дня так, щоб інженер мав повний контроль над сервером як у локальній апаратній, так і за тисячі кілометрів через мобільний інтернет чи супутниковий канал.

### 5.1. Дворівнева мережева топологія керування
- **Рівень 1 — Студійний `LAN Direct`:**
  - Автоматичне миттєве виявлення сервера на L2/L3 через широкомовний протокол маяків `CLNK` та mDNS-сервіс `_chrono-os._tcp.local`.
  - Прямий низьколатентний транспорт для локальних робочих станцій `CrossLink Studio` та `BroadcastDAW`.
- **Рівень 2 — Інтернет `WAN Management Plane` (`WireGuard` на Ядрах 0–1):**
  - Вбудований у ядро Linux модуль **`WireGuard` (`wg-mgmt`)**, чиї робочі потоки `cryptodata` жорстко прив'язані до **Ядер 0–1**.
  - Підтримка роботи за `CGNAT`, `Starlink` та `4G/5G` маршрутизаторами без публічної («білої») IP-адреси завдяки легкому координатору `UDP Hole-Punching / Encrypted Relay` (`PersistentKeepalive = 15s`).
  - **`Multi-WAN Management Failover`:** при втраті основного дротового WAN-шлюзу `chrono_initd` автоматично перемикає маршрут тунелю `wg-mgmt` на підключений по USB смартфон у режимі модема (`cdc_ether` / `rndis_host` / `ipheth`), зберігаючи дистанційний контроль над ефірним сервером.

### 5.2. Демон `chrono_remoted` та Lock-Free міст до RT-ядер
`chrono_remoted` (чистий C++20, виконується виключно на Ядрах 0–1) ніколи не захоплює м'ютекси, спільні з аудіопотоками Ядер 4–9. Обмін відбувається через два фіксовані сегменти спільної пам'яті (`POSIX SHM` з `MAP_POPULATE | MAP_LOCKED`):
1. **`ChronoTelemetrySeqLock` (`RT -> Control`, 60 FPS, `~120–180 kbps`):**
   - RT-рушій без очікування публікує RMS/Peak/True-Peak рівні 256 каналів, фазову помилку `PI-PLL`, лічильники FEC `RAID-6 / EW-RLC`, стан `Dual-Path SMPTE 2022-7`, заповнення `RAM Pre-Roll` та worst-case латентність циклу.
2. **`ChronoCommandRing` (`Control -> RT`, Lock-Free SPSC/MPSC):**
   - Атомарні команди зміни коефіцієнтів `ZDF EQ`, порогів динаміки, крос-точок матриці `RCU` або вибору каналу шини `Remote Cue / PFL`.
3. **`ChronoPflStreamRing` (`RT -> Control`):**
   - Виділений стерео/бінауральний відбір шини `PFL/AFL Cue`, закодований у потік `ULAC-256` для миттєвої трансляції віддаленому звукорежисеру.

### 5.3. Клієнтські інтерфейси та живий `Remote Cue / PFL` у браузері
1. **Десктопний режим `Remote ChronoOS Server Engine`:** нативні застосунки `BroadcastDAW` та `CrossLink Studio` підключаються до `chrono_remoted` напряму по LAN або крізь `wg-mgmt`, відмальовуючи 60 FPS інтерфейс локально на GPU робочої станції.
2. **Автономна вбудована Вебконсоль (`Zero-Dependency Embedded Web UI`):**
   - Статичні ресурси (HTML/CSS/JS + **`ulac256.wasm` обсягом 33 КБ із `WASM SIMD128`**) вшиті безпосередньо в бінарник `chrono_remoted`.
   - Через WebSocket-мультиплексор браузер отримує 60 FPS телеметрію та аудіофрейми `Remote Cue / PFL`, декодує їх у `AudioWorklet` модулем `ulac256.wasm` і дозволяє звукорежисеру з будь-якого ноутбука чи планшета слухати будь-який із 256 каналів у реальному часі, керувати DSP, матрицею, мережею та слотами `Slot A/B`.

### 5.4. Безпека експлуатації: `RBAC`, замок `ON AIR` та `Dead-Man's Rollback`

```mermaid
stateDiagram-v2
    [*] --> ACTIVE_GOOD: Робоча мережева конфігурація (/etc/chrono/network.last_good)
    ACTIVE_GOOD --> STAGED_TEST: Інженер застосовує нові IP / VLAN / MTU (APPLY_TRIAL)
    STAGED_TEST --> COMMITTED_GOOD: Клієнт надсилає підтвердження COMMIT за <= 60 с
    STAGED_TEST --> AUTO_ROLLBACK: Таймер 60 с вичерпано без COMMIT (зв'язок втрачено!)
    AUTO_ROLLBACK --> ACTIVE_GOOD: Атомарне відновлення попереднього мережевого стека
    COMMITTED_GOOD --> ACTIVE_GOOD: Атомарний запис нового network.last_good (fsync)
```

- **Рольова модель `RBAC`:**
  - `Admin` — повне керування ОС, мережею, ключами `WireGuard`, оновленням `Slot A/B` та аудіо.
  - `Engineer` — повне керування матрицею `ulac_hubd`, сценами й DSP `BroadcastDAW`, рекордером `RF64` та `Remote PFL`.
  - `Talent IEM` — ізольований доступ виключно до власного персонального моніторного міксу (`Aux/IEM`) зі смартфона.
  - `Observer` — режим Read-Only телеметрії ефіру та рівнів без права внесення змін.
- **Апаратний/програмний замок `ON AIR`:** коли активний прапор ефіру `ON_AIR_LOCKED`, демон `chrono_remoted` на рівні ядра команд відхиляє потенційно руйнівні операції (перезавантаження, зміна `Sample Rate`, скидання всієї сцени, переформатування сховища чи перемикання мережевого інтерфейсу AoIP).
- **60-секундний транзакційний відкат мережі (`Dead-Man's Rollback`):** будь-яка віддалена зміна IP-адреси, маски, шлюзу, `VLAN`, `MTU` або правил маршрутизації застосовується виключно у транзакційному стані `STAGED_TEST` із запуском монотонного таймера (`CLOCK_MONOTONIC`, `60 с`) всередині `chrono_initd`. Якщо через помилку в налаштуваннях інженер відрізав собі доступ через інтернет і не надіслав криптографічно підписаний токен `COMMIT` вже крізь нову конфігурацію, рівно через 60 секунд `chrono_initd` автоматично повертає попередній робочий стан мережі.

---

## 6. П'ятифазний план розробки `ChronoOS`

| Фаза | Кодова назва | Ключові інженерні результати та критерії приймання |
| :---: | :--- | :--- |
| **Фаза 0** | **`Zero-Touch UEFI RAM-Probe & Hardware Passport`** | Ініціалізація репозиторію, аудит приватності, автономний безмоніторний UEFI RAM-зонд на USB (`Read-Only`, `nomodeset`, DHCP + `sshd` по ключу + UDP-маяк `:50305`), зняття повного апаратного паспорта `Huananzhi X99-QD4` (`IOMMU`, лінії PCIe, NVMe, `RTL8111` PTP/queues, `sb_edac` ECC, `iTCO_wdt`, бекап BIOS ROM, базовий `cyclictest`). |
| **Фаза 1** | **`Immutable PREEMPT_RT Core & A/B Watchdog Boot`** | Збірка мінімального монолітного ядра `Linux 6.12+ LTS PREEMPT_RT`, rootfs на `musl libc` + `toybox` (`0BSD`) у `SquashFS` (`toram`), розмітка NVMe (`ESP` з `ipxe.efi`, `Slot A`, `Slot B`, `/etc/chrono`, `XFS Blackbox`), супервізор `chrono_initd` (C++20) та перевірка автоматичного аварійного відкату `Slot B -> Slot A` через апаратний `iTCO_wdt`. |
| **Фаза 2** | **`12-Core Asymmetric Isolation & Deterministic AoIP NIC Plane`** | Впровадження жорсткої ізоляції ядер (`nosmt`, `isolcpus`, `nohz_full`, `rcu_nocbs`), піннінг черг NIC на Ядра 2–3, налаштування `SO_TXTIME` / `DSCP EF`, стрес-сертифікація `cyclictest` під 100% навантаженням Ядер 0–1 та Ядер 10–11 (ціль: max jitter `< 15 µs` на Ядрах 4–9). |
| **Фаза 3** | **`Hard RT Audio, DSP & Async RF64 Blackbox Plane`** | Інтеграція `ulac_hubd` (`256×256..512×512`), прямого `ALSA mmap` шлюзу з мультикартовим `ASRC`, серверного headless-рушія `BroadcastDAW` на Ядрах 4–9 (`mlockall`) та асинхронного рекордера `RF64 Poly-WAV` із `60s RAM Pre-Roll` (`~2.2 ГБ`) на Ядрах 10–11. |
| **Фаза 4** | **`LAN/WAN Remote Control, WireGuard & WASM PFL Console`** | Реалізація `chrono_remoted` (C++20), Lock-Free кілець `SeqLock` 60 FPS, ядерного тунелю `WireGuard` (`wg-mgmt`) на Ядрах 0–1 із CGNAT traversal та USB-модем failover, транзакційного `60s Dead-Man's Rollback`, `RBAC`, замка `ON AIR`, протоколу для десктопних `BroadcastDAW`/`CrossLink Studio` та вбудованої вебконсолі з живим `ulac256.wasm` `Remote Cue / PFL`. |
| **Фаза 5** | **`24h Broadcast Soak, Chaos & Production Freeze`** | Добовий безперервний прогін 256 каналів при повному DSP-навантаженні та записі `RF64`, імітація обривів кабелю (`LINK_GAP` / `SMPTE 2022-7`), штучного джиттера `tc netem`, помилкових мережевих конфігів через WAN та примусового збою OTA у `Slot B`, фінальна фіксація релізного образу `ChronoOS v1.0-lts-rt`. |
