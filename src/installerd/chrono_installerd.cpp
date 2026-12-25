/*
 * ChronoOS Visual Live-ISO Installer Daemon (chrono_installerd v1.3.0-installer)
 * Clean-Room Static C++20 (0 GPL/LGPL, 0 external libraries, 0 CDN).
 *
 * Dual-Head Synchronized Architecture:
 *   1. Local Graphical UI via DRM Dumb Buffer (/dev/dri/card0) -> /dev/fb0 -> Offscreen 1280x720
 *      with /dev/input/event* keyboard & mouse navigation + Ukrainian Cyrillic font.
 *   2. Synchronized LAN Web Installer on HTTP :8080 (or --port P) with 4-digit PIN guard
 *      (toggleable via F2), live polling/sync across multiple browsers & local screen,
 *      plus UDP :50209 LAN discovery beacon ("CHRONO_INSTALLER_LIVE").
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "hw_analyzer.hpp"
#include "installer_worker.hpp"
#include "local_gui_drm_fb.hpp"
#include "recommender.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <netinet/in.h>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

std::atomic<bool> g_stop{false};
void on_sig(int) { g_stop.store(true, std::memory_order_release); }

/* Embedded 0-CDN Ukrainian Visual Web Installer SPA (synced in real time with Local DRM/FB GUI!) */
const char kInstallerHtml[] = R"HTML(<!DOCTYPE html>
<html lang="uk"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>ChronoOS v1.3.0 — Візуальний Інсталятор</title>
<style>
:root{--bg:#0a0f18;--card:#111827;--bd:#1e293b;--cy:#22d3ee;--gr:#22c55e;--am:#f59e0b;--tx:#e2e8f0;--mu:#94a3b8}
*{box-sizing:border-box;font-family:system-ui,-apple-system,Segoe UI,Roboto,sans-serif}
body{margin:0;background:var(--bg);color:var(--tx)}
.hdr{background:#111927;border-bottom:2px solid var(--cy);padding:12px 20px;display:flex;justify-content:space-between;align-items:center}
.wrap{max-width:1120px;margin:16px auto;padding:0 16px}
.steps{display:grid;grid-template-columns:repeat(7,1fr);gap:6px;margin-bottom:14px}
.st{padding:8px;border-radius:6px;background:#162032;font-size:12px;text-align:center;cursor:pointer;border:1px solid var(--bd)}
.st.act{background:#0e7490;color:#fff;font-weight:700}
.card{background:var(--card);border:1px solid var(--bd);border-radius:10px;padding:18px;margin-bottom:14px}
.rec{background:#0b2239;border-left:4px solid var(--gr);padding:10px 12px;border-radius:6px;margin:10px 0;font-size:13px}
.rec.WARN{border-left-color:var(--am)}
.grid2{display:grid;grid-template-columns:1fr 1fr;gap:14px}
.cores{display:flex;flex-wrap:wrap;gap:8px;margin:12px 0}
.core{width:76px;padding:10px 6px;border-radius:8px;text-align:center;font-weight:700;cursor:pointer;font-size:12px}
.c-os{background:#2563eb}.c-dma{background:#d97706}.c-rt{background:#16a34a}.c-st{background:#475569}
.btn{background:#1e293b;color:#fff;border:1px solid #334155;padding:9px 16px;border-radius:6px;cursor:pointer;font-weight:600}
.btn.pri{background:#0284c7;border-color:#0ea5e9}.btn.ok{background:#16a34a;border-color:#22c55e}
input,select{background:#080c14;color:#fff;border:1px solid #334155;padding:8px;border-radius:6px;width:100%}
label{font-size:12px;color:var(--mu);display:block;margin:8px 0 4px}
.bar{height:28px;background:#1e293b;border-radius:6px;overflow:hidden;margin:10px 0}
.fill{height:100%;background:linear-gradient(90deg,#0284c7,#22c55e);transition:width .3s}
.log{background:#060a11;border:1px solid var(--bd);padding:10px;border-radius:6px;font-family:monospace;font-size:12px;max-height:180px;overflow:auto}
</style></head><body>
<div class="hdr">
  <div><b style="color:var(--cy);font-size:18px">ChronoOS v1.3.0-installer</b> <span style="color:var(--mu);font-size:12px">Dual-Head Live-ISO (Local Screen + LAN Web)</span></div>
  <div style="display:flex;gap:8px;align-items:center">
    <input id="pinIn" placeholder="PIN (4 цифри)" style="width:120px">
    <button class="btn pri" onclick="savePin()">Увійти</button>
  </div>
</div>
<div class="wrap">
  <div class="steps" id="stepRail"></div>
  <div class="card" id="mainPane">Завантаження аналізу обладнання...</div>
  <div style="display:flex;justify-content:space-between">
    <button class="btn" onclick="setStep(curStep-1)">&lt; Назад</button>
    <button class="btn pri" onclick="setStep(curStep+1)">Далі &gt;</button>
  </div>
</div>
<script>
let pin = sessionStorage.getItem('inst_pin') || '';
document.getElementById('pinIn').value = pin;
let st = null, curStep = 0;
const names = ['1. Залізо','2. Ядра CPU','3. Пам\'ять','4. Диски','5. Мережа','6. Адмін','7. Встановлення'];
function hdrs(){ const h={'Content-Type':'application/json'}; if(pin) h['X-Chrono-PIN']=pin; return h; }
function savePin(){ pin=document.getElementById('pinIn').value.trim(); sessionStorage.setItem('inst_pin',pin); poll(); }
async function post(url, body){
  const r = await fetch(url, {method:'POST', headers:hdrs(), body:JSON.stringify(body)});
  const j = await r.json();
  if(r.status===401) alert('Потрібен правильний PIN з локального екрана!');
  else poll();
  return j;
}
function setStep(s){ if(s<0||s>6) return; post('/api/v1/installer/step', {step:s}); }
function applyCfg(patch){ post('/api/v1/installer/config', patch); }
function startInstall(){
  const modeLabel = (st.install_mode==='upgrade') ? 'A/B Upgrade (налаштування та записи збережено)' : 'Чисте форматування та встановлення';
  if(confirm(modeLabel + ' ChronoOS v1.5.1 на ' + st.target_disk + '?')) post('/api/v1/installer/install', {install_mode:st.install_mode, pull_github:st.pull_github});
}
async function checkGh(){
  const r = await post('/api/v1/installer/check-github', {});
  if(r && r.latest_version) alert('GitHub Latest Release: v' + r.latest_version + ' (Ed25519 OK)');
  else alert('GitHub недоступний або перевірка не пройшла: ' + JSON.stringify(r));
}
async function poll(){
  const r = await fetch('/api/v1/installer/state', {headers:hdrs()});
  if(r.status!==200) return;
  st = await r.json(); curStep = st.step;
  document.getElementById('stepRail').innerHTML = names.map((n,i)=>`<div class="st ${i===curStep?'act':''}" onclick="setStep(${i})">${n}</div>`).join('');
  render();
}
function render(){
  if(!st) return;
  const hw = st.hw, rec = st.rec, cfg = st.cfg;
  const p = document.getElementById('mainPane');
  if(curStep===0){
    p.innerHTML = `<h3>Крок 1: Попередній аналіз обладнання (${rec.readiness_score}/100)</h3>
      <div class="rec"><b>${rec.verdict_ua}</b></div>
      <div class="grid2">
        <div><p><b>CPU:</b> ${hw.cpu_model} (${hw.physical_cores} фіз. ядер / ${hw.logical_threads} потоків, L3 ${hw.l3_cache_kb} KB)</p>
        <p><b>RAM:</b> ${(hw.ram_total_mb/1024).toFixed(1)} GiB | <b>ECC:</b> ${hw.ecc_mode}</p>
        <p><b>Watchdog:</b> ${hw.watchdog} | <b>RT Jitter:</b> Avg ${hw.jitter.avg_us.toFixed(2)} us, Max ${hw.jitter.max_us.toFixed(2)} us</p></div>
        <div><p><b>Диски:</b> ${(hw.disks||[]).map(d=>d.dev+' ('+d.transport+' '+d.size_gb+'GiB)').join(', ')}</p>
        <p><b>Мережа:</b> ${(hw.nics||[]).map(n=>n.iface+' ['+n.driver+']').join(', ')}</p>
        <p><b>Аудіо/MIDI:</b> ${(hw.audio_cards||[]).length} карт, ${hw.rawmidi_ports} RawMIDI портів</p></div>
      </div>`;
  } else if(curStep===1){
    p.innerHTML = `<h3>Крок 2: Розподіл фізичних ядер CPU</h3>
      <div class="rec ${rec.steps.cpu.level==='WARNING'?'WARN':''}"><b>[${rec.steps.cpu.level}]</b> ${rec.steps.cpu.reason_ua}</div>
      <div class="grid2">
        <div><label>OS / Control / WAN</label><input id="cOs" value="${cfg.cores_os_control}"></div>
        <div><label>NIC / USB DMA</label><input id="cIo" value="${cfg.cores_io_dma}"></div>
        <div><label>Hard-RT Audio & MIDI Synth</label><input id="cRt" value="${cfg.cores_rt_audio}"></div>
        <div><label>NVMe RF64 Storage</label><input id="cSt" value="${cfg.cores_storage}"></div>
      </div>
      <p style="margin-top:10px"><button class="btn pri" onclick="applyCfg({cores_os_control:cOs.value,cores_io_dma:cIo.value,cores_rt_audio:cRt.value,cores_storage:cSt.value})">Застосувати карту ядер</button></p>`;
  } else if(curStep===2){
    p.innerHTML = `<h3>Крок 3: Бюджет оперативної пам'яті (RAM)</h3>
      <div class="rec"><b>[${rec.steps.ram.level}]</b> ${rec.steps.ram.reason_ua}</div>
      <div class="grid2">
        <div><label>RF64 Pre-Roll (сек, 0..120)</label><input id="rPr" type="number" value="${cfg.rf64_preroll_sec}"></div>
        <div><label>MIDI Soundbank SFZ Pool (MiB)</label><input id="rMd" type="number" value="${cfg.midi_soundbank_max_mb}"></div>
      </div>
      <p style="margin-top:10px"><button class="btn pri" onclick="applyCfg({rf64_preroll_sec:+rPr.value,midi_soundbank_max_mb:+rMd.value})">Застосувати бюджет RAM</button></p>`;
  } else if(curStep===3){
    p.innerHTML = `<h3>Крок 4: Вибір диска, Режим встановлення та Джерело образу</h3>
      <div class="rec"><b>[${rec.steps.disk.level}]</b> ${rec.steps.disk.reason_ua}</div>
      ${st.existing_chrono?'<div class="rec" style="border-left-color:#34d399"><b>[ВИЯВЛЕНО ІСНУЮЧУ CHRONOOS]</b> Рекомендовано режим <b>Upgrade Existing ChronoOS (Keep Settings &amp; Recordings)</b> — оновлює слоти A/B зі збереженням /etc/chrono та /var/rec!</div>':''}
      <label>Цільовий диск</label><select id="dSel">${(hw.disks||[]).map(d=>`<option value="${d.dev}" ${d.dev===st.target_disk?'selected':''}>${d.dev} — ${d.model} (${d.transport}, ${d.size_gb} GiB, ${d.existing_fs})</option>`).join('')}</select>
      <div class="grid2" style="margin-top:8px">
        <div><label>Режим встановлення</label><select id="mSel"><option value="upgrade" ${st.install_mode==='upgrade'?'selected':''}>Upgrade Existing ChronoOS (Keep Settings &amp; Recordings)</option><option value="clean" ${st.install_mode!=='upgrade'?'selected':''}>Clean Full Install (GPT Format)</option></select></div>
        <div><label>Джерело образу</label><select id="gSel"><option value="0" ${!st.pull_github?'selected':''}>Локальний Live-ISO (офлайн)</option><option value="1" ${st.pull_github?'selected':''}>Pull Latest Release from GitHub (Manul02-NDN/ChronoOS)</option></select></div>
      </div>
      <p style="margin-top:10px;display:flex;gap:8px">
        <button class="btn pri" onclick="applyCfg({target_disk:dSel.value,install_mode:mSel.value,pull_github:gSel.value==='1'})">Зберегти вибір</button>
        <button class="btn" onclick="checkGh()">Перевірити останній реліз на GitHub ${st.github_latest_ver?('(v'+st.github_latest_ver+')'):''}</button>
      </p>`;
  } else if(curStep===4){
    p.innerHTML = `<h3>Крок 5: Ім'я сервера, Мережа та Auto-Air</h3>
      <div class="rec"><b>[${rec.steps.net_audio.level}]</b> ${rec.steps.net_audio.reason_ua}</div>
      <div class="grid2">
        <div><label>Hostname</label><input id="hNm" value="${cfg.hostname}"></div>
        <div><label>Auto-Air Policy</label><select id="aPol"><option value="0" ${cfg.default_auto_air_policy===0?'selected':''}>SMART_STAGE</option><option value="1" ${cfg.default_auto_air_policy===1?'selected':''}>FULL_AUTO_AIR</option><option value="2" ${cfg.default_auto_air_policy===2?'selected':''}>MANUAL_QUARANTINE</option></select></div>
      </div>
      <p style="margin-top:10px"><button class="btn pri" onclick="applyCfg({hostname:hNm.value,default_auto_air_policy:+aPol.value})">Зберегти</button></p>`;
  } else if(curStep===5){
    p.innerHTML = `<h3>Крок 6: Головний адміністратор (OwnerAdmin)</h3>
      <div class="rec"><b>[${rec.steps.admin.level}]</b> ${rec.steps.admin.reason_ua}</div>
      <div class="grid2">
        <div><label>Нік адміністратора</label><input id="aUsr" value="${st.admin_user}"></div>
        <div><label>Пароль (PBKDF2-HMAC-SHA256)</label><input id="aPwd" type="password" placeholder="Введіть пароль"></div>
      </div>
      <p style="margin-top:10px;display:flex;gap:8px">
        <button class="btn pri" onclick="applyCfg({admin_user:aUsr.value,admin_pass:aPwd.value||'admin'})">Зберегти акаунт</button>
        <button class="btn" onclick="applyCfg({admin_user:'admin',admin_pass:'admin'})">Стандартні admin / admin</button>
      </p>`;
  } else {
    p.innerHTML = `<h3>Крок 7: Зведення та Встановлення ChronoOS v1.5.1</h3>
      <div class="rec"><b>Режим:</b> ${st.install_mode==='upgrade'?'A/B Upgrade (Keep Settings &amp; Recordings)':'Clean Full Install'} | <b>Джерело:</b> ${st.pull_github?'GitHub Releases (Ed25519)':'Локальний Live-ISO'}<br><b>Kernel cmdline:</b> <code>${st.kernel_cmdline}</code></div>
      <p><b>Диск:</b> ${st.target_disk} | <b>OwnerAdmin:</b> ${st.admin_user} | <b>Стан:</b> ${st.status_line}</p>
      <div class="bar"><div class="fill" style="width:${st.progress_pct}%"></div></div>
      <p><button class="btn ok" onclick="startInstall()" ${st.installing?'disabled':''}>${st.install_mode==='upgrade'?'Оновити (A/B Upgrade) ChronoOS на ':'Встановити ChronoOS на '}${st.target_disk}</button></p>
      <div class="log">${(st.logs||[]).join('<br>')}</div>`;
  }
}
poll(); setInterval(poll, 1000);
</script></body></html>)HTML";

std::string make_4_digit_pin() {
    uint8_t b[2]{};
    int ufd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (ufd >= 0) { (void)::read(ufd, b, sizeof(b)); ::close(ufd); }
    uint32_t v = ((static_cast<uint32_t>(b[0]) << 8) | b[1]) % 9000U + 1000U;
    return std::to_string(v);
}

/* Built-in 4-Class Synthetic Recommendation Matrix Self-Test (Test 1b) */
std::string build_4class_matrix_json() {
    using namespace chrono::installer;
    std::vector<std::pair<std::string, HardwareReport>> cases;

    /* Class 1: 4C / 8GB Mini-PC */
    {
        HardwareReport h{};
        h.vendor = "Intel"; h.cpu_model = "Intel N100 4-Core Mini-PC";
        h.physical_cores = 4; h.logical_threads = 4; h.ram_total_mb = 8192;
        DiskInfo d{}; d.dev_path = "/dev/nvme0n1"; d.transport = "NVMe PCIe"; d.size_gb = 256;
        h.disks.push_back(d);
        NicInfo n{}; n.iface = "eth0"; n.driver = "r8169"; n.bus = "PCIe"; h.nics.push_back(n);
        cases.push_back({"4C_8GB_MiniPC", h});
    }
    /* Class 2: 8C / 16GB Hybrid P+E Desktop */
    {
        HardwareReport h{};
        h.vendor = "Intel"; h.cpu_model = "Intel Core i5 Hybrid 4P+4E";
        h.physical_cores = 8; h.logical_threads = 12; h.is_hybrid_pe = true;
        h.p_cores = {0, 1, 2, 3}; h.e_cores = {4, 5, 6, 7};
        h.ram_total_mb = 16384;
        DiskInfo d{}; d.dev_path = "/dev/nvme0n1"; d.transport = "NVMe PCIe"; d.size_gb = 512;
        h.disks.push_back(d);
        NicInfo n{}; n.iface = "eth0"; n.driver = "igc"; n.bus = "PCIe"; h.nics.push_back(n);
        cases.push_back({"8C_16GB_HybridPE", h});
    }
    /* Class 3: 12C / 64GB Xeon ECC */
    {
        HardwareReport h{};
        h.vendor = "Intel"; h.cpu_model = "Intel Xeon E5-2670 v3";
        h.physical_cores = 12; h.logical_threads = 24; h.smt_active = true;
        h.ram_total_mb = 65536; h.ecc_active = true; h.ecc_mode = "S4ECD4ED";
        h.dmar_x2apic_optout = true;
        DiskInfo d{}; d.dev_path = "/dev/nvme0n1"; d.transport = "NVMe PCIe"; d.size_gb = 512;
        h.disks.push_back(d);
        NicInfo n{}; n.iface = "eth0"; n.driver = "r8169"; n.bus = "PCIe"; h.nics.push_back(n);
        cases.push_back({"12C_64GB_XeonECC", h});
    }
    /* Class 4: 16C / 128GB AMD EPYC/Ryzen Dual-NVMe Dual-NIC */
    {
        HardwareReport h{};
        h.vendor = "AMD"; h.cpu_model = "AMD EPYC / Ryzen 16-Core";
        h.physical_cores = 16; h.logical_threads = 32; h.smt_active = true;
        h.ram_total_mb = 131072; h.ecc_active = true; h.ecc_mode = "AMD64 ECC";
        DiskInfo d1{}; d1.dev_path = "/dev/nvme0n1"; d1.transport = "NVMe PCIe"; d1.size_gb = 512;
        DiskInfo d2{}; d2.dev_path = "/dev/nvme1n1"; d2.transport = "NVMe PCIe"; d2.size_gb = 2048;
        h.disks.push_back(d1); h.disks.push_back(d2);
        NicInfo n1{}; n1.iface = "eth0"; n1.driver = "ixgbe"; n1.bus = "PCIe";
        NicInfo n2{}; n2.iface = "eth1"; n2.driver = "ixgbe"; n2.bus = "PCIe";
        h.nics.push_back(n1); h.nics.push_back(n2);
        cases.push_back({"16C_128GB_AMD_DualNVMe_DualNIC", h});
    }

    std::ostringstream js;
    js << "{";
    for (size_t i = 0; i < cases.size(); ++i) {
        if (i) js << ",";
        auto plan = generate_recommendations(cases[i].second);
        js << "\"" << cases[i].first << "\":" << recommendation_plan_to_json(plan);
    }
    js << "}";
    return js.str();
}

std::string build_state_json(const chrono::installer::InstallerUiState &st) {
    using chrono::profile::json_esc;
    std::string kcmd = chrono::installer::build_kernel_cmdline(st.cfg, st.hw, false);
    std::ostringstream js;
    js << "{"
       << "\"step\":" << st.step << ","
       << "\"revision\":" << st.revision << ","
       << "\"lan_ip\":\"" << json_esc(st.lan_ip) << "\","
       << "\"web_port\":" << st.web_port << ","
       << "\"pin_enabled\":" << (st.pin_enabled ? "true" : "false") << ","
       << "\"web_clients\":" << st.web_clients << ","
       << "\"target_disk\":\"" << json_esc(st.target_disk) << "\","
       << "\"existing_chrono\":" << (st.existing_chrono ? "true" : "false") << ","
       << "\"install_mode\":\"" << json_esc(st.install_mode) << "\","
       << "\"pull_github\":" << (st.pull_github ? "true" : "false") << ","
       << "\"github_latest_ver\":\"" << json_esc(st.github_latest_ver) << "\","
       << "\"admin_user\":\"" << json_esc(st.admin_user) << "\","
       << "\"installing\":" << (st.installing ? "true" : "false") << ","
       << "\"install_done\":" << (st.install_done ? "true" : "false") << ","
       << "\"install_ok\":" << (st.install_ok ? "true" : "false") << ","
       << "\"progress_pct\":" << st.progress_pct << ","
       << "\"status_line\":\"" << json_esc(st.status_line) << "\","
       << "\"kernel_cmdline\":\"" << json_esc(kcmd) << "\","
       << "\"cfg\":" << chrono::profile::serialize_system_profile(st.cfg) << ","
       << "\"hw\":" << chrono::installer::hardware_report_to_json(st.hw) << ","
       << "\"rec\":" << chrono::installer::recommendation_plan_to_json(st.rec) << ","
       << "\"logs\":[";
    for (size_t i = 0; i < st.logs.size(); ++i) {
        if (i) js << ",";
        js << "\"" << json_esc(st.logs[i]) << "\"";
    }
    js << "]}";
    return js.str();
}

void send_http(int fd, int code, const char *status, const char *ctype, const std::string &body) {
    std::ostringstream hdr;
    hdr << "HTTP/1.1 " << code << " " << status << "\r\n"
        << "Content-Type: " << ctype << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Connection: close\r\n"
        << "Cache-Control: no-store\r\n\r\n";
    std::string h = hdr.str();
    (void)::send(fd, h.data(), h.size(), MSG_NOSIGNAL);
    if (!body.empty()) (void)::send(fd, body.data(), body.size(), MSG_NOSIGNAL);
}

} /* namespace */

int main(int argc, char **argv) {
    std::signal(SIGINT,  on_sig);
    std::signal(SIGTERM, on_sig);
    std::signal(SIGPIPE, SIG_IGN);

    bool        probe_json   = false;
    bool        allow_loop   = false;
    bool        live_iso     = false;
    uint16_t    web_port     = 8080U;
    std::string forced_pin;
    std::string payload_dir  = "/toram/factory_payload";
    std::string render_dir;
    int         jitter_sec   = 2;

    for (int i = 1; i < argc; ++i) {
        std::string a(argv[i]);
        if (a == "--probe-json")                  probe_json = true;
        else if (a == "--live-iso")               live_iso   = true;
        else if (a == "--allow-loop")             allow_loop = true;
        else if (a == "--port" && i + 1 < argc)   web_port   = static_cast<uint16_t>(std::atoi(argv[++i]));
        else if (a == "--pin" && i + 1 < argc)    forced_pin = argv[++i];
        else if (a == "--payload-dir" && i + 1 < argc) payload_dir = argv[++i];
        else if (a == "--render-test" && i + 1 < argc) render_dir  = argv[++i];
        else if (a == "--jitter-sec" && i + 1 < argc)  jitter_sec  = std::atoi(argv[++i]);
    }
    (void)live_iso;

    /* Mode 1: Hardware Probe + 4-Class Recommendation Matrix JSON */
    if (probe_json) {
        auto hw   = chrono::installer::probe_local_hardware(jitter_sec, allow_loop);
        auto plan = chrono::installer::generate_recommendations(hw);
        std::printf("{\"hardware\":%s,\"recommendation\":%s,\"matrix_4class\":%s}\n",
                    chrono::installer::hardware_report_to_json(hw).c_str(),
                    chrono::installer::recommendation_plan_to_json(plan).c_str(),
                    build_4class_matrix_json().c_str());
        return 0;
    }

    /* Probe hardware & build initial state */
    chrono::installer::InstallerUiState ui{};
    ui.hw          = chrono::installer::probe_local_hardware(jitter_sec, allow_loop);
    ui.rec         = chrono::installer::generate_recommendations(ui.hw);
    ui.cfg         = ui.rec.profile;
    ui.target_disk = ui.rec.target_disk;
    ui.existing_chrono = chrono::installer::detect_existing_chrono_os(ui.target_disk);
    ui.install_mode    = ui.existing_chrono ? "upgrade" : "clean";
    ui.web_port    = web_port;
    ui.pin         = forced_pin.empty() ? make_4_digit_pin() : forced_pin;
    for (const auto &n : ui.hw.nics) {
        if (!n.ipv4.empty()) { ui.lan_ip = n.ipv4; break; }
    }

    chrono::installer::LocalGuiRenderer gui;
    (void)gui.open_display(1280U, 720U);

    /* Mode 2: Local DRM/FB GUI Rendering & Input Navigation Verification (--render-test) */
    if (!render_dir.empty()) {
        ::mkdir(render_dir.c_str(), 0755);
        std::vector<uint64_t> step_pixels;
        for (int s = 0; s < 7; ++s) {
            ui.step = s;
            if (s == 6) { ui.progress_pct = 75; ui.status_line = "Верифікація SHA-256 Slot B..."; }
            gui.render(ui);
            step_pixels.push_back(gui.count_ui_pixels());
            if (s == 1) (void)gui.save_ppm(render_dir + "/step1_cpu_tiles.ppm");
        }
        /* Simulate keyboard & mouse navigation */
        ui.step = 0;
        bool k_ok = gui.handle_key_or_click(ui, KEY_RIGHT) && (ui.step == 1);
        ui.mouse_x = static_cast<int>(gui.width() - 100U);
        ui.mouse_y = static_cast<int>(gui.height() - 35U);
        bool m_ok = gui.handle_key_or_click(ui, BTN_LEFT) && (ui.step == 2);
        std::printf("{\"ok\":true,\"backend\":\"%s\",\"width\":%u,\"height\":%u,"
                    "\"keyboard_nav\":%s,\"mouse_nav\":%s,\"step_ui_pixels\":[%llu,%llu,%llu,%llu,%llu,%llu,%llu]}\n",
                    gui.backend().c_str(), gui.width(), gui.height(),
                    k_ok ? "true" : "false", m_ok ? "true" : "false",
                    static_cast<unsigned long long>(step_pixels[0]),
                    static_cast<unsigned long long>(step_pixels[1]),
                    static_cast<unsigned long long>(step_pixels[2]),
                    static_cast<unsigned long long>(step_pixels[3]),
                    static_cast<unsigned long long>(step_pixels[4]),
                    static_cast<unsigned long long>(step_pixels[5]),
                    static_cast<unsigned long long>(step_pixels[6]));
        return 0;
    }

    /* Mode 3: Full Dual-Head Visual Installer (Local GUI + HTTP :web_port + UDP :50209 Beacon) */
    std::mutex ui_mu;
    std::atomic<bool> gui_dirty{true};

    /* UDP :50209 Discovery Beacon Thread */
    std::thread beacon_th([&]() {
        int bfd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (bfd < 0) return;
        int one = 1;
        ::setsockopt(bfd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
        struct sockaddr_in dst{};
        dst.sin_family      = AF_INET;
        dst.sin_addr.s_addr = htonl(INADDR_BROADCAST);
        dst.sin_port        = htons(50209U);
        while (!g_stop.load(std::memory_order_acquire)) {
            std::string msg;
            {
                std::lock_guard<std::mutex> lk(ui_mu);
                std::ostringstream os;
                os << "CHRONO_INSTALLER_LIVE ip=" << ui.lan_ip
                   << " port=" << ui.web_port
                   << " step=" << ui.step
                   << " cores=" << ui.hw.physical_cores
                   << " ram_gb=" << (ui.hw.ram_total_mb / 1024ULL)
                   << " cpu=\"" << ui.hw.cpu_model << "\"";
                msg = os.str();
            }
            (void)::sendto(bfd, msg.data(), msg.size(), MSG_DONTWAIT,
                           reinterpret_cast<const struct sockaddr *>(&dst), sizeof(dst));
            for (int i = 0; i < 20 && !g_stop.load(std::memory_order_acquire); ++i) ::usleep(100000);
        }
        ::close(bfd);
    });

    /* Local DRM/FB GUI + evdev Thread */
    std::thread gui_th([&]() {
        while (!g_stop.load(std::memory_order_acquire)) {
            bool redraw = gui_dirty.exchange(false, std::memory_order_acq_rel);
            {
                std::lock_guard<std::mutex> lk(ui_mu);
                if (gui.poll_input(ui)) redraw = true;
                if (redraw) gui.render(ui);
            }
            ::usleep(33000); /* 30 FPS local GUI */
        }
    });

    /* HTTP Server Loop */
    int sfd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sfd < 0) { g_stop.store(true); return 1; }
    int one = 1;
    ::setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa{};
    sa.sin_family      = AF_INET;
    sa.sin_addr.s_addr = INADDR_ANY;
    sa.sin_port        = htons(web_port);
    if (::bind(sfd, reinterpret_cast<struct sockaddr *>(&sa), sizeof(sa)) != 0 || ::listen(sfd, 16) != 0) {
        std::fprintf(stderr, "[chrono_installerd] Failed to bind HTTP port %u\n", web_port);
        g_stop.store(true);
        ::close(sfd);
        return 2;
    }

    std::fprintf(stderr, "[chrono_installerd] v1.3.0-installer listening on http://%s:%u (PIN=%s, GUI=%s)\n",
                 ui.lan_ip.c_str(), web_port, ui.pin.c_str(), gui.backend().c_str());

    struct timeval tv{0, 200000};
    ::setsockopt(sfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    std::thread worker_th;
    while (!g_stop.load(std::memory_order_acquire)) {
        int cfd = ::accept(sfd, nullptr, nullptr);
        if (cfd < 0) continue;
        struct timeval ctv{2, 0};
        ::setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &ctv, sizeof(ctv));

        std::string req;
        char buf[4096];
        size_t hdr_end = std::string::npos;
        size_t content_len = 0;
        while (req.size() < 65536U) {
            ssize_t n = ::recv(cfd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            req.append(buf, static_cast<size_t>(n));
            if (hdr_end == std::string::npos) {
                hdr_end = req.find("\r\n\r\n");
                if (hdr_end != std::string::npos) {
                    std::string hlc = req.substr(0, hdr_end);
                    for (char &ch : hlc) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                    size_t clp = hlc.find("content-length:");
                    if (clp != std::string::npos) {
                        content_len = static_cast<size_t>(std::strtoull(hlc.c_str() + clp + 15U, nullptr, 10));
                        if (content_len > 65536U) content_len = 65536U;
                    }
                }
            }
            if (hdr_end != std::string::npos && (req.size() - (hdr_end + 4U)) >= content_len) break;
        }
        if (hdr_end == std::string::npos) { ::close(cfd); continue; }
        size_t eol = req.find("\r\n");
        if (eol == std::string::npos) { ::close(cfd); continue; }
        std::string line0 = req.substr(0, eol);
        std::string method, path;
        {
            std::istringstream iss(line0);
            iss >> method >> path;
        }
        std::string body = req.substr(hdr_end + 4U, content_len);

        /* Extract X-Chrono-PIN header (case-insensitive for all HTTP clients) */
        std::string hdr_pin;
        {
            std::string req_lc = req.substr(0, hdr_end != std::string::npos ? hdr_end : req.size());
            for (char &ch : req_lc) {
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
            }
            size_t pp = req_lc.find("x-chrono-pin:");
            if (pp != std::string::npos) {
                pp += 13U;
                while (pp < req.size() && (req[pp] == ' ' || req[pp] == '\t')) ++pp;
                size_t pe = req.find("\r\n", pp);
                if (pe != std::string::npos) hdr_pin = req.substr(pp, pe - pp);
            }
        }

        if (method == "GET" && (path == "/" || path == "/index.html")) {
            send_http(cfd, 200, "OK", "text/html; charset=utf-8", kInstallerHtml);
        } else if (method == "GET" && path == "/api/v1/installer/state") {
            std::string js;
            {
                std::lock_guard<std::mutex> lk(ui_mu);
                if (ui.web_clients < 1) ui.web_clients = 1;
                js = build_state_json(ui);
            }
            gui_dirty.store(true, std::memory_order_release);
            send_http(cfd, 200, "OK", "application/json", js);
        } else if (method == "POST") {
            bool pin_ok = false;
            {
                std::lock_guard<std::mutex> lk(ui_mu);
                pin_ok = (!ui.pin_enabled || hdr_pin == ui.pin);
            }
            if (!pin_ok) {
                send_http(cfd, 401, "Unauthorized", "application/json", "{\"error\":\"PIN_REQUIRED\"}");
                ::close(cfd);
                continue;
            }

            if (path == "/api/v1/installer/step") {
                int64_t step = 0;
                if (chrono::profile::extract_int(body, "step", step)) {
                    std::lock_guard<std::mutex> lk(ui_mu);
                    ui.step = static_cast<int>(std::clamp<int64_t>(step, 0, 6));
                    ui.revision++;
                }
                gui_dirty.store(true, std::memory_order_release);
                send_http(cfd, 200, "OK", "application/json", "{\"ok\":true}");
            } else if (path == "/api/v1/installer/config") {
                std::lock_guard<std::mutex> lk(ui_mu);
                chrono::profile::extract_str(body, "hostname", ui.cfg.hostname);
                chrono::profile::extract_str(body, "cores_os_control", ui.cfg.cores_os_control);
                chrono::profile::extract_str(body, "cores_io_dma", ui.cfg.cores_io_dma);
                chrono::profile::extract_str(body, "cores_rt_audio", ui.cfg.cores_rt_audio);
                chrono::profile::extract_str(body, "cores_storage", ui.cfg.cores_storage);
                chrono::profile::extract_bool(body, "toram_enabled", ui.cfg.toram_enabled);
                chrono::profile::extract_bool(body, "nosmt", ui.cfg.nosmt);
                chrono::profile::extract_bool(body, "pcie_aspm_off", ui.cfg.pcie_aspm_off);
                chrono::profile::extract_bool(body, "cstate_lock", ui.cfg.cstate_lock);
                int64_t iv = 0;
                if (chrono::profile::extract_int(body, "rf64_preroll_sec", iv))
                    ui.cfg.rf64_preroll_sec = static_cast<uint32_t>(std::clamp<int64_t>(iv, 0, 120));
                if (chrono::profile::extract_int(body, "midi_soundbank_max_mb", iv))
                    ui.cfg.midi_soundbank_max_mb = static_cast<uint32_t>(std::clamp<int64_t>(iv, 256, 65536));
                if (chrono::profile::extract_int(body, "default_auto_air_policy", iv))
                    ui.cfg.default_auto_air_policy = static_cast<uint8_t>(std::clamp<int64_t>(iv, 0, 2));
                chrono::profile::extract_str(body, "target_disk", ui.target_disk);
                ui.existing_chrono = chrono::installer::detect_existing_chrono_os(ui.target_disk);
                chrono::profile::extract_str(body, "install_mode", ui.install_mode);
                chrono::profile::extract_bool(body, "pull_github", ui.pull_github);
                chrono::profile::extract_str(body, "github_base_url", ui.github_base_url);
                chrono::profile::extract_str(body, "admin_user", ui.admin_user);
                chrono::profile::extract_str(body, "admin_pass", ui.admin_pass);
                chrono::profile::extract_str(body, "ssh_pubkey", ui.ssh_pubkey);
                ui.revision++;
                gui_dirty.store(true, std::memory_order_release);
                send_http(cfd, 200, "OK", "application/json", "{\"ok\":true}");
            } else if (path == "/api/v1/installer/check-github") {
                std::string burl;
                {
                    std::lock_guard<std::mutex> lk(ui_mu);
                    burl = ui.github_base_url;
                }
                chrono::profile::extract_str(body, "github_base_url", burl);
                while (!burl.empty() && burl.back() == '/') burl.pop_back();
                std::string tmp_m = "/tmp/chrono_inst_gh_mnf.json";
                ::unlink(tmp_m.c_str());
                std::string cacert = (::access("/etc/ssl/certs/ca-certificates.crt", R_OK) == 0)
                                     ? "--cacert /etc/ssl/certs/ca-certificates.crt " : "";
                std::string cmd = (::access("/usr/bin/curl", X_OK) == 0)
                    ? ("/usr/bin/curl " + cacert + "--connect-timeout 5 --max-time 15 -fsSL -o '" + tmp_m + "' '" + burl + "/chrono_release.manifest'")
                    : ("/bin/wget -q -T 8 -O '" + tmp_m + "' '" + burl + "/chrono_release.manifest'");
                bool dl_ok = chrono::installer::run_shell_cmd(cmd);
                std::string raw;
                if (dl_ok) {
                    FILE *mf = std::fopen(tmp_m.c_str(), "rb");
                    if (mf) {
                        char mb[4096]; size_t mr = 0;
                        while ((mr = std::fread(mb, 1, sizeof(mb), mf)) > 0) raw.append(mb, mr);
                        std::fclose(mf);
                    }
                }
                ::unlink(tmp_m.c_str());
                uint8_t pk[32]{};
                chrono::manifest::ReleaseManifest mnf{};
                std::string merr;
                if (dl_ok && chrono::installer::get_trusted_pubkey(pk) &&
                    chrono::manifest::parse_and_verify_manifest(raw, pk, mnf, merr)) {
                    {
                        std::lock_guard<std::mutex> lk(ui_mu);
                        ui.github_latest_ver = mnf.version;
                        ui.revision++;
                    }
                    gui_dirty.store(true, std::memory_order_release);
                    send_http(cfd, 200, "OK", "application/json",
                              "{\"ok\":true,\"latest_version\":\"" + mnf.version + "\",\"ed25519_verified\":true}");
                } else {
                    send_http(cfd, 502, "Bad Gateway", "application/json",
                              "{\"ok\":false,\"error\":\"" + (merr.empty() ? std::string("GITHUB_UNREACHABLE") : merr) + "\"}");
                }
            } else if (path == "/api/v1/installer/install") {
                chrono::installer::InstallRequest ireq{};
                bool can_start = false;
                {
                    std::lock_guard<std::mutex> lk(ui_mu);
                    if (!ui.installing) {
                        chrono::profile::extract_str(body, "install_mode", ui.install_mode);
                        chrono::profile::extract_bool(body, "pull_github", ui.pull_github);
                        chrono::profile::extract_str(body, "github_base_url", ui.github_base_url);
                        ui.installing   = true;
                        ui.install_done = false;
                        ui.install_ok   = false;
                        ui.progress_pct = 1;
                        ui.step         = 6;
                        ui.logs.clear();
                        ireq.target_disk     = ui.target_disk;
                        ireq.payload_dir     = payload_dir;
                        ireq.install_mode    = ui.install_mode;
                        ireq.pull_github     = ui.pull_github;
                        ireq.github_base_url = ui.github_base_url;
                        ireq.admin_user      = ui.admin_user;
                        ireq.admin_pass      = ui.admin_pass;
                        ireq.ssh_pubkey      = ui.ssh_pubkey;
                        ireq.profile         = ui.cfg;
                        ireq.hw              = ui.hw;
                        can_start = true;
                    }
                }
                if (can_start) {
                    if (worker_th.joinable()) worker_th.join();
                    worker_th = std::thread([&, ireq]() {
                        auto cb = [&](int pct, const std::string &msg) {
                            std::lock_guard<std::mutex> lk(ui_mu);
                            ui.progress_pct = pct;
                            ui.status_line  = msg;
                            ui.logs.push_back("[" + std::to_string(pct) + "%] " + msg);
                            ui.revision++;
                            gui_dirty.store(true, std::memory_order_release);
                        };
                        bool ok = false;
                        if (ireq.install_mode == "upgrade") {
                            ok = chrono::installer::execute_ab_upgrade(ireq, cb);
                        } else {
                            chrono::installer::InstallRequest clean_req = ireq;
                            if (clean_req.pull_github) {
                                std::string dummy_ver;
                                clean_req.payload_dir = "/tmp/chrono_gh_payload";
                                ok = chrono::installer::pull_github_release_to_dir(
                                         clean_req.github_base_url, clean_req.payload_dir, dummy_ver, cb) &&
                                     chrono::installer::execute_disk_installation(clean_req, cb);
                            } else {
                                ok = chrono::installer::execute_disk_installation(clean_req, cb);
                            }
                        }
                        std::lock_guard<std::mutex> lk(ui_mu);
                        ui.installing   = false;
                        ui.install_done = true;
                        ui.install_ok   = ok;
                        ui.revision++;
                        gui_dirty.store(true, std::memory_order_release);
                    });
                    send_http(cfd, 200, "OK", "application/json", "{\"ok\":true,\"started\":true}");
                } else {
                    send_http(cfd, 409, "Conflict", "application/json", "{\"error\":\"ALREADY_INSTALLING\"}");
                }
            } else {
                send_http(cfd, 404, "Not Found", "application/json", "{\"error\":\"NOT_FOUND\"}");
            }
        } else {
            send_http(cfd, 404, "Not Found", "application/json", "{\"error\":\"NOT_FOUND\"}");
        }
        ::close(cfd);
    }

    if (worker_th.joinable()) worker_th.join();
    if (beacon_th.joinable()) beacon_th.join();
    if (gui_th.joinable())    gui_th.join();
    ::close(sfd);
    return 0;
}
