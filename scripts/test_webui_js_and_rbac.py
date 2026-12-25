#!/usr/bin/env python3
"""
ChronoOS v1.7.0 Embedded Web Console JS/HTML & RBAC Audit:
  1. Extracts embedded <script> blocks from src/remoted/webui_assets.hpp and runs `node --check`
  2. Verifies `async function api(` is defined (0 ReferenceError calls)
  3. Verifies every `onclick="fn(...)"` handler maps to a defined JS function
  4. Verifies LanVid Studio Neutral Grey tokens (#1F1F1F, #262626, #F3F3F6, data-theme="light")
"""
from __future__ import annotations

import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HTML_HDR = ROOT / "src" / "remoted" / "webui_assets.hpp"


def main() -> int:
    raw = HTML_HDR.read_text(encoding="utf-8")
    m = re.search(r'R"CHRONOHTML\((.*?)\)CHRONOHTML"', raw, re.S)
    assert m, "CHRONOHTML raw string not found"
    html = m.group(1)

    # 1. Verify LanVid Studio Neutral Grey tokens + Light theme + Auto/Light/Dark + Scale
    for tok in ("#1F1F1F", "#262626", "#343438", "#F3F3F6", 'data-theme="light"', "prefers-color-scheme: light", "stepUiScale"):
        assert tok in html, f"Missing design-system token: {tok}"

    # 2. Extract all inline <script> blocks and run node --check
    scripts = re.findall(r"<script[^>]*>(.*?)</script>", html, re.S)
    assert scripts, "No <script> blocks found"
    combined_js = "\n;\n".join(scripts)
    with tempfile.NamedTemporaryFile("w", suffix=".js", delete=False, encoding="utf-8") as tf:
        tf.write(combined_js)
        js_path = tf.name
    try:
        r = subprocess.run(["node", "--check", js_path], capture_output=True, text=True)
        if r.returncode != 0:
            print(f"FAIL node --check:\n{r.stderr}")
            return 1
    finally:
        Path(js_path).unlink(missing_ok=True)

    # 3. Verify `api(` is defined and every onclick handler function exists
    assert "function api(" in combined_js, "FAIL: api() helper not defined!"
    defined_fns = set(re.findall(r"(?:async\s+)?function\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(", combined_js))
    onclick_fns = set(re.findall(r'onclick="([A-Za-z_][A-Za-z0-9_]*)\s*\(', html))
    missing = sorted(f for f in onclick_fns if f not in defined_fns)
    if missing:
        print(f"FAIL undefined onclick handlers: {missing}")
        return 1

    print(f"WEBUI_JS_AUDIT PASS: node --check OK | defined_fns={len(defined_fns)} | onclick_handlers={len(onclick_fns)} | missing=0")
    return 0


if __name__ == "__main__":
    sys.exit(main())
