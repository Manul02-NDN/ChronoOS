/*
 * ChronoOS v1.8.1 Clean Web Admin Console (Single-Binary Asset, 0 CDN)
 * LanVid Studio Neutral Grey Design System (Auto / Light / Dark, Default UA / EN, 4-Tab RBAC UI).
 * Copyright (c) 2026 ChronoOS Contributors. Licensed under the MIT License.
 */

#pragma once

#include <string_view>

namespace chrono::webui {

inline constexpr std::string_view kAdminConsoleHtml = R"CHRONOHTML(<!DOCTYPE html>
<html lang="uk">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ChronoOS — Студійна Консоль Керування</title>
<style>
:root{
  --bg-canvas:#1F1F1F;--bg-topbar:#1F1F1F;--bg-card:#262626;--bg-card-hover:#2C2C2E;
  --bg-inset:#19191B;--bg-pill:#1A1A1C;--bg-pill-active:#343438;
  --border:#343438;--border-subtle:#2B2B2E;
  --text:#EBEBF0;--text-sec:#A1A1AA;--muted:#71717A;
  --cta-bg:#EAEAEF;--cta-text:#18181B;
  --btn-sec:#323236;--btn-sec-hover:#3E3E44;
  --blue:#4B8DF8;--blue-soft:rgba(75,141,248,0.16);
  --green:#38C172;--green-soft:rgba(56,193,114,0.15);
  --amber:#E5A043;--amber-soft:rgba(229,160,67,0.16);
  --red:#E85A5A;--red-soft:rgba(232,90,90,0.16);
  --ok:var(--green);--warn:var(--amber);
  --ui-scale:1;
}
html[data-theme="light"]{
  --bg-canvas:#F3F3F6;--bg-topbar:#FFFFFF;--bg-card:#FFFFFF;--bg-card-hover:#F8F8FA;
  --bg-inset:#ECECEF;--bg-pill:#E5E5EA;--bg-pill-active:#FFFFFF;
  --border:#D4D4D8;--border-subtle:#E4E4E7;
  --text:#18181B;--text-sec:#52525B;--muted:#71717A;
  --cta-bg:#18181B;--cta-text:#FFFFFF;
  --btn-sec:#E4E4E7;--btn-sec-hover:#D4D4D8;
  --blue:#2563EB;--blue-soft:rgba(37,99,235,0.12);
  --green:#16A34A;--green-soft:rgba(22,163,74,0.12);
  --amber:#D97706;--amber-soft:rgba(217,119,6,0.12);
  --red:#DC2626;--red-soft:rgba(220,38,38,0.12);
}
*{box-sizing:border-box;margin:0;padding:0}
body{background:var(--bg-canvas);color:var(--text);font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",Inter,Roboto,sans-serif;font-size:13px;line-height:1.45;zoom:var(--ui-scale)}
.topbar{height:54px;background:var(--bg-topbar);border-bottom:1px solid var(--border);display:flex;align-items:center;justify-content:space-between;padding:0 16px;gap:12px;position:sticky;top:0;z-index:40}
.brand{display:flex;align-items:center;gap:10px;min-width:0}
.logo{width:32px;height:32px;border-radius:50%;background:var(--blue-soft);border:1.5px solid var(--blue);color:var(--blue);display:flex;align-items:center;justify-content:center;font-weight:800;font-size:16px;flex-shrink:0}
.brand-title{font-weight:700;font-size:14px;letter-spacing:.2px}
.brand-sub{font-size:11px;color:var(--text-sec);white-space:nowrap;overflow:hidden;text-overflow:ellipsis;max-width:340px}
.nav-pill{display:flex;background:var(--bg-pill);border:1px solid var(--border);border-radius:10px;padding:3px;gap:3px;height:34px;align-items:center}
.nav-btn{border:none;background:transparent;color:var(--text-sec);padding:0 12px;height:26px;border-radius:7px;font-size:12px;font-weight:600;cursor:pointer;white-space:nowrap}
.nav-btn.active{background:var(--bg-pill-active);color:var(--text);box-shadow:0 1px 2px rgba(0,0,0,0.2)}
.top-actions{display:flex;align-items:center;gap:6px;flex-shrink:0}
.btn{position:relative;overflow:hidden;background:var(--btn-sec);border:1px solid var(--border);color:var(--text);padding:8px 13px;min-height:36px;border-radius:8px;font-size:12px;font-weight:600;cursor:pointer;white-space:nowrap;transition:background .09s ease,border-color .09s ease,transform .08s ease,box-shadow .12s ease}
.btn:hover{background:var(--btn-sec-hover);border-color:rgba(75,141,248,0.55);box-shadow:0 2px 8px rgba(0,0,0,0.18)}
.btn:active{transform:translateY(1px) scale(0.965)}
.btn:focus-visible{outline:2px solid var(--blue);outline-offset:1px}
.btn.cta{background:var(--cta-bg);color:var(--cta-text);border-color:transparent}
.btn.blue{background:var(--blue-soft);border-color:var(--blue);color:var(--blue)}
.btn.ok{background:var(--green-soft);border-color:var(--green);color:var(--green)}
.btn.warn{background:var(--amber-soft);border-color:var(--amber);color:var(--amber)}
.btn.danger{background:var(--red-soft);border-color:var(--red);color:var(--red)}
.btn.sm{padding:5px 10px;min-height:30px;font-size:11px;border-radius:6px}
.btn.is-busy{pointer-events:none;opacity:.82;padding-right:24px}
.btn.is-busy::after{content:"";position:absolute;right:7px;top:50%;width:11px;height:11px;margin-top:-6px;border:2px solid currentColor;border-top-color:transparent;border-radius:50%;animation:chronoSpin .6s linear infinite}
.btn.is-ok{border-color:#3FB950 !important;box-shadow:0 0 0 2px rgba(63,185,80,0.35) !important}
.btn.is-rejected{border-color:var(--red) !important;box-shadow:0 0 0 2px rgba(232,90,90,0.38) !important;animation:chronoShake .28s ease}
.btn.onair-live{background:#DC2626 !important;color:#FFF !important;border-color:#F87171 !important;box-shadow:0 0 14px rgba(220,38,38,0.65);animation:chronoPulseRed 1.8s ease-in-out infinite}
.btn .led{display:inline-block;width:7px;height:7px;border-radius:50%;margin-right:6px;background:var(--muted);vertical-align:middle;transition:background .12s,box-shadow .12s}
.btn.active-led .led,.btn.ok .led,.btn.blue .led{background:#3FB950;box-shadow:0 0 6px #3FB950}
.ripple-dot{position:absolute;border-radius:50%;background:rgba(255,255,255,0.28);transform:scale(0);animation:chronoRipple .38s ease-out forwards;pointer-events:none}
@keyframes chronoRipple{to{transform:scale(3.2);opacity:0}}
@keyframes chronoSpin{to{transform:rotate(360deg)}}
@keyframes chronoShake{0%,100%{transform:translateX(0)}22%{transform:translateX(-5px)}45%{transform:translateX(5px)}70%{transform:translateX(-3px)}88%{transform:translateX(3px)}}
@keyframes chronoPulseRed{0%,100%{box-shadow:0 0 10px rgba(220,38,38,0.55)}50%{box-shadow:0 0 20px rgba(248,113,113,0.9)}}
@keyframes wsBreathe{0%,100%{opacity:1;transform:scale(1)}50%{opacity:.45;transform:scale(.82)}}
@keyframes tabFadeIn{from{opacity:0;transform:translateY(4px)}to{opacity:1;transform:translateY(0)}}
.tab-pane.active{display:block;animation:tabFadeIn .14s ease-out}
.ws-led{display:inline-block;width:8px;height:8px;border-radius:50%;background:#3FB950;box-shadow:0 0 7px #3FB950;margin-right:6px;vertical-align:middle;animation:wsBreathe 2.2s ease-in-out infinite}
.ws-led.offline{background:#E5A043;box-shadow:0 0 7px #E5A043;animation:none}
/* Live Toast Stack */
#toastStack{position:fixed;right:16px;bottom:16px;z-index:200;display:flex;flex-direction:column;gap:8px;pointer-events:none;max-width:360px}
.toast-card{pointer-events:auto;position:relative;overflow:hidden;background:var(--bg-card);border:1px solid var(--border);border-left:4px solid var(--blue);border-radius:10px;padding:10px 14px 12px;box-shadow:0 10px 28px rgba(0,0,0,0.38);font-size:12px;font-weight:600;cursor:pointer;animation:toastIn .22s cubic-bezier(0.22,1,0.36,1)}
.toast-card.ok{border-left-color:#3FB950}
.toast-card.warn{border-left-color:var(--amber)}
.toast-card.err{border-left-color:var(--red)}
.toast-bar{position:absolute;left:0;bottom:0;height:2.5px;background:currentColor;opacity:.45;width:100%;animation:toastBar 3.2s linear forwards}
@keyframes toastIn{from{opacity:0;transform:translateX(24px) scale(0.96)}to{opacity:1;transform:translateX(0) scale(1)}}
@keyframes toastBar{from{width:100%}to{width:0}}
/* Floating Slider Bubble & Matrix Hover Card */
#sliderTip,#mxHoverTip{position:fixed;display:none;pointer-events:none;z-index:180;background:var(--bg-card);border:1px solid var(--blue);color:var(--text);padding:4px 9px;border-radius:7px;font-size:11px;font-weight:600;box-shadow:0 6px 18px rgba(0,0,0,0.35);white-space:nowrap}
.banner{display:none;padding:7px 16px;font-size:12px;align-items:center;justify-content:space-between;gap:10px;border-bottom:1px solid var(--border)}
.banner.warn{background:var(--amber-soft);color:var(--text)}
.banner.info{background:var(--blue-soft);color:var(--text)}
.banner.danger{background:var(--red-soft);color:var(--text)}
.main{max-width:1440px;margin:0 auto;padding:16px}
.grid2{display:grid;grid-template-columns:1fr 1fr;gap:14px}
.grid3{display:grid;grid-template-columns:repeat(3,1fr);gap:14px}
@media(max-width:1024px){.grid2,.grid3{grid-template-columns:1fr}}
.card{background:var(--bg-card);border:1px solid var(--border);border-radius:12px;padding:14px 16px;margin-bottom:14px}
.card-h{display:flex;justify-content:space-between;align-items:center;gap:8px;margin-bottom:10px;flex-wrap:wrap}
.card-title{font-size:13px;font-weight:700;letter-spacing:.2px}
.sub-pill{display:inline-flex;background:var(--bg-pill);border:1px solid var(--border);border-radius:9px;padding:3px;gap:3px;margin-bottom:14px}
.sub-btn{border:none;background:transparent;color:var(--text-sec);padding:5px 12px;border-radius:6px;font-size:12px;font-weight:600;cursor:pointer}
.sub-btn.active{background:var(--bg-pill-active);color:var(--text)}
.field{margin-bottom:10px}
.field label{display:block;font-size:11px;color:var(--text-sec);margin-bottom:4px;font-weight:600}
input[type=text],input[type=password],input[type=number],select,textarea{width:100%;background:var(--bg-inset);border:1px solid var(--border);color:var(--text);padding:7px 10px;border-radius:8px;font-size:12px}
input[type=range]{width:100%;accent-color:var(--blue)}
.row{display:flex;gap:8px;align-items:center;flex-wrap:wrap}
.mono{font-family:Consolas,"SFMono-Regular",Menlo,monospace;font-size:11px}
.muted{color:var(--text-sec);font-size:12px}
.badge{display:inline-flex;align-items:center;padding:2px 8px;border-radius:999px;font-size:11px;font-weight:600;background:var(--bg-inset);border:1px solid var(--border);color:var(--text-sec)}
.badge.ok{background:var(--green-soft);border-color:var(--green);color:var(--green)}
.badge.warn{background:var(--amber-soft);border-color:var(--amber);color:var(--amber)}
.badge.danger{background:var(--red-soft);border-color:var(--red);color:var(--red)}
.dropzone{border:1.5px dashed var(--border);background:var(--bg-inset);border-radius:10px;padding:14px;text-align:center;cursor:pointer;transition:border-color .15s}
.dropzone:hover,.dropzone.drag{border-color:var(--blue);background:var(--blue-soft)}
.list-box{background:var(--bg-inset);border:1px solid var(--border);border-radius:8px;max-height:220px;overflow:auto;padding:6px}
.list-item{display:flex;justify-content:space-between;align-items:center;gap:8px;padding:6px 8px;border-bottom:1px solid var(--border-subtle);font-size:12px}
.list-item:last-child{border-bottom:none}
.tab-pane{display:none}
.tab-pane.active{display:block}
.sub-pane{display:none}
.sub-pane.active{display:block}
/* Auth Screen */
#authWrap{min-height:calc(100vh - 54px);display:flex;align-items:center;justify-content:center;padding:24px}
.auth-card{width:100%;max-width:440px;background:var(--bg-card);border:1px solid var(--border);border-radius:14px;padding:22px}
/* Talent Full-Screen Mixer */
#talentWrap{display:none;max-width:1180px;margin:0 auto;padding:16px}
.talent-grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(135px,1fr));gap:12px;margin-top:12px}
.talent-ch{background:var(--bg-card);border:1px solid var(--border);border-radius:12px;padding:12px;text-align:center}
/* VB-Grid Matrix */
.vb-table{border-collapse:collapse;font-size:11px;font-family:Consolas,monospace;width:100%}
.vb-table th,.vb-table td{border:1px solid var(--border);padding:5px 7px;text-align:center;white-space:nowrap}
.vb-table th{background:var(--bg-inset);color:var(--text-sec);cursor:pointer}
.vb-cell{cursor:pointer;user-select:none;min-width:48px}
.vb-cell:hover{outline:1.5px solid var(--blue)}
.vb-ctx{position:fixed;display:none;background:var(--bg-card);border:1px solid var(--blue);border-radius:9px;padding:4px;z-index:100;min-width:190px;box-shadow:0 8px 24px rgba(0,0,0,0.4)}
.vb-ctx button{display:block;width:100%;text-align:left;background:transparent;border:none;color:var(--text);padding:6px 10px;border-radius:6px;font-size:12px;cursor:pointer}
.vb-ctx button:hover{background:var(--blue-soft);color:var(--blue)}
/* Diagnostics CPU Grid */
.cpu-grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(130px,1fr));gap:8px;margin-top:8px}
.cpu-tile{background:var(--bg-inset);border:1px solid var(--border);border-radius:8px;padding:8px;font-size:11px}
.cpu-tile.rt{border-color:var(--green)}
.cpu-tile.io{border-color:var(--blue)}
.cpu-tile.disk{border-color:var(--amber)}
details{background:var(--bg-inset);border:1px solid var(--border);border-radius:8px;padding:8px 10px;margin-top:8px}
summary{cursor:pointer;font-weight:600;font-size:12px;color:var(--text-sec)}
</style>
</head>
<body>

<header class="topbar">
  <div class="brand">
    <div class="logo">~</div>
    <div>
      <div class="brand-title">ChronoOS <span class="badge" id="verBadge">v2.3.0</span> <span class="badge mono" id="lastActPill" style="display:none"></span></div>
      <div class="brand-sub"><span class="ws-led" id="wsPulseDot"></span><span id="liveSummary">Онлайн • 48 кГц • RT &lt; 10 мкс • Очікування підключення</span></div>
    </div>
  </div>

  <nav class="nav-pill" id="mainNav" style="display:none">
    <button class="nav-btn active" id="nav-0" onclick="showTab(0)" data-ua="Пульт ефіру" data-en="Live &amp; Record">Пульт ефіру</button>
    <button class="nav-btn" id="nav-1" onclick="showTab(1)" data-ua="Матриця та LAN" data-en="Matrix &amp; LAN">Матриця та LAN</button>
    <button class="nav-btn" id="nav-2" onclick="showTab(2)" data-ua="Сцена та MIDI" data-en="Stage &amp; MIDI">Сцена та MIDI</button>
    <button class="nav-btn" id="nav-3" onclick="showTab(3)" data-ua="Система та Доступ" data-en="System &amp; Access" style="display:none">Система та Доступ</button>
  </nav>

  <div class="top-actions">
    <button class="btn warn sm" id="reqBadgeBtn" style="display:none" onclick="openRequestsPane()">+0 Запитів</button>
    <button class="btn sm" id="onAirBtn" style="display:none" onclick="toggleOnAir()">ON AIR</button>
    <div class="row" style="gap:2px">
      <button class="btn sm" onclick="stepUiScale(-0.1)" title="Зменшити масштаб">-</button>
      <span class="badge mono" id="scaleLbl">100%</span>
      <button class="btn sm" onclick="stepUiScale(0.1)" title="Збільшити масштаб">+</button>
    </div>
    <button class="btn sm" id="tactileSfxBtn" onclick="toggleTactileSfx()" title="Тактильний клік підтвердження">🔇 Відгук</button>
    <button class="btn sm" id="themeBtn" onclick="cycleTheme()">Авто</button>
    <button class="btn sm" id="langBtn" onclick="toggleLang()">UA</button>
    <button class="btn sm" id="profileBtn" style="display:none" onclick="doLogout()">👤 Вийти</button>
  </div>
</header>

<div id="netRollbackBanner" class="banner danger">
  <span id="netRollbackTxt">Увага: транзакція мережі активна — підтвердіть зміни до відкату.</span>
  <button class="btn cta sm" onclick="confirmNetwork()">Підтвердити мережу</button>
</div>
<div id="osUpdBanner" class="banner info">
  <span id="osUpdTxt">Доступне оновлення ChronoOS</span>
  <div class="row">
    <button class="btn cta sm" onclick="downloadInstallGithub()">Оновити зараз</button>
    <button class="btn sm" onclick="updPref('later')">Пізніше</button>
    <button class="btn sm" onclick="updPref('skip')">Пропустити</button>
  </div>
</div>
<div id="defaultCredsBanner" class="banner warn">
  <span>Використовується стандартний пароль <b>admin / admin</b>. Рекомендуємо змінити пароль для захисту ефіру.</span>
  <div class="row">
    <button class="btn cta sm" onclick="openUsersPane()">Змінити пароль</button>
    <button class="btn sm" onclick="dismissDefaultCreds()">Залишити поки</button>
  </div>
</div>

<!-- ==================== UNAUTHENTICATED SCREEN ==================== -->
<section id="authWrap">
  <div class="auth-card">
    <div style="text-align:center;margin-bottom:14px">
      <div class="logo" style="margin:0 auto 8px;width:42px;height:42px;font-size:20px">~</div>
      <h2 style="font-size:17px" data-ua="Вхід до консолі ChronoOS" data-en="Sign In to ChronoOS">Вхід до консолі ChronoOS</h2>
      <p class="muted" data-ua="Локальний сервер трансляції та сценічного звуку" data-en="Real-time broadcast &amp; stage audio appliance">Локальний сервер трансляції та сценічного звуку</p>
    </div>

    <div class="sub-pill" style="display:flex;width:100%">
      <button class="sub-btn active" id="authTabIn" style="flex:1" onclick="setAuthTab(0)" data-ua="Увійти" data-en="Sign In">Увійти</button>
      <button class="sub-btn" id="authTabReq" style="flex:1" onclick="setAuthTab(1)" data-ua="Подати запит на доступ" data-en="Request Access">Подати запит на доступ</button>
    </div>

    <div id="authPaneIn">
      <div class="field"><label data-ua="Нік (логін)" data-en="Username">Нік (логін)</label><input id="inUser" type="text" value="admin" autocomplete="username"></div>
      <div class="field"><label data-ua="Пароль" data-en="Password">Пароль</label>
        <div class="row" style="flex-wrap:nowrap">
          <input id="inPass" type="password" value="admin" autocomplete="current-password">
          <button class="btn" type="button" onclick="togglePassEye()" title="Показати пароль">👁</button>
        </div>
      </div>
      <button class="btn cta" style="width:100%;padding:9px" onclick="doLogin()" data-ua="Увійти" data-en="Sign In">Увійти</button>
    </div>

    <div id="authPaneReq" style="display:none">
      <div class="field"><label data-ua="Бажаний нік" data-en="Desired Username">Бажаний нік</label><input id="reqUser" type="text" placeholder="engineer1"></div>
      <div class="field"><label data-ua="Пароль" data-en="Password">Пароль</label><input id="reqPass" type="password" placeholder="••••••"></div>
      <div class="field"><label data-ua="Потрібна роль" data-en="Requested Role">Потрібна роль</label>
        <select id="reqRole" onchange="onReqRoleChange()">
          <option value="Engineer">Звукорежисер (Engineer)</option>
          <option value="Talent">Музикант — Навушники (Aux 1..16)</option>
          <option value="Observer">Спостерігач (Тільки перегляд + PFL)</option>
          <option value="Admin">Адміністратор (Admin)</option>
        </select>
      </div>
      <div class="field" id="reqAuxRow" style="display:none"><label data-ua="Лінія навушників (Aux 1..16)" data-en="Headphone Bus (Aux 1..16)">Лінія навушників (Aux 1..16)</label><input id="reqAux" type="number" min="1" max="16" value="1"></div>
      <div class="field"><label data-ua="Коментар для адміністратора" data-en="Note for Admin">Коментар для адміністратора</label><input id="reqNote" type="text" placeholder="FOH / Гітара / Ефір"></div>
      <button class="btn cta" style="width:100%;padding:9px" onclick="submitRoleRequest()" data-ua="Надіслати запит" data-en="Submit Request">Надіслати запит</button>
      <div id="reqWaitBox" class="muted" style="margin-top:8px"></div>
    </div>

    <div id="authMsg" class="muted" style="margin-top:10px;text-align:center"></div>

    <details style="margin-top:14px">
      <summary data-ua="Вхід за сервісним токеном" data-en="Sign in with service token">Вхід за сервісним токеном</summary>
      <div class="row" style="margin-top:8px;flex-wrap:nowrap">
        <input id="inToken" type="password" placeholder="Bearer token...">
        <button class="btn sm" onclick="doTokenLogin()">OK</button>
      </div>
    </details>
  </div>
</section>

<!-- ==================== TALENT FULL-SCREEN IEM MIXER ==================== -->
<section id="talentWrap">
  <div class="card">
    <div class="card-h">
      <div>
        <div class="card-title" id="talentTitle">Персональний мікшер навушників — Лінія Aux 1</div>
        <div class="muted">Сенсорний режим музиканта: зміни впливають лише на ваші навушники</div>
      </div>
      <button class="btn sm" onclick="resetTalentMix()">Скинути в 0.0 дБ</button>
    </div>
    <div id="talentFaders" class="talent-grid"></div>
  </div>
</section>

<!-- ==================== MAIN 4-TAB WORKSPACE ==================== -->
<main class="main" id="workspace" style="display:none">

  <!-- TAB 0: ПУЛЬТ ЕФІРУ (LIVE & RECORD) -->
  <section class="tab-pane active" id="tab-0">
    <div class="grid2">
      <div class="card">
        <div class="card-h">
          <span class="card-title" data-ua="Багатоканальний запис (260-ch RF64) та Архів" data-en="Multitrack Recording (260-ch RF64) &amp; Archive">Багатоканальний запис (260-ch RF64) та Архів</span>
          <span class="badge" id="recStateBadge">Готовий (30 с пре-рол)</span>
        </div>
        <div class="row" style="margin-bottom:10px">
          <button class="btn ok" onclick="recAction('start')" data-write="1">Почати запис (30 с пре-рол)</button>
          <button class="btn danger" onclick="recAction('stop')" data-write="1">Зупинити запис</button>
          <button class="btn sm" onclick="refreshVault()">Оновити архів</button>
        </div>
        <div id="vaultList" class="list-box"><div class="muted">Завантаження списку записів...</div></div>
      </div>

      <div class="card">
        <div class="card-h">
          <span class="card-title" data-ua="Прослухати у браузері (Remote PFL · ulac256.wasm)" data-en="Browser Remote PFL (ulac256.wasm)">Прослухати у браузері (Remote PFL · ulac256.wasm)</span>
          <span class="badge mono" id="pflKbps">0 кбіт/с</span>
        </div>
        <div class="grid3">
          <div class="field"><label>Джерело</label>
            <select id="pflSrcType">
              <option value="1">Головний вихід сцени (PA)</option>
              <option value="0">Окремий канал (1..256)</option>
              <option value="2">Навушники (Aux 1..16)</option>
              <option value="3">Шина звукорежисера (Cue)</option>
            </select>
          </div>
          <div class="field"><label>Номер каналу / лінії</label><input id="inPflCh" type="number" min="0" max="255" value="0"></div>
          <div class="field"><label>Профіль потоку</label>
            <select id="pflProf">
              <option value="0">Без втрат L0 (LAN)</option>
              <option value="2">Економний L2 (WAN)</option>
            </select>
          </div>
        </div>
        <div class="row">
          <button class="btn blue" onclick="startPfl()">Прослухати (PFL)</button>
          <button class="btn" onclick="stopPfl()">Зупинити PFL</button>
          <span class="muted" id="pflStatus">Зупинено</span>
        </div>
      </div>
    </div>

    <div class="grid2">
      <div class="card">
        <div class="card-h">
          <span class="card-title" data-ua="Віртуальний саундчек (Мультитрек-плеєр)" data-en="Virtual Soundcheck (Multitrack Player)">Віртуальний саундчек (Мультитрек-плеєр)</span>
          <span class="badge mono" id="mtBadge">ЗУПИНЕНО</span>
        </div>
        <div id="mtDrop" class="dropzone" onclick="document.getElementById('mtFiles').click()" data-write="1">
          <b>Перетягніть WAV-доріжки (стеми) сюди</b> або натисніть для вибору файлів (24-біт / 48 кГц)
          <input id="mtFiles" type="file" multiple accept=".wav,.rf64" style="display:none" onchange="uploadMultitrackFiles(this.files)">
        </div>
        <div class="row" style="margin-top:10px">
          <button class="btn ok sm" onclick="mtCmd('play')" data-write="1">▶ Старт</button>
          <button class="btn sm" onclick="mtCmd('pause')" data-write="1">⏸ Пауза</button>
          <button class="btn danger sm" onclick="mtCmd('stop')" data-write="1">⏹ Стоп</button>
          <button class="btn sm" onclick="mtToggleLoop()" id="mtLoopBtn" data-write="1">🔁 Петля A-B</button>
          <select id="mtModeSel" style="width:auto" onchange="mtSetMode()" data-write="1">
            <option value="1">Віртуальний саундчек (у пульт)</option>
            <option value="2">Прямий LAN-спліт (у студію)</option>
          </select>
          <label class="row muted" style="gap:4px"><input id="mtPinChk" type="checkbox" checked> Закріпити в ECC RAM</label>
          <span class="mono muted" id="mtTime">00:00 / 00:00</span>
        </div>
        <div style="height:6px;background:var(--bg-inset);border-radius:4px;margin:8px 0;overflow:hidden">
          <div id="mtSeekFill" style="height:100%;width:0%;background:var(--blue)"></div>
        </div>
        <div id="mtSessions" class="list-box"></div>
        <details>
          <summary>Тестова демо-сесія (генератор 16-канального гурту)</summary>
          <div class="row" style="margin-top:8px">
            <button class="btn sm blue" onclick="mtGenDemo()" data-write="1">Згенерувати 16-ch демо-бенд (60 с)</button>
            <span class="muted" id="mtUploadMsg"></span>
          </div>
        </details>
      </div>

      <div class="card">
        <div class="card-h">
          <span class="card-title" data-ua="Концертні сцени (64 пресети)" data-en="Concert Scenes (64 Presets)">Концертні сцени (64 пресети)</span>
          <button class="btn sm" onclick="refreshScenes()">Оновити</button>
        </div>
        <div class="row" style="margin-bottom:10px">
          <input id="scSlot" type="number" min="0" max="63" value="0" style="width:70px">
          <input id="scName" type="text" placeholder="Назва сцени (напр. Гурт — Саундчек)" style="flex:1">
          <button class="btn blue sm" onclick="saveScene()" data-write="1">Зберегти</button>
          <button class="btn ok sm" onclick="recallScene()" data-write="1">Викликати</button>
        </div>
        <div id="scenesList" class="list-box"></div>
      </div>
    </div>
  </section>

  <!-- TAB 1: ПОКАНАЛЬНА МАТРИЦЯ PRO (HTML5 CANVAS 2D HiDPI 60 FPS) -->
  <section class="tab-pane" id="tab-1">
    <div class="card">
      <div class="card-h">
        <div>
          <div class="card-title" data-ua="Поканальна Матриця Pro (ChronoFabric 512×512 · 60 FPS Canvas)" data-en="Channel Matrix Pro (ChronoFabric 512×512 · 60 FPS Canvas)">Поканальна Матриця Pro (ChronoFabric 512×512 · 60 FPS Canvas)</div>
          <div class="muted" id="tieLineBox">Лінія зв'язку (Сцена ↔ Студія): Готова</div>
        </div>
        <div class="row">
          <button class="btn sm" onclick="vbSceneAction('A',event)" data-write="1">A</button>
          <button class="btn sm" onclick="vbSceneAction('B',event)" data-write="1">B</button>
          <button class="btn sm" onclick="vbSceneAction('C',event)" data-write="1">C</button>
          <button class="btn sm" onclick="vbSceneAction('D',event)" data-write="1">D</button>
          <button class="btn sm" id="vbSaveArmBtn" onclick="vbToggleSaveArm()" data-write="1" data-ua="Зберегти" data-en="Save">Зберегти</button>
          <button class="btn sm blue" id="vbLoopGuardBtn" onclick="vbToggleLoopGuard()" data-write="1">Loop Guard: УВІМК</button>
          <button class="btn sm" onclick="refreshFabric(true)" data-ua="Оновити LAN" data-en="Scan LAN">Оновити LAN</button>
        </div>
      </div>
      <div class="row" style="margin-bottom:8px">
        <input type="text" id="mxSrcFilter" placeholder="🔍 Фільтр джерел..." oninput="mxRebuildAxes();mxDraw()" style="width:170px">
        <input type="text" id="mxDstFilter" placeholder="🔍 Фільтр приймачів..." oninput="mxRebuildAxes();mxDraw()" style="width:170px">
        <button class="btn sm" id="mxActiveBtn" onclick="mxToggleActiveOnly()" data-ua="Тільки активні" data-en="Active Only">Тільки активні</button>
        <button class="btn sm" id="mxStereoBtn" onclick="mxToggleStereo()" data-ua="Поканально" data-en="Mono Ch">Поканально</button>
        <button class="btn sm" id="mxDensBtn" onclick="mxCycleDensity()">26px</button>
        <button class="btn sm" onclick="mxFilterIemPhones()" data-ua="📱 Phone 1..16" data-en="📱 Phone 1..16">📱 Phone 1..16</button>
        <button class="btn sm" onclick="vbExpandAll(false)" data-ua="Розгорнути всі" data-en="Expand All">Розгорнути всі</button>
        <button class="btn sm" onclick="vbExpandAll(true)" data-ua="Згорнути всі" data-en="Collapse All">Згорнути всі</button>
        <button class="btn sm ok" onclick="mxPaintDiagPreset()" data-write="1" data-ua="Діагональ 1:1" data-en="Diagonal 1:1">Діагональ 1:1</button>
        <button class="btn sm warn" onclick="mxClearPfl()" data-ua="Скинути PFL" data-en="Clear PFL">Скинути PFL</button>
      </div>
      <div id="fabricTopo" class="row" style="margin-bottom:6px;gap:6px">Автопошук пристроїв у локальній мережі (CPU 0–1)...</div>
      <div id="fabricDevDrawer" style="display:none;margin-bottom:8px;padding:8px 10px;border:1px solid var(--border);border-radius:8px;background:var(--bg-inset)"></div>
      <div id="vbGridWrap" style="position:relative;width:100%;height:560px;border:1px solid var(--border);border-radius:10px;overflow:hidden;background:var(--bg-inset)">
        <canvas id="mxCanvas" style="width:100%;height:100%;display:block;cursor:crosshair"></canvas>
      </div>
      <div id="vbGridMsg" class="mono muted" style="margin-top:8px">Наведіть курсор на клітинку: ЛКМ — маршрут 0.0 dB · Тягнути ЛКМ — діагональ 1:1 · Alt+Колесо — Trim dB · ПКМ — меню</div>
    </div>
  </section>

  <!-- TAB 2: СЦЕНА ТА MIDI (3 SUB-PILLS) -->
  <section class="tab-pane" id="tab-2">
    <div class="sub-pill">
      <button class="sub-btn active" id="s2-0" onclick="showSub(2,0)" data-ua="Мікрофони та Обробка" data-en="Mics &amp; Channel DSP">Мікрофони та Обробка</button>
      <button class="sub-btn" id="s2-1" onclick="showSub(2,1)" data-ua="Звукові карти Auto-Air" data-en="Audio Interfaces Auto-Air">Звукові карти Auto-Air</button>
      <button class="sub-btn" id="s2-2" onclick="showSub(2,2)" data-ua="MIDI та Метроном" data-en="MIDI &amp; Click">MIDI та Метроном</button>
    </div>

    <div class="sub-pane active" id="sub-2-0">
      <div class="card">
        <div class="card-h">
          <span class="card-title" data-ua="64-канальний міст рівнів та Канальна лінійка" data-en="64-Channel Meter Bridge &amp; Channel Strip">64-канальний міст рівнів та Канальна лінійка</span>
          <span class="badge" id="audStat">Затримка DSP: 0.0 мс</span>
        </div>
        <canvas id="meterCanvas" width="1200" height="96" style="width:100%;height:96px;background:var(--bg-inset);border-radius:8px;border:1px solid var(--border);margin-bottom:12px"></canvas>
        <div class="grid2">
          <div>
            <div class="field"><label>Канал сцени (1..64)</label><input id="stCh" type="number" min="0" max="63" value="0"></div>
            <div class="field"><label>Точка відбору цифрового спліту в студію</label>
              <select id="stTap" onchange="setSplitTap()" data-write="1">
                <option value="0">До обробки — Bit-Exact L0 (Преамп)</option>
                <option value="1">Після фільтра НЧ та де-хаму (Post-Clean)</option>
              </select>
            </div>
          </div>
          <div>
            <div class="field"><label>Преамп: <b id="preValLbl">0.0 дБ</b> · <span id="preAutoComp" style="color:var(--green)">Автокомпенсація студії: 0.0 дБ</span></label>
              <input id="stPreamp" type="range" min="-120" max="360" value="0" oninput="onPreampSlide()" data-write="1">
            </div>
            <div class="field"><label>Фейдер залу: <b id="fadValLbl">0.0 дБ</b></label>
              <input id="stFader" type="range" min="-600" max="120" value="0" oninput="applyStageFader()" data-write="1">
            </div>
          </div>
        </div>
        <div class="row">
          <button class="btn blue sm" onclick="applyEqBoost()" data-write="1">8-смуговий EQ (+6 дБ @ 1 кГц)</button>
          <button class="btn warn sm" onclick="killFeedback()" data-write="1">Подавити заводку (1 клік)</button>
          <button class="btn sm" onclick="toggleHotSpare()" data-write="1">Резерв мікрофона A/B</button>
          <span class="muted" id="stageMsg"></span>
        </div>
      </div>
    </div>

    <div class="sub-pane" id="sub-2-1">
      <div class="card">
        <div class="card-h">
          <span class="card-title">Фізичні звукові карти (USB / PCIe ALSA MMAP + Auto-Air)</span>
          <button class="btn sm" onclick="refreshAudioDevices()">Сканувати пристрої</button>
        </div>
        <div class="row" style="margin-bottom:10px">
          <label class="muted">Політика автовиводу в ефір (Auto-Air):</label>
          <select id="autoAirSel" style="width:auto" onchange="setAutoAirPolicy()" data-write="1">
            <option value="0">Вимкнено (тільки вручну)</option>
            <option value="1">Автопідхоплення безпечно (тиша + fade-in)</option>
            <option value="2">Авто-маршрутизація 1:1 одразу</option>
          </select>
        </div>
        <div id="audioDevList" class="list-box"></div>
      </div>
    </div>

    <div class="sub-pane" id="sub-2-2">
      <div class="card">
        <div class="card-h">
          <span class="card-title">256-голосний синтезатор (ECC RAM), LAN MIDI та Метроном</span>
          <button class="btn sm" onclick="refreshMidi()">Оновити MIDI</button>
        </div>
        <div class="row" style="margin-bottom:10px">
          <label class="muted">Темп метронома (BPM):</label>
          <input id="clickBpm" type="number" min="40" max="240" value="120" style="width:84px">
          <button class="btn ok sm" onclick="toggleClick(true)" data-write="1">Старт кліку</button>
          <button class="btn sm" onclick="toggleClick(false)" data-write="1">Стоп кліку</button>
          <button class="btn blue sm" onclick="sendMidiTestNote()" data-write="1">Тест-нота (C4)</button>
          <span class="muted" id="midiStatus">Готово</span>
        </div>
        <div id="midiDevList" class="list-box"></div>
      </div>
    </div>
  </section>

  <!-- TAB 3: СИСТЕМА ТА ДОСТУП (ADMIN ONLY — 4 SUB-PILLS) -->
  <section class="tab-pane" id="tab-3">
    <div class="sub-pill">
      <button class="sub-btn active" id="s3-0" onclick="showSub(3,0)" data-ua="Користувачі" data-en="Users &amp; Roles">Користувачі</button>
      <button class="sub-btn" id="s3-1" onclick="showSub(3,1)" data-ua="Оновлення ОС" data-en="OS Updates">Оновлення ОС</button>
      <button class="sub-btn" id="s3-2" onclick="showSub(3,2)" data-ua="Мережа" data-en="Network">Мережа</button>
      <button class="sub-btn" id="s3-3" onclick="showSub(3,3)" data-ua="Діагностика та Ядра" data-en="Diagnostics &amp; Cores">Діагностика та Ядра</button>
    </div>

    <div class="sub-pane active" id="sub-3-0">
      <div class="grid2">
        <div class="card">
          <div class="card-h"><span class="card-title">Активні користувачі та зміна пароля</span><button class="btn sm" onclick="refreshUsers()">Оновити</button></div>
          <div class="row" style="margin-bottom:10px">
            <input id="newPassOld" type="password" placeholder="Поточний пароль" style="flex:1">
            <input id="newPassVal" type="password" placeholder="Новий пароль" style="flex:1">
            <button class="btn cta sm" onclick="changeOwnPassword()">Змінити мій пароль</button>
          </div>
          <div id="usersList" class="list-box"></div>
        </div>
        <div class="card">
          <div class="card-h"><span class="card-title">Запити на доступ (Схвалення ролей)</span><button class="btn sm" onclick="refreshRequests()">Оновити</button></div>
          <div id="reqsList" class="list-box"></div>
        </div>
      </div>
    </div>

    <div class="sub-pane" id="sub-3-1">
      <div class="grid2">
        <div class="card">
          <div class="card-h"><span class="card-title">Онлайн та USB оновлення ОС (A/B + Ed25519)</span><span class="badge mono" id="otaSlotBadge">Слот A</span></div>
          <div class="row" style="margin-bottom:10px">
            <button class="btn blue sm" onclick="checkGithubRelease()">Перевірити GitHub</button>
            <button class="btn ok sm" onclick="downloadInstallGithub()">Встановити з GitHub</button>
            <button class="btn sm" onclick="runSmartUpdate()">Каскад USB → GitHub</button>
          </div>
          <div class="row" style="margin-bottom:8px">
            <label class="row muted"><input id="autoChkGh" type="checkbox" checked onchange="setAutoCheckGh(this.checked)"> Тиха автоперевірка оновлень у фоні</label>
          </div>
          <div id="otaMsg" class="mono muted"></div>
        </div>
        <div class="card">
          <div class="card-h"><span class="card-title">Завантаження локального пакета (.ota / staging)</span></div>
          <div class="row">
            <input id="stgFile" type="file" style="flex:1">
            <button class="btn sm" onclick="uploadStaging()">Завантажити</button>
          </div>
          <progress id="stgProg" value="0" max="100" style="width:100%;margin-top:8px"></progress>
          <div id="stgMsg" class="mono muted" style="margin-top:4px"></div>
        </div>
      </div>
    </div>

    <div class="sub-pane" id="sub-3-2">
      <div class="card">
        <div class="card-h"><span class="card-title">Мережа LAN та WireGuard WAN (60-с безпечний відкат)</span><button class="btn sm" onclick="refreshNet()">Оновити</button></div>
        <div class="grid3">
          <div class="field"><label>IPv4-адреса (CIDR)</label><input id="netIp" type="text" placeholder="192.0.2.200/24"></div>
          <div class="field"><label>Шлюз (Gateway)</label><input id="netGw" type="text" placeholder="192.0.2.1"></div>
          <div class="field"><label>MTU</label><input id="netMtu" type="number" value="1500"></div>
        </div>
        <div class="row">
          <button class="btn warn sm" onclick="applyNetwork()">Застосувати з 60-с відкатом</button>
          <button class="btn ok sm" onclick="confirmNetwork()">Підтвердити налаштування</button>
          <span class="muted" id="netMsg"></span>
        </div>
      </div>
    </div>

    <div class="sub-pane" id="sub-3-3">
      <div class="card">
        <div class="card-h">
          <span class="card-title" id="cpuMapTitle">Карта ізоляції фізичних ядер процесора</span>
          <span class="badge ok mono" id="rtJitterBadge">RT P99: — мкс</span>
        </div>
        <div id="cpuGrid" class="cpu-grid"></div>
      </div>
      <div class="card">
        <div class="card-h"><span class="card-title">Журнал подій безпеки та системи</span><button class="btn sm" onclick="clearEventLog()">Очистити</button></div>
        <div id="evtBox" class="list-box mono"></div>
        <details>
          <summary>Інженерне тестування мережі (HiL NetEm)</summary>
          <div class="row" style="margin-top:8px">
            <input id="netemLoss" type="number" value="0" min="0" max="50" style="width:90px"> <span class="muted">% втрат</span>
            <input id="netemDelay" type="number" value="0" min="0" max="200" style="width:90px"> <span class="muted">мс затримки</span>
            <button class="btn warn sm" onclick="applyNetem()">Застосувати NetEm</button>
          </div>
        </details>
      </div>
    </div>
  </section>
</main>

<div id="vbCtxMenu" class="vb-ctx">
  <button onclick="vbCtxAction('unity')">Скинути 0.0 дБ (Bit-Exact)</button>
  <button onclick="vbCtxAction('minus3')">Послабити -3.0 дБ</button>
  <button onclick="vbCtxAction('plus3')">Підсилити +3.0 дБ</button>
  <button onclick="vbCtxAction('phase')">Інверсія фази (Ø)</button>
  <button onclick="vbCtxAction('mute')">Вимкнути / Увімкнути (Mute)</button>
  <button onclick="vbCtxAction('del')" style="color:var(--red)">Видалити маршрут</button>
</div>
<div id="toastStack" aria-live="polite"></div>
<div id="sliderTip"></div>
<div id="mxHoverTip"></div>

<script>
let token = localStorage.getItem('chrono_tok') || '';
let curUser = '', curRole = '', curAux = 1;
let uiLang = localStorage.getItem('chrono_lang') || 'UA';
let themeMode = localStorage.getItem('chrono_theme') || 'auto';
let uiScale = parseFloat(localStorage.getItem('chrono_scale') || '1') || 1;
let onAirLocked = false, hsState = 0, mtLoopOn = false;
let vbState = { nodes: [], routes: [], loopGuard: true, saveArmed: false, collapsed: {} };
let vbCtxTarget = null;
let reqPollTimer = null, ws = null;
let pflWs = null, pflCtx = null, pflNode = null;

let lastClickedBtn = null;
let tactileSfxOn = localStorage.getItem('chrono_sfx') === '1';
let tactileAudioCtx = null;
let wsLastMsgTs = Date.now();
let meterCur = new Float32Array(64).fill(-60);
let meterHold = new Float32Array(64).fill(-60);
let meterHoldT = new Float32Array(64).fill(0);
let meterTarget = new Float32Array(64).fill(-60);
let mxPulses = [];

function playTactileTick(ok){
  if (navigator.vibrate) { try { navigator.vibrate(ok ? 8 : [14, 24, 14]); } catch(_){} }
  if (!tactileSfxOn) return;
  try {
    if (!tactileAudioCtx) tactileAudioCtx = new (window.AudioContext || window.webkitAudioContext)();
    const o = tactileAudioCtx.createOscillator(), g = tactileAudioCtx.createGain();
    o.type = 'triangle'; o.frequency.value = ok ? 920 : 280;
    g.gain.setValueAtTime(0.035, tactileAudioCtx.currentTime);
    g.gain.exponentialRampToValueAtTime(0.0001, tactileAudioCtx.currentTime + 0.025);
    o.connect(g); g.connect(tactileAudioCtx.destination);
    o.start(); o.stop(tactileAudioCtx.currentTime + 0.028);
  } catch(_){}
}
function toggleTactileSfx(){
  tactileSfxOn = !tactileSfxOn;
  localStorage.setItem('chrono_sfx', tactileSfxOn ? '1' : '0');
  const b = document.getElementById('tactileSfxBtn');
  if (b) { b.textContent = tactileSfxOn ? '🔊 Відгук' : '🔇 Відгук'; b.className = tactileSfxOn ? 'btn sm blue' : 'btn sm'; }
  playTactileTick(true);
  showToast(tactileSfxOn ? '✓ Тактильний аудіо-відгук увімкнено' : 'Тактильний аудіо-відгук вимкнено', 'ok');
}
function showToast(msg, kind){
  const st = document.getElementById('toastStack'); if (!st) return;
  while (st.childElementCount >= 3) st.firstChild.remove();
  const d = document.createElement('div');
  d.className = 'toast-card ' + (kind || 'ok');
  d.innerHTML = '<div>' + String(msg).replace(/</g,'&lt;') + '</div><div class="toast-bar"></div>';
  d.onclick = () => d.remove();
  st.appendChild(d);
  setTimeout(() => { if (d.parentNode) d.remove(); }, 3250);
  const pill = document.getElementById('lastActPill');
  if (pill) { pill.style.display = 'inline-flex'; pill.textContent = String(msg).slice(0, 34); }
}
function statusReasonText(status, data){
  if (status === 423) return '🔒 Дію заблоковано: спочатку вимкніть захист прямого ефіру ON AIR';
  if (status === 409) return '⚠ Заблоковано захистом Loop Guard: виявлено звукову петлю (Shift+Клік для примусу)';
  if (status === 403) return '⛔ Недостатньо прав вашої ролі для цієї дії';
  if (status === 401) return '🔑 Сесія завершилася — увійдіть повторно';
  if (status === 0)   return '⚡ Сервер не відповів — перевірте з\'єднання LAN';
  return '⚠ Помилка HTTP ' + status + (data && data.error ? (': ' + data.error) : '');
}
async function uiAction(el, okLabel, reqFn){
  const btn = el || lastClickedBtn;
  let busyTimer = null;
  if (btn && btn.classList) {
    busyTimer = setTimeout(() => btn.classList.add('is-busy'), 45);
  }
  try {
    const res = await reqFn();
    if (busyTimer) clearTimeout(busyTimer);
    if (btn && btn.classList) btn.classList.remove('is-busy');
    const st = (res && typeof res.status === 'number') ? res.status : 200;
    if (st >= 200 && st < 300) {
      if (btn && btn.classList) { btn.classList.add('is-ok'); setTimeout(() => btn.classList.remove('is-ok'), 850); }
      playTactileTick(true);
      if (okLabel) showToast('✓ ' + okLabel, 'ok');
    } else {
      if (btn && btn.classList) { btn.classList.add('is-rejected'); setTimeout(() => btn.classList.remove('is-rejected'), 320); }
      playTactileTick(false);
      showToast(statusReasonText(st, res && res.data), st === 423 || st === 409 ? 'warn' : 'err');
    }
    return res;
  } catch (e) {
    if (busyTimer) clearTimeout(busyTimer);
    if (btn && btn.classList) { btn.classList.remove('is-busy'); btn.classList.add('is-rejected'); setTimeout(() => btn.classList.remove('is-rejected'), 320); }
    playTactileTick(false);
    showToast(statusReasonText(0, null), 'err');
    return { status: 0, data: {} };
  }
}

document.addEventListener('pointerdown', (e) => {
  const b = e.target && e.target.closest ? e.target.closest('.btn,.nav-btn,.sub-btn') : null;
  if (!b) return;
  lastClickedBtn = b;
  const rc = b.getBoundingClientRect();
  const dot = document.createElement('span');
  const sz = Math.max(rc.width, rc.height);
  dot.className = 'ripple-dot';
  dot.style.width = dot.style.height = sz + 'px';
  dot.style.left = (e.clientX - rc.left - sz / 2) + 'px';
  dot.style.top = (e.clientY - rc.top - sz / 2) + 'px';
  b.appendChild(dot);
  setTimeout(() => dot.remove(), 400);
});

function hdrs(extra){ const h = Object.assign({}, extra||{}); if (token) h['Authorization'] = 'Bearer ' + token; return h; }
async function api(url, opts){
  opts = opts || {};
  opts.headers = hdrs(opts.headers);
  return fetch(url, opts);
}
async function apiPost(url, obj, labelOpt){
  const lbl = labelOpt !== undefined ? labelOpt : (lastClickedBtn ? (lastClickedBtn.textContent || '').trim() : '');
  return uiAction(lastClickedBtn, lbl, async () => {
    const r = await api(url, { method:'POST', headers:{'Content-Type':'application/json'}, body: JSON.stringify(obj||{}) });
    let d = {}; try { d = await r.json(); } catch(_){}
    return { status: r.status, data: d };
  });
}

/* Theme, Scale & Language */
const mqLight = window.matchMedia('(prefers-color-scheme: light)');
function applyTheme(){
  const light = themeMode === 'light' || (themeMode === 'auto' && mqLight.matches);
  document.documentElement.setAttribute('data-theme', light ? 'light' : 'dark');
  const b = document.getElementById('themeBtn');
  if (b) b.textContent = themeMode === 'auto' ? (uiLang==='UA'?'Авто':'Auto') : (themeMode === 'light' ? '☀' : '☾');
}
mqLight.addEventListener('change', applyTheme);
function cycleTheme(){
  themeMode = themeMode === 'auto' ? 'light' : (themeMode === 'light' ? 'dark' : 'auto');
  localStorage.setItem('chrono_theme', themeMode);
  applyTheme();
}
function stepUiScale(d){
  uiScale = Math.max(0.8, Math.min(1.3, Math.round((uiScale + d) * 10) / 10));
  localStorage.setItem('chrono_scale', String(uiScale));
  document.documentElement.style.setProperty('--ui-scale', String(uiScale));
  const l = document.getElementById('scaleLbl'); if (l) l.textContent = Math.round(uiScale * 100) + '%';
}
function applyLang(){
  document.documentElement.lang = uiLang === 'UA' ? 'uk' : 'en';
  document.getElementById('langBtn').textContent = uiLang;
  document.querySelectorAll('[data-ua]').forEach(el => {
    el.textContent = uiLang === 'UA' ? el.getAttribute('data-ua') : el.getAttribute('data-en');
  });
  applyTheme();
}
function toggleLang(){
  uiLang = uiLang === 'UA' ? 'EN' : 'UA';
  localStorage.setItem('chrono_lang', uiLang);
  applyLang();
}

/* Navigation & RBAC Layout */
function showTab(i){
  for (let k = 0; k < 4; ++k) {
    const p = document.getElementById('tab-' + k);
    const b = document.getElementById('nav-' + k);
    if (p) p.classList.toggle('active', k === i);
    if (b) b.classList.toggle('active', k === i);
  }
  if (i === 0) { refreshVault(); refreshMt(); refreshScenes(); }
  if (i === 1) { refreshFabric(); }
  if (i === 2) { refreshAudioDevices(); refreshMidi(); }
  if (i === 3) { refreshUsers(); refreshRequests(); refreshUpdateStatus(); refreshNet(); }
}
function showSub(tab, idx){
  for (let k = 0; k < 4; ++k) {
    const p = document.getElementById('sub-' + tab + '-' + k);
    const b = document.getElementById('s' + tab + '-' + k);
    if (p) p.classList.toggle('active', k === idx);
    if (b) b.classList.toggle('active', k === idx);
  }
}
function openRequestsPane(){ showTab(3); showSub(3, 0); refreshRequests(); }
function openUsersPane(){ showTab(3); showSub(3, 0); refreshUsers(); }

function applyRbacView(role, user, auxBus){
  curRole = role || ''; curUser = user || ''; curAux = auxBus || 1;
  const isAuth = !!token && !!curRole;
  document.getElementById('authWrap').style.display = isAuth ? 'none' : 'flex';
  document.getElementById('profileBtn').style.display = isAuth ? 'inline-block' : 'none';
  document.getElementById('profileBtn').textContent = '👤 ' + curUser + ' • ' + (uiLang==='UA'?'Вийти':'Logout');
  if (!isAuth) {
    document.getElementById('mainNav').style.display = 'none';
    document.getElementById('workspace').style.display = 'none';
    document.getElementById('talentWrap').style.display = 'none';
    document.getElementById('onAirBtn').style.display = 'none';
    document.getElementById('reqBadgeBtn').style.display = 'none';
    return;
  }
  const rUp = curRole.toUpperCase();
  const isTalent = rUp.includes('TALENT');
  const isAdmin = rUp.includes('ADMIN') || rUp.includes('OWNER');
  const isObs = rUp.includes('OBSERVER');

  document.getElementById('talentWrap').style.display = isTalent ? 'block' : 'none';
  document.getElementById('workspace').style.display = isTalent ? 'none' : 'block';
  document.getElementById('mainNav').style.display = isTalent ? 'none' : 'flex';
  document.getElementById('onAirBtn').style.display = (!isTalent && !isObs) ? 'inline-block' : 'none';
  document.getElementById('nav-2').style.display = isObs ? 'none' : 'inline-block';
  document.getElementById('nav-3').style.display = isAdmin ? 'inline-block' : 'none';

  document.querySelectorAll('[data-write="1"]').forEach(el => {
    el.disabled = isObs;
    el.style.opacity = isObs ? '0.45' : '1';
  });

  if (isTalent) {
    renderTalentMixer(curAux);
  } else {
    showTab(0);
    connectTelemetryWs();
    if (isAdmin) refreshRequests();
  }
}

/* Auth Flows */
function setAuthTab(i){
  document.getElementById('authPaneIn').style.display = i === 0 ? 'block' : 'none';
  document.getElementById('authPaneReq').style.display = i === 1 ? 'block' : 'none';
  document.getElementById('authTabIn').classList.toggle('active', i === 0);
  document.getElementById('authTabReq').classList.toggle('active', i === 1);
}
function togglePassEye(){
  const p = document.getElementById('inPass');
  p.type = p.type === 'password' ? 'text' : 'password';
}
function onReqRoleChange(){
  const v = document.getElementById('reqRole').value;
  document.getElementById('reqAuxRow').style.display = v === 'Talent' ? 'block' : 'none';
}
async function doLogin(){
  const u = document.getElementById('inUser').value.trim();
  const p = document.getElementById('inPass').value;
  const r = await apiPost('/api/v1/auth/login', { username: u, password: p });
  if (r.status === 200 && r.data.token) {
    token = r.data.token;
    localStorage.setItem('chrono_tok', token);
    document.getElementById('authMsg').textContent = '';
    if (r.data.default_credentials_active) document.getElementById('defaultCredsBanner').style.display = 'flex';
    applyRbacView(r.data.role || 'Admin', r.data.username || u, r.data.aux_bus || 1);
  } else {
    document.getElementById('authMsg').textContent = 'Помилка входу: ' + (r.data.error || ('HTTP ' + r.status));
  }
}
async function doTokenLogin(){
  token = document.getElementById('inToken').value.trim();
  if (!token) return;
  localStorage.setItem('chrono_tok', token);
  await checkSession();
}
function doLogout(){
  token = ''; localStorage.removeItem('chrono_tok');
  document.getElementById('defaultCredsBanner').style.display = 'none';
  if (ws) { try { ws.close(); } catch(_){} ws = null; }
  applyRbacView('', '', 1);
}
async function checkSession(){
  if (!token) { applyRbacView('', '', 1); return; }
  try {
    const r = await api('/api/v1/auth/me');
    if (r.status === 200) {
      const d = await r.json();
      if (d.default_credentials_active) document.getElementById('defaultCredsBanner').style.display = 'flex';
      applyRbacView(d.role || 'Admin', d.username || 'admin', d.aux_bus || 1);
      return;
    }
  } catch(_){}
  doLogout();
}
async function submitRoleRequest(){
  const u = document.getElementById('reqUser').value.trim();
  const p = document.getElementById('reqPass').value;
  const role = document.getElementById('reqRole').value;
  const aux = parseInt(document.getElementById('reqAux').value || '1', 10);
  const note = document.getElementById('reqNote').value.trim();
  const r = await apiPost('/api/v1/auth/request-role', { username: u, password: p, role: role, aux_bus: aux, note: note });
  const wb = document.getElementById('reqWaitBox');
  if (r.status === 200 || r.status === 201) {
    wb.textContent = 'Запит надіслано. Очікування підтвердження адміністратором...';
    if (reqPollTimer) clearInterval(reqPollTimer);
    reqPollTimer = setInterval(async () => {
      const lr = await apiPost('/api/v1/auth/login', { username: u, password: p });
      if (lr.status === 200 && lr.data.token) {
        clearInterval(reqPollTimer); reqPollTimer = null;
        token = lr.data.token; localStorage.setItem('chrono_tok', token);
        applyRbacView(lr.data.role || role, lr.data.username || u, lr.data.aux_bus || aux);
      }
    }, 3000);
  } else {
    wb.textContent = 'Помилка запиту: ' + (r.data.error || r.status);
  }
}
async function dismissDefaultCreds(){
  document.getElementById('defaultCredsBanner').style.display = 'none';
  await apiPost('/api/v1/auth/dismiss-default-prompt', {});
}

/* Talent IEM Mixer + Mobile Wi-Fi IEM (<5 ms) QR & APK Download */
function renderTalentMixer(bus){
  document.getElementById('talentTitle').textContent = 'Персональний мікшер навушників — Лінія Aux ' + bus;
  const stems = ['Загальний рівень','Вокал','Гітара','Клавіші','Ударні','Бас','Метроном','Плейбек'];
  const qrCard = `<div class="talent-ch" style="min-width:210px"><div style="font-weight:700;margin-bottom:4px">ChronoIEM CMON2 (&lt;5 ms)</div>`+
    `<div class="mono muted" style="margin-bottom:6px">Phone ${bus} • UDP :50220 / :50221</div>`+
    `<img src="/api/v1/iem/qr?bus=${bus}" alt="IEM QR" style="width:140px;height:140px;background:#fff;border-radius:8px;padding:4px">`+
    `<div class="row" style="justify-content:center;margin-top:8px"><a class="btn sm blue" href="/download/ChronoIEM-Monitor.apk" download>Завантажити Android APK</a></div></div>`;
  document.getElementById('talentFaders').innerHTML = qrCard + stems.map((nm, i) =>
    `<div class="talent-ch"><div style="font-weight:700;margin-bottom:8px">${nm}</div>`+
    `<div class="mono muted" id="talVal${i}">0.0 дБ</div>`+
    `<input type="range" min="-600" max="60" value="0" style="margin:10px 0" oninput="sendTalentFader(${bus},${i-1},${i},this.value)">`+
    `<div class="row" style="justify-content:center"><button class="btn sm" onclick="sendTalentFader(${bus},${i-1},${i},-600)">Mute</button></div></div>`
  ).join('');
}
async function sendTalentFader(bus, stemCh, idx, val){
  const el = document.getElementById('talVal' + idx);
  if (el) el.textContent = (parseInt(val,10)/10).toFixed(1) + ' дБ';
  const body = { aux_bus_id: bus, master_gain_x10: parseInt(val, 10) };
  if (stemCh >= 0) body.stem_ch = stemCh;
  await apiPost('/api/v1/audio/aux', body);
}
function resetTalentMix(){ renderTalentMixer(curAux); }

/* Live & Record, Vault, Remote PFL, Multitrack, Scenes */
async function toggleOnAir(){
  onAirLocked = !onAirLocked;
  await apiPost('/api/v1/system/on-air', { locked: onAirLocked });
  const b = document.getElementById('onAirBtn');
  if (b) { b.className = onAirLocked ? 'btn danger sm' : 'btn sm'; b.textContent = onAirLocked ? '● ON AIR' : 'ON AIR'; }
}
async function recAction(act){
  const r = await apiPost('/api/v1/audio/recorder', { action: act });
  document.getElementById('recStateBadge').textContent = act === 'start' ? '● ЗАПИС (260-ch RF64)' : 'Зупинено (30 с пре-рол)';
  document.getElementById('recStateBadge').className = act === 'start' ? 'badge danger' : 'badge';
  if (r.status === 200) refreshVault();
}
async function refreshVault(){
  try {
    const r = await api('/api/v1/vault/list');
    if (r.status !== 200) return;
    const d = await r.json();
    const box = document.getElementById('vaultList');
    box.innerHTML = (d.files || []).map(f =>
      `<div class="list-item"><span class="mono">${f.name} (${((f.bytes||0)/1048576).toFixed(1)} MiB)</span>`+
      `<a class="btn sm" href="/api/v1/vault/download?file=${encodeURIComponent(f.name)}" target="_blank">Скачати</a></div>`
    ).join('') || '<div class="muted" style="padding:6px">Архів записів порожній.</div>';
  } catch(_){}
}
function startPfl(){
  stopPfl();
  const srcType = parseInt(document.getElementById('pflSrcType').value, 10);
  const idx = parseInt(document.getElementById('inPflCh').value || '0', 10);
  const prof = parseInt(document.getElementById('pflProf').value, 10);
  const proto = location.protocol === 'https:' ? 'wss://' : 'ws://';
  pflWs = new WebSocket(proto + location.host + '/ws/pfl?token=' + encodeURIComponent(token) + '&src=' + srcType + '&ch=' + idx + '&profile=' + prof);
  pflWs.binaryType = 'arraybuffer';
  document.getElementById('pflStatus').textContent = 'Підключення PFL...';
  pflWs.onopen = () => { document.getElementById('pflStatus').textContent = '● Прослуховування активне'; };
  pflWs.onmessage = ev => {
    const kb = ev.data && ev.data.byteLength ? Math.round((ev.data.byteLength * 8 * 50) / 1000) : 0;
    document.getElementById('pflKbps').textContent = kb + ' кбіт/с';
  };
  pflWs.onclose = () => { document.getElementById('pflStatus').textContent = 'Зупинено'; };
}
function stopPfl(){
  if (pflWs) { try { pflWs.close(); } catch(_){} pflWs = null; }
  if (pflCtx) { try { pflCtx.close(); } catch(_){} pflCtx = null; }
  document.getElementById('pflStatus').textContent = 'Зупинено';
}
function fmtSec(fr, sr){ const s = Math.floor((fr||0)/(sr||48000)); return String(Math.floor(s/60)).padStart(2,'0')+':'+String(s%60).padStart(2,'0'); }
async function refreshMt(){
  try {
    const r = await api('/api/v1/multitrack/list');
    if (r.status !== 200) return;
    const j = await r.json();
    const p = j.player || {};
    const stN = ['ЗУПИНЕНО','ГРАЄ','ПАУЗА','ЗАВАНТАЖЕННЯ'];
    document.getElementById('mtBadge').textContent = (stN[p.state]||'ГОТОВО') + (p.pin_to_ram ? ' • ECC RAM' : ' • XFS');
    document.getElementById('mtTime').textContent = fmtSec(p.pos_frame, p.sample_rate) + ' / ' + fmtSec(p.total_frames, p.sample_rate);
    const pct = p.total_frames ? Math.min(100, (p.pos_frame * 100) / p.total_frames) : 0;
    document.getElementById('mtSeekFill').style.width = pct.toFixed(1) + '%';
    document.getElementById('mtModeSel').value = String(p.mode || 1);
    document.getElementById('mtPinChk').checked = !!p.pin_to_ram;
    document.getElementById('mtSessions').innerHTML = (j.sessions || []).map(s =>
      `<div class="list-item"><span><b>${s.title||s.id}</b> (${s.channels} кан., ${fmtSec(s.total_frames, s.sample_rate)})</span>`+
      `<div class="row"><button class="btn sm blue" onclick="mtLoad('${s.id}',0)" data-write="1">З диска</button>`+
      `<button class="btn sm ok" onclick="mtLoad('${s.id}',1)" data-write="1">У RAM</button>`+
      `<button class="btn sm danger" onclick="mtDel('${s.id}')" data-write="1">Вид.</button></div></div>`
    ).join('') || '<div class="muted" style="padding:6px">Немає завантажених сесій. Перетягніть WAV-файли вище.</div>';
  } catch(_){}
}
async function uploadMultitrackFiles(files){
  if (!files || !files.length) return;
  const msg = document.getElementById('mtUploadMsg');
  msg.textContent = 'Створення сесії...';
  const cr = await apiPost('/api/v1/multitrack/session/create', { title: 'Сесія ' + new Date().toLocaleTimeString(), pin_to_ram: document.getElementById('mtPinChk').checked });
  const sid = cr.data.session_id;
  if (!sid) { msg.textContent = 'Помилка створення сесії'; return; }
  for (let i = 0; i < files.length; ++i) {
    msg.textContent = 'Завантаження ' + (i+1) + '/' + files.length + ': ' + files[i].name;
    await api('/api/v1/multitrack/session/upload?session_id=' + encodeURIComponent(sid) + '&name=' + encodeURIComponent(files[i].name), { method:'POST', body: files[i] });
  }
  await apiPost('/api/v1/multitrack/session/finalize', { session_id: sid });
  msg.textContent = 'Готово (' + files.length + ' доріжок)';
  refreshMt();
}
async function mtCmd(act){ await apiPost('/api/v1/multitrack/transport', { action: act }); refreshMt(); }
async function mtToggleLoop(){ mtLoopOn = !mtLoopOn; await apiPost('/api/v1/multitrack/transport', { action:'loop', loop_enabled: mtLoopOn }); document.getElementById('mtLoopBtn').className = mtLoopOn ? 'btn sm blue' : 'btn sm'; }
async function mtSetMode(){ await apiPost('/api/v1/multitrack/transport', { action:'mode', mode: parseInt(document.getElementById('mtModeSel').value, 10) }); }
async function mtLoad(sid, pin){ await apiPost('/api/v1/multitrack/transport', { action:'load', session_id: sid, pin_to_ram: !!pin }); refreshMt(); }
async function mtDel(sid){ await apiPost('/api/v1/multitrack/session/delete', { session_id: sid }); refreshMt(); }
async function mtGenDemo(){
  document.getElementById('mtUploadMsg').textContent = 'Генерація 16-канального демо-бенду...';
  await apiPost('/api/v1/multitrack/demo/generate', { channels: 16, duration_s: 60 });
  document.getElementById('mtUploadMsg').textContent = 'Демо-сесію створено';
  refreshMt();
}
async function refreshScenes(){
  try {
    const r = await api('/api/v1/audio/scenes');
    if (r.status !== 200) return;
    const d = await r.json();
    document.getElementById('scenesList').innerHTML = (d.scenes || []).map(s =>
      `<div class="list-item"><span><b>#${s.slot}</b> ${s.name||'Без назви'}</span>`+
      `<button class="btn sm ok" onclick="recallSceneById(${s.slot})" data-write="1">Викликати</button></div>`
    ).join('') || '<div class="muted" style="padding:6px">Збережених сцен ще немає.</div>';
  } catch(_){}
}
async function saveScene(){
  const slot = parseInt(document.getElementById('scSlot').value || '0', 10);
  const name = document.getElementById('scName').value.trim() || ('Сцена ' + slot);
  await apiPost('/api/v1/audio/scenes', { action:'save', slot: slot, name: name });
  refreshScenes();
}
async function recallScene(){ await recallSceneById(parseInt(document.getElementById('scSlot').value || '0', 10)); }
async function recallSceneById(slot){ await apiPost('/api/v1/audio/scenes', { action:'recall', slot: slot }); }

/* VB-Grid LAN Matrix */
function vbToggleSaveArm(){
  vbState.saveArmed = !vbState.saveArmed;
  const b = document.getElementById('vbSaveArmBtn');
  if (b) b.className = vbState.saveArmed ? 'btn sm warn' : 'btn sm';
  document.getElementById('vbGridMsg').textContent = vbState.saveArmed ? 'Натисніть Сцена A/B/C/D (або Shift+Click) для збереження' : '';
}
async function vbSceneAction(slot, ev){
  const doSave = vbState.saveArmed || (ev && ev.shiftKey);
  const r = await apiPost(doSave ? '/api/v1/fabric/scene/save' : '/api/v1/fabric/scene/load', { name: 'quick_' + slot });
  vbState.saveArmed = false;
  document.getElementById('vbSaveArmBtn').className = 'btn sm';
  document.getElementById('vbGridMsg').textContent = (doSave ? 'Збережено' : 'Завантажено') + ' сцену ' + slot + ' (HTTP ' + r.status + ')';
  if (!doSave) refreshFabric();
}
async function vbToggleLoopGuard(){
  const next = !vbState.loopGuard;
  const r = await apiPost('/api/v1/fabric/route', { action:'set_loop_guard', enabled: next });
  if (r.status === 200) vbState.loopGuard = next;
  const b = document.getElementById('vbLoopGuardBtn');
  b.textContent = 'Захист петель: ' + (vbState.loopGuard ? 'УВІМК' : 'ВИМК');
  b.className = vbState.loopGuard ? 'btn sm blue' : 'btn sm warn';
}
function vbExpandAll(col){ (vbState.nodes||[]).forEach(n => { vbState.collapsed[n.node_id] = !!col; }); renderVbGrid(); }
function vbToggleNode(nid){ vbState.collapsed[nid] = !vbState.collapsed[nid]; renderVbGrid(); }
async function vbPatchCell(sn, sd, sc, dn, dd, dc, ev){
  const force = !!(ev && ev.shiftKey);
  const ex = (vbState.routes||[]).find(rt => rt.src_node===sn && rt.src_dev_id===sd && rt.src_ch===sc && rt.dst_node===dn && rt.dst_dev_id===dd && rt.dst_ch===dc);
  if (ex) {
    await apiPost('/api/v1/fabric/route', { action:'remove', route_id: ex.route_id });
    document.getElementById('vbGridMsg').textContent = 'Видалено маршрут #' + ex.route_id;
  } else {
    const r = await apiPost('/api/v1/fabric/route', { src_node: sn, src_dev_id: sd, src_ch: sc, dst_node: dn, dst_dev_id: dd, dst_ch: dc, gain_db_x10: 0, force: force });
    document.getElementById('vbGridMsg').textContent = r.status === 200 ? ('Зʼєднано ' + sn + ' → ' + dn + ' (0.0 дБ Bit-Exact)') : ('Заблоковано захистом петель: ' + JSON.stringify(r.data));
  }
  refreshFabric();
}
function vbOpenCtx(ev, sn, sd, dn, dd){
  ev.preventDefault();
  const rt = (vbState.routes||[]).find(x => x.src_node===sn && x.src_dev_id===sd && x.dst_node===dn && x.dst_dev_id===dd);
  if (!rt) return;
  vbCtxTarget = rt;
  const m = document.getElementById('vbCtxMenu');
  m.style.left = Math.min(ev.clientX, window.innerWidth - 200) + 'px';
  m.style.top = Math.min(ev.clientY, window.innerHeight - 200) + 'px';
  m.style.display = 'block';
}
async function vbCtxAction(act){
  document.getElementById('vbCtxMenu').style.display = 'none';
  if (!vbCtxTarget) return;
  const rt = vbCtxTarget;
  if (act === 'del') {
    await apiPost('/api/v1/fabric/route', { action:'remove', route_id: rt.route_id });
  } else {
    let g = rt.gain_db_x10 || 0, fl = rt.flags || 1;
    if (act === 'unity') g = 0;
    if (act === 'minus3') g = Math.max(-600, g - 30);
    if (act === 'plus3') g = Math.min(120, g + 30);
    if (act === 'phase') fl ^= 4;
    if (act === 'mute') fl ^= 2;
    await apiPost('/api/v1/fabric/route', { action:'update', route_id: rt.route_id, gain_db_x10: g, flags: fl });
  }
  refreshFabric();
}
document.addEventListener('click', () => { const m = document.getElementById('vbCtxMenu'); if (m) m.style.display = 'none'; });
/* HiDPI HTML5 Canvas 2D Channel Matrix Pro (60 FPS, 3-Level PC -> Device -> Channel, 45-deg headers, Mini-Map) */
const mxState = {
  rows: [], cols: [], activeOnly: false, stereo: false, cellPx: 26,
  scrollX: 0, scrollY: 0, hoverR: -1, hoverC: -1,
  dragDiag: false, dragMinimap: false, dragEnable: true, dragR0: -1, dragC0: -1,
  pflSrc: {}, bound: false, leftW: 244, topH: 138,
  collapsedDev: {}, filterNode: '', selectedNode: '', knownDevKeys: null, stageboxId: 'chrono-xeon',
  txTrunks: 0, rxTrunks: 0, cfab2RxPkts: 0, cfab2TxPkts: 0, cmon2Mask: 0, iemQrBus: 1
};
function mxToggleActiveOnly(){ mxState.activeOnly = !mxState.activeOnly; const b=document.getElementById('mxActiveBtn'); if(b) b.className = mxState.activeOnly?'btn sm blue':'btn sm'; mxRebuildAxes(); mxDraw(); }
function mxToggleStereo(){ mxState.stereo = !mxState.stereo; const b=document.getElementById('mxStereoBtn'); if(b){ b.textContent = mxState.stereo?(uiLang==='UA'?'Стерео 1-2':'Stereo 1-2'):(uiLang==='UA'?'Поканально':'Mono Ch'); b.className = mxState.stereo?'btn sm blue':'btn sm'; } mxRebuildAxes(); mxDraw(); }
function mxCycleDensity(){ mxState.cellPx = mxState.cellPx===18?26:(mxState.cellPx===26?34:18); const b=document.getElementById('mxDensBtn'); if(b) b.textContent = mxState.cellPx+'px'; mxDraw(); }
function mxClearPfl(){ mxState.pflSrc = {}; mxDraw(); }
function mxFilterIemPhones(){
  const inp = document.getElementById('mxDstFilter');
  if (!inp) return;
  inp.value = (inp.value.trim().toLowerCase() === 'phone') ? '' : 'phone';
  mxState.scrollX = 0;
  mxRebuildAxes(); mxDraw();
}
function mxPreviewIemQr(bus){
  mxState.iemQrBus = Math.max(1, Math.min(16, parseInt(bus||'1', 10) || 1));
  renderFabricNodesStrip();
}
function mxSelectNodeChip(nid){
  mxState.selectedNode = (mxState.selectedNode === nid) ? '' : nid;
  mxState.filterNode = mxState.selectedNode;
  renderFabricNodesStrip();
  mxRebuildAxes(); mxDraw();
}
async function mxToggleDeviceAttach(nid, devId, curAttached){
  const r = await apiPost('/api/v1/fabric/device/config', { node_id: nid, dev_id: devId, is_attached: !curAttached, is_primary_out: false });
  if (r.ok) refreshFabric(false);
}
async function mxPaintDiagPreset(){
  const srcs = mxState.rows.filter(x => !x.summary && !x.isGroup);
  const dsts = mxState.cols.filter(x => !x.summary && !x.isGroup);
  const n = Math.min(8, srcs.length, dsts.length);
  for(let i=0;i<n;i++){
    const r = srcs[i], c = dsts[i];
    await apiPost('/api/v1/fabric/route', { src_node:r.node, src_dev_id:r.dev, src_ch:r.ch, dst_node:c.node, dst_dev_id:c.dev, dst_ch:c.ch, gain_db_x10:0, force:false });
  }
  refreshFabric(false);
}
function mxFindRoute(r, c){
  if (!r || !c || r.isGroup || c.isGroup) return null;
  return (vbState.routes||[]).find(x => x.src_node===r.node && x.src_dev_id===r.dev && (x.src_ch||0)===r.ch && x.dst_node===c.node && x.dst_dev_id===c.dev && (x.dst_ch||0)===c.ch);
}
function mxShortDev(name, maxLen){
  if (!name) return 'Audio';
  const s = name.replace(/CrossLink_Virtual_System\s*\(ASIO\/HAL\)/i,'CrossLink ASIO')
                .replace(/CrossLink_DAW_Direct\s*\(BroadcastDAW\)/i,'BroadcastDAW')
                .replace(/CrossLink_Broadcast_Tap\s*\(OBS Studio\)/i,'OBS Tap')
                .replace(/Virtual Soundcheck & 512x512 Matrix/i,'Virtual Soundcheck')
                .replace(/Stagebox ALSA Direct MMAP/i,'Stagebox ALSA')
                .replace(/ChronoIEM Phone 1\.\.16\s*\(L\/R\)/i,'ChronoIEM CMON2');
  return s.length > maxLen ? (s.slice(0, maxLen - 1) + '…') : s;
}
function mxRebuildAxes(){
  const sf = ((document.getElementById('mxSrcFilter')||{}).value||'').toLowerCase();
  const df = ((document.getElementById('mxDstFilter')||{}).value||'').toLowerCase();
  const step = mxState.stereo ? 2 : 1;
  mxState.rows = []; mxState.cols = [];
  const allNodes = (vbState.nodes && vbState.nodes.length) ? vbState.nodes : [];
  const palette = ['#38C172', '#38BDF8', '#F5B041', '#C084FC', '#F472B6', '#2DD4BF'];
  allNodes.forEach((n, ni) => {
    if (mxState.filterNode && n.node_id !== mxState.filterNode && !n.is_stagebox) return;
    const nodeCol = !!vbState.collapsed[n.node_id];
    const accent = n.is_stagebox ? '#38C172' : palette[(ni % (palette.length - 1)) + 1];
    const ico = n.is_stagebox ? '🎛' : '🖥';
    const devs = (n.devices||[]).filter(d => d.is_attached !== false);
    devs.forEach(d => {
      const rawIn  = (typeof d.in_ch === 'number') ? d.in_ch : (d.ch_in || 0);
      const rawOut = (typeof d.out_ch === 'number') ? d.out_ch : (d.ch_out || 0);
      const isIem  = (d.backend === 'chrono-iem-wifi' || /ChronoIEM\s+Phone/i.test(d.name || ''));
      const capCh  = isIem ? 32 : 24;
      const nIn    = Math.min(capCh, Math.max(0, rawIn));
      const nOut   = Math.min(capCh, Math.max(0, rawOut));
      const devAcc = isIem ? '#C084FC' : accent;
      const dk = n.node_id + ':' + d.dev_id;
      const devCol = nodeCol || !!mxState.collapsedDev[dk];
      const shortD = mxShortDev(d.name, 22);
      const hdrLbl = (devCol ? '▶ ' : '▼ ') + ico + ' ' + n.node_id + ' · ' + shortD;
      if (nIn > 0) {
        const groupMatch = !sf || (n.node_id + ' ' + d.name).toLowerCase().includes(sf);
        if (groupMatch) {
          mxState.rows.push({ isGroup:true, summary:devCol, node:n.node_id, dev:d.dev_id, devKey:dk, ch:0, span:nIn, label:hdrLbl + ' (' + rawIn + ')', fullName:n.node_id + ' → ' + d.name, accent:devAcc });
        }
        if (!devCol) {
          for (let c = 0; c < nIn; c += step) {
            const chNum = (c + 1 < 10 ? '0' : '') + (c + 1);
            const chLbl = '   ' + chNum + ' · ' + (mxState.stereo ? ('Ch ' + (c+1) + '-' + (c+2)) : ('In ' + (c+1)));
            if (sf && !(n.node_id + ' ' + d.name + ' ' + chLbl).toLowerCase().includes(sf)) continue;
            if (mxState.activeOnly && !(vbState.routes||[]).some(x => x.src_node===n.node_id && x.src_dev_id===d.dev_id && (x.src_ch||0)===c)) continue;
            mxState.rows.push({ isGroup:false, summary:false, node:n.node_id, dev:d.dev_id, devKey:dk, ch:c, span:step, label:chLbl, fullName:n.node_id + ' → ' + shortD + ' #' + (c+1), accent:devAcc });
          }
        }
      }
      if (nOut > 0) {
        const groupMatch = !df || (n.node_id + ' ' + d.name + (isIem ? ' phone cmon2 iem' : '')).toLowerCase().includes(df);
        if (groupMatch) {
          mxState.cols.push({ isGroup:true, summary:devCol, isIem:isIem, node:n.node_id, dev:d.dev_id, devKey:dk, ch:0, span:nOut, label:(devCol?'▶ ':'▼ ') + n.node_id + ' · ' + mxShortDev(d.name, 16), fullName:n.node_id + ' → ' + d.name, accent:devAcc });
        }
        if (!devCol) {
          for (let c = 0; c < nOut; c += step) {
            const phBus = Math.floor(c / 2) + 1;
            const phSide = (c % 2 === 0) ? 'L' : 'R';
            const chNum = (c + 1 < 10 ? '0' : '') + (c + 1);
            const chLbl = isIem
              ? (mxState.stereo ? ('Phone ' + phBus + ' L/R') : ('Phone ' + phBus + ' ' + phSide))
              : (chNum + ' · ' + mxShortDev(d.name, 14));
            const fullNm = isIem
              ? (n.node_id + ' → ChronoIEM CMON2 (:50220) Phone ' + phBus + (mxState.stereo ? ' (L/R)' : (' ' + phSide)))
              : (n.node_id + ' → ' + shortD + ' #' + (c+1));
            if (df && !(n.node_id + ' ' + d.name + ' ' + chLbl + (isIem ? (' cmon2 iem phone' + phBus) : '')).toLowerCase().includes(df)) continue;
            if (mxState.activeOnly && !(vbState.routes||[]).some(x => x.dst_node===n.node_id && x.dst_dev_id===d.dev_id && (x.dst_ch||0)===c)) continue;
            mxState.cols.push({ isGroup:false, summary:false, isIem:isIem, phoneBus:isIem?phBus:0, node:n.node_id, dev:d.dev_id, devKey:dk, ch:c, span:step, label:chLbl, fullName:fullNm, accent:devAcc });
          }
        }
      }
    });
  });
}
function mxBindEvents(cv){
  if (mxState.bound) return; mxState.bound = true;
  const hit = (e) => {
    const rc = cv.getBoundingClientRect();
    const x = e.clientX - rc.left, y = e.clientY - rc.top;
    const cp = mxState.cellPx;
    if (x < mxState.leftW && y < mxState.topH) return { zone:'minimap', x, y };
    if (x < mxState.leftW && y >= mxState.topH) {
      const r = Math.floor((y - mxState.topH + mxState.scrollY) / cp);
      if (r >= 0 && r < mxState.rows.length) return { zone:'left', r };
    }
    if (x >= mxState.leftW && y < mxState.topH) {
      const c = Math.floor((x - mxState.leftW + mxState.scrollX) / cp);
      if (c >= 0 && c < mxState.cols.length) return { zone:'top', c };
    }
    if (x >= mxState.leftW && y >= mxState.topH) {
      const c = Math.floor((x - mxState.leftW + mxState.scrollX) / cp);
      const r = Math.floor((y - mxState.topH + mxState.scrollY) / cp);
      if (r >= 0 && r < mxState.rows.length && c >= 0 && c < mxState.cols.length) return { zone:'grid', r, c };
    }
    return { zone:'none' };
  };
  cv.addEventListener('mousedown', (e) => {
    const h = hit(e);
    if (h.zone === 'left') {
      const row = mxState.rows[h.r];
      if (row && row.isGroup) { mxState.collapsedDev[row.devKey] = !mxState.collapsedDev[row.devKey]; mxRebuildAxes(); mxDraw(); }
      return;
    }
    if (h.zone === 'top') {
      const col = mxState.cols[h.c];
      if (col && col.isGroup) { mxState.collapsedDev[col.devKey] = !mxState.collapsedDev[col.devKey]; mxRebuildAxes(); mxDraw(); }
      return;
    }
    if (h.zone === 'minimap') {
      mxState.dragMinimap = true;
      const totW = Math.max(1, mxState.cols.length * mxState.cellPx - (cv.clientWidth - mxState.leftW));
      const totH = Math.max(1, mxState.rows.length * mxState.cellPx - (cv.clientHeight - mxState.topH));
      mxState.scrollX = Math.max(0, Math.min(totW, (h.x / mxState.leftW) * totW));
      mxState.scrollY = Math.max(0, Math.min(totH, (h.y / mxState.topH) * totH));
      mxDraw(); return;
    }
    if (h.zone === 'grid' && e.button === 0) {
      const row = mxState.rows[h.r], col = mxState.cols[h.c];
      if (row.isGroup) { mxState.collapsedDev[row.devKey] = !mxState.collapsedDev[row.devKey]; mxRebuildAxes(); mxDraw(); return; }
      if (col.isGroup) { mxState.collapsedDev[col.devKey] = !mxState.collapsedDev[col.devKey]; mxRebuildAxes(); mxDraw(); return; }
      mxState.dragDiag = true; mxState.dragR0 = h.r; mxState.dragC0 = h.c;
      mxPulses.push({ r: h.r, c: h.c, t0: performance.now() });
      vbPatchCell(row.node, row.dev, row.ch, col.node, col.dev, col.ch, e);
      mxDraw();
    }
  });
  cv.addEventListener('mouseleave', () => { const tip = document.getElementById('mxHoverTip'); if (tip) tip.style.display = 'none'; });
  cv.addEventListener('mousemove', (e) => {
    const h = hit(e);
    cv.style.cursor = h.zone === 'minimap' ? (mxState.dragMinimap ? 'grabbing' : 'grab') : (h.zone === 'grid' ? 'pointer' : 'default');
    const tip = document.getElementById('mxHoverTip');
    if (mxState.dragMinimap) {
      const rc = cv.getBoundingClientRect();
      const totW = Math.max(1, mxState.cols.length * mxState.cellPx - (cv.clientWidth - mxState.leftW));
      const totH = Math.max(1, mxState.rows.length * mxState.cellPx - (cv.clientHeight - mxState.topH));
      mxState.scrollX = Math.max(0, Math.min(totW, ((e.clientX - rc.left) / mxState.leftW) * totW));
      mxState.scrollY = Math.max(0, Math.min(totH, ((e.clientY - rc.top) / mxState.topH) * totH));
      mxDraw(); return;
    }
    if (h.zone === 'grid') {
      mxState.hoverR = h.r; mxState.hoverC = h.c;
      const row = mxState.rows[h.r], col = mxState.cols[h.c], rt = mxFindRoute(row, col);
      const info = '['+(row.fullName||row.label)+'] → ['+(col.fullName||col.label)+'] • ' + (rt ? (((rt.gain_db_x10||0)/10).toFixed(1)+' дБ') : ((row.isGroup||col.isGroup)?'Клік: згорнути/розгорнути':'Вимкн.'));
      const msg = document.getElementById('vbGridMsg');
      if (msg) msg.textContent = info + ' · Клік: перемкнути | Alt+Колесо: рівень | ПКМ: меню';
      if (tip) {
        tip.style.display = 'block';
        tip.textContent = info;
        tip.style.left = Math.min(window.innerWidth - 280, e.clientX + 14) + 'px';
        tip.style.top  = Math.max(8, e.clientY - 30) + 'px';
      }
      mxDraw();
    } else if (tip) {
      tip.style.display = 'none';
    }
  });
  window.addEventListener('mouseup', () => { mxState.dragDiag = false; mxState.dragMinimap = false; });
  cv.addEventListener('wheel', (e) => {
    e.preventDefault();
    if (e.ctrlKey) { mxCycleDensity(); return; }
    if (e.altKey && mxState.hoverR >= 0 && mxState.hoverC >= 0) {
      const row = mxState.rows[mxState.hoverR], col = mxState.cols[mxState.hoverC], rt = mxFindRoute(row, col);
      if (rt) apiPost('/api/v1/fabric/route', { action:'update', route_id: rt.route_id, gain_db_x10: Math.max(-600, Math.min(120, (rt.gain_db_x10||0) + (e.deltaY<0?5:-5))), flags: rt.flags||0 }).then(refreshFabric);
      return;
    }
    const maxY = Math.max(0, mxState.rows.length * mxState.cellPx - (cv.clientHeight - mxState.topH));
    const maxX = Math.max(0, mxState.cols.length * mxState.cellPx - (cv.clientWidth - mxState.leftW));
    mxState.scrollY = Math.max(0, Math.min(maxY, mxState.scrollY + e.deltaY * 0.6));
    mxState.scrollX = Math.max(0, Math.min(maxX, mxState.scrollX + e.deltaX * 0.6));
    mxDraw();
  }, { passive:false });
  cv.addEventListener('contextmenu', (e) => {
    const h = hit(e);
    if (h.zone === 'grid') { const row = mxState.rows[h.r], col = mxState.cols[h.c]; vbOpenCtx(e, row.node, row.dev, col.node, col.dev); }
  });
}
function mxDraw(){
  const cv = document.getElementById('mxCanvas'); if (!cv) return;
  mxBindEvents(cv);
  const dpr = window.devicePixelRatio || 1;
  const W = cv.clientWidth || 960, H = cv.clientHeight || 540;
  if (cv.width !== Math.round(W*dpr) || cv.height !== Math.round(H*dpr)) { cv.width = Math.round(W*dpr); cv.height = Math.round(H*dpr); }
  const ctx = cv.getContext('2d'); ctx.setTransform(dpr,0,0,dpr,0,0);
  const isLight = document.documentElement.getAttribute('data-theme') === 'light';
  const bg = isLight ? '#F3F3F6' : '#19191B', card = isLight ? '#FFFFFF' : '#262626';
  const brd = isLight ? '#D4D4D8' : '#343438', brd8 = isLight ? '#A1A1AA' : '#4C4C54';
  const txt = isLight ? '#18181B' : '#EBEBF0', sec = isLight ? '#52525B' : '#A1A1AA';
  const lw = mxState.leftW, th = mxState.topH, cp = mxState.cellPx;

  ctx.fillStyle = bg; ctx.fillRect(0,0,W,H);

  /* Grid cells + Crosshair */
  ctx.save(); ctx.beginPath(); ctx.rect(lw, th, W-lw, H-th); ctx.clip();
  if (mxState.hoverR >= 0) { ctx.fillStyle = 'rgba(75,141,248,0.12)'; ctx.fillRect(lw, th + mxState.hoverR*cp - mxState.scrollY, W-lw, cp); }
  if (mxState.hoverC >= 0) { ctx.fillStyle = 'rgba(75,141,248,0.12)'; ctx.fillRect(lw + mxState.hoverC*cp - mxState.scrollX, th, cp, H-th); }
  for(let r=0; r<mxState.rows.length; r++){
    const ry = th + r*cp - mxState.scrollY;
    if (ry+cp < th || ry > H) continue;
    ctx.strokeStyle = (r%8===0)?brd8:brd; ctx.beginPath(); ctx.moveTo(lw, ry); ctx.lineTo(W, ry); ctx.stroke();
    for(let c=0; c<mxState.cols.length; c++){
      const cx = lw + c*cp - mxState.scrollX;
      if (cx+cp < lw || cx > W) continue;
      if (r===0) { ctx.strokeStyle = (c%8===0)?brd8:brd; ctx.beginPath(); ctx.moveTo(cx, th); ctx.lineTo(cx, H); ctx.stroke(); }
      const rowObj = mxState.rows[r], colObj = mxState.cols[c];
      if (rowObj.isGroup || colObj.isGroup) {
        ctx.fillStyle = isLight ? 'rgba(0,0,0,0.035)' : 'rgba(255,255,255,0.03)';
        ctx.fillRect(cx, ry, cp, cp);
        continue;
      }
      const rt = mxFindRoute(rowObj, colObj);
      if (!rt) continue;
      const muted = (rt.flags & 2) !== 0, ph = (rt.flags & 4) !== 0;
      const isSamePc = (rowObj.node === colObj.node);
      const isStageboxLink = (!isSamePc && (rowObj.node === mxState.stageboxId || colObj.node === mxState.stageboxId));
      /* Color coding: Green = Same-PC (0 LAN), Cyan = PC <-> Xeon, Gold = PC A -> PC B */
      ctx.fillStyle = muted ? '#E5A043' : (isSamePc ? '#38C172' : (isStageboxLink ? '#38BDF8' : '#F5B041'));
      ctx.fillRect(cx+2, ry+2, cp-4, cp-4);
      const sigDb = meterCur[r % 64] || -60;
      if (!muted && sigDb > -55) {
        const glowA = Math.min(0.45, ((sigDb + 55) / 55) * 0.45);
        ctx.fillStyle = 'rgba(255,255,255,' + glowA.toFixed(2) + ')';
        ctx.fillRect(cx+4, ry+4, cp-8, cp-8);
      }
      ctx.fillStyle = muted || rt.gain_db_x10===0 ? '#111' : '#FFF';
      ctx.font = '600 10px Segoe UI, sans-serif'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
      ctx.fillText(muted ? 'M' : (rt.gain_db_x10===0 && !ph ? '✓' : (((rt.gain_db_x10||0)/10).toFixed(0)+(ph?'Ø':''))), cx+cp/2, ry+cp/2);
    }
  }
  /* Click Pulse Ring animations on mxCanvas */
  const nowP = performance.now();
  mxPulses = mxPulses.filter(p => (nowP - p.t0) < 360);
  mxPulses.forEach(p => {
    const k = (nowP - p.t0) / 360;
    const pcx = lw + p.c * cp - mxState.scrollX + cp / 2;
    const pcy = th + p.r * cp - mxState.scrollY + cp / 2;
    ctx.strokeStyle = 'rgba(63,185,80,' + (1 - k).toFixed(2) + ')';
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.arc(pcx, pcy, cp * (0.35 + k * 0.85), 0, Math.PI * 2);
    ctx.stroke();
  });
  ctx.restore();

  /* Top Sticky Axis with 45-degree Angled Column Labels */
  ctx.save(); ctx.fillStyle = card; ctx.fillRect(lw, 0, W-lw, th);
  ctx.beginPath(); ctx.rect(lw, 0, W-lw, th); ctx.clip();
  for(let c=0; c<mxState.cols.length; c++){
    const cx = lw + c*cp - mxState.scrollX;
    if (cx+cp < lw || cx > W) continue;
    ctx.fillStyle = mxState.cols[c].accent; ctx.fillRect(cx, 0, cp-1, 4);
    ctx.save();
    ctx.translate(cx + cp*0.55, th - 12);
    ctx.rotate(-Math.PI / 4);
    ctx.fillStyle = (c===mxState.hoverC)?txt:sec;
    ctx.font = '600 11px Segoe UI, sans-serif'; ctx.textAlign = 'left'; ctx.textBaseline = 'middle';
    ctx.fillText(mxState.cols[c].label, 0, 0);
    ctx.restore();
  }
  ctx.restore();

  /* Left Sticky Axis */
  ctx.save(); ctx.fillStyle = card; ctx.fillRect(0, th, lw, H-th);
  ctx.beginPath(); ctx.rect(0, th, lw, H-th); ctx.clip();
  for(let r=0; r<mxState.rows.length; r++){
    const ry = th + r*cp - mxState.scrollY;
    if (ry+cp < th || ry > H) continue;
    ctx.fillStyle = mxState.rows[r].accent; ctx.fillRect(0, ry, 4, cp-1);
    ctx.fillStyle = (r===mxState.hoverR)?txt:sec;
    ctx.font = '600 11px Segoe UI, sans-serif'; ctx.textAlign = 'left'; ctx.textBaseline = 'middle';
    ctx.fillText(mxState.rows[r].label, 8, ry + cp/2);
    /* Live Input LED */
    const hasSig = (vbState.routes||[]).some(x=>x.src_node===mxState.rows[r].node && x.src_dev_id===mxState.rows[r].dev && (x.src_ch||0)===mxState.rows[r].ch);
    ctx.fillStyle = hasSig ? '#38C172' : brd; ctx.fillRect(lw-10, ry+4, 5, cp-8);
  }
  ctx.restore();

  /* Top-Left Interactive Mini-Map Radar */
  ctx.fillStyle = card; ctx.fillRect(0, 0, lw, th);
  ctx.strokeStyle = brd; ctx.strokeRect(0.5, 0.5, lw-1, th-1);
  ctx.fillStyle = sec; ctx.font = '700 10px Segoe UI, sans-serif'; ctx.textAlign='left'; ctx.fillText('MINI-MAP RADAR', 8, 14);
  const mx0=8, my0=22, mw=lw-16, mh=th-30;
  ctx.fillStyle = bg; ctx.fillRect(mx0, my0, mw, mh);
  const rn = Math.max(1, mxState.rows.length), cn = Math.max(1, mxState.cols.length);
  (vbState.routes||[]).forEach(rt => {
    const ri = mxState.rows.findIndex(x=>x.node===rt.src_node && x.dev===rt.src_dev_id && x.ch===(rt.src_ch||0));
    const ci = mxState.cols.findIndex(x=>x.node===rt.dst_node && x.dev===rt.dst_dev_id && x.ch===(rt.dst_ch||0));
    if (ri>=0 && ci>=0) { ctx.fillStyle = '#38C172'; ctx.fillRect(mx0+(ci/cn)*mw, my0+(ri/rn)*mh, 3, 3); }
  });
  const vx = mx0 + (mxState.scrollX / Math.max(1, cn*cp)) * mw;
  const vy = my0 + (mxState.scrollY / Math.max(1, rn*cp)) * mh;
  const vw = Math.min(mw, ((W-lw) / Math.max(1, cn*cp)) * mw);
  const vh = Math.min(mh, ((H-th) / Math.max(1, rn*cp)) * mh);
  ctx.strokeStyle = '#4B8DF8'; ctx.lineWidth = 1.5; ctx.strokeRect(vx, vy, Math.max(10, vw), Math.max(10, vh));
}
function renderVbGrid(){ mxRebuildAxes(); mxDraw(); }
function renderFabricNodesStrip(){
  const topo = document.getElementById('fabricTopo');
  const drawer = document.getElementById('fabricDevDrawer');
  if (!topo) return;
  const nodes = vbState.nodes || [];
  const actTrunks = (mxState.txTrunks || 0) + (mxState.rxTrunks || 0);
  let iemOnline = 0;
  for (let b = 0; b < 16; ++b) { if ((mxState.cmon2Mask & (1 << b)) !== 0) ++iemOnline; }
  const cfabLbl = actTrunks > 0
    ? ('CFAB2 :50218/:50219 • TX ' + (mxState.txTrunks||0) + ' / RX ' + (mxState.rxTrunks||0))
    : 'CFAB2 :50218/:50219 • Silent-Skip 0 pkt/s';
  const cmonLbl = 'CMON2 :50220/:50221 • Phone 1..16 (' + iemOnline + '/16)';
  topo.innerHTML = nodes.map(n => {
    const on = (n.online !== false);
    const sel = (mxState.selectedNode === n.node_id);
    const ico = n.is_stagebox ? '🎛' : '🖥';
    const dot = on ? '<span style="display:inline-block;width:7px;height:7px;border-radius:50%;background:var(--green);margin-right:5px"></span>'
                   : '<span style="display:inline-block;width:7px;height:7px;border-radius:50%;background:var(--amber);margin-right:5px"></span>';
    const stLbl = on ? ((n.devices||[]).length + (uiLang==='UA'?' пристр.':' devs')) : (uiLang==='UA'?'Офлайн (маршрути збережено)':'Offline (routes preserved)');
    return `<button class="btn sm ${sel?'blue':''}" onclick="mxSelectNodeChip('${n.node_id.replace(/'/g,"\\'")}')">${dot}${ico} <b>${n.node_id}</b> <span class="mono" style="opacity:.8">(${n.ip})</span> · ${stLbl}</button>`;
  }).join('') + `<span class="badge ok">${uiLang==='UA'?'Маршрутів':'Routes'}: ${(vbState.routes||[]).length}</span>`
    + `<span class="badge mono" title="On-Demand LAN Audio Trunk (HMAC-SHA256-64)">${cfabLbl}</span>`
    + `<span class="badge mono" title="ChronoIEM 0.50 ms Twin-Tail Wi-Fi Monitor">${cmonLbl}</span>`
    + `<span class="badge mono" title="Ізольований потік автовиявлення">LAN Discovery: CPU 0–1</span>`;
  if (drawer) {
    const activeNode = nodes.find(x => x.node_id === mxState.selectedNode);
    if (!activeNode) { drawer.style.display = 'none'; }
    else {
      drawer.style.display = 'block';
      const iemRow = activeNode.is_stagebox
        ? `<div class="list-item" style="flex-wrap:wrap"><div class="row"><b>📱 ChronoIEM CMON2 (:50220/:50221) — Phone ${mxState.iemQrBus} QR</b>`
          + Array.from({length:16}, (_,k)=>`<button class="btn sm ${mxState.iemQrBus===(k+1)?'blue':''}" onclick="mxPreviewIemQr(${k+1})">${k+1}</button>`).join('')
          + `<a class="btn sm ok" href="/download/ChronoIEM-Monitor.apk" download>APK</a></div>`
          + `<img src="/api/v1/iem/qr?bus=${mxState.iemQrBus}" alt="Phone QR" style="width:76px;height:76px;background:#fff;border-radius:6px;padding:3px"></div>`
        : '';
      drawer.innerHTML = `<div class="row" style="justify-content:space-between;margin-bottom:6px"><b>${activeNode.is_stagebox?'🎛':'🖥'} ${activeNode.node_id} (${activeNode.ip}) — Аудіопристрої</b><button class="btn sm" onclick="mxSelectNodeChip('${activeNode.node_id.replace(/'/g,"\\'")}')">Показати всі ПК</button></div>`
        + (activeNode.devices||[]).map(d => {
          const att = (d.is_attached !== false);
          return `<div class="list-item"><span><b>🎧 ${d.name}</b> <span class="muted mono">(${d.in_ch||0} in × ${d.out_ch||0} out · ${d.backend||'audio'})</span></span>`
            + `<button class="btn sm ${att?'ok':''}" data-write="1" onclick="mxToggleDeviceAttach('${activeNode.node_id.replace(/'/g,"\\'")}',${d.dev_id},${att?'true':'false'})">${att?'У матриці ✓':'Підключити'}</button></div>`;
        }).join('') + iemRow;
    }
  }
}
async function refreshFabric(triggerDiscover){
  try {
    if (triggerDiscover) {
      await apiPost('/api/v1/fabric/discover', {});
      await new Promise(res => setTimeout(res, 280));
    }
    const r = await api('/api/v1/fabric/topology');
    if (r.status !== 200) return;
    const d = await r.json();
    if (d.stagebox_id) mxState.stageboxId = d.stagebox_id;
    mxState.txTrunks = d.active_tx_trunks || 0;
    mxState.rxTrunks = d.active_rx_trunks || 0;
    mxState.cfab2RxPkts = d.cfab2_rx_pkts || 0;
    mxState.cfab2TxPkts = d.cfab2_tx_pkts || 0;
    mxState.cmon2Mask = d.cmon2_active_mask || 0;
    const prevKeys = mxState.knownDevKeys;
    const curKeys = new Set();
    const newDevs = [];
    (d.nodes || []).forEach(n => {
      (n.devices || []).forEach(dev => {
        const k = n.node_id + '|' + dev.dev_id + '|' + dev.name;
        curKeys.add(k);
        if (prevKeys && !prevKeys.has(k)) newDevs.push(n.node_id + ' → ' + dev.name);
      });
    });
    mxState.knownDevKeys = curKeys;
    if (newDevs.length > 0 && typeof showToast === 'function') {
      showToast('🔌 Новий пристрій у LAN: ' + newDevs[0] + (newDevs.length > 1 ? (' (+' + (newDevs.length - 1) + ')') : ''), 'ok');
    }
    vbState.nodes = d.nodes || []; vbState.routes = d.routes || [];
    if (typeof d.loop_guard === 'boolean') vbState.loopGuard = d.loop_guard;
    const b = document.getElementById('vbLoopGuardBtn');
    if (b) { b.textContent = 'Захист петель: ' + (vbState.loopGuard ? 'УВІМК' : 'ВИМК'); b.className = vbState.loopGuard ? 'btn sm blue' : 'btn sm warn'; }
    renderFabricNodesStrip();
    renderVbGrid();
  } catch(_){}
}
setInterval(() => { refreshFabric(false); }, 2500);

/* Stage & MIDI */
async function onPreampSlide(){
  const ch = parseInt(document.getElementById('stCh').value || '0', 10);
  const v = parseInt(document.getElementById('stPreamp').value || '0', 10);
  document.getElementById('preValLbl').textContent = (v/10).toFixed(1) + ' дБ';
  document.getElementById('preAutoComp').textContent = 'Автокомпенсація студії: ' + (-v/10).toFixed(1) + ' дБ';
  await apiPost('/api/v1/audio/preamp', { ch: ch, gain_db_x10: v });
}
async function applyStageFader(){
  const ch = parseInt(document.getElementById('stCh').value || '0', 10);
  const v = parseInt(document.getElementById('stFader').value || '0', 10);
  document.getElementById('fadValLbl').textContent = (v/10).toFixed(1) + ' дБ';
  await apiPost('/api/v1/audio/channel', { ch: ch, fader_db_x10: v });
}
async function setSplitTap(){
  const ch = parseInt(document.getElementById('stCh').value || '0', 10);
  const tap = parseInt(document.getElementById('stTap').value || '0', 10);
  await apiPost('/api/v1/audio/split', { ch: ch, tap_point: tap });
}
async function applyEqBoost(){
  const ch = parseInt(document.getElementById('stCh').value || '0', 10);
  await apiPost('/api/v1/audio/channel', { ch: ch, eq_band: 3, eq_gain_x10: 60 });
  document.getElementById('stageMsg').textContent = 'Застосовано EQ +6.0 дБ @ 1 кГц';
}
async function killFeedback(){
  const ch = parseInt(document.getElementById('stCh').value || '0', 10);
  await apiPost('/api/v1/audio/feedback-kill', { ch: ch });
  document.getElementById('stageMsg').textContent = 'Заводку подавлено (Notch -18 дБ)';
}
async function toggleHotSpare(){
  hsState = 1 - hsState;
  const ch = parseInt(document.getElementById('stCh').value || '0', 10);
  await apiPost('/api/v1/audio/hot-spare', { ch: ch, active_b: hsState });
  document.getElementById('stageMsg').textContent = 'Активний мікрофон: ' + (hsState ? 'Резерв B' : 'Основний A');
}
async function refreshAudioDevices(){
  try {
    const r = await api('/api/v1/audio/devices');
    if (r.status !== 200) return;
    const d = await r.json();
    document.getElementById('audioDevList').innerHTML = (d.devices || []).map(x =>
      `<div class="list-item"><span><b>${x.name}</b> (${x.in_ch}×${x.out_ch} кан., ${x.sample_rate||48000} Гц)</span>`+
      `<span class="badge ok">${x.status||'Активний'}</span></div>`
    ).join('') || '<div class="muted" style="padding:6px">Фізичні аудіопристрої не знайдено.</div>';
  } catch(_){}
}
async function setAutoAirPolicy(){
  await apiPost('/api/v1/audio/devices/policy', { policy: parseInt(document.getElementById('autoAirSel').value, 10) });
}
async function refreshMidi(){
  try {
    const r = await api('/api/v1/midi/status');
    if (r.status !== 200) return;
    const d = await r.json();
    document.getElementById('midiStatus').textContent = 'Голосів: ' + (d.active_voices||0) + ' / 256 • LAN MIDI OK';
    document.getElementById('midiDevList').innerHTML = (d.devices || []).map(x =>
      `<div class="list-item"><span><b>${x.name}</b></span><span class="badge">${x.type||'USB-MIDI'}</span></div>`
    ).join('') || '<div class="muted" style="padding:6px">USB-MIDI пристрої не підключено (LAN MIDI активний).</div>';
  } catch(_){}
}
async function toggleClick(en){
  const bpm = parseInt(document.getElementById('clickBpm').value || '120', 10);
  await apiPost('/api/v1/midi/click', { enabled: !!en, bpm: bpm });
}
async function sendMidiTestNote(){ await apiPost('/api/v1/midi/test-note', { note: 60, velocity: 100 }); }

/* System & Access (Admin Only) */
async function refreshUsers(){
  try {
    const r = await api('/api/v1/auth/users');
    if (r.status !== 200) return;
    const d = await r.json();
    document.getElementById('usersList').innerHTML = (d.users || []).map(u =>
      `<div class="list-item"><span><b>${u.username}</b></span><span class="badge">${u.role}</span></div>`
    ).join('');
  } catch(_){}
}
async function changeOwnPassword(){
  const o = document.getElementById('newPassOld').value, n = document.getElementById('newPassVal').value;
  const r = await apiPost('/api/v1/auth/change-password', { old_password: o, new_password: n }, 'Пароль успішно змінено');
  if (r.status === 200) { document.getElementById('defaultCredsBanner').style.display = 'none'; }
}
async function refreshRequests(){
  try {
    const r = await api('/api/v1/auth/role-requests');
    if (r.status !== 200) return;
    const d = await r.json();
    const pend = (d.requests || []).filter(x => x.status === 'pending');
    const rb = document.getElementById('reqBadgeBtn');
    if (rb) { rb.style.display = pend.length ? 'inline-block' : 'none'; rb.textContent = '+' + pend.length + ' Запитів'; }
    document.getElementById('reqsList').innerHTML = pend.map(x =>
      `<div class="list-item"><span><b>${x.username}</b> → ${x.role} (${x.note||''})</span>`+
      `<div class="row"><button class="btn ok sm" onclick="decideReq('${x.id}','approve')">Схвалити</button>`+
      `<button class="btn danger sm" onclick="decideReq('${x.id}','reject')">Відхилити</button></div></div>`
    ).join('') || '<div class="muted" style="padding:6px">Нових запитів на доступ немає.</div>';
  } catch(_){}
}
async function decideReq(id, act){ await apiPost('/api/v1/auth/role-requests/decide', { id: id, decision: act }); refreshRequests(); refreshUsers(); }
async function refreshUpdateStatus(){
  try {
    const r = await api('/api/v1/system/update/status');
    if (r.status !== 200) return;
    const d = await r.json();
    document.getElementById('otaSlotBadge').textContent = 'Слот ' + (d.active_slot || 'A');
    if (d.update_available && !onAirLocked && !d.dismissed) {
      document.getElementById('osUpdBanner').style.display = 'flex';
      document.getElementById('osUpdTxt').textContent = 'Доступне оновлення ChronoOS v' + d.latest_version + ' (Ed25519 підтверджено)';
    }
  } catch(_){}
}
async function checkGithubRelease(){
  document.getElementById('otaMsg').textContent = 'Перевірка GitHub Releases...';
  const r = await apiPost('/api/v1/system/update/check-github', {});
  document.getElementById('otaMsg').textContent = 'HTTP ' + r.status + ': ' + JSON.stringify(r.data);
}
async function downloadInstallGithub(){
  document.getElementById('otaMsg').textContent = 'Завантаження та перевірка підпису Ed25519...';
  const r = await apiPost('/api/v1/system/update/github', {});
  document.getElementById('otaMsg').textContent = 'HTTP ' + r.status + ': ' + JSON.stringify(r.data);
}
async function runSmartUpdate(){
  document.getElementById('otaMsg').textContent = 'Запуск каскаду USB → GitHub...';
  const r = await apiPost('/api/v1/system/update/smart', {});
  document.getElementById('otaMsg').textContent = 'HTTP ' + r.status + ': ' + JSON.stringify(r.data);
}
async function updPref(act){
  document.getElementById('osUpdBanner').style.display = 'none';
  await apiPost('/api/v1/system/update/prefs', { action: act });
}
async function setAutoCheckGh(en){ await apiPost('/api/v1/system/update/prefs', { action:'set_auto_check', enabled: !!en }); }
function uploadStaging(){
  const f = document.getElementById('stgFile').files[0]; if (!f) return;
  const xhr = new XMLHttpRequest();
  xhr.open('POST', '/api/v1/staging/upload?name=' + encodeURIComponent(f.name));
  if (token) xhr.setRequestHeader('Authorization', 'Bearer ' + token);
  xhr.upload.onprogress = e => { if (e.lengthComputable) document.getElementById('stgProg').value = Math.round(e.loaded*100/e.total); };
  xhr.onload = () => { document.getElementById('stgMsg').textContent = 'HTTP ' + xhr.status + ': ' + xhr.responseText; };
  xhr.send(f);
}
async function refreshNet(){
  try {
    const r = await api('/api/v1/network/status');
    if (r.status !== 200) return;
    const d = await r.json();
    if (d.ip) document.getElementById('netIp').value = d.ip;
    if (d.gateway) document.getElementById('netGw').value = d.gateway;
    if (d.rollback_active) document.getElementById('netRollbackBanner').style.display = 'flex';
  } catch(_){}
}
async function applyNetwork(){
  const r = await apiPost('/api/v1/network/config', { ip: document.getElementById('netIp').value, gateway: document.getElementById('netGw').value, mtu: parseInt(document.getElementById('netMtu').value||'1500',10) });
  document.getElementById('netMsg').textContent = 'HTTP ' + r.status;
  if (r.status === 200) document.getElementById('netRollbackBanner').style.display = 'flex';
}
async function confirmNetwork(){
  await apiPost('/api/v1/network/confirm', {});
  document.getElementById('netRollbackBanner').style.display = 'none';
  document.getElementById('netMsg').textContent = 'Налаштування мережі підтверджено';
}
async function applyNetem(){
  await apiPost('/api/v1/debug/netem', { loss_pct: parseFloat(document.getElementById('netemLoss').value||'0'), delay_ms: parseInt(document.getElementById('netemDelay').value||'0',10) });
}
function clearEventLog(){ document.getElementById('evtBox').innerHTML = ''; }

/* Telemetry WebSocket (Dynamic CPU Model + Meters + Diagnostics) */
function renderCpuGrid(t){
  const model = t.cpu_model || 'Серверний процесор (Hard-RT)';
  const cores = t.cpu_count || 12;
  document.getElementById('cpuMapTitle').textContent = model + ' — Карта ізоляції ' + cores + ' фізичних ядер';
  const grid = document.getElementById('cpuGrid');
  if (!grid || grid.childElementCount === cores) return;
  let h = '';
  for (let i = 0; i < cores; ++i) {
    let role = 'Hard-RT Аудіо / DSP', cls = 'rt';
    if (i <= 1) { role = 'ОС / Веб / Керування'; cls = ''; }
    else if (i <= 3) { role = 'Мережа NIC / USB IRQ'; cls = 'io'; }
    else if (i >= cores - 2) { role = 'Диск RF64 / Архів'; cls = 'disk'; }
    h += `<div class="cpu-tile ${cls}"><b>Ядро ${i}</b><div class="muted">${role}</div></div>`;
  }
  grid.innerHTML = h;
}
function drawMeters(peaks){
  if (peaks) {
    for (let i = 0; i < Math.min(peaks.length, 64); ++i) {
      meterTarget[i] = Math.max(-60, Math.min(0, (peaks[i] || -960) / 10));
    }
  }
}
function tickMeters60Fps(){
  const cv = document.getElementById('meterCanvas');
  if (cv && cv.offsetParent !== null) {
    const ctx = cv.getContext('2d');
    ctx.clearRect(0, 0, cv.width, cv.height);
    const n = 64, bw = cv.width / n;
    for (let i = 0; i < n; ++i) {
      const tgt = meterTarget[i];
      meterCur[i] = tgt > meterCur[i] ? (meterCur[i] * 0.35 + tgt * 0.65) : Math.max(tgt, meterCur[i] - 0.65);
      if (meterCur[i] >= meterHold[i]) { meterHold[i] = meterCur[i]; meterHoldT[i] = 36; }
      else if (meterHoldT[i] > 0) { meterHoldT[i]--; }
      else { meterHold[i] = Math.max(-60, meterHold[i] - 0.45); }
      const db = meterCur[i];
      const h = Math.max(2, Math.min(cv.height - 6, ((db + 60) / 60) * (cv.height - 6)));
      ctx.fillStyle = db > -3 ? '#E85A5A' : (db > -12 ? '#E5A043' : '#38C172');
      ctx.fillRect(i * bw + 1, cv.height - h - 2, Math.max(2, bw - 3), h);
      const hy = cv.height - Math.max(3, ((meterHold[i] + 60) / 60) * (cv.height - 6)) - 2;
      ctx.fillStyle = '#EBEBF0';
      ctx.fillRect(i * bw + 1, hy, Math.max(2, bw - 3), 2);
    }
  }
  if (mxPulses.length > 0) { mxDraw(); }
  requestAnimationFrame(tickMeters60Fps);
}
function attachEnhancedSliders(){
  const tip = document.getElementById('sliderTip');
  document.querySelectorAll('input[type="range"]').forEach(el => {
    if (el.dataset.enh) return; el.dataset.enh = '1';
    const updTrack = () => {
      const mn = parseFloat(el.min||'0'), mx = parseFloat(el.max||'100'), v = parseFloat(el.value||'0');
      const pct = Math.max(0, Math.min(100, ((v - mn) / Math.max(1e-6, mx - mn)) * 100));
      el.style.background = `linear-gradient(90deg, var(--blue) ${pct}%, var(--bg-inset) ${pct}%)`;
    };
    updTrack();
    el.addEventListener('input', (e) => {
      updTrack();
      if (tip) {
        const rc = el.getBoundingClientRect();
        tip.style.display = 'block';
        tip.textContent = (parseFloat(el.value)/10).toFixed(1) + ' дБ';
        tip.style.left = Math.max(8, rc.left + rc.width * 0.5 - 26) + 'px';
        tip.style.top  = Math.max(8, rc.top - 28) + 'px';
      }
    });
    const hideTip = () => { if (tip) tip.style.display = 'none'; };
    el.addEventListener('pointerup', hideTip);
    el.addEventListener('blur', hideTip);
    el.addEventListener('dblclick', () => {
      el.value = '0'; updTrack();
      el.dispatchEvent(new Event('input', { bubbles:true }));
      el.dispatchEvent(new Event('change', { bubbles:true }));
      showToast('✓ Скинуто в 0.0 дБ', 'ok');
    });
    el.addEventListener('wheel', (e) => {
      e.preventDefault();
      const step = e.shiftKey ? 1 : 5;
      const mn = parseFloat(el.min||'-600'), mx = parseFloat(el.max||'120');
      el.value = String(Math.max(mn, Math.min(mx, parseFloat(el.value||'0') + (e.deltaY < 0 ? step : -step))));
      updTrack();
      el.dispatchEvent(new Event('input', { bubbles:true }));
    }, { passive:false });
  });
}
setInterval(() => {
  const led = document.getElementById('wsPulseDot');
  const sum = document.getElementById('liveSummary');
  if (!led || !sum) return;
  const stale = token && (Date.now() - wsLastMsgTs > 3500);
  led.classList.toggle('offline', !!stale);
  if (stale) sum.textContent = '⟳ Перепідключення до сервера...';
}, 1500);
function connectTelemetryWs(){
  if (ws) return;
  const proto = location.protocol === 'https:' ? 'wss://' : 'ws://';
  ws = new WebSocket(proto + location.host + '/ws/telemetry?token=' + encodeURIComponent(token));
  ws.onmessage = ev => {
    try {
      wsLastMsgTs = Date.now();
      const led = document.getElementById('wsPulseDot'); if (led) led.classList.remove('offline');
      const t = JSON.parse(ev.data);
      const freeH = t.rec_free_hours != null ? t.rec_free_hours.toFixed(1) : '—';
      const jit = t.rt_jitter_p99_us != null ? t.rt_jitter_p99_us.toFixed(1) : '2.7';
      if (t.os_version) { const vb = document.getElementById('verBadge'); if (vb) vb.textContent = 'v' + String(t.os_version).replace(/^v/i,''); }
      document.getElementById('liveSummary').textContent = (uiLang==='UA' ? ('Онлайн • 48 кГц • RT ' + jit + ' мкс • Запис: ' + freeH + ' год вільно') : ('Online • 48 kHz • RT ' + jit + ' µs • Rec: ' + freeH + ' h free'));
      document.getElementById('rtJitterBadge').textContent = 'RT P99: ' + jit + ' мкс';
      renderCpuGrid(t);
      if (t.peaks_x10) drawMeters(t.peaks_x10);
      if (t.event_line) {
        const eb = document.getElementById('evtBox');
        if (eb) {
          const d = document.createElement('div'); d.textContent = t.event_line;
          eb.prepend(d); while (eb.childElementCount > 40) eb.lastChild.remove();
        }
      }
    } catch(_){}
  };
  ws.onclose = () => { ws = null; if (token) setTimeout(connectTelemetryWs, 3000); };
}

/* Drag & Drop for Multitrack */
const dropEl = document.getElementById('mtDrop');
if (dropEl) {
  dropEl.addEventListener('dragover', e => { e.preventDefault(); dropEl.classList.add('drag'); });
  dropEl.addEventListener('dragleave', () => dropEl.classList.remove('drag'));
  dropEl.addEventListener('drop', e => { e.preventDefault(); dropEl.classList.remove('drag'); uploadMultitrackFiles(e.dataTransfer.files); });
}

/* Init */
document.documentElement.style.setProperty('--ui-scale', String(uiScale));
document.getElementById('scaleLbl').textContent = Math.round(uiScale * 100) + '%';
if (tactileSfxOn) { const b = document.getElementById('tactileSfxBtn'); if (b) { b.textContent = '🔊 Відгук'; b.className = 'btn sm blue'; } }
attachEnhancedSliders();
requestAnimationFrame(tickMeters60Fps);
applyLang();
checkSession();
</script>
</body>
</html>
)CHRONOHTML";

} /* namespace chrono::webui */
