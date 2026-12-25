/*
 * ChronoOS Embedded Studio Dark Web Admin Console (Single-Binary Asset, 0 CDN)
 * Copyright (c) 2026 ChronoOS Project. Pure HTML5 / CSS3 / Canvas / WebSocket.
 *
 * Strictly < 100 KB, zero external dependencies, works completely air-gapped on
 * studio LAN or over encrypted WireGuard WAN tunnel.
 */

#pragma once

#include <string_view>

namespace chrono::webui {

inline constexpr std::string_view kAdminConsoleHtml = R"CHRONOHTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ChronoOS RT Broadcast Appliance Console</title>
<style>
:root{
  --bg:#1F1F1F;--topbar:#1F1F1F;--panel:#262626;--panel2:#2D2D30;--inset:#18181A;
  --pill-track:#2B2B2E;--pill-active:#434446;--border:#343438;--border-subtle:#2D2D31;
  --txt:#F2F2F7;--muted:#A8A8AC;--dim:#78787E;--cta-bg:#ECECEC;--cta-txt:#18181A;
  --cyan:#6490E2;--cyan-soft:#27344A;--cyan-txt:#88B2FF;
  --green:#68CE67;--amber:#E5A043;--red:#F25F5C;--purple:#A46CF5;
  --ui-scale:1;
}
:root[data-theme="light"]{
  --bg:#F3F3F6;--topbar:#FAFAFC;--panel:#FFFFFF;--panel2:#F7F7FA;--inset:#EFEFF4;
  --pill-track:#E6E6EC;--pill-active:#FFFFFF;--border:#DCDCE2;--border-subtle:#E8E8EE;
  --txt:#1C1C1E;--muted:#525258;--dim:#84848C;--cta-bg:#1C1C1E;--cta-txt:#FFFFFF;
  --cyan:#3478F6;--cyan-soft:#E5EFFD;--cyan-txt:#2362D6;
  --green:#2AA844;--amber:#C97D16;--red:#DF3F3B;--purple:#8647E5;
}
*{box-sizing:border-box;margin:0;padding:0}
body{background:var(--bg);color:var(--txt);font:13px/1.45 "Segoe UI",system-ui,-apple-system,sans-serif;zoom:var(--ui-scale)}
.hud{display:flex;flex-wrap:wrap;align-items:center;justify-content:space-between;gap:10px;
  min-height:54px;padding:8px 16px;background:var(--topbar);border-bottom:1px solid var(--border)}
.brand{display:flex;align-items:center;gap:10px}
.brand-dot{width:10px;height:10px;border-radius:50%;background:var(--green)}
.brand h1{font-size:15px;font-weight:700;letter-spacing:.3px}
.brand span{font-size:11px;color:var(--cyan-txt);padding:2px 8px;border:1px solid var(--border);border-radius:6px;background:var(--cyan-soft)}
.pills{display:flex;flex-wrap:wrap;align-items:center;gap:6px}
.pill{padding:4px 9px;border-radius:8px;background:var(--panel2);border:1px solid var(--border);font-size:11px;font-family:Consolas,monospace;color:var(--txt)}
.pill.ok{border-color:var(--green);color:var(--green)}
.pill.warn{border-color:var(--amber);color:var(--amber)}
.pill.bad{border-color:var(--red);color:var(--red)}
.btn{cursor:pointer;border:1px solid var(--border);background:var(--pill-track);color:var(--txt);
  padding:6px 12px;border-radius:8px;font-size:12px;font-weight:600;transition:.12s}
.btn:hover{border-color:var(--cyan);background:var(--panel2)}
.btn.primary{background:var(--cta-bg);border-color:var(--cta-bg);color:var(--cta-txt)}
.btn.ok{background:var(--green);border-color:var(--green);color:#18181A}
.btn.danger{background:var(--red);border-color:var(--red);color:#FFFFFF}
.onair-btn{padding:6px 14px;font-weight:700;letter-spacing:.5px;border-radius:8px;cursor:pointer;border:1px solid var(--border)}
.onair-btn.locked{background:var(--red);border-color:var(--red);color:#fff}
.onair-btn.unlocked{background:var(--pill-track);color:var(--muted)}
.authbar{display:flex;flex-wrap:wrap;align-items:center;gap:8px;padding:7px 16px;background:var(--topbar);border-bottom:1px solid var(--border)}
.authbar input{background:var(--inset);border:1px solid var(--border);color:var(--txt);padding:5px 9px;border-radius:8px;width:280px;font-family:Consolas,monospace;font-size:12px}
.tx-banner{display:none;align-items:center;justify-content:space-between;padding:10px 16px;
  background:#3D2E1B;border-bottom:1px solid var(--amber);color:#F2F2F7;font-weight:600}
.tx-banner.active{display:flex}
.wrap{max-width:1460px;margin:0 auto;padding:14px 16px;display:grid;gap:14px}
.card{background:var(--panel);border:1px solid var(--border);border-radius:12px;padding:14px 16px}
.card-title{display:flex;justify-content:space-between;align-items:center;margin-bottom:10px;font-size:12px;font-weight:700;text-transform:uppercase;letter-spacing:.6px;color:var(--muted)}
.zones{display:grid;grid-template-columns:repeat(4,1fr);gap:10px}
@media(max-width:1100px){.zones{grid-template-columns:repeat(2,1fr)}}
.zone{background:var(--inset);border:1px solid var(--border-subtle);border-radius:10px;padding:10px}
.zone h3{font-size:11px;margin-bottom:7px;display:flex;justify-content:space-between}
.z-ctrl h3{color:var(--cyan-txt)}.z-dma h3{color:var(--purple)}.z-rt h3{color:var(--green)}.z-sto h3{color:var(--amber)}
.cores-grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(108px,1fr));gap:6px}
.core{background:var(--panel);border:1px solid var(--border-subtle);border-radius:8px;padding:6px;font-family:Consolas,monospace;font-size:11px}
.core-top{display:flex;justify-content:space-between;font-weight:700;margin-bottom:4px}
.bar-bg{height:5px;background:var(--inset);border-radius:3px;overflow:hidden;margin:4px 0}
.bar-fg{height:100%;background:var(--cyan);transition:width .08s linear}
.z-rt .bar-fg{background:var(--green)}.z-sto .bar-fg{background:var(--amber)}.z-dma .bar-fg{background:var(--purple)}
.core-sub{color:var(--muted);font-size:10px;display:flex;justify-content:space-between}
.tabs{display:inline-flex;gap:4px;background:var(--pill-track);padding:3px;border-radius:9px;margin-bottom:12px;flex-wrap:wrap;min-height:34px;align-items:center}
.tab{cursor:pointer;padding:6px 14px;border-radius:7px;background:transparent;border:none;color:var(--muted);font-weight:600;font-size:12px}
.tab.active{background:var(--pill-active);color:var(--txt)}
.pane{display:none}.pane.active{display:block}
.grid2{display:grid;grid-template-columns:1fr 1fr;gap:12px}
@media(max-width:900px){.grid2{grid-template-columns:1fr}}
.field{margin-bottom:8px}
.field label{display:block;font-size:11px;color:var(--muted);margin-bottom:3px}
.field input,.field select{width:100%;background:var(--inset);border:1px solid var(--border);color:var(--txt);padding:6px 10px;border-radius:8px;font-family:Consolas,monospace;font-size:12px}
.kv{display:grid;grid-template-columns:155px 1fr;gap:5px 10px;font-family:Consolas,monospace;font-size:12px}
.kv div:nth-child(odd){color:var(--muted)}
.prog-bg{height:8px;background:var(--inset);border:1px solid var(--border);border-radius:4px;overflow:hidden;margin-top:6px}
.prog-fg{height:100%;width:0%;background:var(--cyan);transition:width .1s}
.logbox{max-height:175px;overflow-y:auto;background:var(--inset);border:1px solid var(--border);border-radius:8px;padding:8px;font-family:Consolas,monospace;font-size:11px}
.logline{padding:3px 0;border-bottom:1px solid var(--border-subtle)}
canvas{width:100%;height:120px;background:var(--inset);border:1px solid var(--border);border-radius:8px;display:block}
</style>
</head>
<body>
<div class="hud">
  <div class="brand">
    <div class="brand-dot" id="wsDot"></div>
    <h1 id="hudHost">CHRONO-OS</h1>
    <span id="hudVer">v1.7.0-studio-ui</span>
  </div>
  <div class="pills">
    <button class="btn" onclick="stepUiScale(-0.1)">-</button>
    <span class="pill" id="uiScaleLbl">100%</span>
    <button class="btn" onclick="stepUiScale(0.1)">+</button>
    <button class="btn" id="btnTheme" onclick="cycleTheme()">Авто</button>
    <button class="btn" id="btnLang" onclick="toggleLang()">UA</button>
    <div class="pill warn" id="hudReqBadge" style="display:none;cursor:pointer" onclick="showTab(5)">+0 Requests</div>
    <div class="pill ok" id="hudSlot">SLOT: -</div>
    <div class="pill ok" id="hudWdt">iTCO_wdt: ARMED</div>
    <div class="pill ok" id="hudEcc">ECC: S4ECD4ED (0/0)</div>
    <div class="pill" id="hudWg">WG0 WAN: STANDBY</div>
    <div class="pill" id="hudRec">/var/rec: -- GiB (-- hrs RF64)</div>
    <button class="onair-btn unlocked" id="btnOnAir" onclick="toggleOnAir()">ON AIR: OFF</button>
  </div>
</div>

<div class="tx-banner" id="txBanner">
  <div>DEAD-MAN'S NETWORK ROLLBACK ARMED — Auto-reverting unconfirmed network changes in <span id="txSec">60</span>s (<span id="txId">-</span>)</div>
  <div style="display:flex;gap:8px">
    <button class="btn ok" onclick="commitNetwork()">COMMIT NETWORK</button>
    <button class="btn danger" onclick="rollbackNetwork()">ROLLBACK NOW</button>
  </div>
</div>

<div class="authbar">
  <button class="btn primary" onclick="openAuthModal()">Sign In / Request Role</button>
  <span style="color:var(--muted);font-size:11px">or Token:</span>
  <input type="password" id="tokInput" placeholder="Paste Bearer token (or use Sign In)...">
  <button class="btn" onclick="applyToken()">Connect</button>
  <span class="pill" id="authRole">ROLE:connecting...</span>
  <span style="margin-left:auto;color:var(--muted);font-family:Consolas,monospace;font-size:11px" id="wsFps">WS: 0 fps</span>
</div>

<div id="authModal" style="display:none;position:fixed;inset:0;background:#000b;z-index:99;align-items:center;justify-content:center">
  <div class="card" style="width:420px;max-width:94vw;border-color:var(--cyan)">
    <div class="card-title"><span>ChronoOS Access — Sign In / Request Role</span><button class="btn" onclick="closeAuthModal()">X</button></div>
    <div style="display:flex;gap:6px;margin-bottom:10px">
      <button class="btn primary" onclick="setAuthMode(0)">Sign In (admin/admin)</button>
      <button class="btn" onclick="setAuthMode(1)">Request Role</button>
    </div>
    <div id="authLoginBox">
      <div class="field"><label>Username</label><input id="lgUser" value="admin"></div>
      <div class="field"><label>Password</label><input id="lgPass" type="password" value="admin"></div>
      <button class="btn ok" style="width:100%" onclick="doLogin()">Sign In</button>
    </div>
    <div id="authReqBox" style="display:none">
      <div class="field"><label>Desired Username</label><input id="rqUser" placeholder="e.g. sound_eng"></div>
      <div class="field"><label>Password (min 4 chars)</label><input id="rqPass" type="password"></div>
      <div class="field"><label>Desired Role</label>
        <select id="rqRole"><option>Engineer</option><option>Talent</option><option>Observer</option><option>Admin</option></select>
      </div>
      <div class="field"><label>Talent Aux Bus (1..16)</label><input id="rqAux" type="number" min="1" max="16" value="1"></div>
      <div class="field"><label>Note (Name / Instrument)</label><input id="rqNote" placeholder="e.g. FOH / Guitar IEM"></div>
      <button class="btn primary" style="width:100%" onclick="doRequestRole()">Submit Role Request</button>
    </div>
    <div id="authPendingBox" style="display:none;padding:10px;background:#1a1500;border:1px solid var(--amber);border-radius:6px;margin-top:8px">
      <b style="color:var(--amber)">Request sent to Administrator...</b>
      <div style="font-size:11px;margin-top:4px">Waiting for approval. Console will open automatically without re-login.</div>
    </div>
    <div id="authMsg" style="margin-top:8px;font-family:Consolas,monospace;font-size:11px;color:var(--cyan)"></div>
  </div>
</div>

<div id="firstLoginModal" style="display:none;position:fixed;inset:0;background:#000b;z-index:100;align-items:center;justify-content:center">
  <div class="card" style="width:440px;max-width:94vw;border-color:var(--amber)">
    <div class="card-title"><span style="color:var(--amber)">Default Admin Credentials Active (Optional)</span></div>
    <p style="font-size:12px;color:var(--muted);margin-bottom:10px">You signed in with default <b>admin / admin</b>. You may change them now or keep working immediately.</p>
    <div class="field"><label>New Username (optional)</label><input id="chUser" placeholder="Leave blank to keep 'admin'"></div>
    <div class="field"><label>New Password (min 4 chars)</label><input id="chPass" type="password" placeholder="New password"></div>
    <div style="display:flex;flex-direction:column;gap:6px;margin-top:10px">
      <button class="btn ok" onclick="doChangeCreds()">Змінити нік та пароль</button>
      <button class="btn" onclick="document.getElementById('firstLoginModal').style.display='none'">Нагадати наступного разу</button>
      <button class="btn" onclick="doDismissPrompt()">Залишити як є (більше не питати)</button>
    </div>
    <div id="chMsg" style="margin-top:6px;font-family:Consolas,monospace;font-size:11px;color:var(--cyan)"></div>
  </div>
</div>

<div class="wrap">
  <div class="card">
    <div class="card-title">
      <span>Xeon E5-2670 v3 — 12 Physical Cores Asymmetric Hard-RT Isolation Map (60 FPS SeqLock)</span>
      <span id="pkgTemp">Pkg: -- °C | Uptime: --s</span>
    </div>
    <div class="zones">
      <div class="zone z-ctrl"><h3><span>Cores 0–1: Control & WAN</span><span>SCHED_OTHER</span></h3><div class="cores-grid" id="zone0"></div></div>
      <div class="zone z-dma"><h3><span>Cores 2–3: NIC DMA & IRQ</span><span>FIFO 80-85</span></h3><div class="cores-grid" id="zone1"></div></div>
      <div class="zone z-rt" style="grid-column:span 1"><h3><span>Cores 4–9: Hard-RT Audio</span><span>nohz_full</span></h3><div class="cores-grid" id="zone2"></div></div>
      <div class="zone z-sto"><h3><span>Cores 10–11: XFS Blackbox</span><span>NVMe Async</span></h3><div class="cores-grid" id="zone3"></div></div>
    </div>
  </div>

  <div class="card">
    <div class="tabs">
      <div class="tab active" onclick="showTab(0)">Network & WAN WireGuard</div>
      <div class="tab" onclick="showTab(1)">RBAC & Talent IEM</div>
      <div class="tab" onclick="showTab(2)">System A/B OTA & Bundle Staging</div>
      <div class="tab" onclick="showTab(3)">Audio Matrix & Remote PFL</div>
      <div class="tab" onclick="showTab(4)">512x512 Tandem, Scenes & Vault</div>
      <div class="tab" onclick="showTab(5);refreshUsers()">Users & Role Requests</div>
      <div class="tab" onclick="showTab(6);refreshDevices()">Audio Devices & Auto-Air</div>
      <div class="tab" onclick="showTab(7);refreshMidi()">MIDI, LAN Hub & USB Multi-Out</div>
      <div class="tab" onclick="showTab(8);refreshMt()">Multitrack & Virtual Soundcheck</div>
    </div>

    <div class="pane active" id="pane0">
      <div class="grid2">
        <div>
          <div class="card-title"><span>Live LAN & WireGuard WAN Overlay Telemetry</span></div>
          <div class="kv" id="netKv"></div>
        </div>
        <div>
          <div class="card-title"><span>Transactional Network & WAN Mutation (60s Dead-Man's Rollback)</span></div>
          <div class="field"><label>eth0 MTU (1280..1500)</label><input id="inMtu" type="number" value="1500"></div>
          <div class="field"><label>Optional Secondary Alias CIDR on eth0 (leave blank for none)</label><input id="inAlias" placeholder="e.g. secondary management alias/24"></div>
          <div class="field"><label>WAN Coordinator Endpoint (host:port for STUN / NAT Hole-Punch)</label><input id="inCoord" placeholder="host:51880"></div>
          <div class="field"><label>Rollback Safety Timer (seconds, default 60)</label><input id="inRbSec" type="number" value="60"></div>
          <button class="btn primary" onclick="applyNetwork()">Apply Transactional Network Config</button>
          <details style="margin-top:10px;border:1px solid var(--border);border-radius:5px;padding:7px;background:#0a0e16">
            <summary style="cursor:pointer;color:var(--amber);font-size:11px;font-weight:700">HiL NetEm Test Bench (Admin, auto-cleared on ON AIR)</summary>
            <div style="display:grid;grid-template-columns:1fr 1fr 1fr;gap:6px;margin-top:7px">
              <div class="field"><label>Loss %</label><input id="neLoss" type="number" min="0" max="50" value="5"></div>
              <div class="field"><label>Delay ms</label><input id="neDelay" type="number" min="0" max="500" value="0"></div>
              <div class="field"><label>Max Sec</label><input id="neDur" type="number" min="1" max="120" value="30"></div>
            </div>
            <div style="display:flex;gap:6px">
              <button class="btn warn" onclick="applyNetem(false)">Apply NetEm</button>
              <button class="btn" onclick="applyNetem(true)">Clear NetEm</button>
            </div>
            <div id="neMsg" style="margin-top:5px;font-family:Consolas,monospace;font-size:11px;color:var(--muted)"></div>
          </details>
        </div>
      </div>
    </div>

    <div class="pane" id="pane1">
      <div class="grid2">
        <div>
          <div class="card-title"><span>Talent IEM Personal Monitor Bus Control (Aux 1..16)</span></div>
          <div class="field"><label>Target Aux Bus (1..16)</label><input id="inAuxBus" type="number" min="1" max="16" value="3"></div>
          <div class="field"><label>Aux Master Trim (0.1 dB units, e.g. -30 = -3.0 dB)</label><input id="inAuxGain" type="number" min="-600" max="120" value="0"></div>
          <button class="btn ok" onclick="setAuxGain()">Update Aux Monitor Mix</button>
          <div id="auxResp" style="margin-top:8px;font-family:Consolas,monospace;font-size:11px;color:var(--cyan)"></div>
        </div>
        <div>
          <div class="card-title"><span>Issue Signed RBAC Bearer Token (Admin Only)</span></div>
          <div class="field"><label>Role</label>
            <select id="issRole"><option>Talent</option><option>Observer</option><option>Engineer</option><option>Admin</option></select>
          </div>
          <div class="field"><label>Bound Aux Bus ID (1..16 for Talent)</label><input id="issAux" type="number" min="0" max="16" value="3"></div>
          <div class="field"><label>Label</label><input id="issLabel" value="talent_iem_3"></div>
          <button class="btn primary" onclick="issueToken()">Generate Signed Token</button>
          <div id="issOut" style="margin-top:8px;word-break:break-all;font-family:Consolas,monospace;font-size:11px;color:var(--green)"></div>
        </div>
      </div>
    </div>

    <div class="pane" id="pane2">
      <div class="grid2">
        <div>
          <div class="card-title"><span>GitHub Cloud Update &amp; Live-ISO / USB Upgrade</span></div>
          <div style="background:#0c1422;border:1px solid #243855;border-radius:6px;padding:8px;margin-bottom:8px;font-size:11px;font-family:Consolas,monospace">
            <div>Current: <b id="ghCurVer">-</b> | Latest GitHub: <b id="ghLatVer">-</b></div>
            <div style="color:var(--cyan);margin-top:4px">Power Button (PWR_SW): <b>2x = Safe Off | 3x = USB/ISO/GitHub Update | 4x+1s = Factory Reset</b></div>
            <div id="pwrBtnStat" style="color:var(--muted);margin-top:2px">State: checking...</div>
          </div>
          <div style="display:flex;gap:8px;flex-wrap:wrap;margin-bottom:10px">
            <button class="btn primary" onclick="checkGithubRelease()">Check GitHub Release</button>
            <button class="btn ok" onclick="downloadInstallGithub()">Download &amp; Install from GitHub</button>
            <button class="btn" onclick="runSmartUpdate()">Scan USB (.ota / .iso) + GitHub</button>
            <label style="display:flex;align-items:center;gap:6px;font-size:11px;color:var(--muted)"><input type="checkbox" id="autoChkGh" checked onchange="setAutoCheckGh(this.checked)"> Auto-check GitHub</label>
          </div>
          <div id="osUpdBanner" style="display:none;background:#0e2a1f;border:1px solid var(--green);border-radius:6px;padding:8px 10px;margin-bottom:10px;font-size:12px;align-items:center;justify-content:space-between;gap:8px">
            <span id="osUpdBannerTxt">ChronoOS update available</span>
            <span style="display:flex;gap:6px">
              <button class="btn ok" onclick="downloadInstallGithub()">Update A/B Now</button>
              <button class="btn" onclick="updPref('dismiss_later')">Later</button>
              <button class="btn" onclick="updPref('skip_version')">Skip Version</button>
            </span>
          </div>
          <div class="card-title"><span>Local Signed Capsule (.ota) or Live-ISO (.iso) Upload</span></div>
          <div class="field"><label>Select Signed .ota or .iso Image</label><input type="file" id="otaFile" accept=".ota,.iso"></div>
          <div style="display:flex;gap:8px;margin-top:8px">
            <button class="btn primary" onclick="uploadOta(false)">Verify &amp; Flash Standby Slot</button>
            <button class="btn danger" onclick="activateStandby()">Arm Standby Slot &amp; Reboot</button>
          </div>
          <div class="prog-bg"><div class="prog-fg" id="otaProg"></div></div>
          <div id="otaMsg" style="margin-top:6px;font-family:Consolas,monospace;font-size:11px"></div>
        </div>
        <div>
          <div class="card-title"><span>Phase-3 Ecosystem Bundle Staging (/var/rec/staging/)</span></div>
          <div class="field"><label>Upload .bundle / Archive (Streaming SHA-256)</label><input type="file" id="stgFile"></div>
          <button class="btn ok" onclick="uploadStaging()">Stream Upload to XFS Staging</button>
          <div class="prog-bg"><div class="prog-fg" id="stgProg"></div></div>
          <div id="stgMsg" style="margin-top:6px;font-family:Consolas,monospace;font-size:11px"></div>
        </div>
      </div>
    </div>

    <div class="pane" id="pane3">
      <div class="card-title">
        <span>Stage FOH 0-ms MixRack, Tandem Digital Split &amp; ulac256.wasm Remote PFL</span>
        <span id="audStat">DSP: 0ms Lookahead | REC: ARMED (30s Pre-Roll) | Split Rev: 0</span>
      </div>
      <div id="tieLineBox" style="background:#101a2a;border:1px solid #264060;padding:6px 10px;border-radius:6px;margin-bottom:8px;font-family:Consolas,monospace;font-size:11px;color:var(--cyan)">
        Tie-Line (Stage &harr; Studio): Ready
      </div>
      <div style="background:var(--bg-card,#262626);border:1px solid var(--border);border-radius:10px;padding:10px 12px;margin-bottom:10px;font-size:11px">
        <div style="display:flex;justify-content:space-between;align-items:center;flex-wrap:wrap;gap:6px">
          <b>LAN Audio Fabric &mdash; VB-Grid Multi-Slot Matrix (v1.8.0)</b>
          <div style="display:flex;gap:5px;flex-wrap:wrap;align-items:center">
            <button class="btn" onclick="vbSceneAction('A',event)">Scene A</button>
            <button class="btn" onclick="vbSceneAction('B',event)">Scene B</button>
            <button class="btn" onclick="vbSceneAction('C',event)">Scene C</button>
            <button class="btn" onclick="vbSceneAction('D',event)">Scene D</button>
            <button class="btn" id="vbSaveArmBtn" onclick="vbToggleSaveArm()">Save</button>
            <button class="btn primary" id="vbLoopGuardBtn" onclick="vbToggleLoopGuard()">LoopGuard: ON</button>
            <button class="btn" onclick="vbExpandAll(false)">+All</button>
            <button class="btn" onclick="vbExpandAll(true)">-All</button>
            <button class="btn" onclick="refreshFabric()">Refresh LAN</button>
          </div>
        </div>
        <div id="fabricTopo" style="font-family:Consolas,monospace;color:var(--muted);margin-top:6px">Click Refresh LAN to view all PCs, physical cards &amp; virtual buses.</div>
        <div id="vbGridWrap" style="margin-top:8px;overflow:auto;max-height:240px"></div>
        <div id="vbGridMsg" style="margin-top:4px;font-family:Consolas,monospace;color:var(--cyan)"></div>
      </div>
      <canvas id="meterCanvas" width="1200" height="110"></canvas>
      <div class="grid2" style="margin-top:10px">
        <div style="background:#0c111a;border:1px solid var(--border);border-radius:6px;padding:10px">
          <div class="card-title"><span>Channel Strip, Digital Split Tap &amp; Studio Auto-Trim</span></div>
          <div style="display:grid;grid-template-columns:1fr 1fr;gap:8px">
            <div class="field"><label>Channel (0..63)</label><input id="stCh" type="number" min="0" max="63" value="0"></div>
            <div class="field"><label>Split Tap Point</label>
              <select id="stTap" onchange="setSplitTap()">
                <option value="0">TAP_PRE_DSP (Bit-Exact L0)</option>
                <option value="1">TAP_POST_CLEAN (HPF + De-Hum)</option>
              </select>
            </div>
            <div class="field"><label>Stage Preamp (0.1 dB): <b id="preAutoComp" style="color:var(--green)">Studio Comp: 0.0 dB</b></label>
              <input id="stPreamp" type="range" min="-120" max="360" value="0" oninput="onPreampSlide()">
            </div>
            <div class="field"><label>Stage Fader (0.1 dB)</label>
              <input id="stFader" type="range" min="-600" max="120" value="0" oninput="applyStageFader()">
            </div>
          </div>
          <div style="display:flex;gap:6px;flex-wrap:wrap;margin-top:6px">
            <button class="btn primary" onclick="applyEqBoost()">8-Band ZDF EQ (+6dB @ 1k)</button>
            <button class="btn warn" onclick="killFeedback()">1-Click Kill Feedback</button>
            <button class="btn" onclick="toggleHotSpare()">Hot-Spare A/B</button>
            <button class="btn ok" onclick="recAction('start')">REC RF64 (30s Pre-Roll)</button>
            <button class="btn danger" onclick="recAction('stop')">STOP REC</button>
          </div>
          <div id="stageMsg" style="margin-top:6px;font-family:Consolas,monospace;font-size:11px;color:var(--muted)"></div>
        </div>
        <div style="background:#0c111a;border:1px solid var(--border);border-radius:6px;padding:10px">
          <div class="card-title"><span>Browser Remote Cue / PFL (ulac256.wasm SIMD128)</span><span id="pflKbps">0 kbps</span></div>
          <div style="display:grid;grid-template-columns:1fr 1fr 1fr;gap:8px">
            <div class="field"><label>Source</label>
              <select id="pflSrcType">
                <option value="1">Stage Main PA</option>
                <option value="0">Channel (0..255)</option>
                <option value="2">Aux IEM (1..16)</option>
                <option value="3">Engineer Cue</option>
              </select>
            </div>
            <div class="field"><label>Index</label><input id="inPflCh" type="number" min="0" max="255" value="0"></div>
            <div class="field"><label>WAN Profile</label>
              <select id="pflProf">
                <option value="0">L0 Lossless (LAN)</option>
                <option value="2" selected>L2 Clean (~190k)</option>
                <option value="3">L3 Mobile (~100k)</option>
              </select>
            </div>
          </div>
          <div style="display:flex;gap:8px;margin-top:8px">
            <button class="btn primary" onclick="selectPfl()">Apply Route</button>
            <button class="btn ok" id="btnPflListen" onclick="toggleWasmPfl()">Listen Remote PFL (WASM)</button>
          </div>
          <div id="pflMsg" style="margin-top:6px;font-family:Consolas,monospace;font-size:11px;color:var(--cyan)">ulac256.wasm embedded (0 CDN). Click Listen to start AudioWorklet.</div>
        </div>
      </div>
      <div id="talentIemPane" style="display:none;margin-top:12px;background:#0a1622;border:2px solid var(--cyan);border-radius:10px;padding:14px">
        <div class="card-title"><span id="talentTitle" style="color:var(--cyan);font-size:15px">Musician Personal IEM Mixer</span></div>
        <div id="talentFaders" style="display:grid;grid-template-columns:repeat(auto-fit,minmax(130px,1fr));gap:10px"></div>
      </div>
    </div>

    <div class="pane" id="pane4">
      <div class="grid2">
        <div style="background:#0c111a;border:1px solid var(--border);border-radius:6px;padding:10px">
          <div class="card-title"><span>512x512 RCU Matrix, SMPTE 2022-7 &amp; Engineer Tie-Line</span></div>
          <div style="display:grid;grid-template-columns:1fr 1fr 1fr;gap:6px">
            <div class="field"><label>Dst (0..511)</label><input id="mxDst" type="number" min="0" max="511" value="0"></div>
            <div class="field"><label>Src (0..511)</label><input id="mxSrc" type="number" min="0" max="511" value="0"></div>
            <div class="field"><label>Gain (0.1dB)</label><input id="mxGain" type="number" min="-900" max="120" value="0"></div>
          </div>
          <div style="display:flex;gap:6px;flex-wrap:wrap">
            <button class="btn primary" onclick="setMatrixRoute()">Set RCU Crosspoint</button>
            <button class="btn ok" onclick="toggleTieLine(1)">Talk to Stage (-20dB Cue Dim)</button>
            <button class="btn" onclick="toggleTieLine(0)">Release Tie-Line</button>
          </div>
          <div id="mxMsg" style="margin-top:6px;font-family:Consolas,monospace;font-size:11px;color:var(--cyan)">SMPTE 2022-7 &amp; 16x ULAC-IEM Mobile Streams ready.</div>
        </div>
        <div style="background:#0c111a;border:1px solid var(--border);border-radius:6px;padding:10px">
          <div class="card-title"><span>64 Concert Scenes (Morph + Recall Safe) &amp; RF64 Vault (25 MiB/s)</span></div>
          <div style="display:grid;grid-template-columns:1fr 1fr 1fr;gap:6px">
            <div class="field"><label>Scene (0..63)</label><input id="scSlot" type="number" min="0" max="63" value="0"></div>
            <div class="field"><label>Morph ms</label><input id="scMorph" type="number" min="0" max="5000" value="500"></div>
            <div class="field"><label>Recall Safe Ch</label><input id="scSafeCh" type="number" min="0" max="255" value="0"></div>
          </div>
          <div style="display:flex;gap:6px;flex-wrap:wrap">
            <button class="btn primary" onclick="sceneSave()">Save Scene</button>
            <button class="btn ok" onclick="sceneRecall()">Recall + Morph</button>
            <button class="btn" onclick="setRecallSafe(1)">Set Recall Safe</button>
            <button class="btn" onclick="refreshVault()">List RF64 Vault</button>
          </div>
          <div id="vaultBox" style="margin-top:6px;font-family:Consolas,monospace;font-size:11px;color:var(--green)"></div>
        </div>
      </div>
    </div>

    <div class="pane" id="pane5">
      <div class="grid2">
        <div>
          <div class="card-title"><span>Users &amp; Pending Role Requests</span><button class="btn" onclick="refreshUsers()">Refresh</button></div>
          <div id="usersList" class="logbox" style="max-height:240px"></div>
        </div>
        <div>
          <div class="card-title"><span>Create User Directly (Admin / OwnerAdmin)</span></div>
          <div class="field"><label>Username</label><input id="cuName" placeholder="username"></div>
          <div class="field"><label>Password</label><input id="cuPass" type="password"></div>
          <div style="display:grid;grid-template-columns:1fr 1fr;gap:6px">
            <div class="field"><label>Role</label><select id="cuRole"><option>Engineer</option><option>Talent</option><option>Observer</option><option>Admin</option></select></div>
            <div class="field"><label>Aux Bus (Talent)</label><input id="cuAux" type="number" min="1" max="16" value="1"></div>
          </div>
          <button class="btn ok" onclick="createUser()">Create User</button>
          <div id="cuMsg" style="margin-top:6px;font-family:Consolas,monospace;font-size:11px;color:var(--cyan)"></div>
        </div>
      </div>
    </div>

    <div class="pane" id="pane6">
      <div class="card-title">
        <span>Hot-Plug USB / PCIe Audio Interfaces (2..64 ch, Q24 SIMD ASRC) &amp; Auto-Air Policy</span>
        <div style="display:flex;gap:6px;align-items:center">
          <select id="hpPolicy" onchange="setHotplugPolicy()" style="background:#080b11;border:1px solid var(--border);color:var(--txt);padding:4px 8px;border-radius:4px">
            <option value="0">Smart Stage (Default)</option>
            <option value="1">Full Auto-Air</option>
            <option value="2">Manual Quarantine</option>
          </select>
          <button class="btn" onclick="refreshDevices()">Refresh</button>
        </div>
      </div>
      <div id="devList" class="logbox" style="max-height:240px"></div>
    </div>

    <div class="pane" id="pane7">
      <div class="card-title">
        <span>RawMIDI (16 Ports), Bidirectional LAN MIDI Hub (LVSP 0x8) &amp; 256-Voice ECC Synth</span>
        <div style="display:flex;gap:6px">
          <button class="btn danger" onclick="midiPanic()">MIDI PANIC</button>
          <button class="btn" onclick="midiLearn(1,0)">MIDI Learn (Ch1 Fader)</button>
          <button class="btn" onclick="refreshMidi()">Refresh</button>
        </div>
      </div>
      <div class="grid2">
        <div>
          <div id="midiSummary" class="logbox" style="max-height:130px;margin-bottom:8px"></div>
          <div style="display:flex;gap:6px;margin-bottom:8px;flex-wrap:wrap">
            <button class="btn primary" onclick="toggleLanMcast(1)">Multicast ON (239.255.50.215:50215)</button>
            <button class="btn" onclick="toggleLanMcast(0)">Multicast OFF</button>
            <input id="lanPeerIp" placeholder="Peer IP" style="width:120px;background:#080b11;border:1px solid var(--border);color:var(--txt);padding:4px">
            <button class="btn ok" onclick="addLanPeer()">Add Unicast Peer</button>
          </div>
          <div id="midiPeers" class="logbox" style="max-height:110px"></div>
        </div>
        <div>
          <div style="display:flex;gap:6px;margin-bottom:8px;align-items:center">
            <label style="font-size:11px">Stage Click BPM:</label>
            <input id="clkBpm" type="number" value="120" style="width:64px;background:#080b11;border:1px solid var(--border);color:var(--txt);padding:4px">
            <button class="btn ok" onclick="setClick(1)">Click ON</button>
            <button class="btn" onclick="setClick(0)">Click OFF</button>
          </div>
          <div id="midiInstBox" class="logbox" style="max-height:110px;margin-bottom:8px"></div>
          <div id="usbOutBox" class="logbox" style="max-height:110px"></div>
        </div>
      </div>
    </div>

    <div class="pane" id="pane8">
      <div class="card-title">
        <span>Multitrack Browser Upload &amp; Hard-RT Virtual Soundcheck (XFS Linear / ECC RAM)</span>
        <span id="mtBadge" class="pill">STOPPED | OFF</span>
      </div>
      <div class="grid2">
        <div style="background:#0c111a;border:1px solid var(--border);border-radius:6px;padding:10px">
          <div class="card-title"><span>1. Upload Stems (.wav / .rf64 / .tar) or Generate Demo Band</span></div>
          <div id="mtDrop" style="border:2px dashed var(--cyan);border-radius:6px;padding:12px;text-align:center;background:#08101c;margin-bottom:8px;cursor:pointer"
               ondragover="event.preventDefault()" ondrop="mtOnDrop(event)">
            <div style="color:var(--cyan);font-weight:700">Drag &amp; Drop WAV/RF64 Stems, Folder or .tar Here</div>
            <div style="display:flex;gap:6px;justify-content:center;margin-top:8px;flex-wrap:wrap">
              <input id="mtTitle" placeholder="Session Title (optional)" style="width:170px;background:#070a0f;border:1px solid var(--border);color:var(--txt);padding:4px 7px;border-radius:4px">
              <input id="mtFiles" type="file" multiple accept=".wav,.rf64,.bw64,.tar" style="display:none" onchange="mtUploadFiles(this.files)">
              <input id="mtDir" type="file" webkitdirectory multiple style="display:none" onchange="mtUploadFiles(this.files)">
              <button class="btn primary" onclick="document.getElementById('mtFiles').click()">Select Files</button>
              <button class="btn" onclick="document.getElementById('mtDir').click()">Select Folder</button>
            </div>
          </div>
          <div style="display:flex;gap:6px;flex-wrap:wrap;margin-bottom:8px">
            <button class="btn ok" onclick="mtGenDemo(32)">Generate 32-ch Demo Band</button>
            <button class="btn ok" onclick="mtGenDemo(64)">Generate 64-ch Demo Band</button>
            <button class="btn" onclick="mtImportVault()">Import from RF64 Vault</button>
            <button class="btn" onclick="refreshMt()">Refresh</button>
          </div>
          <div class="prog-bg"><div class="prog-fg" id="mtProg"></div></div>
          <div id="mtUpMsg" style="margin-top:5px;font-family:Consolas,monospace;font-size:11px;color:var(--cyan)">Ready (2 MiB chunked XFS upload, auto PolyphaseAsrc 44.1/88.2/96 -> 48 kHz).</div>
          <div class="card-title" style="margin-top:10px"><span>Server Multitrack Sessions</span></div>
          <div id="mtSessions" class="logbox" style="max-height:145px"></div>
        </div>

        <div style="background:#0c111a;border:1px solid var(--border);border-radius:6px;padding:10px">
          <div class="card-title"><span>2. Clickless Transport, Mode &amp; DAW Quick Guide</span><span id="mtTime" style="font-family:Consolas,monospace">00:00 / 00:00</span></div>
          <div id="mtSeekBar" onclick="mtSeekClick(event)" style="height:14px;background:#070a0f;border:1px solid var(--border);border-radius:4px;cursor:pointer;position:relative;overflow:hidden;margin-bottom:8px">
            <div id="mtSeekFill" style="height:100%;width:0%;background:linear-gradient(90deg,var(--cyan),var(--green))"></div>
          </div>
          <div style="display:flex;gap:6px;flex-wrap:wrap;margin-bottom:8px;align-items:center">
            <button class="btn ok" onclick="mtCmd({action:'play'})">PLAY</button>
            <button class="btn warn" onclick="mtCmd({action:'pause'})">PAUSE</button>
            <button class="btn danger" onclick="mtCmd({action:'stop'})">STOP</button>
            <button class="btn" onclick="mtToggleLoop()">A-B / LOOP</button>
            <select id="mtModeSel" onchange="mtSetMode()" style="background:#080b11;border:1px solid var(--border);color:var(--txt);padding:5px;border-radius:4px">
              <option value="1">Virtual Soundcheck (Stage Ch 1..N)</option>
              <option value="2">Direct LAN Split (No Stage Override)</option>
              <option value="0">Bypass / OFF</option>
            </select>
            <label style="font-size:11px;display:flex;align-items:center;gap:4px">
              <input id="mtPinChk" type="checkbox" onchange="mtSetMode()"> Pin ECC RAM
            </label>
          </div>
          <div style="background:#08101c;border:1px solid #1e3350;border-radius:5px;padding:7px;font-size:11px;color:var(--muted);margin-bottom:8px">
            <b style="color:var(--cyan)">DAW Connect (REAPER / Cubase / Ableton / Logic):</b>
            1) Open <b>CrossLinkStudio</b> &rarr; select Xeon Stagebox (:50300).
            2) In DAW Audio Device select <b>CrossLink ASIO (ULAC-256)</b> (Windows) or <b>CrossLinkAudio</b> (macOS).
            3) Track names sync automatically via <b>CSPL2</b>!
          </div>
          <div id="mtMeters" style="display:grid;grid-template-columns:repeat(auto-fill,minmax(122px,1fr));gap:4px;max-height:175px;overflow-y:auto"></div>
        </div>
      </div>
    </div>
  </div>

  <div class="card">
    <div class="card-title"><span>Lock-Free Audit & Security Event Ring (Latest Events)</span><button class="btn" onclick="refreshEvents()">Refresh</button></div>
    <div class="logbox" id="evtBox"></div>
  </div>
</div>

<script>
let token = sessionStorage.getItem('chrono_tok') || '';
if (token) document.getElementById('tokInput').value = token;
let ws = null, frames = 0, lastFpsTs = performance.now(), curOnAir = 0, lastTelem = null;

function hdrs(extra){
  const h = Object.assign({}, extra || {});
  if (token) h['Authorization'] = 'Bearer ' + token;
  return h;
}
function showTab(idx){
  document.querySelectorAll('.tab').forEach((t,i)=>t.classList.toggle('active',i===idx));
  document.querySelectorAll('.pane').forEach((p,i)=>p.classList.toggle('active',i===idx));
}
function applyToken(){
  token = document.getElementById('tokInput').value.trim();
  sessionStorage.setItem('chrono_tok', token);
  connectWs();
  refreshEvents();
}
async function apiPost(url, obj){
  const r = await fetch(url, {method:'POST', headers:hdrs({'Content-Type':'application/json'}), body:JSON.stringify(obj||{})});
  const txt = await r.text();
  let j = {};
  try { j = JSON.parse(txt); } catch(_){ j = {raw:txt}; }
  return {status:r.status, data:j};
}
function renderTelem(d){
  lastTelem = d;
  document.getElementById('hudHost').textContent = (d.hostname||'chrono-os').toUpperCase();
  document.getElementById('hudVer').textContent = 'v' + (d.os_version||'0.2.0');
  const rb = d.last_rollback_from ? (' [RB<-' + d.last_rollback_from + ']') : '';
  document.getElementById('hudSlot').textContent = 'SLOT ' + d.active_slot + (d.boot_ok?' (OK)':' (TRIAL)') + rb;
  const reqB = document.getElementById('hudReqBadge');
  if (reqB) {
    const pc = d.pending_requests || 0;
    reqB.style.display = pc > 0 ? 'inline-block' : 'none';
    reqB.textContent = '+' + pc + ' Requests';
  }
  document.getElementById('hudWdt').textContent = 'iTCO_wdt: ' + (d.wdt_active ? (d.wdt_timeout_sec+'s OK') : 'OFF');
  document.getElementById('hudEcc').textContent = 'ECC ' + d.ecc_mode + ' (' + d.ecc_ce + '/' + d.ecc_ue + ')';
  document.getElementById('hudEcc').className = 'pill ' + (d.ecc_ue>0 ? 'bad' : 'ok');
  const wgEl = document.getElementById('hudWg');
  wgEl.textContent = 'WG0: ' + (d.wg_up ? d.wg_overlay_ip : 'DOWN') + (d.wan_route===1?' [USB-WAN]':' [LAN]');
  wgEl.className = 'pill ' + (d.wg_up ? 'ok' : 'warn');
  const gib = (d.rec_free_bytes / (1024*1024*1024)).toFixed(1);
  const hrs = (d.rec_rf64_mins / 60).toFixed(1);
  document.getElementById('hudRec').textContent = '/var/rec: ' + gib + ' GiB (' + hrs + 'h 260ch)';
  curOnAir = d.on_air_locked ? 1 : 0;
  const oa = document.getElementById('btnOnAir');
  oa.textContent = curOnAir ? 'ON AIR: LOCKED' : 'ON AIR: OFF';
  oa.className = 'onair-btn ' + (curOnAir ? 'locked' : 'unlocked');
  document.getElementById('pkgTemp').textContent = 'Pkg: ' + (d.pkg_temp_mc/1000).toFixed(1) + ' °C | NVMe: ' + (d.nvme_temp_mc/1000).toFixed(1) + ' °C | Uptime: ' + d.uptime_sec + 's';

  const tb = document.getElementById('txBanner');
  if (d.net_tx_pending) {
    tb.classList.add('active');
    document.getElementById('txSec').textContent = d.net_tx_seconds_left;
    document.getElementById('txId').textContent = d.net_tx_id;
  } else {
    tb.classList.remove('active');
  }

  const buckets = [[],[],[],[]];
  (d.cores||[]).forEach(c => {
    const pct = (c.usage_permille/10).toFixed(1);
    const tc = (c.temp_mc/1000).toFixed(0);
    const jmax = (c.jitter_max_ns/1000).toFixed(2);
    const html = `<div class="core"><div class="core-top"><span>CPU${c.id}</span><span>${pct}%</span></div>`+
      `<div class="bar-bg"><div class="bar-fg" style="width:${Math.min(100,pct)}%"></div></div>`+
      `<div class="core-sub"><span>${c.mhz}MHz ${tc}°C</span><span>${c.jitter_max_ns>0?(jmax+'µs'):'-'}</span></div></div>`;
    buckets[c.plane||0].push(html);
  });
  for(let z=0;z<4;z++) document.getElementById('zone'+z).innerHTML = buckets[z].join('');

  document.getElementById('netKv').innerHTML =
    `<div>eth0 Link / IPv4</div><div>${d.eth0_up?'UP':'DOWN'} ${d.eth0_speed}Mbps | ${d.eth0_ipv4} (MTU ${d.eth0_mtu})</div>`+
    `<div>eth0 RX / TX</div><div>${(d.eth0_rx/1048576).toFixed(1)} MiB / ${(d.eth0_tx/1048576).toFixed(1)} MiB</div>`+
    `<div>WireGuard wg0</div><div>${d.wg_up?'UP':'DOWN'} ${d.wg_overlay_ip} (UDP :${d.wg_port})</div>`+
    `<div>WG Public Key</div><div style="word-break:break-all">${d.wg_pubkey||'-'}</div>`+
    `<div>WG Peer / Handshake</div><div>${d.wg_endpoint||'none'} | age: ${d.wg_hs_age>=0?(d.wg_hs_age+'s'):'never'}</div>`+
    `<div>NAT / Multi-WAN</div><div>NAT=${d.nat_state} (${d.coord_ep||'-'}) | Backup=${d.backup_iface||'none'} | Rollbacks=${d.net_rollbacks}</div>`;

  drawMeters(d);
}
function drawMeters(d){
  const cv = document.getElementById('meterCanvas');
  if(!cv) return;
  const ctx = cv.getContext('2d');
  const w = cv.width, h = cv.height;
  ctx.clearRect(0,0,w,h);
  const peaks = d.peaks64 || [];
  const n = 64, bw = w / n;
  for(let i=0;i<n;i++){
    const db = (peaks[i] !== undefined ? peaks[i]/10.0 : -90.0);
    const norm = Math.max(0, Math.min(1, (db + 72)/72));
    const bh = norm * (h - 16);
    ctx.fillStyle = db > -3 ? '#ff1744' : (db > -12 ? '#ffab00' : '#00e676');
    ctx.fillRect(i*bw + 2, h - 14 - bh, Math.max(2, bw - 4), bh);
    if(i % 4 === 0){
      ctx.fillStyle = '#6f829e';
      ctx.font = '10px Consolas';
      ctx.fillText(String(i+1), i*bw + 2, h - 3);
    }
  }
}
function connectWs(){
  if (ws) { try{ws.close();}catch(_){} }
  const proto = location.protocol === 'https:' ? 'wss:' : 'ws:';
  const q = token ? ('?token=' + encodeURIComponent(token)) : '';
  ws = new WebSocket(proto + '//' + location.host + '/ws/telemetry' + q);
  ws.onopen = () => { document.getElementById('wsDot').style.background = '#00e676'; };
  ws.onclose = () => {
    document.getElementById('wsDot').style.background = '#ff1744';
    setTimeout(connectWs, 1500);
  };
  ws.onmessage = (ev) => {
    frames++;
    const now = performance.now();
    if (now - lastFpsTs >= 1000) {
      document.getElementById('wsFps').textContent = 'WS: ' + frames + ' fps';
      frames = 0; lastFpsTs = now;
    }
    try {
      const m = JSON.parse(ev.data);
      if (m.role) {
        document.getElementById('authRole').textContent = 'ROLE: ' + m.role + (m.aux_bus ? (' (Aux '+m.aux_bus+')') : '');
        if (m.role === 'Talent' && m.aux_bus > 0) initTalentIemView(m.aux_bus);
      }
      if (m.telemetry) renderTelem(m.telemetry);
    } catch(_){}
  };
}
async function toggleOnAir(){
  const r = await apiPost('/api/v1/audio/on_air', {locked: curOnAir ? 0 : 1});
  if (r.status !== 200) alert('ON AIR toggle rejected (' + r.status + '): ' + JSON.stringify(r.data));
  refreshEvents();
}
async function applyNetem(clear){
  const body = clear ? {iface:'eth0',loss_pct:0,delay_ms:0,duration_sec:1} : {
    iface:'eth0', loss_pct:parseInt(document.getElementById('neLoss').value,10)||0,
    delay_ms:parseInt(document.getElementById('neDelay').value,10)||0,
    duration_sec:parseInt(document.getElementById('neDur').value,10)||30
  };
  const r = await apiPost('/api/v1/devtools/netem', body);
  document.getElementById('neMsg').textContent = 'HTTP ' + r.status + ': ' + JSON.stringify(r.data);
  refreshEvents();
}
async function setMatrixRoute(){
  const r = await apiPost('/api/v1/audio/matrix', {
    dst:parseInt(document.getElementById('mxDst').value,10)||0,
    src:parseInt(document.getElementById('mxSrc').value,10)||0,
    gain_x10:parseInt(document.getElementById('mxGain').value,10)||0
  });
  document.getElementById('mxMsg').textContent = 'Matrix HTTP ' + r.status + ': ' + JSON.stringify(r.data);
}
async function toggleTieLine(act){
  const r = await apiPost('/api/v1/audio/tie_line', {dir:1, active:act});
  document.getElementById('mxMsg').textContent = 'Tie-Line HTTP ' + r.status + ': ' + JSON.stringify(r.data);
}
async function sceneSave(){
  const s = parseInt(document.getElementById('scSlot').value,10)||0;
  const r = await apiPost('/api/v1/audio/scene/save', {slot:s});
  document.getElementById('vaultBox').textContent = 'Scene Save ' + s + ': ' + JSON.stringify(r.data);
}
async function sceneRecall(){
  const s = parseInt(document.getElementById('scSlot').value,10)||0;
  const m = parseInt(document.getElementById('scMorph').value,10)||0;
  const r = await apiPost('/api/v1/audio/scene/recall', {slot:s, morph_ms:m});
  document.getElementById('vaultBox').textContent = 'Scene Recall ' + s + ' (' + m + 'ms): ' + JSON.stringify(r.data);
}
async function setRecallSafe(sf){
  const ch = parseInt(document.getElementById('scSafeCh').value,10)||0;
  const r = await apiPost('/api/v1/audio/recall_safe', {ch:ch, safe:sf});
  document.getElementById('vaultBox').textContent = 'RecallSafe ch' + ch + ': ' + JSON.stringify(r.data);
}
async function refreshVault(){
  const r = await fetch('/api/v1/rec/list', {headers:hdrs()});
  const j = await r.json();
  document.getElementById('vaultBox').textContent = 'RF64 Vault (' + (j.throttle_mib_s||25) + ' MiB/s CPU11): ' +
    (j.files||[]).map(f => f.name + ' (' + (f.bytes/1048576).toFixed(1) + ' MiB)').join(', ');
}
function openAuthModal(){ document.getElementById('authModal').style.display='flex'; }
function closeAuthModal(){ document.getElementById('authModal').style.display='none'; }
function setAuthMode(m){
  document.getElementById('authLoginBox').style.display = m===0?'block':'none';
  document.getElementById('authReqBox').style.display = m===1?'block':'none';
}
let pendTimer = null;
async function doLogin(){
  const r = await apiPost('/api/v1/auth/login', {username:document.getElementById('lgUser').value.trim(), password:document.getElementById('lgPass').value});
  if (r.status === 200 && r.data.token) {
    token = r.data.token; sessionStorage.setItem('chrono_tok', token);
    document.getElementById('tokInput').value = token;
    if (r.data.status === 'PENDING') { startPendingPoll(); return; }
    closeAuthModal(); connectWs(); refreshEvents();
    if (r.data.suggest_credential_change) document.getElementById('firstLoginModal').style.display='flex';
  } else {
    document.getElementById('authMsg').textContent = 'Login failed (' + r.status + '): ' + JSON.stringify(r.data);
  }
}
async function doRequestRole(){
  const r = await apiPost('/api/v1/auth/request-role', {
    username:document.getElementById('rqUser').value.trim(), password:document.getElementById('rqPass').value,
    requested_role:document.getElementById('rqRole').value, aux_bus:parseInt(document.getElementById('rqAux').value,10)||1,
    note:document.getElementById('rqNote').value.trim()
  });
  if (r.status === 200 && r.data.token) {
    token = r.data.token; sessionStorage.setItem('chrono_tok', token);
    startPendingPoll();
  } else {
    document.getElementById('authMsg').textContent = 'Request failed: ' + JSON.stringify(r.data);
  }
}
function startPendingPoll(){
  document.getElementById('authPendingBox').style.display = 'block';
  if (pendTimer) clearInterval(pendTimer);
  pendTimer = setInterval(async () => {
    const r = await fetch('/api/v1/auth/status', {headers:hdrs()});
    if (r.status === 200) {
      const j = await r.json();
      if (j.status === 'ACTIVE' && j.token) {
        clearInterval(pendTimer); pendTimer = null;
        token = j.token; sessionStorage.setItem('chrono_tok', token);
        document.getElementById('tokInput').value = token;
        document.getElementById('authPendingBox').style.display = 'none';
        closeAuthModal(); connectWs(); refreshEvents();
      }
    }
  }, 2000);
}
async function doChangeCreds(){
  const r = await apiPost('/api/v1/auth/change-credentials', {
    new_username:document.getElementById('chUser').value.trim(), new_password:document.getElementById('chPass').value
  });
  if (r.status === 200 && r.data.token) {
    token = r.data.token; sessionStorage.setItem('chrono_tok', token);
    document.getElementById('tokInput').value = token;
    document.getElementById('firstLoginModal').style.display='none';
    connectWs();
  } else {
    document.getElementById('chMsg').textContent = JSON.stringify(r.data);
  }
}
async function doDismissPrompt(){
  await apiPost('/api/v1/auth/dismiss-prompt', {});
  document.getElementById('firstLoginModal').style.display='none';
}
async function refreshUsers(){
  const r = await fetch('/api/v1/users/list', {headers:hdrs()});
  if (r.status !== 200) { document.getElementById('usersList').textContent = 'Admin required (' + r.status + ')'; return; }
  const j = await r.json();
  document.getElementById('usersList').innerHTML = (j.users||[]).map(u => {
    const acts = u.status === 'PENDING'
      ? `<button class="btn ok" onclick="approveUser('${u.username}')">Approve</button> <button class="btn danger" onclick="rejectUser('${u.username}')">Reject</button>`
      : (u.is_owner ? '<span style="color:var(--amber)">[OWNER]</span>' : `<button class="btn danger" onclick="deleteUser('${u.username}')">Delete</button>`);
    return `<div class="logline"><b>${u.username}</b> | ${u.role}${u.aux_bus?(' Aux'+u.aux_bus):''} | ${u.status} ${u.note?('('+u.note+')'):''} ${acts}</div>`;
  }).join('');
}
async function createUser(){
  const r = await apiPost('/api/v1/users/create', {
    username:document.getElementById('cuName').value.trim(), password:document.getElementById('cuPass').value,
    role:document.getElementById('cuRole').value, aux_bus:parseInt(document.getElementById('cuAux').value,10)||1
  });
  document.getElementById('cuMsg').textContent = JSON.stringify(r.data);
  refreshUsers();
}
async function approveUser(u){ await apiPost('/api/v1/users/approve', {username:u}); refreshUsers(); }
async function rejectUser(u){ await apiPost('/api/v1/users/reject', {username:u}); refreshUsers(); }
async function deleteUser(u){ await apiPost('/api/v1/users/delete', {username:u}); refreshUsers(); }
async function setHotplugPolicy(){
  await apiPost('/api/v1/audio/devices/policy', {policy:parseInt(document.getElementById('hpPolicy').value,10)||0});
  refreshDevices();
}
async function approveDev(slot){ await apiPost('/api/v1/audio/devices/approve', {slot:slot}); refreshDevices(); }
async function midiPanic(){ await apiPost('/api/v1/midi/panic', {}); refreshMidi(); }
async function midiLearn(tt,idx){ await apiPost('/api/v1/midi/learn', {mode:1,target_type:tt,target_idx:idx}); refreshMidi(); }
async function toggleLanMcast(on){ await apiPost('/api/v1/midi/lan/config', {multicast:on,fwd_mask:65535,tx_clock:1}); refreshMidi(); }
async function addLanPeer(){
  const ip = document.getElementById('lanPeerIp').value.trim();
  if (!ip) return;
  await apiPost('/api/v1/midi/lan/peer', {add:1,ip:ip,port:50215,port_mask:65535,dir:3});
  refreshMidi();
}
async function setClick(on){
  const bpm = Math.round((parseFloat(document.getElementById('clkBpm').value)||120)*10);
  await apiPost('/api/v1/midi/click', {enable:on,bpm_x10:bpm,stem:13,gain_x10:0});
  refreshMidi();
}
async function refreshMidi(){
  const r = await fetch('/api/v1/midi/state', {headers:hdrs()});
  if (r.status !== 200) return;
  const j = await r.json();
  document.getElementById('midiSummary').innerHTML =
    `<div class="logline" style="color:var(--cyan)">Voices: ${j.active_voices}/${j.peak_voices} (stolen=${j.voices_stolen}) | SFZ: ${j.sfz_regions} regions (${(j.sfz_bytes/1024).toFixed(0)} KiB, gen=${j.sfz_rcu_gen}) | rt_alloc=${j.rt_alloc_count}</div>` +
    `<div class="logline">LAN MIDI Hub (LVSP 0x8 :50215): Mcast=${j.lan_midi_mcast_on?'ON':'OFF'} | TX=${j.lan_midi_tx_pkts}pkts/${j.lan_midi_tx_events}ev | RX=${j.lan_midi_rx_pkts}pkts/${j.lan_midi_rx_events}ev (dedup=${j.lan_midi_rx_deduped}) | UnplugPanics=${j.unplug_panics}</div>`;
  document.getElementById('midiPeers').innerHTML =
    (j.peers||[]).filter(p=>p.active).map(p=>`<div class="logline">Peer ${p.ip}:${p.port} (${p.name}, ${p.dynamic?'Dynamic':'Static'}) TX=${p.tx_pkts} RX=${p.rx_pkts}</div>`).join('') || '<div class="logline">No active Unicast peers (Multicast active)</div>';
  document.getElementById('midiInstBox').innerHTML =
    (j.instruments||[]).filter(x=>x.engine>0).map(x=>`<div class="logline">Inst ${x.slot+1}: <b>${x.bank}</b> (eng=${x.engine}, stem=${x.stem+1}, voices=${x.voices})</div>`).join('');
  document.getElementById('usbOutBox').innerHTML =
    `<div class="logline" style="color:var(--green)">USB Out Mode: ${j.usb_out_active_ch}ch (${j.usb_out_foldback?'2ch Foldback':'Discrete Multi-Out'})</div>` +
    (j.usb_out_peaks_x10||[]).slice(0,16).map((v,i)=>`Out${i+1}:${(v/10).toFixed(1)}dB`).join(' | ');
}
async function refreshDevices(){
  const r = await fetch('/api/v1/audio/devices', {headers:hdrs()});
  if (r.status !== 200) return;
  const j = await r.json();
  const stNames = ['OFFLINE','STABILIZING_350MS','READY_MUTED','LIVE','QUARANTINED','UNPLUGGED'];
  document.getElementById('hpPolicy').value = String(j.hotplug_policy||0);
  document.getElementById('devList').innerHTML =
    `<div class="logline" style="color:var(--cyan)">RawMIDI=${j.rawmidi_ready?'READY':'OFF'} | USB_IRQ_Cores2_3=${j.usb_irq_pinned?'PINNED':'DEFAULT'} | Active=${j.active_hw_devices}</div>` +
    (j.devices||[]).filter(d=>d.present).map(d => {
      const btn = (d.state===2||d.state===4) ? ` <button class="btn ok" onclick="approveDev(${d.slot})">Approve &amp; Go Live</button>` : '';
      return `<div class="logline"><b>[Slot ${d.slot}] ${d.name}</b> (${d.hw_uid}) | ${d.in_ch}ch | ${stNames[d.state]||d.state} | ${d.is_master?'MASTER':'ASRC '+(d.asrc_ppm_x10/10).toFixed(1)+'ppm'} | ch=${d.start_ch===65535?'unpatched':d.start_ch} | VU=${(d.peak_x10/10).toFixed(1)}dB${btn}</div>`;
    }).join('');
}
async function applyNetwork(){
  const body = {
    mtu: parseInt(document.getElementById('inMtu').value, 10) || 1500,
    secondary_cidr: document.getElementById('inAlias').value.trim(),
    coord_endpoint: document.getElementById('inCoord').value.trim(),
    rollback_timeout_sec: parseInt(document.getElementById('inRbSec').value, 10) || 60
  };
  const r = await apiPost('/api/v1/network/apply', body);
  if (r.status !== 200) alert('Network apply failed (' + r.status + '): ' + JSON.stringify(r.data));
  refreshEvents();
}
async function commitNetwork(){
  const tx = lastTelem ? lastTelem.net_tx_id : '';
  const r = await apiPost('/api/v1/network/commit', {tx_id: tx});
  if (r.status !== 200) alert('Commit failed: ' + JSON.stringify(r.data));
  refreshEvents();
}
async function rollbackNetwork(){
  const r = await apiPost('/api/v1/network/rollback', {});
  if (r.status !== 200) alert('Rollback failed: ' + JSON.stringify(r.data));
  refreshEvents();
}
async function setAuxGain(){
  const bus = parseInt(document.getElementById('inAuxBus').value, 10);
  const gain_x10 = parseInt(document.getElementById('inAuxGain').value, 10);
  const r = await apiPost('/api/v1/audio/aux', {aux_bus_id: bus, master_gain_x10: gain_x10});
  document.getElementById('auxResp').textContent = 'HTTP ' + r.status + ': ' + JSON.stringify(r.data);
  refreshEvents();
}
async function issueToken(){
  const r = await apiPost('/api/v1/rbac/issue', {
    role: document.getElementById('issRole').value,
    aux_bus_id: parseInt(document.getElementById('issAux').value, 10) || 0,
    label: document.getElementById('issLabel').value.trim()
  });
  document.getElementById('issOut').textContent = r.status === 200 ? ('Token: ' + r.data.token) : ('HTTP ' + r.status + ': ' + JSON.stringify(r.data));
}
function xhrUpload(url, file, progId, msgId){
  if (!file) { alert('Select a file first'); return; }
  const xhr = new XMLHttpRequest();
  xhr.open('POST', url, true);
  if (token) xhr.setRequestHeader('Authorization', 'Bearer ' + token);
  xhr.upload.onprogress = (e) => {
    if (e.lengthComputable) document.getElementById(progId).style.width = ((e.loaded/e.total)*100).toFixed(1) + '%';
  };
  xhr.onload = () => {
    document.getElementById(msgId).textContent = 'HTTP ' + xhr.status + ': ' + xhr.responseText;
    refreshEvents();
  };
  xhr.onerror = () => { document.getElementById(msgId).textContent = 'Network error during upload'; };
  xhr.send(file);
}
function uploadOta(){
  const f = document.getElementById('otaFile').files[0];
  xhrUpload('/api/v1/system/ota', f, 'otaProg', 'otaMsg');
}
async function activateStandby(){
  const r = await apiPost('/api/v1/system/ota/activate', {reboot: true});
  document.getElementById('otaMsg').textContent = 'HTTP ' + r.status + ': ' + JSON.stringify(r.data);
}
async function refreshUpdateStatus(){
  const r = await fetch('/api/v1/system/update/status', {headers: token ? {Authorization:'Bearer '+token} : {}});
  if(r.status !== 200) return;
  const d = await r.json();
  if(document.getElementById('ghCurVer')) document.getElementById('ghCurVer').textContent = d.current_version || '-';
  if(document.getElementById('ghLatVer')) document.getElementById('ghLatVer').textContent = d.latest_github_version || '(not checked)';
  if(document.getElementById('pwrBtnStat')) document.getElementById('pwrBtnStat').textContent =
    'Devices: ' + (d.pwrbtn_devices||0) + ' | Last Action: ' + (d.pwrbtn_last_action||'NONE') + ' (' + (d.pwrbtn_last_detail||'') + ') | Update: ' + (d.last_status||'IDLE');
}
async function api(url, opts={}){
  const h = Object.assign({}, hdrs(), opts.headers||{});
  if (opts.body && !h['Content-Type']) h['Content-Type'] = 'application/json';
  return fetch(url, Object.assign({}, opts, {headers: h}));
}
let uiScale = parseFloat(localStorage.getItem('chrono_ui_scale') || '1') || 1;
let uiTheme = localStorage.getItem('chrono_ui_theme') || 'auto';
let uiLang  = localStorage.getItem('chrono_ui_lang') || 'ua';
function applyTheme(){
  const sysLight = window.matchMedia && window.matchMedia('(prefers-color-scheme: light)').matches;
  const isLight = (uiTheme === 'light') || (uiTheme === 'auto' && sysLight);
  document.documentElement.setAttribute('data-theme', isLight ? 'light' : 'dark');
  const bt = document.getElementById('btnTheme');
  if (bt) bt.textContent = uiTheme === 'auto' ? (uiLang==='ua'?'Авто':'Auto') : (uiTheme === 'light' ? (uiLang==='ua'?'Світла':'Light') : (uiLang==='ua'?'Темна':'Dark'));
}
function cycleTheme(){ uiTheme = uiTheme==='auto'?'light':(uiTheme==='light'?'dark':'auto'); localStorage.setItem('chrono_ui_theme', uiTheme); applyTheme(); }
function toggleLang(){ uiLang = uiLang==='ua'?'en':'ua'; localStorage.setItem('chrono_ui_lang', uiLang); const b=document.getElementById('btnLang'); if(b) b.textContent=uiLang.toUpperCase(); applyTheme(); }
function stepUiScale(d){ uiScale = Math.max(0.75, Math.min(1.5, Math.round((uiScale + d)*100)/100)); localStorage.setItem('chrono_ui_scale', String(uiScale)); document.documentElement.style.setProperty('--ui-scale', String(uiScale)); const l=document.getElementById('uiScaleLbl'); if(l) l.textContent=Math.round(uiScale*100)+'%'; }
if (window.matchMedia) { try { window.matchMedia('(prefers-color-scheme: light)').addEventListener('change', applyTheme); } catch(_){} }
applyTheme(); stepUiScale(0);

async function pollBgUpdateBanner(){
  try{
    const r = await api('/api/v1/system/update/status');
    if (r.status !== 200) return;
    const d = await r.json();
    const b = document.getElementById('osUpdBanner');
    const t = document.getElementById('osUpdBannerTxt');
    const c = document.getElementById('autoChkGh');
    if (c && typeof d.auto_check_enabled === 'boolean') c.checked = d.auto_check_enabled;
    if (b && d.prompt_visible) {
      if (t) t.textContent = 'Доступна ChronoOS v' + (d.latest_version || '') + ' (Ed25519 Verified)';
      b.style.display = 'flex';
    } else if (b) {
      b.style.display = 'none';
    }
  }catch(_){}
}
setInterval(pollBgUpdateBanner, 15000);
setTimeout(pollBgUpdateBanner, 1500);

let vbState = { nodes: [], routes: [], loopGuard: true, saveArmed: false, collapsed: {} };
function vbToggleSaveArm(){
  vbState.saveArmed = !vbState.saveArmed;
  const b = document.getElementById('vbSaveArmBtn');
  if (b) b.className = vbState.saveArmed ? 'btn warn' : 'btn';
  const m = document.getElementById('vbGridMsg');
  if (m) m.textContent = vbState.saveArmed ? 'Click Scene A/B/C/D (or Shift+Click) to save global LAN snapshot' : '';
}
async function vbSceneAction(slot, ev){
  const doSave = vbState.saveArmed || (ev && ev.shiftKey);
  const ep = doSave ? '/api/v1/fabric/scene/save' : '/api/v1/fabric/scene/load';
  const r = await apiPost(ep, { name: 'quick_' + slot });
  vbState.saveArmed = false;
  const b = document.getElementById('vbSaveArmBtn'); if (b) b.className = 'btn';
  const m = document.getElementById('vbGridMsg');
  if (m) m.textContent = (doSave ? 'Saved' : 'Recalled') + ' Quick Scene ' + slot + ' (HTTP ' + r.status + ')';
  if (!doSave) refreshFabric();
}
async function vbToggleLoopGuard(){
  const next = !vbState.loopGuard;
  const r = await apiPost('/api/v1/fabric/route', { action: 'set_loop_guard', enabled: next });
  if (r.status === 200) vbState.loopGuard = next;
  const b = document.getElementById('vbLoopGuardBtn');
  if (b) { b.textContent = 'LoopGuard: ' + (vbState.loopGuard ? 'ON' : 'OFF'); b.className = vbState.loopGuard ? 'btn primary' : 'btn warn'; }
}
function vbExpandAll(col){
  (vbState.nodes || []).forEach(n => { vbState.collapsed[n.node_id] = !!col; });
  renderVbGrid();
}
function vbToggleNode(nid){
  vbState.collapsed[nid] = !vbState.collapsed[nid];
  renderVbGrid();
}
async function vbPatchCell(sn, sd, sc, dn, dd, dc, ev){
  const force = !!(ev && ev.shiftKey);
  const existing = (vbState.routes || []).find(rt => rt.src_node === sn && rt.src_dev_id === sd && rt.src_ch === sc && rt.dst_node === dn && rt.dst_dev_id === dd && rt.dst_ch === dc);
  const m = document.getElementById('vbGridMsg');
  if (existing) {
    await apiPost('/api/v1/fabric/route', { action: 'remove', route_id: existing.route_id });
    if (m) m.textContent = 'Removed route #' + existing.route_id;
  } else {
    const r = await apiPost('/api/v1/fabric/route', { src_node: sn, src_dev_id: sd, src_ch: sc, dst_node: dn, dst_dev_id: dd, dst_ch: dc, gain_db_x10: 0, force: force });
    if (m) m.textContent = (r.status === 200) ? ('Patched ' + sn + '[' + sc + '] -> ' + dn + '[' + dc + '] (0.0 dB Bit-Exact)') : ('Blocked: ' + JSON.stringify(r.data));
  }
  refreshFabric();
}
function renderVbGrid(){
  const wrap = document.getElementById('vbGridWrap');
  if (!wrap) return;
  const slots = [];
  (vbState.nodes || []).forEach(n => {
    const col = !!vbState.collapsed[n.node_id];
    (n.devices || []).slice(0, col ? 1 : 3).forEach(d => {
      slots.push({ node: n.node_id, dev: d.dev_id, name: n.node_id + ':' + d.name.slice(0, 14), ch: col ? 1 : Math.min(d.in_ch || d.out_ch || 2, 2), collapsed: col });
    });
  });
  if (!slots.length) { wrap.innerHTML = ''; return; }
  let h = '<table style="border-collapse:collapse;font-size:10px;font-family:Consolas,monospace"><tr><th style="padding:3px 6px;border:1px solid var(--border)">SRC \\ DST</th>';
  slots.forEach(s => { h += `<th style="padding:3px 6px;border:1px solid var(--border);cursor:pointer" onclick="vbToggleNode('${s.node}')">${s.collapsed ? '[+] ' : '[-] '}${s.name}</th>`; });
  h += '</tr>';
  slots.forEach(sr => {
    h += `<tr><td style="padding:3px 6px;border:1px solid var(--border);font-weight:700;cursor:pointer" onclick="vbToggleNode('${sr.node}')">${sr.name}</td>`;
    slots.forEach(ds => {
      const rt = (vbState.routes || []).find(x => x.src_node === sr.node && x.src_dev_id === sr.dev && x.dst_node === ds.node && x.dst_dev_id === ds.dev);
      const isSelf = (sr.node === ds.node && sr.dev === ds.dev);
      const bg = rt ? (rt.gain_db_x10 === 0 ? '#1b5e3a' : '#264f78') : (isSelf ? 'rgba(229,160,67,0.12)' : 'transparent');
      const txt = rt ? (rt.gain_db_x10 === 0 ? '0.0' : (rt.gain_db_x10 / 10).toFixed(1)) : (isSelf ? 'LG' : '&middot;');
      h += `<td style="text-align:center;padding:3px 6px;border:1px solid var(--border);cursor:pointer;background:${bg}" title="Click patch | Shift+Click override LoopGuard" onclick="vbPatchCell('${sr.node}',${sr.dev},0,'${ds.node}',${ds.dev},0,event)">${txt}</td>`;
    });
    h += '</tr>';
  });
  h += '</table>';
  wrap.innerHTML = h;
}
async function refreshFabric(){
  try{
    const r = await api('/api/v1/fabric/topology');
    const d = await r.json();
    vbState.nodes = d.nodes || [];
    vbState.routes = d.routes || [];
    if (typeof d.loop_guard === 'boolean') vbState.loopGuard = d.loop_guard;
    const b = document.getElementById('vbLoopGuardBtn');
    if (b) { b.textContent = 'LoopGuard: ' + (vbState.loopGuard ? 'ON' : 'OFF'); b.className = vbState.loopGuard ? 'btn primary' : 'btn warn'; }
    const el = document.getElementById('fabricTopo');
    if(el && d.nodes){
      el.innerHTML = d.nodes.map(n => `<div><b>${n.node_id}</b> (${n.ip}) &mdash; ${n.devices.length} devices [${n.devices.map(x=>x.name).join(', ')}]</div>`).join('')
        + `<div style="color:var(--cyan);margin-top:4px">Active Routes: ${(d.routes||[]).length} | Trunks TX:${d.active_tx_trunks||0} RX:${d.active_rx_trunks||0} | LoopGuard: ${vbState.loopGuard ? 'ON' : 'OFF'}</div>`;
    }
    renderVbGrid();
  }catch(e){}
}
async function updPref(act){
  const v = (document.getElementById('ghLatVer')||{}).textContent || '';
  await api('/api/v1/system/update/prefs',{method:'POST',body:JSON.stringify({action:act,version:v})});
  const b = document.getElementById('osUpdBanner'); if(b) b.style.display='none';
}
async function setAutoCheckGh(en){
  await api('/api/v1/system/update/prefs',{method:'POST',body:JSON.stringify({action:'set_auto_check',enabled:!!en})});
}
async function checkGithubRelease(){
  document.getElementById('otaMsg').textContent = 'Checking https://github.com/Manul02-NDN/ChronoOS/releases/latest...';
  const r = await apiPost('/api/v1/system/update/check-github', {});
  document.getElementById('otaMsg').textContent = 'HTTP ' + r.status + ': ' + JSON.stringify(r.data);
  refreshUpdateStatus();
}
async function downloadInstallGithub(){
  document.getElementById('otaMsg').textContent = 'Downloading & verifying Ed25519 release from GitHub...';
  const r = await apiPost('/api/v1/system/update/github', {});
  document.getElementById('otaMsg').textContent = 'HTTP ' + r.status + ': ' + JSON.stringify(r.data);
  refreshUpdateStatus();
}
async function runSmartUpdate(){
  document.getElementById('otaMsg').textContent = 'Running Smart Update Cascade (USB .ota / .iso -> GitHub)...';
  const r = await apiPost('/api/v1/system/update/smart', {});
  document.getElementById('otaMsg').textContent = 'HTTP ' + r.status + ': ' + JSON.stringify(r.data);
  refreshUpdateStatus();
}
setInterval(() => { if(token) refreshUpdateStatus(); }, 5000);
function uploadStaging(){
  const f = document.getElementById('stgFile').files[0];
  if (!f) { alert('Select a file'); return; }
  xhrUpload('/api/v1/staging/upload?name=' + encodeURIComponent(f.name), f, 'stgProg', 'stgMsg');
}
let pflWs = null, pflCtx = null, pflNode = null, hsState = 0, talentInitBus = 0;
function initTalentIemView(bus){
  if (talentInitBus === bus) return;
  talentInitBus = bus;
  showTab(3);
  document.getElementById('talentIemPane').style.display = 'block';
  document.getElementById('talentTitle').textContent = 'Musician Personal IEM Mixer — Aux ' + bus + ' (Touch Ready)';
  const stems = ['Master IEM','Vocals','Lead Gtr','Keys','Drums','Bass','Click','Playback'];
  document.getElementById('talentFaders').innerHTML = stems.map((nm,i)=>
    `<div style="background:#0f1826;padding:10px;border-radius:8px;text-align:center"><div style="font-weight:700;margin-bottom:6px">${nm}</div>`+
    `<input type="range" min="-600" max="60" value="0" style="width:100%" oninput="sendTalentFader(${bus},${i-1},this.value)"></div>`
  ).join('');
}
async function sendTalentFader(bus, stemCh, val){
  const body = {aux_bus_id: bus, master_gain_x10: parseInt(val,10)};
  if (stemCh >= 0) body.stem_ch = stemCh;
  await apiPost('/api/v1/audio/aux', body);
}
async function onPreampSlide(){
  const ch = parseInt(document.getElementById('stCh').value,10)||0;
  const v = parseInt(document.getElementById('stPreamp').value,10)||0;
  document.getElementById('preAutoComp').textContent = 'Studio Comp: ' + (-v/10).toFixed(1) + ' dB';
  await apiPost('/api/v1/audio/preamp', {ch, preamp_db_x10: v});
}
async function setSplitTap(){
  const ch = parseInt(document.getElementById('stCh').value,10)||0;
  const tap = parseInt(document.getElementById('stTap').value,10)||0;
  const r = await apiPost('/api/v1/audio/split_tap', {ch, tap_mode: tap});
  document.getElementById('stageMsg').textContent = 'Split Tap CH'+(ch+1)+' -> '+(tap?'POST_CLEAN':'PRE_DSP')+' (HTTP '+r.status+')';
}
async function applyStageFader(){
  const ch = parseInt(document.getElementById('stCh').value,10)||0;
  const v = parseInt(document.getElementById('stFader').value,10)||0;
  await apiPost('/api/v1/audio/stage_fader', {ch, fader_db_x10: v, muted: 0});
}
async function applyEqBoost(){
  const ch = parseInt(document.getElementById('stCh').value,10)||0;
  const r = await apiPost('/api/v1/audio/eq', {ch, band:3, freq_hz:1000, gain_x10:60, q_x100:141, type:0, on:1});
  document.getElementById('stageMsg').textContent = '8-Band ZDF EQ applied (HTTP '+r.status+')';
}
async function killFeedback(){
  const ch = parseInt(document.getElementById('stCh').value,10)||0;
  const r = await apiPost('/api/v1/audio/kill_feedback', {ch, freq_hz:2400});
  document.getElementById('stageMsg').textContent = 'Kill Feedback Notch placed on CH'+(ch+1)+' (HTTP '+r.status+')';
}
async function toggleHotSpare(){
  hsState = hsState ? 0 : 1;
  const ch = parseInt(document.getElementById('stCh').value,10)||0;
  const r = await apiPost('/api/v1/audio/hot_spare', {ch, use_b: hsState});
  document.getElementById('stageMsg').textContent = 'Hot-Spare CH'+(ch+1)+' -> Capsule '+(hsState?'B':'A')+' (HTTP '+r.status+')';
}
async function recAction(act){
  const r = await apiPost('/api/v1/audio/recorder', {action: act, preroll_sec: 30});
  document.getElementById('stageMsg').textContent = 'RF64 Recorder '+act+': HTTP '+r.status;
}
async function selectPfl(){
  const src_type = parseInt(document.getElementById('pflSrcType').value, 10) || 0;
  const src_idx  = parseInt(document.getElementById('inPflCh').value, 10) || 0;
  const profile  = parseInt(document.getElementById('pflProf').value, 10) || 2;
  const r = await apiPost('/api/v1/audio/pfl', {src_type, src_idx, profile});
  document.getElementById('pflMsg').textContent = 'PFL Route HTTP ' + r.status + ': ' + JSON.stringify(r.data);
}
async function toggleWasmPfl(){
  const btn = document.getElementById('btnPflListen');
  if (pflWs) {
    try { pflWs.close(); } catch(_){}
    if (pflCtx) { try { await pflCtx.close(); } catch(_){} }
    pflWs = null; pflCtx = null; pflNode = null;
    btn.textContent = 'Listen Remote PFL (WASM)';
    document.getElementById('pflMsg').textContent = 'Remote PFL stopped.';
    return;
  }
  try {
    const wasmResp = await fetch('/assets/ulac256.wasm');
    const wasmBytes = await wasmResp.arrayBuffer();
    const wkCode = `class UlacPflProc extends AudioWorkletProcessor{
      constructor(){super();this.w=null;this.q=[];this.o=0;this.cur=null;
        this.port.onmessage=async e=>{
          if(e.data.t==='init'){const m=await WebAssembly.instantiate(e.data.b,{});this.w=m.instance.exports;
            const mem=this.w.memory.buffer;this.pcm=new Int32Array(mem,this.w.ulac_wasm_pcm_ptr(),32*192);
            this.bit=new Uint8Array(mem,this.w.ulac_wasm_bit_ptr(),32768);}
          else if(e.data.t==='f'&&this.w){const u=new Uint8Array(e.data.b);this.bit.set(u,0);
            if(this.w.ulac_wasm_decode_frame(u.length,192)){
              const l=new Float32Array(96),r=new Float32Array(96),k=1/8388608;
              for(let i=0;i<96;i++){l[i]=this.pcm[i]*k;r[i]=this.pcm[96+i]*k;}
              if(this.q.length<32)this.q.push([l,r]);}}};}
      process(_,outs){const o=outs[0];if(!o||o.length<2)return true;const L=o[0],R=o[1];
        for(let i=0;i<L.length;i++){if(!this.cur||this.o>=96){this.cur=this.q.shift()||null;this.o=0;}
          if(this.cur){L[i]=this.cur[0][this.o];R[i]=this.cur[1][this.o];this.o++;}else{L[i]=0;R[i]=0;}}return true;}
    }registerProcessor('ulac-pfl',UlacPflProc);`;
    pflCtx = new (window.AudioContext || window.webkitAudioContext)({sampleRate: 48000});
    const url = URL.createObjectURL(new Blob([wkCode], {type:'application/javascript'}));
    await pflCtx.audioWorklet.addModule(url);
    pflNode = new AudioWorkletNode(pflCtx, 'ulac-pfl', {outputChannelCount:[2]});
    pflNode.connect(pflCtx.destination);
    pflNode.port.postMessage({t:'init', b:wasmBytes}, [wasmBytes]);
    const proto = location.protocol === 'https:' ? 'wss:' : 'ws:';
    const q = token ? ('?token=' + encodeURIComponent(token)) : '';
    pflWs = new WebSocket(proto + '//' + location.host + '/ws/pfl' + q);
    pflWs.binaryType = 'arraybuffer';
    let rxFrames = 0;
    pflWs.onmessage = ev => {
      const buf = ev.data;
      if (buf && buf.byteLength > 16) {
        const pay = buf.slice(16);
        pflNode.port.postMessage({t:'f', b:pay}, [pay]);
        if (++rxFrames % 50 === 0) document.getElementById('pflMsg').textContent = 'Streaming ULAC-256 WASM PFL (' + rxFrames + ' frames)';
      }
    };
    btn.textContent = 'Stop Remote PFL';
  } catch(err) {
    document.getElementById('pflMsg').textContent = 'PFL error: ' + err;
  }
}
setInterval(async ()=>{
  try {
    const r = await fetch('/api/v1/audio/state', {headers: hdrs()});
    if (r.status !== 200) return;
    const a = await r.json();
    document.getElementById('audStat').textContent =
      'DSP: '+a.dsp_proc_us_avg+'us avg / '+a.dsp_proc_us_max+'us max ('+a.stage_lookahead_samples+'ms LA) | '+
      'ALSA: '+a.alsa_card_name+' (xrun='+a.alsa_xruns+') | Split Rev '+a.manifest_revision;
    document.getElementById('pflKbps').textContent = (a.pfl_kbps||0) + ' kbps';
    document.getElementById('tieLineBox').textContent = 'Tie-Line (Stage <-> Studio): ' + (a.tie_line_msg||'') + ' | Clips=' + (a.clip_alert_count||0);
  } catch(_){}
}, 1000);
async function refreshEvents(){
  try {
    const r = await fetch('/api/v1/events', {headers: hdrs()});
    if (r.status !== 200) return;
    const j = await r.json();
    document.getElementById('evtBox').innerHTML = (j.events||[]).map(e =>
      `<div class="logline">[#${e.seq}] <b>${e.tag}</b> — ${e.message}</div>`
    ).join('');
  } catch(_){}
}
connectWs();
refreshEvents();
let mtLastData = null;
function fmtSec(fr, sr){ const s = Math.floor((fr||0)/(sr||48000)); return String(Math.floor(s/60)).padStart(2,'0')+':'+String(s%60).padStart(2,'0'); }
async function refreshMt(){
  try {
    const r = await fetch('/api/v1/multitrack/list', {headers: hdrs()});
    if (r.status !== 200) return;
    const j = await r.json();
    mtLastData = j;
    const p = j.player || {};
    const stNames = ['STOPPED','PLAYING','PAUSED','LOADING'];
    const mdNames = ['OFF','VIRTUAL SOUNDCHECK','DIRECT LAN SPLIT'];
    document.getElementById('mtBadge').textContent = (stNames[p.state]||'?')+' | '+(mdNames[p.mode]||'?')+(p.pin_to_ram?' | ECC RAM PINNED':' | XFS STREAM');
    document.getElementById('mtTime').textContent = fmtSec(p.pos_frame, p.sample_rate)+' / '+fmtSec(p.total_frames, p.sample_rate);
    const pct = p.total_frames ? Math.min(100, (p.pos_frame * 100) / p.total_frames) : 0;
    document.getElementById('mtSeekFill').style.width = pct.toFixed(1) + '%';
    document.getElementById('mtModeSel').value = String(p.mode || 1);
    document.getElementById('mtPinChk').checked = !!p.pin_to_ram;
    const sbox = document.getElementById('mtSessions');
    sbox.innerHTML = (j.sessions||[]).map(s =>
      `<div class="logline" style="display:flex;justify-content:space-between;align-items:center;gap:6px">`+
      `<span><b>${s.title||s.id}</b> (${s.channels}ch, ${fmtSec(s.total_frames,s.sample_rate)}, ${((s.bytes||0)/1048576).toFixed(1)} MiB)</span>`+
      `<span style="display:flex;gap:4px">`+
      `<button class="btn primary" style="padding:2px 6px;font-size:10px" onclick="mtLoad('${s.id}',0)">Load XFS</button>`+
      `<button class="btn ok" style="padding:2px 6px;font-size:10px" onclick="mtLoad('${s.id}',1)">Pin RAM</button>`+
      `<button class="btn danger" style="padding:2px 6px;font-size:10px" onclick="mtDel('${s.id}')">Del</button></span></div>`
    ).join('') || '<div class="logline">No multitrack sessions yet. Upload stems or click Generate Demo Band.</div>';
    const curS = (j.sessions||[]).find(x => x.id === p.session_id);
    const trks = (curS && curS.tracks) ? curS.tracks : [];
    const pks  = p.peaks_x10 || [];
    const lim  = Math.min(pks.length || trks.length, 64);
    let mh = '';
    for (let i = 0; i < lim; i++) {
      const db = (pks[i] !== undefined ? pks[i] : -900) / 10;
      const w  = Math.max(0, Math.min(100, (db + 60) * 1.66));
      const nm = trks[i] || ('Ch ' + (i + 1));
      mh += `<div style="background:#080c14;border:1px solid var(--border);border-radius:4px;padding:4px;font-size:10px">`+
            `<div style="display:flex;justify-content:space-between"><span>${i+1}. ${nm}</span>`+
            `<button class="btn" style="padding:0 4px;font-size:9px" onclick="mtSoloPfl(${i})">PFL</button></div>`+
            `<div class="bar-bg"><div class="bar-fg" style="width:${w.toFixed(0)}%;background:${db>-3?'var(--red)':'var(--green)'}"></div></div></div>`;
    }
    document.getElementById('mtMeters').innerHTML = mh;
  } catch(_){}
}
async function mtCmd(obj){
  const r = await apiPost('/api/v1/multitrack/transport', obj);
  if (r.status === 423) document.getElementById('mtUpMsg').textContent = 'BLOCKED (HTTP 423 Locked): Turn OFF ON AIR before Virtual Soundcheck!';
  refreshMt();
}
function mtLoad(sid, pin){ mtCmd({action:'load', session_id:sid, mode:Number(document.getElementById('mtModeSel').value)||1, pin_to_ram:pin, loop_enabled:1}); }
function mtSetMode(){ mtCmd({action:'mode', mode:Number(document.getElementById('mtModeSel').value), pin_to_ram:document.getElementById('mtPinChk').checked?1:0}); }
function mtToggleLoop(){ const p=(mtLastData&&mtLastData.player)||{}; mtCmd({action:'loop', loop_a:0, loop_b:p.total_frames||0, loop_enabled:p.loop_enabled?0:1}); }
function mtSeekClick(ev){
  const p = (mtLastData && mtLastData.player) || {};
  if (!p.total_frames) return;
  const rc = ev.currentTarget.getBoundingClientRect();
  const frac = Math.max(0, Math.min(1, (ev.clientX - rc.left) / rc.width));
  mtCmd({action:'seek', frame: Math.floor(frac * p.total_frames)});
}
async function mtSoloPfl(ch){
  await apiPost('/api/v1/audio/pfl', {src_type:0, src_idx:ch, profile:2});
  document.getElementById('mtUpMsg').textContent = 'Routed Track #' + (ch + 1) + ' to Browser Remote PFL (ulac256.wasm).';
}
async function mtGenDemo(ch){
  document.getElementById('mtUpMsg').textContent = 'Generating ' + ch + '-ch Demo Band on CPU 11...';
  const r = await apiPost('/api/v1/multitrack/generate-demo', {channels:ch, duration_sec:16, title:'Demo Band '+ch+'ch'});
  document.getElementById('mtUpMsg').textContent = r.data.ok ? ('Generated ' + r.data.session_id + ' (' + r.data.channels + 'ch)') : ('Error: ' + JSON.stringify(r.data));
  refreshMt();
}
async function mtImportVault(){
  const r = await fetch('/api/v1/rec/list', {headers: hdrs()});
  const j = await r.json();
  if (!j.files || !j.files.length) { document.getElementById('mtUpMsg').textContent = 'No RF64 recordings in /var/rec.'; return; }
  const fn = j.files[0].name;
  const res = await apiPost('/api/v1/multitrack/import-vault', {vault_file: fn, title: 'Vault ' + fn});
  document.getElementById('mtUpMsg').textContent = res.data.ok ? ('Imported ' + fn + ' (zero-copy)') : ('Error: ' + JSON.stringify(res.data));
  refreshMt();
}
async function mtDel(sid){ await apiPost('/api/v1/multitrack/delete', {session_id:sid}); refreshMt(); }
function mtOnDrop(ev){ ev.preventDefault(); if (ev.dataTransfer && ev.dataTransfer.files) mtUploadFiles(ev.dataTransfer.files); }
async function mtUploadFiles(fileList){
  const files = Array.from(fileList || []).filter(f => /\.(wav|rf64|bw64|tar)$/i.test(f.name));
  if (!files.length) return;
  const title = document.getElementById('mtTitle').value.trim() || ('Upload_' + files.length + 'stems');
  const cr = await apiPost('/api/v1/multitrack/session/create', {title});
  if (!cr.data.ok) { document.getElementById('mtUpMsg').textContent = 'Create failed: ' + cr.status; return; }
  const sid = cr.data.session_id;
  const totalBytes = files.reduce((a,f)=>a+f.size, 0);
  let sent = 0; const t0 = performance.now(); const CHUNK = 2 * 1024 * 1024;
  for (const f of files) {
    let off = 0;
    while (off < f.size) {
      const end = Math.min(f.size, off + CHUNK);
      const blob = f.slice(off, end);
      const url = '/api/v1/multitrack/upload-chunk?session=' + encodeURIComponent(sid) +
                  '&file=' + encodeURIComponent(f.name) + '&offset=' + off + '&eof=' + (end >= f.size ? 1 : 0);
      const ur = await fetch(url, {method:'POST', headers: hdrs(), body: blob});
      if (ur.status !== 200) { document.getElementById('mtUpMsg').textContent = 'Upload failed HTTP ' + ur.status; return; }
      off = end; sent += blob.size;
      const pct = totalBytes ? (sent * 100 / totalBytes) : 100;
      const mbps = (sent / 1048576) / Math.max(0.05, (performance.now() - t0) / 1000);
      document.getElementById('mtProg').style.width = pct.toFixed(1) + '%';
      document.getElementById('mtUpMsg').textContent = 'Uploading ' + f.name + ' (' + pct.toFixed(0) + '%, ' + mbps.toFixed(1) + ' MB/s)...';
    }
  }
  document.getElementById('mtUpMsg').textContent = 'Finalizing (SRC -> 48 kHz + packing session_linear.rf64 on CPU 11)...';
  const fin = await apiPost('/api/v1/multitrack/finalize', {session_id:sid, title});
  document.getElementById('mtUpMsg').textContent = fin.data.ok ? ('Ready: ' + fin.data.channels + 'ch, resampled=' + fin.data.resampled_stems) : ('Finalize error: ' + JSON.stringify(fin.data));
  refreshMt();
}
setInterval(()=>{ if (document.getElementById('pane8').classList.contains('active')) refreshMt(); }, 500);
</script>
</body>
</html>
)CHRONOHTML";

static_assert(kAdminConsoleHtml.size() < 100000, "Embedded Web UI must be strictly < 100 KB");

} // namespace chrono::webui
