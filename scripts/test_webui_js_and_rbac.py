#!/usr/bin/env python3
"""
ChronoOS v1.8.1 Clean Web Console DOM, JS & RBAC Audit Gate:
  - Can audit local `src/remoted/webui_assets.hpp` OR live server URL (`--url http://...:8080/`)
  - ASSERT 1: Legacy 9-tab frame & hardcoded CPU banner completely absent
  - ASSERT 2: New 54px 4-tab structure, UA default + EN toggle, Auto/Light/Dark, Scale, RBAC UI,
              Talent full-screen IEM mixer, CPU map & evtBox strictly inside Diagnostics sub-tab
  - ASSERT 3: `node --check` passes with 0 syntax errors, `missing onclick = 0`, VB-Grid & REST/WS intact
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
import tempfile
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HTML_HDR = ROOT / "src" / "remoted" / "webui_assets.hpp"


def load_html(url: str | None) -> str:
    if url:
        with urllib.request.urlopen(url, timeout=8) as resp:
            cc = resp.headers.get("Cache-Control", "")
            assert "no-store" in cc.lower(), f"Missing Cache-Control: no-store on {url} (got: {cc!r})"
            return resp.read().decode("utf-8")
    raw = HTML_HDR.read_text(encoding="utf-8")
    m = re.search(r'R"CHRONOHTML\((.*?)\)CHRONOHTML"', raw, re.S)
    assert m, "CHRONOHTML raw string not found"
    return m.group(1)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", default=None, help="Optional live HTTP URL to audit (e.g. http://<host>:8080/)")
    args = ap.parse_args()

    html = load_html(args.url)

    # ASSERT 1: Legacy 9-tab frame & hardcoded CPU banner MUST NOT exist
    forbidden = [
        "Network & WAN WireGuard",
        "RBAC & Talent IEM",
        "System A/B OTA & Bundle Staging",
        "512x512 Tandem, Scenes & Vault",
        "XEON E5-2670 V3 — 12 PHYSICAL CORES",
        "XEON E5-2670 V3",
    ]
    for bad in forbidden:
        assert bad not in html, f"ASSERT 1 FAILED: legacy string still present: {bad!r}"

    # ASSERT 2: New 54px 5-tab structure (1. Швидкий Ефір + 4 expert tabs), Neutral Grey tokens, Scale, Theme, UA/EN, RBAC & Diagnostics placement
    required = [
        "height:54px",
        "#1F1F1F", "#262626", "#343438", "#F3F3F6",
        'data-theme="light"', "prefers-color-scheme: light", "stepUiScale",
        "1. Швидкий Ефір", "Пульт і Запис", "Матриця 512×512", "Сцена та MIDI", "Система та Доступ",
        "Блок налаштувань", "Скинути пік RT",
        "Діагностика та Ядра", "talentWrap", "applyRbacView",
        "mxCanvas", "Loop Guard",
        # v2.2.0-live-ux tactile feedback assertions
        "uiAction", "toastStack", ".is-busy", ".is-ok", ".is-rejected",
        "chronoShake", "wsPulseDot", "mxHoverTip", "tickMeters60Fps",
    ]
    for tok in required:
        assert tok in html, f"ASSERT 2 FAILED: missing required token: {tok!r}"

    # Ensure zero blocking alert()/confirm() calls remain in JS
    assert "alert(" not in html and "confirm(" not in html, "ASSERT 2 FAILED: blocking alert()/confirm() found"

    # Verify cpuGrid and evtBox live strictly inside sub-4-3 (Diagnostics sub-tab inside tab-4)
    m_diag = re.search(r'<div class="sub-pane" id="sub-4-3">(.*?)</div>\s*</section>', html, re.S)
    assert m_diag, "ASSERT 2 FAILED: sub-4-3 diagnostics container not found"
    diag_html = m_diag.group(1)
    assert 'id="cpuGrid"' in diag_html, "ASSERT 2 FAILED: cpuGrid not inside sub-4-3"
    assert 'id="evtBox"' in diag_html, "ASSERT 2 FAILED: evtBox not inside sub-4-3"
    # Verify neither cpuGrid nor evtBox appears outside sub-4-3
    assert html.count('id="cpuGrid"') == 1 and html.count('id="evtBox"') == 1

    # ASSERT 3: JS syntax check (`node --check`), `api()`, and 0 missing onclick handlers
    scripts = re.findall(r"<script[^>]*>(.*?)</script>", html, re.S)
    assert scripts, "ASSERT 3 FAILED: No <script> blocks found"
    combined_js = "\n;\n".join(scripts)
    with tempfile.NamedTemporaryFile("w", suffix=".js", delete=False, encoding="utf-8") as tf:
        tf.write(combined_js)
        js_path = tf.name
    try:
        r = subprocess.run(["node", "--check", js_path], capture_output=True, text=True)
        if r.returncode != 0:
            print(f"ASSERT 3 FAILED node --check:\n{r.stderr}")
            return 1
    finally:
        Path(js_path).unlink(missing_ok=True)

    assert "function api(" in combined_js, "ASSERT 3 FAILED: api() helper not defined"
    for ep in ("/api/v1/quick-air/control", "/api/v1/system/reset-rt-jitter",
               "/api/v1/fabric/topology", "/api/v1/fabric/route", "/api/v1/fabric/scene/save",
               "/api/v1/multitrack/list", "/api/v1/audio/recorder", "/api/v1/auth/login", "/ws/telemetry"):
        assert ep in combined_js, f"ASSERT 3 FAILED: missing API endpoint {ep}"

    defined_fns = set(re.findall(r"(?:async\s+)?function\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(", combined_js))
    onclick_fns = set(re.findall(r'onclick="([A-Za-z_][A-Za-z0-9_]*)\s*\(', html))
    missing = sorted(f for f in onclick_fns if f not in defined_fns)
    if missing:
        print(f"ASSERT 3 FAILED undefined onclick handlers: {missing}")
        return 1

    src_label = args.url if args.url else "local webui_assets.hpp"
    print(f"WEBUI_DOM_RBAC_AUDIT PASS ({src_label}): ASSERT 1-3 OK | node --check OK | defined_fns={len(defined_fns)} | onclick={len(onclick_fns)} | missing=0")
    return 0


if __name__ == "__main__":
    sys.exit(main())
