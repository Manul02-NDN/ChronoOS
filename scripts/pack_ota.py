#!/usr/bin/env python3
"""
ChronoOS Sovereign Ed25519 A/B OTA Capsule Generator & Verifier (pack_ota.py)
Copyright (c) 2026 ChronoOS Project. Zero external Python package dependencies.

Implements pure-Python RFC 8032 Ed25519 key generation, signing, and verification
(self-tested against official RFC 8032 Section 7.1 test vectors) and packs
ChronoOS release artifacts into a signed binary CHROTA02 capsule:

    [8B magic "CHROTA02"]
    [4B LE uint32 header_len]
    [UTF-8 canonical JSON header binding version + component sizes & SHA-256]
    [64B Ed25519 signature over ("CHROTA02" || header_json)]
    [Concatenated payloads: vmlinuz-chrono-rt, initramfs-chrono.img, rootfs.squashfs]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import secrets
import struct
import sys
import time
from pathlib import Path

# ======================== Pure-Python RFC 8032 Ed25519 ========================
_P = (1 << 255) - 19
_L = (1 << 252) + 27742317777372353535851937790883648493
_D = (-121665 * pow(121666, _P - 2, _P)) % _P
_I = pow(2, (_P - 1) // 4, _P)


def _xrecover(y: int) -> int:
    xx = ((y * y - 1) * pow(_D * y * y + 1, _P - 2, _P)) % _P
    x = pow(xx, (_P + 3) // 8, _P)
    if (x * x - xx) % _P != 0:
        x = (x * _I) % _P
    if x % 2 != 0:
        x = _P - x
    return x


_BY = (4 * pow(5, _P - 2, _P)) % _P
_BX = _xrecover(_BY)
_B_EXT = (_BX % _P, _BY % _P, 1, (_BX * _BY) % _P)


def _ed_add(p1: tuple[int, int, int, int], p2: tuple[int, int, int, int]) -> tuple[int, int, int, int]:
    x1, y1, z1, t1 = p1
    x2, y2, z2, t2 = p2
    a = ((y1 - x1) * (y2 - x2)) % _P
    b = ((y1 + x1) * (y2 + x2)) % _P
    c = (t1 * 2 * _D * t2) % _P
    d = (z1 * 2 * z2) % _P
    e = (b - a) % _P
    f = (d - c) % _P
    g = (d + c) % _P
    h = (b + a) % _P
    return ((e * f) % _P, (g * h) % _P, (f * g) % _P, (e * h) % _P)


def _ed_mul(pt: tuple[int, int, int, int], scalar: int) -> tuple[int, int, int, int]:
    res = (0, 1, 1, 0)
    addend = pt
    s = scalar
    while s > 0:
        if s & 1:
            res = _ed_add(res, addend)
        addend = _ed_add(addend, addend)
        s >>= 1
    return res


def _encode_point(pt: tuple[int, int, int, int]) -> bytes:
    x, y, z, _ = pt
    zi = pow(z, _P - 2, _P)
    xp = (x * zi) % _P
    yp = (y * zi) % _P
    raw = bytearray(yp.to_bytes(32, "little"))
    raw[31] |= (xp & 1) << 7
    return bytes(raw)


def _decode_point(b: bytes) -> tuple[int, int, int, int]:
    if len(b) != 32:
        raise ValueError("Invalid Ed25519 point length")
    y = int.from_bytes(b, "little") & ((1 << 255) - 1)
    if y >= _P:
        raise ValueError("Non-canonical Ed25519 y coordinate")
    x_sign = (b[31] >> 7) & 1
    xx = ((y * y - 1) * pow(_D * y * y + 1, _P - 2, _P)) % _P
    x = pow(xx, (_P + 3) // 8, _P)
    if (x * x - xx) % _P != 0:
        x = (x * _I) % _P
    if (x * x - xx) % _P != 0:
        raise ValueError("Point not on Ed25519 curve")
    if x == 0 and x_sign == 1:
        raise ValueError("Invalid x=0 with sign=1")
    if (x & 1) != x_sign:
        x = _P - x
    return (x, y, 1, (x * y) % _P)


def ed25519_public_from_seed(seed: bytes) -> bytes:
    if len(seed) != 32:
        raise ValueError("Ed25519 seed must be 32 bytes")
    h = bytearray(hashlib.sha512(seed).digest())
    h[0] &= 248
    h[31] &= 127
    h[31] |= 64
    a = int.from_bytes(h[:32], "little")
    return _encode_point(_ed_mul(_B_EXT, a))


def ed25519_sign(seed: bytes, msg: bytes) -> bytes:
    h = bytearray(hashlib.sha512(seed).digest())
    h[0] &= 248
    h[31] &= 127
    h[31] |= 64
    a = int.from_bytes(h[:32], "little")
    prefix = bytes(h[32:64])
    pk = _encode_point(_ed_mul(_B_EXT, a))
    r = int.from_bytes(hashlib.sha512(prefix + msg).digest(), "little") % _L
    r_bytes = _encode_point(_ed_mul(_B_EXT, r))
    k = int.from_bytes(hashlib.sha512(r_bytes + pk + msg).digest(), "little") % _L
    s = (r + k * a) % _L
    return r_bytes + s.to_bytes(32, "little")


def ed25519_verify(pk: bytes, msg: bytes, sig: bytes) -> bool:
    if len(pk) != 32 or len(sig) != 64:
        return False
    s = int.from_bytes(sig[32:64], "little")
    if s >= _L:
        return False
    try:
        a_pt = _decode_point(pk)
        r_pt = _decode_point(sig[:32])
    except ValueError:
        return False
    k = int.from_bytes(hashlib.sha512(sig[:32] + pk + msg).digest(), "little") % _L
    lhs = _ed_mul(_B_EXT, s)
    rhs = _ed_add(r_pt, _ed_mul(a_pt, k))
    return _encode_point(lhs) == _encode_point(rhs)


def _selftest_rfc8032() -> None:
    seed1 = bytes.fromhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60")
    pk1 = bytes.fromhex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a")
    sig1 = bytes.fromhex(
        "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
        "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"
    )
    assert ed25519_public_from_seed(seed1) == pk1, "RFC 8032 TV1 pubkey mismatch"
    assert ed25519_sign(seed1, b"") == sig1, "RFC 8032 TV1 signature mismatch"
    assert ed25519_verify(pk1, b"", sig1), "RFC 8032 TV1 verify failed"
    bad = bytearray(sig1)
    bad[10] ^= 1
    assert not ed25519_verify(pk1, b"", bytes(bad)), "RFC 8032 tamper check failed"


def sha256_file(path: Path) -> tuple[int, str]:
    h = hashlib.sha256()
    total = 0
    with path.open("rb") as f:
        while True:
            chunk = f.read(262144)
            if not chunk:
                break
            h.update(chunk)
            total += len(chunk)
    return total, h.hexdigest()


def ensure_keys(key_path: Path, pub_path: Path) -> tuple[bytes, bytes]:
    key_path.parent.mkdir(parents=True, exist_ok=True)
    if key_path.exists():
        seed = bytes.fromhex(key_path.read_text(encoding="utf-8").strip())
    else:
        seed = secrets.token_bytes(32)
        key_path.write_text(seed.hex() + "\n", encoding="utf-8")
        try:
            os.chmod(key_path, 0o600)
        except OSError:
            pass
    pk = ed25519_public_from_seed(seed)
    pub_path.write_text(pk.hex() + "\n", encoding="utf-8")
    return seed, pk


def pack_capsule(
    release_dir: Path,
    out_ota: Path,
    version: str,
    kernel_rel: str,
    seed: bytes,
    pk: bytes,
    manifest_out: Path | None = None,
    version_short: str | None = None,
) -> None:
    comp_names = ["vmlinuz-chrono-rt", "initramfs-chrono.img", "rootfs.squashfs"]
    comps = []
    for name in comp_names:
        p = release_dir / name
        if not p.is_file():
            raise FileNotFoundError(f"Missing release component: {p}")
        sz, digest = sha256_file(p)
        comps.append({"name": name, "size": sz, "sha256": digest})

    ts_now = int(time.time())
    hdr_obj = {
        "format": "CHROTA02",
        "version": version,
        "kernel": kernel_rel,
        "timestamp": ts_now,
        "signer_pubkey": pk.hex(),
        "components": comps,
    }
    hdr_bytes = json.dumps(hdr_obj, separators=(",", ":")).encode("utf-8")
    magic = b"CHROTA02"
    signed_msg = magic + hdr_bytes
    sig = ed25519_sign(seed, signed_msg)
    if not ed25519_verify(pk, signed_msg, sig):
        raise RuntimeError("Internal Ed25519 post-sign verification failed")

    out_ota.parent.mkdir(parents=True, exist_ok=True)
    with out_ota.open("wb") as out:
        out.write(magic)
        out.write(struct.pack("<I", len(hdr_bytes)))
        out.write(hdr_bytes)
        out.write(sig)
        for name in comp_names:
            with (release_dir / name).open("rb") as src:
                while True:
                    buf = src.read(262144)
                    if not buf:
                        break
                    out.write(buf)

    ota_sz, ota_sha = sha256_file(out_ota)
    print(f"[OK] Packed signed ChronoOS OTA capsule: {out_ota.name}")
    print(f"     Version      : {version} ({kernel_rel})")
    print(f"     Total Size   : {ota_sz:,} bytes ({ota_sz / (1024 * 1024):.2f} MiB)")
    print(f"     Capsule SHA  : {ota_sha}")
    print(f"     Ed25519 Pub  : {pk.hex()}")
    print(f"     Ed25519 Sig  : {sig.hex()[:64]}...")

    if manifest_out is not None:
        vshort = version_short or version.split("-", 1)[0]
        mnf_core = {
            "format": "CHRMNF01",
            "version": vshort,
            "version_full": version,
            "kernel": kernel_rel,
            "build_timestamp": ts_now,
            "ota_filename": out_ota.name,
            "ota_size": ota_sz,
            "ota_sha256": ota_sha,
            "signer_pubkey": pk.hex(),
            "components": comps,
        }
        core_bytes = json.dumps(mnf_core, separators=(",", ":")).encode("utf-8")
        mnf_sig = ed25519_sign(seed, b"CHRMNF01" + core_bytes)
        if not ed25519_verify(pk, b"CHRMNF01" + core_bytes, mnf_sig):
            raise RuntimeError("Internal Ed25519 manifest post-sign verification failed")
        # Append ed25519_sig_hex as final key so verifiers reconstruct core_bytes trivially
        full_json = core_bytes[:-1].decode("utf-8") + f',"ed25519_sig_hex":"{mnf_sig.hex()}"}}\n'
        manifest_out.parent.mkdir(parents=True, exist_ok=True)
        manifest_out.write_text(full_json, encoding="utf-8")
        print(f"[OK] Wrote Ed25519-signed release manifest: {manifest_out.name}")


def main() -> int:
    _selftest_rfc8032()
    repo_root = Path(__file__).resolve().parent.parent
    ap = argparse.ArgumentParser(description="ChronoOS Ed25519 OTA Capsule Packer")
    ap.add_argument("--key", type=Path, default=repo_root / ".secrets" / "chrono_ota_signing.key")
    ap.add_argument("--pub", type=Path, default=repo_root / ".secrets" / "chrono_ota_signing.pub")
    ap.add_argument("--ensure-keys", action="store_true", help="Generate/verify Ed25519 keypair and print pubkey hex")
    ap.add_argument("--release-dir", type=Path, help="Directory with vmlinuz-chrono-rt, initramfs-chrono.img, rootfs.squashfs")
    ap.add_argument("--out", type=Path, help="Output .ota file path")
    ap.add_argument("--version", default="1.5.1-pwrbtn-ota")
    ap.add_argument("--version-short", default=None)
    ap.add_argument("--kernel", default="6.12.123-chrono-rt")
    ap.add_argument("--manifest-out", type=Path, default=None, help="Output Ed25519-signed chrono_release.manifest")
    args = ap.parse_args()

    seed, pk = ensure_keys(args.key, args.pub)
    if args.ensure_keys and not args.release_dir:
        print(pk.hex())
        return 0

    if not args.release_dir or not args.out:
        ap.error("--release-dir and --out are required unless --ensure-keys is used alone")

    pack_capsule(
        args.release_dir, args.out, args.version, args.kernel, seed, pk,
        manifest_out=args.manifest_out, version_short=args.version_short,
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
