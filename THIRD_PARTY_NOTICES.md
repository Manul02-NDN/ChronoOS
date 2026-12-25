# Third-Party Notices & Bootable Media License Disclosures

All `ChronoOS` userspace daemons (`chrono_initd`, `chrono_remoted`, `chrono_audiod`, `chrono_installerd`, `chrono_beacon`, `chrono_cyclictest`), client tools (`chrono_tandem_cli`, `chrono_lan_midi_bridge`), vendored clean-room audio/IO modules (`third_party/ulac256/`, `third_party/broadcast_io/`), and build/test scripts are licensed under the **MIT License** (`LICENSE`), with **0 dynamic `GPL`/`LGPL` library dependencies** (`readelf -d` verifies `0 NEEDED`).

The distributed bootable Live-ISO (`chrono_os_installer.iso`) and Factory images aggregate the following separate upstream open-source components:

1. **Linux Kernel `6.12.123 LTS` (`PREEMPT_RT`)**
   - **License:** `GPL-2.0-only` (with Linux-syscall-note; strict syscall boundary separation from MIT userspace).
   - **Upstream Source:** `https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.12.123.tar.xz`
   - **Exact Configuration & Build Script:** [`kernel/chrono_x99_rt.config`](kernel/chrono_x99_rt.config) and [`scripts/build_cloud_iso.sh`](scripts/build_cloud_iso.sh) (including the WireGuard housekeeping CPU isolation patch).
2. **musl libc**
   - **License:** `MIT` (`https://musl.libc.org/`) — statically linked into `ChronoOS` userspace daemons.
3. **GNU GRUB 2 (`grub-efi` / `grub-pc` bootloader in ISO & EFI partition)**
   - **License:** `GPL-3.0-or-later` (`https://www.gnu.org/software/grub/`) — separate bootloader binary on the ISO/EFI partition.
4. **Alpine Linux Base Userspace Utilities (`busybox`, `openssh`, `iproute2`, `wireguard-tools`, `sfdisk`, `e2fsprogs`, `xfsprogs`, `dosfstools`)**
   - **License:** Respective open-source licenses (`GPL-2.0`, `BSD`, `MIT`) as packaged by Alpine Linux (`https://alpinelinux.org/`).
5. **CPU Microcode (`intel-ucode`, `amd-ucode`)**
   - Redistributed in early `initramfs` under the respective Intel / AMD redistributable firmware licenses via Alpine Linux packages.
