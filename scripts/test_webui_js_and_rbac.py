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

    # ASSERT 2: New 54px 4-tab structure, Neutral Grey tokens, Scale, Theme, UA/EN, RBAC & Diagnostics placement
    required = [
        "height:54px",
        "#1F1F1F", "#262626", "#343438", "#F3F3F6",
        'data-theme="light"', "prefers-color-scheme: light", "stepUiScale",
        "Пульт ефіру", "Матриця та LAN", "Сцена та MIDI", "Система та Доступ",
        "Діагностика та Ядра", "talentWrap", "applyRbacView",
        "mxCanvas", "Loop Guard",
        # v2.2.0-live-ux tactile feedback assertions
        "uiAction", "toastStack", ".is-busy", ".is-ok", ".is-rejected",
        "chronoShake", "wsPulseDot", "mxHoverTip", "tickMeters60Fps",
        # v2.3.0 CFAB2 (:50218/:50219) & ChronoIEM CMON2 (:50220/:50221) Phone 1..16 integration
        "v2.3.0", "CFAB2 :50218/:50219", "CMON2 :50220/:50221", "Phone 1..16", "chrono-iem-wifi",
    ]
    for tok in required:
        assert tok in html, f"ASSERT 2 FAILED: missing required token: {tok!r}"

    # Verify UA (default) and EN localization parity (missing == 0 translation keys)
    all_open_tags = re.findall(r"<[A-Za-z][^>]*>", html)
    ua_tags = [t for t in all_open_tags if 'data-ua="' in t]
    en_tags = [t for t in all_open_tags if 'data-en="' in t]
    missing_i18n = [
        t for t in (set(ua_tags) | set(en_tags))
        if not re.search(r'data-ua="[^"]+"', t) or not re.search(r'data-en="[^"]+"', t)
    ]
    assert len(ua_tags) >= 30 and len(missing_i18n) == 0, (
        f"ASSERT 2 FAILED: UA/EN localization parity violation (ua={len(ua_tags)}, en={len(en_tags)}, missing={len(missing_i18n)})"
    )

    # Verify 4-section 54px top-bar layout (<header class="topbar"> has brand + 4-tab nav-pill + top-actions + alert banners)
    m_top = re.search(r'<header class="topbar">(.*?)</header>', html, re.S)
    assert m_top, "ASSERT 2 FAILED: 54px topbar header missing"
    top_html = m_top.group(1)
    for sec_cls in ('class="brand"', 'id="mainNav"', 'class="top-actions"'):
        assert sec_cls in top_html, f"ASSERT 2 FAILED: topbar missing section {sec_cls}"
    assert len(re.findall(r'id="nav-[0-3]"', top_html)) == 4, "ASSERT 2 FAILED: topbar must contain 4 nav buttons (nav-0..nav-3)"

    # Ensure zero blocking alert()/confirm() calls remain in JS
    assert "alert(" not in html and "confirm(" not in html, "ASSERT 2 FAILED: blocking alert()/confirm() found"

    # Verify cpuGrid and evtBox live strictly inside sub-3-3 (Diagnostics sub-tab inside tab-3)
    m_diag = re.search(r'<div class="sub-pane" id="sub-3-3">(.*?)</div>\s*</section>', html, re.S)
    assert m_diag, "ASSERT 2 FAILED: sub-3-3 diagnostics container not found"
    diag_html = m_diag.group(1)
    assert 'id="cpuGrid"' in diag_html, "ASSERT 2 FAILED: cpuGrid not inside sub-3-3"
    assert 'id="evtBox"' in diag_html, "ASSERT 2 FAILED: evtBox not inside sub-3-3"
    # Verify neither cpuGrid nor evtBox appears outside sub-3-3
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
        # Headless verification that mxRebuildAxes() exposes all 16 stereo ChronoIEM CMON2 phone buses (32 L/R cols & 16 stereo cols)
        probe_code = """
const fs = require('fs'), vm = require('vm');
const src = fs.readFileSync(process.argv[1], 'utf8');
const mkEl = () => ({ style:{ setProperty(){} }, classList:{ add(){}, remove(){}, toggle(){} }, addEventListener(){}, setAttribute(){}, getAttribute(){ return ''; }, querySelectorAll(){ return []; }, getBoundingClientRect(){ return {left:0,top:0,width:100,height:30}; }, value:'' });
const sandbox = {
  window: { matchMedia: () => ({ matches:false, addEventListener(){} }), addEventListener(){}, devicePixelRatio:1, innerWidth:1280, innerHeight:800 },
  document: { documentElement: mkEl(), getElementById: () => mkEl(), querySelectorAll: () => [], addEventListener(){}, createElement: () => mkEl() },
  localStorage: { getItem: () => null, setItem(){} },
  navigator: {}, location: { protocol:'http:', host:'localhost:8080' },
  fetch: async () => ({ status:200, json: async () => ({}) }),
  requestAnimationFrame: () => 0, setInterval: () => 0, setTimeout: () => 0, clearInterval(){}, clearTimeout(){},
  performance: { now: () => 0 }, Float32Array, Array, Math, Date, JSON, Set, String, Number, Object, RegExp, parseInt, parseFloat, encodeURIComponent, console
};
vm.createContext(sandbox);
vm.runInContext(src + `
;vbState.nodes = [{ node_id:'chrono-xeon', ip:'127.0.0.1', is_stagebox:true, online:true, devices:[
  { dev_id:0, in_ch:64, out_ch:64, is_attached:true, name:'Stagebox ALSA Direct MMAP', backend:'alsa-mmap' },
  { dev_id:2, in_ch:0,  out_ch:32, is_attached:true, name:'ChronoIEM Phone 1..16 (L/R)', backend:'chrono-iem-wifi' }
]}];
mxState.stereo = false; mxRebuildAxes();
globalThis._iemMono = mxState.cols.filter(c => !c.isGroup && c.isIem).map(c => c.label);
mxState.stereo = true; mxRebuildAxes();
globalThis._iemStereo = mxState.cols.filter(c => !c.isGroup && c.isIem).map(c => c.label);
`, sandbox);
if (sandbox._iemMono.length !== 32 || sandbox._iemMono[0] !== 'Phone 1 L' || sandbox._iemMono[31] !== 'Phone 16 R') {
  console.error('IEM mono axis mismatch:', sandbox._iemMono.length, sandbox._iemMono[0], sandbox._iemMono[31]);
  process.exit(2);
}
if (sandbox._iemStereo.length !== 16 || sandbox._iemStereo[0] !== 'Phone 1 L/R' || sandbox._iemStereo[15] !== 'Phone 16 L/R') {
  console.error('IEM stereo axis mismatch:', sandbox._iemStereo.length, sandbox._iemStereo[0], sandbox._iemStereo[15]);
  process.exit(3);
}
"""
        r2 = subprocess.run(["node", "-e", probe_code, js_path], capture_output=True, text=True)
        if r2.returncode != 0:
            print(f"ASSERT 3 FAILED ChronoIEM Phone 1..16 axis probe:\n{r2.stderr}")
            return 1
    finally:
        Path(js_path).unlink(missing_ok=True)

    assert "function api(" in combined_js, "ASSERT 3 FAILED: api() helper not defined"
    for ep in ("/api/v1/fabric/topology", "/api/v1/fabric/route", "/api/v1/fabric/scene/save",
               "/api/v1/multitrack/list", "/api/v1/audio/recorder", "/api/v1/auth/login", "/ws/telemetry"):
        assert ep in combined_js, f"ASSERT 3 FAILED: missing API endpoint {ep}"

    defined_fns = set(re.findall(r"(?:async\s+)?function\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(", combined_js))
    onclick_fns = set(re.findall(r'onclick="([A-Za-z_][A-Za-z0-9_]*)\s*\(', html))
    missing = sorted(f for f in onclick_fns if f not in defined_fns)
    if missing:
        print(f"ASSERT 3 FAILED undefined onclick handlers: {missing}")
        return 1

    src_label = args.url if args.url else "local webui_assets.hpp"
    print(
        f"WEBUI_DOM_RBAC_AUDIT PASS ({src_label}): ASSERT 1-3 OK | node --check OK | "
        f"i18n_pairs={len(ua_tags)} (missing_i18n=0) | iem_phones=16 (32 L/R) | "
        f"defined_fns={len(defined_fns)} | onclick={len(onclick_fns)} | missing=0"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
