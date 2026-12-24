# Звіт про розробку, OTA-розгортання та сертифікацію `ChronoOS v0.3.0-stagebox-rt` (`DIRECTIVE CHRONO-OS-3`)

> **Статус документа:** Сертифікаційний інженерний звіт Фази 3 (`CHRONO-OS-3`)  
> **Версія ОС:** `ChronoOS v0.3.0-stagebox-rt` (`Linux 6.12.123-chrono-rt #1 SMP PREEMPT_RT x86_64`)  
> **Суверенний аудіодемон:** `chrono_audiod` (`642.1 KiB`, чистий статичний C++20 поверх `musl libc`, `-O3 -mavx2 -Werror -static`, **`0` динамічних `NEEDED` / `0` `GPL/LGPL` бібліотек**, включно з прямим `ALSA Kernel MMAP` поверх `<sound/asound.h>`)  
> **Суверенний демон керування та PFL:** `chrono_remoted` (`1.4 MiB`, статичний C++20 із вшитим **`ulac256.wasm`** `63.86 KiB`, `0` CDN)  
> **Стан слотів NVMe:** обидва слоти (`CHRONO_A` та `CHRONO_B`) синхронізовані підписаною `Ed25519` капсулою `chrono_os_v0.3.0.ota` (`38.36 MiB`), працюють у `100% Immutable Diskless toram` зі змонтованими `/etc/chrono` (`ext4`) та `471.4 GiB` `/var/rec` (`XFS`).

---

## 1. Прийом та сертифікація екосистемних бандлів (`Крок 0`)

Оригінальні кодові бази екосистеми передано через авторизований потоковий шлюз `POST /api/v1/staging/upload` у `/var/rec/staging/` (і локально збережено в git-ігнорованому `.staging_cache/`):
- `ulac256.bundle` (`v1.8.1-eth`, `1,012,747` байтів, `SHA-256: 0913d104d11350bf...`);
- `crosslink.bundle` (`v1.0.2-ulac`, `467,157` байтів, `SHA-256: 7e9f658a07cb65c0...`);
- `broadcastdaw.bundle` (`v4.2.0-broadcast-dsp`, `475,093` байтів, `SHA-256: 71106448a51733e2...`).

### Сертифікація ядра `libulac256.a` на `Xeon E5-2670 v3` (`x86_64-linux-musl`, `-O3 -mavx2`)
- **Інваріант №1 (`0` FP-інструкцій):** `check_no_fp.sh: PASSED (0 floating-point instructions in libulac256.a)` (`320.1 KiB`).
- **Інваріант №2 (`10/10` канонічних SHA-256):** `test_bit_identity: 10/10 canonical SHA-256 match` (`INPUT_PCM_256CH`, `BITSTREAM/PCM L0..L3`, `EWRLC_REPAIR_PKT`, `ASRC_256CH_100PPM`).
- **WebAssembly декодер (`ulac256.wasm`):** зібрано автономно через `clang++ --target=wasm32-unknown-unknown -msimd128 -O3 -nostdlib` (`65,394` байтів = `63.86 KiB`, `0` Emscripten runtime, `SHA-256: 1c5c3f0503c264df...`) і вшито в `src/remoted/ulac256_wasm_asset.hpp`.

---

## 2. Архітектура Hard-RT Аудіоплощини `chrono_audiod` на Ядрах `2–11`

Демон `src/audiod/chrono_audiod.cpp` запускається під супервізією `PID 1` (`chrono_initd`), блокує всю пам'ять через `mlockall(MCL_CURRENT | MCL_FUTURE)` і розподіляє робочі потоки строго по ізольованих фізичних ядрах Xeon (`nohz_full`, `isolcpus`):

| Фізичні ядра Xeon | Політика / Пріоритет | Призначення потоку | Гарантії реального часу |
| :---: | :---: | :--- | :--- |
| **`CPU 0–1`** | `SCHED_OTHER` | `chrono_initd`, `chrono_remoted`, `WireGuard wg0`, `sshd`, Web UI & `/ws/pfl` | Повна ізоляція від RT-аудіо (`HK_TYPE_DOMAIN`, `timer_migration=0`) |
| **`CPU 2`** | `SCHED_FIFO 84` | 256-канальний `ULAC-256 Container v3` + `4-Lane RAID-6 (34,32)` TX (`:50210`, `DSCP EF 46`, `sendmmsg`), `PTP-Lite` сервер та `60 Гц Tandem Split Manifest` (`CSPL1` UDP `:50211`) | Zero-copy `SfPacketizer::packetize_superframe_iov` + `UdpEngine::send_batch_iov` |
| **`CPU 3`** | `SCHED_FIFO 82` | `Remote PFL` стереокодер `ULAC-256` (`96` семплів = `2.0 ms`, профілі `L0/L1/L2/L3`) -> Lock-Free SPSC кільце `ChronoPflRing` у `/dev/shm/chrono_bus_v1` | Жодного блокування RT-майстра |
| **`CPU 4`** | `SCHED_FIFO 92` | Майстер-такт `1.000 ms` (`48` семплів @ `48 kHz`), прямий `ALSA Direct MMAP` HAL (`src/audiod/alsa_mmap_hal.cpp`, `0` LGPL `libasound`!), `Hot-Spare Mic Failover A/B` (`5 ms` косинусний кросфейд), Двопультовий Спліт, сумування `Stage Main PA`, `16 × Stereo Aux/IEM` та `Cue/PFL` | `stage_lookahead_samples == 0`, `rt_alloc_count == 0`, `ALSA xruns == 0` |
| **`CPU 5–8`** | `SCHED_FIFO 92` | 4 паралельні Zero-Latency Stage MixRack DSP-потоки (`64` канали = `16` каналів/ядро): `8-Band float64 ZDF EQ + 10th-Order Elliptic Brickwall + 4x Feedback Notch`, `Adaptive 50/60 Hz De-Hum`, `De-Bleed Gate`, `Fast VCA / Smooth Opto Comp`, `64-ch Gain-Sharing Automixer` | `avg = 95 µs`, `max = 138 µs` (`9.5%` бюджету `1,000 µs`!) |
| **`CPU 10`** | `SCHED_OTHER` | Чорна скринька `260-ch RF64 Poly-WAV` (`daw::disk::PolyWavWriter`, `4 MiB` блоки, `4096 B` вирівнювання, `fallocate`) + безперервний **`30-секундний RAM Pre-Roll`** (`1.123 GiB` у `64 GiB ECC RAM`) | `chunk_max = 2.18 ms` (`< 5.0 ms`), `overruns = 0` |

### Двопультовий Цифровий Спліт («Сцена FOH 0-ms MixRack» ↔ «Студія Трансляції»)
- **`TAP_PRE_DSP` (за замовчуванням):** 100% побітово точна копія 24-бітного сигналу після спільного преампа та `Hot-Spare A/B` — до будь-якого сценічного EQ, компресора чи фейдера (`max_err == 0`).
- **`TAP_POST_CLEAN`:** 0-latency сценічний `ZDF HPF + Adaptive 50/60 Hz De-Hum` безпосередньо перед подачею в студійний спліт (оптимально для студійного Auto-Tune), із повним ігноруванням сценічного компресора, `Mute` та фейдера.
- **`Tandem Split Manifest` (60 Гц, UDP `:50211` + `/api/v1/audio/manifest` + `ChronoSharedBus`):** передає `manifest_revision`, `stage_preamp_db_x10[256]`, автоматично розрахований `recommended_studio_trim_comp_db_x10 = -(stage_preamp - ref_preamp)`, `tap_mode`, `hot_spare_active_b`, `stage_muted`, частоти придушеної заводки `feedback_notch_hz[256][4]` та канал зв'язку `Stage <-> Studio Tie-Line / Clip Alert`.

---

## 3. Склад релізу `ChronoOS v0.3.0-stagebox-rt` (`build/phase3_slot/`)

| Артефакт | Розмір | Хеш `SHA-256` | Призначення |
| :--- | :---: | :--- | :--- |
| `vmlinuz-chrono-rt` | `13.0 MiB` | `816b914e5bed389d...` | Монолітне ядро `6.12.123-chrono-rt` (`PREEMPT_RT`, патч `WireGuard HK_TYPE_DOMAIN`, USB-модеми) |
| `initramfs-chrono.img` | `16.6 MiB` | `7ee81443780e6857...` | Ранній `intel-ucode` (`0x49`), `SHA-256 toram`, монтування `CHRONO_CFG` та `CHRONO_REC` |
| `rootfs.squashfs` | `8.8 MiB` | `545007df2aed1eb0...` | Образ ОС (`Zstd L15`): `chrono_initd`, `chrono_remoted` (`+ ulac256.wasm`), `chrono_audiod`, `chrono_rx_verify`, `test_bit_identity` |
| `chrono_audiod` | `642.1 KiB` | *(статичний ELF64)* | Суверенний Hard-RT аудіодемон (`0` `NEEDED` / `0` GPL/LGPL, `libulac256` + `BroadcastDAW` DSP + `RF64` + `ALSA MMAP`) |
| `chrono_remoted` | `1.4 MiB` | *(статичний ELF64)* | Сервер керування, бінарний `/ws/pfl`, `GET /assets/ulac256.wasm` (`63.86 KiB`), `Stage FOH & Digital Split` + `Musician IEM` UI |
| `chrono_os_v0.3.0.ota` | `38.36 MiB` | `36c141e9ebb8e6cc...` | Підписана `Ed25519` капсула `CHROTA02` (`40,219,251` байтів), синхронізована в обидва слоти `CHRONO_A` та `CHRONO_B` |

---

## 4. Результати 6 сертифікаційних випробувань (`scripts/test_phase3_audio.py`)

| Тест | Контур перевірки | Фактичний результат на живому сервері Xeon (`Slot A/B v0.3.0`) | Статус |
| :---: | :--- | :--- | :---: |
| **Тест 1/6** | **`libulac256` Integrity** | `0` FP-інструкцій (`check_no_fp.sh`) + **`10/10` канонічних SHA-256** (`test_bit_identity`) + `0` динамічних `NEEDED` залежностей на всіх 5 демонах. | **PASS** |
| **Тест 2/6** | **Zero-Latency Stage DSP Benchmark (`CPU 4–9`)** | `64-ch` активний DSP + `256-ch` спліт + `16× Stereo Aux/IEM`: **`avg = 95 µs`, `max = 138 µs`** (`< 1,000 µs` бюджету), **`lookahead = 0`**, **`rt_alloc = 0`**, живий `ALSA Direct MMAP` на `PCH (/dev/snd/pcmC0D0p)` (`xruns = 0`). | **PASS** |
| **Тест 3/6** | **Двопультовий Спліт + Автокомпенсація Преампа** | **3a (`TAP_PRE_DSP`):** при `Stage Fader=-18 dB`, `ZDF EQ=+12 dB`, `Comp=8:1` 256-ch спліт (`1,825` UDP-пакетів) має **`max_err = 0`**.<br>**3b (`TAP_POST_CLEAN`):** `50 Hz` фон придушено на **`37.33 dB`**, дельта `1 kHz` вокалу = **`0.04 dB`** попри `Stage Mute=1` і `Fader=-36 dB`.<br>**3c (`Preamp Auto-Comp`):** `Stage Preamp=-6.0 dB` -> живий `CSPL1` UDP `:50211` `comp=+6.0 dB` -> залишкова похибка приймача = **`0.020 dB`**. | **PASS** |
| **Тест 4/6** | **Живий `256-ch L0` Ethernet + `260-ch RF64 Pre-Roll` на XFS** | Прийнято **`6,520` живих пакетів** (`7.0 MiB`, `384` `RAID-6 (34,32)` FEC-пакети, **`max_err = 0`**) одночасно із записом **`256.0 MiB` (`7.17 с` із `RAM Pre-Roll`)** у `RF64 Poly-WAV` на XFS `/var/rec`: **`chunk_max = 2.18 ms`** (`< 5.0 ms`), **`overruns = 0`**. | **PASS** |
| **Тест 5/6** | **`Remote PFL` `ulac256.wasm` через `WireGuard wg0` + `Talent IEM`** | Вшитий `ulac256.wasm` (`65,394` B, `0` CDN) + через шифрований тунель `wg0` (`<WG_CLIENT_IP> <-> <WG_SERVER_IP>:8080/ws/pfl`) прийнято й декодовано **`288/288` кадрів `ULAC-256 L2`** (`peak = 0.509`); токен `Talent (Aux 3)` має `200 OK` на `Aux 3` і **`403 Forbidden`** на `Aux 4`, `stage_fader`, `preamp`, `split_tap` і `recorder`. | **PASS** |
| **Тест 6/6** | **60-с Повнонавантажений Аудит RT-джиттера (`CPU 4–9`)** | Одночасно: `256-ch L0` AoIP (`164,806` пакетів) + `64-ch` DSP + запис **`2,289.8 MiB` `260-ch RF64`** на XFS + шифрований `WireGuard wg0 /ws/pfl` + `3,728` кадрів `60 FPS` WebSocket -> **`Worst-Case P99 = 2.90 µs`**, **`Worst-Case Max = 8.83 µs`** (`< 15.0 µs`), **`XRUN = 0`**, **`RT_ALLOC = 0`**, **`OVERRUN = 0`**. | **PASS** |

### Детальна таблиця 60-секундного повнонавантаженого RT-аудиту (`1,439,994` вибірок, Тест 6)

| Ізольоване RT-ядро (`nohz_full`) | Вибірок (`60 с`) | `Min (µs)` | `Avg (µs)` | `P99 (µs)` | `Max (µs)` | Цільовий поріг (`< 15.00 µs`) |
| :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **`CPU 4`** | `239,999` | `2.12` | `2.43` | **`2.90`** | **`8.61`** | **PASS** *(запас `42.6%`)* |
| **`CPU 5`** | `239,999` | `2.21` | `2.48` | **`2.80`** | **`8.83`** | **PASS** *(запас `41.1%`)* |
| **`CPU 6`** | `239,999` | `2.21` | `2.44` | **`2.70`** | **`8.46`** | **PASS** *(запас `43.6%`)* |
| **`CPU 7`** | `239,999` | `2.18` | `2.36` | **`2.70`** | **`8.54`** | **PASS** *(запас `43.1%`)* |
| **`CPU 8`** | `239,999` | `2.20` | `2.46` | **`2.70`** | **`8.44`** | **PASS** *(запас `43.7%`)* |
| **`CPU 9`** | `239,999` | `2.21` | `2.32` | **`2.60`** | **`8.37`** | **PASS** *(запас `44.2%`)* |
