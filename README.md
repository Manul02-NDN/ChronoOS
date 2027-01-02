# ChronoOS `v2.4.1` — Серверна Hard-RT ОС для 256-канального AoIP, Сценічного Реку ChronoFX та Запису RF64

[![ChronoOS Release](https://img.shields.io/badge/ChronoOS-v2.4.1_carbon--rt-2EA043?style=flat-square&logo=linux)](https://github.com/Manul02-NDN/ChronoOS/releases/latest)
[![Kernel](https://img.shields.io/badge/Linux-6.12_LTS_PREEMPT__RT-green?style=flat-square)](kernel/chrono_x99_rt.config)
[![Suite Client](https://img.shields.io/badge/LanVid_Suite-v6.5.1-0A84FF?style=flat-square)](https://github.com/Manul02-NDN/lanvid/releases/latest)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue?style=flat-square)](LICENSE)

> **English Summary:** **ChronoOS v2.4.1 (`v2.4.1-carbon-rt`)** is a 100% open-source (`MIT`) immutable diskless RAM server operating system built on a monolithic `Linux 6.12.123 LTS PREEMPT_RT` kernel and 6 zero-dependency static `musl` C++20/C99 daemons (`NEEDED == 0`, `rt_alloc == 0`). Certified on physical multi-core Xeon hardware with **`< 15.0 µs` worst-case RT wakeup jitter** across isolated audio cores (`CPU 4–9`), hardware `FTZ + DAZ` subnormal immunity, **1-click `1. Швидкий Ефір` (`8..256` ch)** with `C1`-continuous multitrack loop crossfade, 50 zero-latency `.cfx` Stage Rack plugins, `256×256` `0-FP` `ULAC-256` + `RAID-6` AoIP, 16-bus `ChronoIEM` (`CMON2`), 260-channel `RF64` blackbox recording, Dual-Slot A/B `Ed25519` NVMe OTA updates, an embedded Ukrainian Web Console (`:8080`), and the native Win32/Direct2D desktop controller **`ChronoControl v2.4.1`** (shipped in **LanVid & CrossLink Studio Suite v6.5.1**).

**ChronoOS `v2.4.1`** — спеціалізована серверна операційна система жорсткого реального часу (**Immutable Diskless RAM-OS** на базі ядра `Linux 6.12.123 LTS PREEMPT_RT` та 6 повністю статичних `musl`-демонів із `0` зовнішніх динамічних залежностей `NEEDED == 0`), створена для виділених студійних і концертних аудіосерверів (стейджбоксів), сценічної обробки `ChronoFX` із нульовою затримкою (`0` семплів), розподіленої матриці `512×512`, персонального Wi-Fi моніторингу `ChronoIEM` та багатоканального запису `260-ch RF64`.

---

## Завантаження образів `ChronoOS v2.4.1` та клієнтського комплексу `Suite v6.5.1`

| Артефакт | Пряме посилання (`Latest CDN`) | Призначення |
| :--- | :--- | :--- |
| **Завантажувальний Live-ISO (`UEFI + Legacy BIOS`)** | **[`chrono_os_installer.iso`](https://github.com/Manul02-NDN/ChronoOS/releases/latest/download/chrono_os_installer.iso)** | Візуальний інсталятор ОС (локальний DRM/FB екран + синхронний вебмайстер `:8080`, чисте встановлення, недеструктивне A/B-оновлення або Live RAM Trial без запису на диск) |
| **Підписана капсула Dual-Slot A/B OTA (`Ed25519`)** | **[`chrono_os.ota`](https://github.com/Manul02-NDN/ChronoOS/releases/latest/download/chrono_os.ota)** · **[`chrono_release.manifest`](https://github.com/Manul02-NDN/ChronoOS/releases/latest/download/chrono_release.manifest)** | Атомарне оновлення неактивного слота NVMe (`Slot A / Slot B`) через вебконсоль `:8080`, пульт `ChronoControl` або 3 кліки кнопки живлення |
| **Архів статичних `musl`-демонів Linux x86_64** | **[`ChronoOS-v2.4.1-linux-x86_64-musl-daemons.tar.gz`](https://github.com/Manul02-NDN/ChronoOS/releases/latest/download/ChronoOS-v2.4.1-linux-x86_64-musl-daemons.tar.gz)** | Всі 6 статичних демонів (`chrono_initd`, `chrono_audiod`, `chrono_remoted`, `chrono_installerd`, `chrono_beacon`, `chrono_cyclictest`, `NEEDED == 0`) |
| **Контрольні суми релізу** | **[`SHA256SUMS.txt`](https://github.com/Manul02-NDN/ChronoOS/releases/latest/download/SHA256SUMS.txt)** | Перевірка цілісності `.iso`, `.ota`, `.img` та клієнтських утиліт |
| **Десктопний комплекс Windows x64 (`Suite v6.5.1`)** | **[`LanVid-Suite-Windows-x64-Setup.exe`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/LanVid-Suite-Windows-x64-Setup.exe)** | Містить нативний пульт **`ChronoControl v2.4.1`**, `BroadcastDAW v6.5.1`, `CrossLink Studio` (`CrossLinkAsioV2.dll`), `ChronoFX.clap` (`50/50 .cfx`), `ChronoIEM Hub` та відеоінструменти `LanVid` (`SSE4.2+` і `AVX2`) |
| **Клієнтські пакети macOS / Linux / Android (`Suite v6.5.1`)** | **[`LanVid-Suite-macOS.pkg`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/LanVid-Suite-macOS.pkg)** · **[`lanvid-suite_amd64.deb`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/lanvid-suite_amd64.deb)** · **[`ChronoIEM-Monitor-latest.apk`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/ChronoIEM-Monitor-latest.apk)** | Кросплатформні клієнти macOS (`arm64`), Linux (`x86_64`) та мобільний монітор музиканта `ChronoIEM` |

---

## 3-кроковий запуск ефіру (`8..256` каналів)

1. **`1. Швидкий Ефір` (`ChronoOS :8080` або `ChronoControl v2.4.1`):** оберіть фізичні сценічні входи, завантажений WAV-мультитрек (`C1`-безшовний кросфейд петлі та 128-слотовий фідер без просідань) або 64-канальний тест-генератор і масштаб `8 / 16 / 32 / 64 / 128 / 256` каналів -> натисніть **«Увімкнути роздачу зі сцени»**.
2. **`⚡ Простий Ефір` (`CrossLink Studio`):** підключіться в 1 клік до сервера, оберіть фізичний аудіовихід робочої станції та пару повернення майстра (наприклад, `Ch 15–16`, із апаратною `PI-PLL` синхронізацією годинників).
3. **`BroadcastDAW v6.5.1` або ASIO DAW (`Blackmagic Fairlight Live`, REAPER):** натисніть `+ Доріжки з ефіру CrossLink` у `BroadcastDAW` або відкрийте 256-канальний `CrossLinkAsioV2.dll` (Multi-Host `SPMC` без конфліктів між кількома ASIO-хостами).

---

## Ключові можливості `ChronoOS v2.4.1`

1. **Ізольована Hard-RT архітектура (`< 15.0 мкс` піковий джитер):**
   - Сервісна площина (`chrono_remoted`, HTTP/WebSocket `:8080`, фонові дискові та OTA-операції) жорстко закріплена за `CPU 0–1` і витримує шторм у `1000+` одночасних HTTP-запитів без жодного впливу на аудіоядра.
   - Мережевий AoIP-транспорт (`CPU 2–3`) та Hard-RT DSP-конвеєр (`CPU 4–9`, `isolcpus=managed_irq,domain`, `nohz_full`, `rcu_nocbs`, `/dev/cpu_dma_latency = 0`, `PR_SET_TIMERSLACK = 1`, кеш-вирівняні персональні дзвінки `DspWorkerBell`) забезпечують підтверджений піковий джитер **`3.4–8.7 мкс`** та апаратний імунітет `FTZ + DAZ` (`MXCSR`) до субнормальних чисел при затуханні хвостів IIR/реверберації.
2. **Сценічний рек `ChronoFX Stage Rack` (`50 / 50` плагінів `.cfx`, `0` семплів затримки):**
   - До 4 послідовних слотів `.cfx` на кожному з 64 сценічних каналів із нульовою алгоритмічною затримкою (`0 smp`), `rt_alloc == 0` та миттєвим керуванням із вебконсолі `:8080` або десктопного пульта `ChronoControl`.
3. **256-канальний тандем `ULAC-256 + RAID-6`, `CFAB2` та `CSPL2` (`HMAC-SHA256-64`):**
   - Побітово точний `0-FP` кодек `libulac256` (`15/15` об'єктів `0 FP`), матриця комутації `512×512` із захистом від петель `LoopGuard`, автосинхронізація гейнів сценічних преампів і назв каналів із `BroadcastDAW` (`Stage Tandem`, автокомпенсація `0.0000 dB`) та двосторонній `LAN MIDI2 Hub (:50215)`.
4. **Персональний моніторинг `ChronoIEM` (`16` стереошин `CMON2`) та `Remote PFL`:**
   - Вбудований сервер моніторних ліній із генерацією SVG QR-кодів підключення смартфонів, серверним `0-smp` DSP на кожній шині (3-смуговий EQ, компресор, реверберація, стереоширина `0..200%`, лімітер) та дистанційним прослуховуванням будь-якого каналу чи шини (`ulac256.wasm` у браузері або WASAPI у `ChronoControl.exe`).
5. **260-канальний рекордер `RF64 Poly-WAV` та `Virtual Soundcheck`:**
   - Асинхронний запис на XFS-розділ (`/var/rec`, `CPU 10`) із кільцевим `Pre-Roll` у RAM, захистом від переповнення диска та миттєвим перемиканням входів на записаний мультитрек для віртуального саундчеку.
6. **Подвійне керування (`WebUI :8080` + `ChronoControl.exe`) та захист ефіру `ON AIR`:**
   - Повністю українська реактивна вебконсоль `http://<SERVER_IP>:8080` (збереження сесії після `F5`, RBAC-ролі `OwnerAdmin / Admin / Engineer / Talent IEM / Observer`) і нативний Win32/Direct2D пульт `ChronoControl.exe`. Режим **`ON AIR`** блокує (`HTTP 423 Locked`) перезавантаження, прошивку OTA та деструктивні мережеві зміни під час живого виступу.

---

## Швидке розгортання

1. Запишіть [`chrono_os_installer.iso`](https://github.com/Manul02-NDN/ChronoOS/releases/latest/download/chrono_os_installer.iso) на флешку **Ventoy** (простим копіюванням файлу) або через **Rufus / BalenaEtcher / `dd`**.
2. Завантажте сервер із USB — відкриється візуальний інсталятор на локальному моніторі та синхронно на `http://<SERVER_IP>:8080` (за 4-значним PIN-кодом із екрана).
3. Після встановлення на NVMe/SSD відкрийте `http://<SERVER_IP>:8080` або запустіть **`ChronoControl.exe`** із пакета [`LanVid-Suite-Windows-x64-Setup.exe`](https://github.com/Manul02-NDN/lanvid/releases/latest/download/LanVid-Suite-Windows-x64-Setup.exe).

### Відтворювана Clean-Room збірка образу з вихідників
```bash
chmod +x scripts/build_cloud_iso.sh
bash scripts/build_cloud_iso.sh
```

> [!CAUTION]
> **Примітка для материнських плат `X99` (`Huananzhi X99-QD4`):** не вмикайте заводський пункт `UEFI Network Stack (PXE)` у BIOS (викликає зависання POST). Використовуйте штатне UEFI-завантаження з NVMe або USB.

## Ліцензія
100% **[MIT License](LICENSE)** — нуль `GPL/LGPL` бібліотек у власному коді демонів і кодеків.
