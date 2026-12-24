#!/usr/bin/env python3
"""
ChronoOS v1.0.0-certified Factory UEFI/Ventoy RAM-Embedded Image Builder
Creates a self-contained bootable FAT32 GPT/MBR-less superfloppy / ESP image:
  - Boots via direct USB dd OR simple copy onto a Ventoy exFAT/NTFS USB stick!
  - Embeds full ChronoOS v1.0.0-certified (vmlinuz-chrono-rt, initramfs-chrono.img,
    rootfs.squashfs, manifest.sha256, BOOTX64.EFI, ipxe.efi) into a secondary CPIO
    initrd (/boot/chrono_factory_payload.cpio.gz) loaded completely into 64 GiB RAM
    by UEFI GRUB so Ventoy BlockIO teardown never breaks boot!
  - Supports Live Diskless RAM Stagebox mode AND one-command offline bare-metal
    NVMe installation via: chrono_factory_install --target /dev/nvme0n1 --yes
"""
import argparse
import gzip
import hashlib
import os
import struct
import sys


def cpio_newc_entry(name: str, data: bytes, mode: int = 0o100644) -> bytes:
    nb = name.encode("utf-8") + b"\x00"
    hdr = (
        f"070701"
        f"{0:08x}{mode:08x}{0:08x}{0:08x}"
        f"{1:08x}{0:08x}{len(data):08x}"
        f"{0:08x}{0:08x}{0:08x}{0:08x}"
        f"{len(nb):08x}{0:08x}"
    ).encode("ascii")
    out = hdr + nb
    if len(out) % 4:
        out += b"\x00" * (4 - (len(out) % 4))
    out += data
    if len(out) % 4:
        out += b"\x00" * (4 - (len(out) % 4))
    return out


def build_factory_cpio_gz(files: dict) -> bytes:
    parts = [cpio_newc_entry("chrono_factory_media", b"", mode=0o040755)]
    for rel, path in files.items():
        with open(path, "rb") as f:
            data = f.read()
        parts.append(cpio_newc_entry(f"chrono_factory_media/{rel}", data, mode=0o100644))
    parts.append(cpio_newc_entry("TRAILER!!!", b"", mode=0))
    return gzip.compress(b"".join(parts), compresslevel=1)


def create_fat32_image(img_path: str, size_mb: int, tree: dict):
    """Pure-Python minimal FAT32 filesystem image writer (zero external mkfs dependency on Windows)."""
    bps = 512
    spc = 8  # 4 KiB clusters
    reserved = 32
    num_fats = 2
    total_sectors = (size_mb * 1024 * 1024) // bps
    # Approximate FAT size
    clusters = (total_sectors - reserved) // spc
    fat_sectors = ((clusters + 2) * 4 + bps - 1) // bps
    data_start_sector = reserved + num_fats * fat_sectors
    total_clusters = (total_sectors - data_start_sector) // spc

    fat = [0] * (total_clusters + 2)
    fat[0] = 0x0FFFFFF8
    fat[1] = 0x0FFFFFFF
    next_cluster = 2

    def alloc_chain(n_clusters: int):
        nonlocal next_cluster
        if n_clusters == 0:
            return 0, []
        chain = list(range(next_cluster, next_cluster + n_clusters))
        next_cluster += n_clusters
        for i in range(len(chain) - 1):
            fat[chain[i]] = chain[i + 1]
        fat[chain[-1]] = 0x0FFFFFFF
        return chain[0], chain

    cluster_bytes = bps * spc
    cluster_data = {}

    def fmt_83(name: str) -> bytes:
        up = name.upper()
        if "." in up:
            base, ext = up.rsplit(".", 1)
        else:
            base, ext = up, ""
        return base[:8].ljust(8, " ").encode("ascii") + ext[:3].ljust(3, " ").encode("ascii")

    def lfn_checksum(short83: bytes) -> int:
        s = 0
        for b in short83:
            s = (((s & 1) << 7) | (s >> 1)) + b
            s &= 0xFF
        return s

    def make_dir_entries(name: str, attr: int, first_cl: int, fsize: int) -> bytes:
        short83 = fmt_83(name)
        entries = bytearray()
        need_lfn = (name.upper() != name) or ("." in name and (len(name.rsplit(".", 1)[0]) > 8 or len(name.rsplit(".", 1)[1]) > 3)) or ("." not in name and len(name) > 8) or ("-" in name) or ("_" in name)
        if need_lfn:
            chk = lfn_checksum(short83)
            u16 = name.encode("utf-16-le") + b"\x00\x00"
            chunks = [u16[i:i + 26] for i in range(0, len(u16), 26)]
            for idx in range(len(chunks) - 1, -1, -1):
                c = chunks[idx]
                if len(c) < 26:
                    c += b"\xff" * (26 - len(c))
                seq = (idx + 1) | (0x40 if idx == len(chunks) - 1 else 0)
                lfn = struct.pack("<B10sBBB12sH4s", seq, c[0:10], 0x0F, 0, chk, c[10:22], 0, c[22:26])
                entries += lfn
        ent = struct.pack(
            "<11sBBBHHHHHHHL",
            short83, attr, 0, 0, 0, 0, 0,
            (first_cl >> 16) & 0xFFFF, 0, 0, first_cl & 0xFFFF, fsize
        )
        entries += ent
        return bytes(entries)

    # Build directory hierarchy recursively
    root_cl, _ = alloc_chain(1)

    def build_dir(node: dict, my_cl: int, parent_cl: int):
        buf = bytearray()
        if my_cl != root_cl:
            buf += struct.pack("<11sBBBHHHHHHHL", b".          ", 0x10, 0, 0, 0, 0, 0, (my_cl >> 16) & 0xFFFF, 0, 0, my_cl & 0xFFFF, 0)
            p = 0 if parent_cl == root_cl else parent_cl
            buf += struct.pack("<11sBBBHHHHHHHL", b"..         ", 0x10, 0, 0, 0, 0, 0, (p >> 16) & 0xFFFF, 0, 0, p & 0xFFFF, 0)
        for name, val in node.items():
            if isinstance(val, dict):
                sub_cl, _ = alloc_chain(1)
                build_dir(val, sub_cl, my_cl)
                buf += make_dir_entries(name, 0x10, sub_cl, 0)
            else:
                data = val
                ncl = (len(data) + cluster_bytes - 1) // cluster_bytes if len(data) > 0 else 0
                fcl, chain = alloc_chain(ncl)
                for i, cnum in enumerate(chain):
                    chunk = data[i * cluster_bytes:(i + 1) * cluster_bytes]
                    cluster_data[cnum] = chunk.ljust(cluster_bytes, b"\x00")
                buf += make_dir_entries(name, 0x20, fcl, len(data))
        cluster_data[my_cl] = bytes(buf).ljust(cluster_bytes, b"\x00")

    build_dir(tree, root_cl, root_cl)

    # Boot sector (BPB) + FSInfo
    bpb = bytearray(512)
    bpb[0:3] = b"\xEB\x58\x90"
    bpb[3:11] = b"CHRONOOS"
    struct.pack_into("<HBHBHHBHHHLL", bpb, 11, bps, spc, reserved, num_fats, 0, 0, 0xF8, 0, 63, 255, 0, total_sectors)
    struct.pack_into("<LHHLHH", bpb, 36, fat_sectors, 0, 0, root_cl, 1, 6)
    bpb[64] = 0x80
    bpb[66] = 0x29
    struct.pack_into("<L11s8s", bpb, 67, 0x20261000, b"CHRONO_V1  ", b"FAT32   ")
    bpb[510:512] = b"\x55\xAA"

    fsi = bytearray(512)
    struct.pack_into("<L", fsi, 0, 0x41615252)
    struct.pack_into("<LLL", fsi, 484, 0x61417272, total_clusters - next_cluster, next_cluster)
    fsi[510:512] = b"\x55\xAA"

    fat_bytes = bytearray(fat_sectors * bps)
    for i, val in enumerate(fat):
        struct.pack_into("<L", fat_bytes, i * 4, val)

    with open(img_path, "wb") as f:
        f.truncate(total_sectors * bps)
        f.seek(0)
        f.write(bpb)
        f.write(fsi)
        f.seek(6 * bps)
        f.write(bpb)
        for fi in range(num_fats):
            f.seek((reserved + fi * fat_sectors) * bps)
            f.write(fat_bytes)
        for cnum, cdata in cluster_data.items():
            f.seek((data_start_sector + (cnum - 2) * spc) * bps)
            f.write(cdata)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--release-dir", required=True)
    ap.add_argument("--efi-grub", required=True)
    ap.add_argument("--ipxe", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    req = {
        "vmlinuz-chrono-rt": os.path.join(args.release_dir, "vmlinuz-chrono-rt"),
        "initramfs-chrono.img": os.path.join(args.release_dir, "initramfs-chrono.img"),
        "rootfs.squashfs": os.path.join(args.release_dir, "rootfs.squashfs"),
        "manifest.sha256": os.path.join(args.release_dir, "manifest.sha256"),
        "BOOTX64.EFI": args.efi_grub,
        "ipxe.efi": args.ipxe,
    }
    for k, p in req.items():
        if not os.path.isfile(p):
            print(f"[FATAL] Missing factory asset {k}: {p}", file=sys.stderr)
            sys.exit(1)

    print("[FACTORY] Building RAM-embedded CPIO payload (Ventoy & bare-metal USB safe)...")
    payload_cpio = build_factory_cpio_gz(req)
    with open(req["vmlinuz-chrono-rt"], "rb") as f:
        vmlinuz = f.read()
    with open(req["initramfs-chrono.img"], "rb") as f:
        initrd = f.read()
    with open(req["BOOTX64.EFI"], "rb") as f:
        bootx64 = f.read()
    with open(req["ipxe.efi"], "rb") as f:
        ipxe = f.read()

    grub_cfg = (
        'set timeout=5\n'
        'set default=0\n'
        'set kargs="nosmt pcie_aspm=off intremap=no_x2apic_optout processor.max_cstate=1 '
        'intel_idle.max_cstate=0 isolcpus=managed_irq,domain,2-11 nohz_full=2-11 rcu_nocbs=2-11 '
        'irqaffinity=0-1 tsc=reliable clocksource=tsc nmi_watchdog=0 nosoftlockup audit=0 '
        'nomodeset console=tty0 chrono.live=1"\n\n'
        'menuentry "ChronoOS v1.0.0-certified (Live Diskless RAM Stagebox & Factory Installer)" {\n'
        '    linux /boot/vmlinuz-chrono-rt $kargs\n'
        '    initrd /boot/initramfs-chrono.img /boot/chrono_factory_payload.cpio.gz\n'
        '}\n'
        'menuentry "ChronoOS iPXE Safe Netboot (X99-QD4 Safe)" {\n'
        '    chainloader /EFI/BOOT/ipxe.efi\n'
        '}\n'
    ).encode("utf-8")

    tree = {
        "EFI": {
            "BOOT": {
                "BOOTX64.EFI": bootx64,
                "ipxe.efi": ipxe,
            }
        },
        "boot": {
            "vmlinuz-chrono-rt": vmlinuz,
            "initramfs-chrono.img": initrd,
            "chrono_factory_payload.cpio.gz": payload_cpio,
            "grub": {
                "grub.cfg": grub_cfg,
            },
        },
    }

    total_payload_mb = (len(vmlinuz) + len(initrd) + len(payload_cpio) + len(bootx64) + len(ipxe)) // (1024 * 1024)
    img_mb = max(96, total_payload_mb + 20)
    print(f"[FACTORY] Writing {img_mb} MiB UEFI/Ventoy FAT32 image -> {args.out}")
    create_fat32_image(args.out, img_mb, tree)

    sha = hashlib.sha256()
    with open(args.out, "rb") as f:
        while True:
            b = f.read(1048576)
            if not b:
                break
            sha.update(b)
    sz = os.path.getsize(args.out)
    print(f"[OK] Factory image ready: {args.out} ({sz:,} bytes / {sz / 1048576:.2f} MiB)")
    print(f"     SHA-256: {sha.hexdigest()}")


if __name__ == "__main__":
    main()
