#!/usr/bin/env python3
"""
ChronoOS Development Key Generator (Ed25519 OTA Signing Keypair)
Generates local .secrets/chrono_ota_signing.key & .secrets/chrono_ota_signing.pub
for local builds or forks without a configured CHRONO_OTA_SIGNING_KEY secret.
"""
import argparse
import os
import sys

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out-dir", default=".secrets")
    args = ap.parse_args()

    try:
        from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
        from cryptography.hazmat.primitives import serialization
    except ImportError:
        print("[FATAL] Install python cryptography: pip install cryptography", file=sys.stderr)
        sys.exit(1)

    os.makedirs(args.out_dir, exist_ok=True)
    key_path = os.path.join(args.out_dir, "chrono_ota_signing.key")
    pub_path = os.path.join(args.out_dir, "chrono_ota_signing.pub")

    if os.path.isfile(key_path) and os.path.isfile(pub_path):
        pub_hex = open(pub_path, "r", encoding="utf-8").read().strip()
        print(f"[OK] Existing Ed25519 OTA keypair found in {args.out_dir} (pub={pub_hex})")
        return

    priv = Ed25519PrivateKey.generate()
    raw_priv = priv.private_bytes(
        encoding=serialization.Encoding.Raw,
        format=serialization.PrivateFormat.Raw,
        encryption_algorithm=serialization.NoEncryption(),
    )
    raw_pub = priv.public_key().public_bytes(
        encoding=serialization.Encoding.Raw,
        format=serialization.PublicFormat.Raw,
    )
    with open(key_path, "w", encoding="utf-8") as f:
        f.write(raw_priv.hex() + "\n")
    with open(pub_path, "w", encoding="utf-8") as f:
        f.write(raw_pub.hex() + "\n")
    try:
        os.chmod(key_path, 0o600)
    except Exception:
        pass
    print(f"[OK] Generated new Ed25519 OTA keypair in {args.out_dir} (pub={raw_pub.hex()})")

if __name__ == "__main__":
    main()
