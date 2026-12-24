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
  --bg:#090c12;--panel:#111722;--panel2:#161e2e;--border:#233047;
  --txt:#e6edf7;--muted:#8899b3;--cyan:#00e5ff;--green:#00e676;
  --amber:#ffab00;--red:#ff1744;--purple:#b388ff;
}
*{box-sizing:border-box;margin:0;padding:0}
body{background:var(--bg);color:var(--txt);font:13px/1.45 "Segoe UI",system-ui,-apple-system,sans-serif}
.hud{display:flex;flex-wrap:wrap;align-items:center;justify-content:space-between;gap:10px;
  padding:10px 16px;background:linear-gradient(180deg,#141c2b,#0e131d);border-bottom:1px solid var(--border)}
.brand{display:flex;align-items:center;gap:10px}
.brand-dot{width:10px;height:10px;border-radius:50%;background:var(--green);box-shadow:0 0 10px var(--green)}
.brand h1{font-size:15px;font-weight:700;letter-spacing:.5px}
.brand span{font-size:11px;color:var(--cyan);padding:2px 7px;border:1px solid #00e5ff55;border-radius:4px;background:#00e5ff12}
.pills{display:flex;flex-wrap:wrap;align-items:center;gap:8px}
.pill{padding:4px 9px;border-radius:5px;background:var(--panel2);border:1px solid var(--border);font-size:11px;font-family:Consolas,monospace}
.pill.ok{border-color:#00e67666;color:#9effce}
.pill.warn{border-color:#ffab0088;color:#ffd980}
.pill.bad{border-color:#ff174488;color:#ff8fa3}
.btn{cursor:pointer;border:1px solid var(--border);background:var(--panel2);color:var(--txt);
  padding:6px 12px;border-radius:5px;font-size:12px;font-weight:600;transition:.15s}
.btn:hover{border-color:var(--cyan)}
.btn.primary{background:#00bcd422;border-color:var(--cyan);color:var(--cyan)}
.btn.ok{background:#00e67620;border-color:var(--green);color:var(--green)}
.btn.danger{background:#ff174420;border-color:var(--red);color:#ff6e89}
.onair-btn{padding:6px 14px;font-weight:800;letter-spacing:1px;border-radius:5px;cursor:pointer;border:2px solid #556}
.onair-btn.locked{background:#ff1744;border-color:#ff6e89;color:#fff;box-shadow:0 0 16px #ff1744aa}
.onair-btn.unlocked{background:#1a2232;color:#9aa8bf}
.authbar{display:flex;flex-wrap:wrap;align-items:center;gap:8px;padding:7px 16px;background:#0d121b;border-bottom:1px solid var(--border)}
.authbar input{background:#070a0f;border:1px solid var(--border);color:var(--txt);padding:5px 9px;border-radius:4px;width:340px;font-family:Consolas,monospace;font-size:12px}
.tx-banner{display:none;align-items:center;justify-content:space-between;padding:10px 16px;
  background:#3b2600;border-bottom:2px solid var(--amber);color:#ffe49c;font-weight:600}
.tx-banner.active{display:flex}
.wrap{max-width:1460px;margin:0 auto;padding:14px 16px;display:grid;gap:14px}
.card{background:var(--panel);border:1px solid var(--border);border-radius:8px;padding:12px 14px}
.card-title{display:flex;justify-content:space-between;align-items:center;margin-bottom:10px;font-size:12px;font-weight:700;text-transform:uppercase;letter-spacing:.7px;color:var(--muted)}
.zones{display:grid;grid-template-columns:repeat(4,1fr);gap:10px}
@media(max-width:1100px){.zones{grid-template-columns:repeat(2,1fr)}}
.zone{background:#0c1018;border:1px solid var(--border);border-radius:6px;padding:9px}
.zone h3{font-size:11px;margin-bottom:7px;display:flex;justify-content:space-between}
.z-ctrl h3{color:var(--cyan)}.z-dma h3{color:var(--purple)}.z-rt h3{color:var(--green)}.z-sto h3{color:var(--amber)}
.cores-grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(108px,1fr));gap:6px}
.core{background:var(--panel2);border:1px solid #223049;border-radius:5px;padding:6px;font-family:Consolas,monospace;font-size:11px}
.core-top{display:flex;justify-content:space-between;font-weight:700;margin-bottom:4px}
.bar-bg{height:5px;background:#080b10;border-radius:3px;overflow:hidden;margin:4px 0}
.bar-fg{height:100%;background:var(--cyan);transition:width .08s linear}
.z-rt .bar-fg{background:var(--green)}.z-sto .bar-fg{background:var(--amber)}.z-dma .bar-fg{background:var(--purple)}
.core-sub{color:var(--muted);font-size:10px;display:flex;justify-content:space-between}
.tabs{display:flex;gap:6px;border-bottom:1px solid var(--border);padding-bottom:8px;margin-bottom:12px;flex-wrap:wrap}
.tab{cursor:pointer;padding:6px 13px;border-radius:5px;background:#0d121c;border:1px solid var(--border);color:var(--muted);font-weight:600;font-size:12px}
.tab.active{background:#00e5ff18;border-color:var(--cyan);color:var(--cyan)}
.pane{display:none}.pane.active{display:block}
.grid2{display:grid;grid-template-columns:1fr 1fr;gap:12px}
@media(max-width:900px){.grid2{grid-template-columns:1fr}}
.field{margin-bottom:8px}
.field label{display:block;font-size:11px;color:var(--muted);margin-bottom:3px}
.field input,.field select{width:100%;background:#080b11;border:1px solid var(--border);color:var(--txt);padding:6px 8px;border-radius:4px;font-family:Consolas,monospace;font-size:12px}
.kv{display:grid;grid-template-columns:155px 1fr;gap:5px 10px;font-family:Consolas,monospace;font-size:12px}
.kv div:nth-child(odd){color:var(--muted)}
.prog-bg{height:8px;background:#080b11;border:1px solid var(--border);border-radius:4px;overflow:hidden;margin-top:6px}
.prog-fg{height:100%;width:0%;background:var(--cyan);transition:width .1s}
.logbox{max-height:175px;overflow-y:auto;background:#070a0f;border:1px solid var(--border);border-radius:5px;padding:7px;font-family:Consolas,monospace;font-size:11px}
.logline{padding:2px 0;border-bottom:1px solid #141c2b}
canvas{width:100%;height:120px;background:#070a0f;border:1px solid var(--border);border-radius:5px;display:block}
</style>
</head>
<body>
<div class="hud">
  <div class="brand">
    <div class="brand-dot" id="wsDot"></div>
    <h1 id="hudHost">CHRONO-OS</h1>
    <span id="hudVer">v0.2.0-remote-plane</span>
  </div>
  <div class="pills">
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
  <span style="color:var(--muted);font-size:11px">RBAC Bearer Token:</span>
  <input type="password" id="tokInput" placeholder="Paste Admin / Engineer / Talent / Observer token...">
  <button class="btn primary" onclick="applyToken()">Connect WS / Auth</button>
  <span class="pill" id="authRole">ROLE:connecting...</span>
  <span style="margin-left:auto;color:var(--muted);font-family:Consolas,monospace;font-size:11px" id="wsFps">WS: 0 fps</span>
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
          <div class="card-title"><span>Signed Ed25519 A/B OTA Update (.chronoos.ota)</span></div>
          <div class="field"><label>Select Signed Capsule (.ota)</label><input type="file" id="otaFile"></div>
          <div style="display:flex;gap:8px;margin-top:8px">
            <button class="btn primary" onclick="uploadOta(false)">Verify & Flash Standby Slot</button>
            <button class="btn danger" onclick="activateStandby()">Arm Standby Slot & Reboot</button>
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
        <span>256-Channel ULAC-256 / BroadcastDAW Bridge & ulac256.wasm Remote PFL Scaffold</span>
        <span id="audStat">HUB: STANDBY | REC: STOPPED | LUFS-I: -23.0 | TP: -1.2 dBTP</span>
      </div>
      <canvas id="meterCanvas" width="1200" height="120"></canvas>
      <div style="display:flex;gap:10px;align-items:center;margin-top:10px">
        <span style="color:var(--muted);font-size:12px">Remote Cue / PFL Target Channel (0..255):</span>
        <input id="inPflCh" type="number" min="0" max="255" value="0" style="width:80px;background:#080b11;border:1px solid var(--border);color:var(--txt);padding:4px 7px;border-radius:4px">
        <button class="btn primary" onclick="selectPfl()">Route Remote PFL</button>
        <span style="font-family:Consolas,monospace;font-size:11px;color:var(--muted)" id="pflMsg">Phase-3 ulac256.wasm SIMD128 decoder hook ready.</span>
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
      if (m.role) document.getElementById('authRole').textContent = 'ROLE: ' + m.role + (m.aux_bus ? (' (Aux '+m.aux_bus+')') : '');
      if (m.telemetry) renderTelem(m.telemetry);
    } catch(_){}
  };
}
async function toggleOnAir(){
  const r = await apiPost('/api/v1/audio/on_air', {locked: curOnAir ? 0 : 1});
  if (r.status !== 200) alert('ON AIR toggle rejected (' + r.status + '): ' + JSON.stringify(r.data));
  refreshEvents();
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
function uploadStaging(){
  const f = document.getElementById('stgFile').files[0];
  if (!f) { alert('Select a file'); return; }
  xhrUpload('/api/v1/staging/upload?name=' + encodeURIComponent(f.name), f, 'stgProg', 'stgMsg');
}
async function selectPfl(){
  const ch = parseInt(document.getElementById('inPflCh').value, 10) || 0;
  const r = await apiPost('/api/v1/audio/pfl', {channel: ch});
  document.getElementById('pflMsg').textContent = 'HTTP ' + r.status + ': ' + JSON.stringify(r.data);
}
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
</script>
</body>
</html>
)CHRONOHTML";

static_assert(kAdminConsoleHtml.size() < 100000, "Embedded Web UI must be strictly < 100 KB");

} // namespace chrono::webui
