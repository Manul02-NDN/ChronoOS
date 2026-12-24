#!/usr/bin/env python3
"""
ChronoOS v1.0.0-certified 24-Hour Continuous Overnight Burn-In Soak Launcher
Runs the complete Phase-5 Gate 3 full-stack burn-in (256-ch SMPTE 2022-7 +
64-ch Stage DSP + 30s Scene Morph + 0.50ms ULAC-IEM Twin-Tail + 260-ch RF64 +
CPU 11 Vault Export + CPU 4-9 RT Jitter + VmRSS & ECC 0/0 audit) for 86,400 s.
"""
import argparse
import subprocess
import sys


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--server", required=True, help="ChronoOS Xeon LAN or WireGuard IP")
    ap.add_argument("--local", required=True, help="Studio workstation IP")
    ap.add_argument("--hours", type=float, default=24.0, help="Soak duration in hours (default: 24.0)")
    args = ap.parse_args()

    sec = int(args.hours * 3600)
    print(f"=== Starting ChronoOS v1.0.0-certified {args.hours:.1f}-hour ({sec}s) Continuous Soak ===")
    cmd = [
        sys.executable, r"scripts\test_phase5_v1_certification.py",
        "--server", args.server,
        "--local", args.local,
        "--burn-sec", str(sec),
        "--out-json", r"probe_logs\chrono_24h_soak_results.json",
    ]
    sys.exit(subprocess.call(cmd))


if __name__ == "__main__":
    main()
