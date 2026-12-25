# Contributing to ChronoOS

Thank you for your interest in contributing to **ChronoOS**!

## Engineering Invariants (Checked Automatically by CI)

Every pull request must preserve the following hard real-time and licensing invariants:

1. **Zero GPL/LGPL Userspace Linkage:** All `ChronoOS` daemons (`chrono_initd`, `chrono_remoted`, `chrono_audiod`, `chrono_installerd`, `chrono_beacon`, `chrono_cyclictest`) must compile statically against `musl` with `-Wall -Wextra -Werror` and **`0` `NEEDED` dynamic entries** in `readelf -d`.
2. **Zero Floating-Point in `libulac256.a`:** `third_party/ulac256/scripts/check_no_fp.sh` must pass (`0` x87/SSE/AVX floating-point instructions) and `test_bit_identity` must match `10/10` canonical SHA-256 vectors.
3. **Zero Real-Time Heap Allocations (`rt_alloc == 0`):** No `new`/`malloc`/`std::vector` growth, mutexes, or file I/O inside `chrono_audiod`'s Hard-RT audio/MIDI cycle (`CPU 4–9`).
4. **Zero Lookahead on Stage PA / Aux IEM:** `stage_lookahead_samples == 0`.
5. **Privacy Hygiene:** Never commit private keys (`.secrets/`), local machine paths, RFC1918 lab IP literals, or binary build artifacts. Run `scripts/privacy_audit.ps1` before committing.

## Building Locally from a Clean Clone

### 1. Generate Development Ed25519 OTA Signing Keys
```bash
python3 scripts/init_dev_keys.py --out-dir .secrets
```

### 2. Build the Complete Bootable Hybrid Live-ISO (Ubuntu 24.04 + Docker)
```bash
bash scripts/build_cloud_iso.sh
```
Output artifacts are placed in `build/release_v<VERSION>/`:
- `chrono_os_v<VERSION>_installer.iso` & `chrono_os_installer.iso` (Hybrid UEFI + Legacy BIOS)
- `chrono_os_v<VERSION>.ota` (Ed25519-signed A/B OTA capsule)
- `chrono_os_v<VERSION>_factory.img` (96 MiB UEFI FAT32 image)

### 3. Build Windows Studio Client Tools (MSVC 2022+ AVX2)
```powershell
cl /nologo /std:c++20 /O2 /arch:AVX2 /W4 /WX /EHsc /Iinclude src\tandem_client\chrono_lan_midi_bridge.cpp ws2_32.lib winmm.lib
```
