// ============================================================================
// 手机端 Web App：设备自带 HTTP 服务托管的单页应用 + JSON API
//
// 为什么把网页放进固件：
//   - 设备热点通常没有外网，不能依赖 CDN / 在线资源；
//   - 网页随固件 OTA 一起升级，不需要单独维护文件系统版本；
//   - 单文件 HTML（内联 CSS/JS）一次请求就能打开，弱网也稳定。
//
// 线程模型：
//   - HTTP 任务只读 webui_publish_state() 发布的快照，写操作转成回调；
//   - 回调由 app_main 投递到控制队列，由唯一的 control_task 串行执行。
// ============================================================================
#include "webui.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"

#include "ota.h"

namespace {

constexpr const char* TAG = "webui";

portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
WebStateView s_state = {};
WebHandlers s_handlers = {};

char s_json[4096];

// ---------------------------------------------------------------------------
// JSON 拼接工具
// ---------------------------------------------------------------------------
char* app(char* p, char* end, const char* fmt, ...) {
    if (p >= end) return end - 1;
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(p, static_cast<size_t>(end - p), fmt, ap);
    va_end(ap);
    if (n < 0) return p;
    if (static_cast<size_t>(n) >= static_cast<size_t>(end - p)) return end - 1;
    return p + n;
}

char* app_json_str(char* p, char* end, const char* s, size_t maxLen) {
    p = app(p, end, "\"");
    for (size_t i = 0; s[i] != '\0' && i < maxLen; ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '"' || c == '\\') {
            p = app(p, end, "\\%c", c);
        } else if (c < 0x20) {
            p = app(p, end, "\\u%04x", static_cast<unsigned>(c));
        } else {
            p = app(p, end, "%c", c);
        }
    }
    return app(p, end, "\"");
}

esp_err_t send_json(httpd_req_t* req, const char* json) {
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json);
}

esp_err_t send_error(httpd_req_t* req, const char* status, const char* message) {
    char buf[192];
    std::snprintf(buf, sizeof(buf), "{\"ok\":false,\"error\":\"%s\"}", message);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, buf);
}

// ---------------------------------------------------------------------------
// 极简 JSON 取值（只处理本 App 自己发的请求体）
// ---------------------------------------------------------------------------
const char* find_key(const char* body, const char* key) {
    char pattern[40];
    std::snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char* p = std::strstr(body, pattern);
    if (p == nullptr) return nullptr;
    p = std::strchr(p + std::strlen(pattern), ':');
    if (p == nullptr) return nullptr;
    ++p;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    return p;
}

bool json_float(const char* body, const char* key, float* out) {
    const char* p = find_key(body, key);
    if (p == nullptr) return false;
    char* endp = nullptr;
    const float v = std::strtof(p, &endp);
    if (endp == p) return false;
    *out = v;
    return true;
}

bool json_bool(const char* body, const char* key, bool* out) {
    const char* p = find_key(body, key);
    if (p == nullptr) return false;
    if (std::strncmp(p, "true", 4) == 0) {
        *out = true;
        return true;
    }
    if (std::strncmp(p, "false", 5) == 0) {
        *out = false;
        return true;
    }
    char* endp = nullptr;
    const float v = std::strtof(p, &endp);
    if (endp == p) return false;
    *out = (v != 0.0f);
    return true;
}

bool read_body(httpd_req_t* req, char* buf, size_t cap) {
    size_t total = 0;
    while (total + 1 < cap) {
        const int got = httpd_req_recv(req, buf + total, cap - 1 - total);
        if (got == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (got <= 0) break;
        total += static_cast<size_t>(got);
    }
    buf[total] = '\0';
    return total > 0;
}

// ---------------------------------------------------------------------------
// GET /api/state
// ---------------------------------------------------------------------------
const char* const kOtaStateNames[] = {
    "idle", "portal", "connecting", "checking", "downloading", "applying", "uptodate", "error",
};

esp_err_t api_state(httpd_req_t* req) {
    WebStateView st;
    portENTER_CRITICAL(&s_lock);
    st = s_state;
    portEXIT_CRITICAL(&s_lock);

    OtaStatus ota = {};
    ota_get_status(&ota);
    int otaIdx = static_cast<int>(ota.state);
    if (otaIdx < 0 || otaIdx >= static_cast<int>(sizeof(kOtaStateNames) / sizeof(kOtaStateNames[0]))) {
        otaIdx = static_cast<int>(sizeof(kOtaStateNames) / sizeof(kOtaStateNames[0])) - 1;
    }

    char* p = s_json;
    char* const end = s_json + sizeof(s_json);

    p = app(p, end, "{\"fw\":");
    p = app_json_str(p, end, st.fw_version, sizeof(st.fw_version) - 1);
    p = app(p, end, ",\"index\":%u,\"count\":%u,\"bypass\":%s,\"master\":%.3f,\"dmax\":%.0f",
            static_cast<unsigned>(st.preset_index), static_cast<unsigned>(st.preset_count),
            st.bypassed ? "true" : "false", static_cast<double>(st.master),
            static_cast<double>(fx::kDelayMaxMs));

    p = app(p, end, ",\"presets\":[");
    for (size_t i = 0; i < kWebMaxPresets; ++i) {
        const WebPresetView& pr = st.presets[i];
        unsigned fxCount = 0;
        for (size_t s = 0; s < fx::kNumSlots; ++s) {
            if (((pr.enabled_mask >> s) & 1u) != 0u) ++fxCount;
        }
        if (i != 0) p = app(p, end, ",");
        p = app(p, end, "{\"name\":");
        p = app_json_str(p, end, pr.name, sizeof(pr.name) - 1);
        p = app(p, end, ",\"fx\":%u}", fxCount);
    }
    p = app(p, end, "]");

    // 开关状态：bit i = 当前预设第 i 个效果槽
    p = app(p, end, ",\"on\":[");
    const unsigned mask =
        st.presets[st.preset_index < kWebMaxPresets ? st.preset_index : 0].enabled_mask;
    for (size_t s = 0; s < fx::kNumSlots; ++s) {
        p = app(p, end, (s == 0) ? "%u" : ",%u", ((mask >> s) & 1u) != 0u ? 1u : 0u);
    }
    p = app(p, end, "]");

    p = app(p, end, ",\"params\":[");
    for (size_t s = 0; s < fx::kNumSlots; ++s) {
        if (s != 0) p = app(p, end, ",");
        p = app(p, end, "[");
        for (size_t k = 0; k < fx::kMaxParamsPerSlot; ++k) {
            p = app(p, end, (k == 0) ? "%.4f" : ",%.4f",
                    static_cast<double>(st.params[s][k]));
        }
        p = app(p, end, "]");
    }
    p = app(p, end, "]");

    p = app(p, end,
            ",\"cpu\":%.1f,\"heap\":%u,\"over\":%u,\"clip\":%u,\"toneUpdate\":%s",
            static_cast<double>(st.cpu_permille) / 10.0, static_cast<unsigned>(st.heap_kb),
            static_cast<unsigned>(st.overruns), static_cast<unsigned>(st.clip_count),
            st.tone_update ? "true" : "false");

    p = app(p, end, ",\"ota\":{\"state\":\"%s\",\"pct\":%d,\"busy\":%s,\"msg\":",
            kOtaStateNames[otaIdx], ota.progress, ota_busy() ? "true" : "false");
    p = app_json_str(p, end, ota.message, sizeof(ota.message) - 1);
    p = app(p, end, "}}");
    *p = '\0';

    return send_json(req, s_json);
}

// ---------------------------------------------------------------------------
// POST /api/*
// ---------------------------------------------------------------------------
esp_err_t api_preset_post(httpd_req_t* req) {
    char body[128];
    if (!read_body(req, body, sizeof(body))) {
        return send_error(req, "400 Bad Request", "empty body");
    }
    float index = 0.0f;
    if (!json_float(body, "index", &index)) {
        return send_error(req, "400 Bad Request", "missing index");
    }
    const int idx = static_cast<int>(index);
    if (idx < 0 || idx >= static_cast<int>(kWebMaxPresets)) {
        return send_error(req, "400 Bad Request", "index out of range");
    }
    if (s_handlers.on_select_preset != nullptr) {
        s_handlers.on_select_preset(static_cast<uint8_t>(idx));
    }
    return send_json(req, "{\"ok\":true}");
}

esp_err_t api_bypass_post(httpd_req_t* req) {
    char body[96];
    bool value = false;
    if (!read_body(req, body, sizeof(body)) || !json_bool(body, "value", &value)) {
        return send_error(req, "400 Bad Request", "missing value");
    }
    if (s_handlers.on_bypass != nullptr) s_handlers.on_bypass(value);
    return send_json(req, "{\"ok\":true}");
}

esp_err_t api_master_post(httpd_req_t* req) {
    char body[96];
    float value = 0.0f;
    if (!read_body(req, body, sizeof(body)) || !json_float(body, "value", &value)) {
        return send_error(req, "400 Bad Request", "missing value");
    }
    if (s_handlers.on_master != nullptr) s_handlers.on_master(value);
    return send_json(req, "{\"ok\":true}");
}

esp_err_t api_slot_post(httpd_req_t* req) {
    char body[128];
    float slot = 0.0f;
    bool on = false;
    if (!read_body(req, body, sizeof(body)) || !json_float(body, "slot", &slot) ||
        !json_bool(body, "on", &on)) {
        return send_error(req, "400 Bad Request", "missing slot/on");
    }
    const int s = static_cast<int>(slot);
    if (s < 0 || s >= static_cast<int>(fx::kNumSlots)) {
        return send_error(req, "400 Bad Request", "slot out of range");
    }
    if (s_handlers.on_slot_enabled != nullptr) {
        s_handlers.on_slot_enabled(static_cast<uint8_t>(s), on);
    }
    return send_json(req, "{\"ok\":true}");
}

esp_err_t api_param_post(httpd_req_t* req) {
    char body[160];
    float slot = 0.0f;
    float param = 0.0f;
    float value = 0.0f;
    if (!read_body(req, body, sizeof(body)) || !json_float(body, "slot", &slot) ||
        !json_float(body, "param", &param) || !json_float(body, "value", &value)) {
        return send_error(req, "400 Bad Request", "missing slot/param/value");
    }
    const int s = static_cast<int>(slot);
    const int k = static_cast<int>(param);
    if (s < 0 || s >= static_cast<int>(fx::kNumSlots) || k < 0 ||
        k >= static_cast<int>(fx::kMaxParamsPerSlot)) {
        return send_error(req, "400 Bad Request", "slot/param out of range");
    }
    if (s_handlers.on_param != nullptr) {
        s_handlers.on_param(static_cast<uint8_t>(s), static_cast<uint8_t>(k), value);
    }
    return send_json(req, "{\"ok\":true}");
}

esp_err_t api_tones_reset_post(httpd_req_t* req) {
    char body[32];
    read_body(req, body, sizeof(body)); // 请求体为空也允许
    if (ota_busy()) {
        return send_error(req, "409 Conflict", "ota busy");
    }
    if (s_handlers.on_reset_tones != nullptr) s_handlers.on_reset_tones();
    return send_json(req, "{\"ok\":true}");
}

esp_err_t api_ota_start_post(httpd_req_t* req) {
    char body[32];
    read_body(req, body, sizeof(body));
    if (ota_busy()) {
        return send_error(req, "409 Conflict", "ota busy");
    }
    ota_start();
    return send_json(req, "{\"ok\":true}");
}

// ---------------------------------------------------------------------------
// 静态资源
// ---------------------------------------------------------------------------
const char kAppHtml[] = R"HTML(<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">
<meta name="theme-color" content="#08090b">
<meta name="apple-mobile-web-app-capable" content="yes">
<meta name="apple-mobile-web-app-title" content="Guitar FX">
<meta name="apple-mobile-web-app-status-bar-style" content="black-translucent">
<title>Guitar FX</title>
<link rel="manifest" href="/manifest.webmanifest">
<link rel="icon" href="/icon.svg" type="image/svg+xml">
<style>
:root{--bg:#08090b;--card:#101216;--card2:#0b0d10;--line:#23262d;--line2:#2f333c;
--text:#eef1f5;--muted:#8b93a1;--green:#34d399;--red:#f87171;--amber:#fbbf24}
*{box-sizing:border-box;-webkit-tap-highlight-color:transparent}
html,body{margin:0;min-height:100%;background:var(--bg);color:var(--text);
font-family:system-ui,-apple-system,"PingFang SC","Noto Sans SC","Microsoft YaHei",sans-serif;
font-size:15px;line-height:1.4;overscroll-behavior-y:none}
body{background:radial-gradient(1200px 520px at 50% -10%,#141922 0%,#08090b 56%) fixed}
[hidden]{display:none!important}
button{font:inherit;color:inherit;background:none;border:0;padding:0;cursor:pointer}
a{color:inherit;text-decoration:none}
h1,h2,h3,p{margin:0}
header{position:sticky;top:0;z-index:20;padding:calc(12px + env(safe-area-inset-top)) 18px 10px;
background:rgba(8,9,11,.8);backdrop-filter:blur(16px);-webkit-backdrop-filter:blur(16px);
border-bottom:1px solid rgba(255,255,255,.06)}
.brand-row{display:flex;align-items:center;justify-content:space-between;gap:12px}
.brand{display:flex;align-items:center;gap:9px;font-weight:800;letter-spacing:.14em;font-size:15px}
.brand-dot{width:8px;height:8px;border-radius:50%;background:#fff;box-shadow:0 0 10px #fff}
.pill{font-size:11px;font-weight:700;letter-spacing:.1em;padding:5px 10px;border-radius:999px;border:1px solid}
.pill.on{color:var(--green);border-color:rgba(52,211,153,.55);background:rgba(52,211,153,.12)}
.pill.off{color:var(--muted);border-color:var(--line2);background:rgba(255,255,255,.03)}
.meta{margin-top:6px;font-size:12px;color:var(--muted);display:flex;gap:7px;align-items:center}
.conn{color:var(--muted);transition:color .2s}
.conn.ok{color:var(--green)}
.conn.bad{color:var(--red)}
.sep{opacity:.5}
main{max-width:640px;margin:0 auto;padding:16px 14px calc(28px + env(safe-area-inset-bottom));
display:flex;flex-direction:column;gap:14px}
.card{background:linear-gradient(180deg,#111318,#0d0f13);border:1px solid var(--line);
border-radius:18px;padding:16px 14px}
.card-head{display:flex;align-items:center;justify-content:space-between;gap:10px;margin-bottom:12px}
h2{font-size:13px;font-weight:700;letter-spacing:.14em;color:#c9d0da;text-transform:uppercase}
.muted{color:var(--muted);font-size:12px}
.presets{display:grid;grid-template-columns:1fr 1fr;gap:10px}
.preset{display:flex;flex-direction:column;gap:3px;align-items:flex-start;
padding:13px 14px;border-radius:14px;border:1px solid var(--line);
background:rgba(255,255,255,.015);transition:border-color .15s,background .15s}
.preset .pname{font-size:15px;font-weight:700}
.preset .pfx{font-size:11px;color:var(--muted);letter-spacing:.06em}
.preset.active{border-color:#f1f4f8;background:linear-gradient(180deg,#1c2027,#14171c);
box-shadow:inset 0 0 0 1px rgba(255,255,255,.14)}
.preset.active .pfx{color:#cfd6e0}
.chain{display:grid;grid-template-columns:repeat(3,1fr);gap:9px}
.pedal{position:relative;border:1px solid var(--line);border-radius:14px;
background:var(--card2);overflow:hidden;transition:border-color .15s,background .15s}
.pedal:before{content:"";position:absolute;left:0;right:0;top:0;height:3px;background:var(--c);opacity:.2}
.pedal.on{border-color:var(--c);background:rgba(255,255,255,.02)}
.pedal.on:before{opacity:1}
.pedal-main{display:flex;flex-direction:column;align-items:flex-start;gap:2px;width:100%;
padding:14px 10px 10px;min-height:76px;text-align:left}
.pedal-abbr{font-size:14px;font-weight:800;letter-spacing:.08em;color:#dbe1e9}
.pedal.on .pedal-abbr{color:var(--c)}
.pedal-name{font-size:9px;letter-spacing:.12em;color:var(--muted)}
.pedal-val{margin-top:auto;font-size:11px;font-weight:600;color:#cfd6e0;font-variant-numeric:tabular-nums}
.pedal:not(.on) .pedal-val{color:#5f6673}
.power{position:absolute;top:8px;right:8px;width:24px;height:24px;border-radius:50%;
border:1px solid var(--line2);display:flex;align-items:center;justify-content:center}
.power:after{content:"";width:8px;height:8px;border-radius:50%;background:#4b515c}
.power.on{border-color:var(--c);background:rgba(255,255,255,.04)}
.power.on:after{background:var(--c);box-shadow:0 0 8px var(--c)}
.master{margin-top:14px;padding-top:12px;border-top:1px solid var(--line)}
.master-head{display:flex;justify-content:space-between;font-size:12px;color:var(--muted);margin-bottom:4px}
.master-head b{color:#e7ebf1;font-size:13px;font-variant-numeric:tabular-nums}
input[type=range]{width:100%;height:30px;margin:0;background:transparent;accent-color:#e7ebf1}
.btn{display:inline-flex;align-items:center;justify-content:center;min-height:40px;padding:0 16px;
border-radius:12px;border:1px solid var(--line2);background:#14171c;font-size:13px;font-weight:600;
transition:transform .08s,background .15s,border-color .15s}
.btn:active{transform:scale(.97)}
.btn.small{min-height:32px;padding:0 12px;font-size:12px;border-radius:10px}
.btn.primary{background:#eef1f5;color:#0a0b0d;border-color:#eef1f5}
.btn.danger{background:#2a1416;color:#ffb4b4;border-color:#5b2a2e}
.btn:disabled{opacity:.45}
.btn.active{border-color:#fff;color:#fff;background:#1b1f26}
.alert{display:flex;gap:12px;align-items:center;justify-content:space-between;
padding:14px;border-radius:16px;border:1px solid rgba(251,191,36,.4);
background:linear-gradient(180deg,rgba(251,191,36,.12),rgba(251,191,36,.04))}
.alert b{font-size:13px}
.alert p{font-size:12px;color:#d6c69a;margin-top:3px}
.ota-state{display:flex;justify-content:space-between;font-size:13px;font-weight:600}
.bar{height:8px;border-radius:99px;background:#191c22;overflow:hidden;margin:10px 0 8px}
.bar i{display:block;height:100%;width:0;border-radius:99px;background:var(--green);transition:width .3s}
.bar i.err{background:var(--red)}
.ota-msg{font-size:12px;color:var(--muted);min-height:18px;word-break:break-word}
.row{display:flex;gap:10px;margin-top:12px}
.row .btn{flex:1}
.stats{text-align:center;font-size:11px;color:#5f6673;letter-spacing:.05em}
.sheet,.modal{position:fixed;inset:0;z-index:60;display:none}
.sheet.show,.modal.show{display:block}
.sheet-backdrop,.modal-backdrop{position:absolute;inset:0;background:rgba(0,0,0,.62);
backdrop-filter:blur(3px);-webkit-backdrop-filter:blur(3px)}
.sheet-card{position:absolute;left:0;right:0;bottom:0;max-height:84vh;overflow:auto;
background:#121419;border-radius:24px 24px 0 0;padding:18px 18px calc(24px + env(safe-area-inset-bottom));
transform:translateY(105%);transition:transform .24s cubic-bezier(.2,.85,.25,1);
border-top:1px solid #2a2e37}
.sheet.show .sheet-card{transform:none}
.sheet-head{display:flex;align-items:center;gap:10px;margin-bottom:16px}
.sheet-head h3{flex:1;font-size:16px;letter-spacing:.16em;font-weight:800}
.sheet-dot{width:10px;height:10px;border-radius:50%;background:#fff;box-shadow:0 0 10px #fff}
.icon-btn{width:34px;height:34px;border-radius:50%;border:1px solid var(--line2);
display:flex;align-items:center;justify-content:center;color:var(--muted);font-size:15px}
.rows{display:flex;flex-direction:column;gap:16px}
.prow .plabel{display:flex;justify-content:space-between;font-size:13px;color:#b9c0cb;margin-bottom:2px}
.prow .plabel b{color:#eef1f5;font-variant-numeric:tabular-nums;font-weight:600}
.modal.show{display:flex;align-items:center;justify-content:center;padding:22px}
.modal-card{position:relative;width:100%;max-width:360px;background:#14171c;border:1px solid #2a2e37;
border-radius:20px;padding:20px}
.modal-card h3{font-size:16px;margin-bottom:8px}
.modal-card p{font-size:13px;color:var(--muted);line-height:1.55}
.toast{position:fixed;left:50%;bottom:calc(26px + env(safe-area-inset-bottom));transform:translate(-50%,16px);
z-index:90;padding:10px 18px;border-radius:999px;background:#1d2128;border:1px solid #343945;
font-size:13px;opacity:0;pointer-events:none;transition:opacity .18s,transform .18s;white-space:nowrap}
.toast.show{opacity:1;transform:translate(-50%,0)}
@media (min-width:520px){.chain{grid-template-columns:repeat(4,1fr)}}
</style>
</head>
<body>
<header>
  <div class="brand-row">
    <div class="brand"><span class="brand-dot"></span>GUITAR FX</div>
    <span id="statusPill" class="pill on">ACTIVE</span>
  </div>
  <div class="meta"><span id="conn" class="conn">连接中…</span><span class="sep">·</span><span id="fw">v—</span></div>
</header>

<main>
  <div id="toneAlert" class="alert" hidden>
    <div>
      <b>固件包含新的出厂音色</b>
      <p>你的预设已保留。确认后可用出厂音色覆盖。</p>
    </div>
    <button type="button" id="restoreBtn" class="btn small">恢复出厂</button>
  </div>

  <section class="card">
    <div class="card-head">
      <h2>音色</h2>
      <span class="muted" id="presetPos">1 / 4</span>
    </div>
    <div class="presets" id="presets"></div>
  </section>

  <section class="card">
    <div class="card-head">
      <h2>信号链</h2>
      <button type="button" id="bypassBtn" class="btn small">旁路</button>
    </div>
    <div class="chain" id="chain"></div>
    <div class="master">
      <div class="master-head"><span>主音量</span><b id="masterVal">80%</b></div>
      <input type="range" id="master" min="0" max="100" step="1" aria-label="主音量">
    </div>
  </section>

  <section class="card">
    <div class="card-head">
      <h2>固件更新</h2>
      <span class="muted" id="otaVer">v—</span>
    </div>
    <div class="ota-state"><span id="otaState">就绪</span><span class="muted" id="otaPct"></span></div>
    <div class="bar"><i id="otaBar"></i></div>
    <p class="ota-msg" id="otaMsg"></p>
    <div class="row">
      <button type="button" id="otaCheck" class="btn primary">检查更新</button>
      <a class="btn" href="/setup">网络设置</a>
    </div>
    <button type="button" id="resetTones" class="btn" style="width:100%;margin-top:10px">恢复出厂音色</button>
  </section>

  <div class="stats" id="stats"></div>
</main>

<div id="sheet" class="sheet" aria-hidden="true">
  <div class="sheet-backdrop" data-close="sheet"></div>
  <div class="sheet-card" role="dialog" aria-modal="true">
    <div class="sheet-head">
      <span class="sheet-dot" id="sheetDot"></span>
      <h3 id="sheetTitle">DRIVE</h3>
      <button type="button" id="sheetPower" class="pill on">ON</button>
      <button type="button" class="icon-btn" data-close="sheet" aria-label="关闭">✕</button>
    </div>
    <div class="rows" id="sheetRows"></div>
  </div>
</div>

<div id="confirm" class="modal" aria-hidden="true">
  <div class="modal-backdrop" id="confirmBackdrop"></div>
  <div class="modal-card" role="dialog" aria-modal="true">
    <h3 id="cfTitle">确认</h3>
    <p id="cfText"></p>
    <div class="row">
      <button type="button" id="cfCancel" class="btn">取消</button>
      <button type="button" id="cfOk" class="btn danger">确认</button>
    </div>
  </div>
</div>

<div id="toast" class="toast"></div>

<script>
'use strict';
var $=function(s,r){return (r||document).querySelector(s);};
var $$=function(s,r){return Array.prototype.slice.call((r||document).querySelectorAll(s));};
var DMAX=600;
function num(v,d){d=d||0;return Number(v).toFixed(d);}
function lin(v,a,b,d){return num(a+(b-a)*v,d);}
function ex(v,a,b,d){return num(a*Math.pow(b/a,v),d);}
function db(v){return (v>=0?'+':'')+num(v,1)+' dB';}
function pct(v){return Math.round(v*100)+'%';}
function dmax(){return DMAX||600;}

var SLOTS=[
 {abbr:'GTE',name:'GATE',color:'#4ADE80',
  params:[{n:'阈值',f:function(v){return lin(v,-60,-10)+' dB';}},
          {n:'释放',f:function(v){return ex(v,20,500)+' ms';}}],
  sum:function(p){return lin(p[0],-60,-10)+' dB';}},
 {abbr:'EQ',name:'EQ',color:'#22D3EE',
  params:[{n:'低频',f:function(v){return db(lin(v,-15,15));}},
          {n:'中频增益',f:function(v){return db(lin(v,-15,15));}},
          {n:'中频频率',f:function(v){return ex(v,200,5000)+' Hz';}},
          {n:'高频',f:function(v){return db(lin(v,-15,15));}}],
  sum:function(p){return ex(p[2],200,5000)+' Hz';}},
 {abbr:'DRV',name:'DRIVE',color:'#FF6B3D',
  params:[{n:'增益',f:function(v){return ex(v,1,80,1)+'×';}},
          {n:'音色',f:function(v){return ex(v,500,9000)+' Hz';}},
          {n:'电平',f:function(v){return num(lin(v,0,2),2);}}],
  sum:function(p){return ex(p[0],1,80,1)+'×';}},
 {abbr:'CHR',name:'CHORUS',color:'#A78BFA',
  params:[{n:'速率',f:function(v){return ex(v,0.1,6,2)+' Hz';}},
          {n:'深度',f:function(v){return lin(v,0,7,1)+' ms';}},
          {n:'混合',f:function(v){return pct(v);}}],
  sum:function(p){return ex(p[0],0.1,6,2)+' Hz';}},
 {abbr:'DLY',name:'DELAY',color:'#60A5FA',
  params:[{n:'时间',f:function(v){return ex(v,20,dmax())+' ms';}},
          {n:'反馈',f:function(v){return pct(v*0.95);}},
          {n:'音色',f:function(v){return ex(v,400,9000)+' Hz';}},
          {n:'混合',f:function(v){return pct(v);}}],
  sum:function(p){return ex(p[0],20,dmax())+' ms';}},
 {abbr:'RVB',name:'REVERB',color:'#F472B6',
  params:[{n:'空间',f:function(v){return pct(v);}},
          {n:'阻尼',f:function(v){return pct(v);}},
          {n:'混合',f:function(v){return pct(v);}},
          {n:'预延迟',f:function(v){return lin(v,0,120)+' ms';}}],
  sum:function(p){return 'MIX '+pct(p[2]);}},
 {abbr:'CAB',name:'CAB',color:'#FBBF24',
  params:[{n:'混合',f:function(v){return pct(v);}},
          {n:'高切',f:function(v){return ex(v,3000,12000)+' Hz';}},
          {n:'低切',f:function(v){return ex(v,60,250)+' Hz';}}],
  sum:function(p){return pct(p[0]);}}
];

var S=null, sheetSlot=-1, presetsSig='', masterBusy=false, confirmResolve=null;
var timers={};

function api(path,body){
  var opt={cache:'no-store'};
  if(body!==undefined){
    opt.method='POST';
    opt.headers={'Content-Type':'application/json'};
    opt.body=JSON.stringify(body);
  }
  return fetch(path,opt).then(function(res){
    if(!res.ok){
      return res.text().then(function(t){throw new Error(t||('HTTP '+res.status));});
    }
    return res.json();
  });
}

function toast(msg){
  var el=$('#toast');
  el.textContent=msg;
  el.classList.add('show');
  clearTimeout(timers.toast);
  timers.toast=setTimeout(function(){el.classList.remove('show');},1800);
}

function setConn(ok){
  var el=$('#conn');
  el.textContent=ok?'已连接':'已断开';
  el.className='conn '+(ok?'ok':'bad');
}

function queueSend(key,fn){
  clearTimeout(timers[key]);
  timers[key]=setTimeout(function(){
    fn().catch(function(){toast('发送失败');});
  },120);
}

function buildChain(){
  var box=$('#chain');
  SLOTS.forEach(function(m,i){
    var el=document.createElement('div');
    el.className='pedal';
    el.style.setProperty('--c',m.color);
    el.innerHTML='<button type="button" class="pedal-main">'+
      '<span class="pedal-abbr">'+m.abbr+'</span>'+
      '<span class="pedal-name">'+m.name+'</span>'+
      '<span class="pedal-val">—</span></button>'+
      '<button type="button" class="power" aria-label="开关 '+m.name+'"></button>';
    el.querySelector('.pedal-main').addEventListener('click',function(){openSheet(i);});
    el.querySelector('.power').addEventListener('click',function(e){
      e.stopPropagation();
      toggleSlot(i);
    });
    box.appendChild(el);
  });
}

function renderPresets(){
  var st=S;
  var sig=st.presets.map(function(p){return p.name;}).join('\u0001')+'|'+st.count;
  var box=$('#presets');
  if(sig!==presetsSig){
    presetsSig=sig;
    box.innerHTML='';
    st.presets.forEach(function(p,i){
      var b=document.createElement('button');
      b.type='button';
      b.className='preset';
      b.innerHTML='<span class="pname"></span><span class="pfx"></span>';
      b.querySelector('.pname').textContent=p.name;
      b.addEventListener('click',function(){selectPreset(i);});
      box.appendChild(b);
    });
  }
  $$('.preset',box).forEach(function(b,i){
    var p=st.presets[i];
    if(!p) return;
    b.classList.toggle('active',i===st.index);
    b.querySelector('.pfx').textContent=p.fx+' FX';
  });
}

function renderChain(){
  $$('.pedal',$('#chain')).forEach(function(el,i){
    var p=S.params[i];
    var on=!!S.on[i];
    el.classList.toggle('on',on);
    el.querySelector('.pedal-val').textContent=SLOTS[i].sum(p);
    var pw=el.querySelector('.power');
    pw.classList.toggle('on',on);
    pw.setAttribute('aria-pressed',on?'true':'false');
  });
}

var OTA_TEXT={idle:'就绪',portal:'等待配网',connecting:'连接 Wi-Fi',checking:'检查固件',
  downloading:'下载中',applying:'校验并切换',uptodate:'已是最新版本',error:'升级失败'};

function renderOta(){
  var o=(S.ota||{});
  var name=OTA_TEXT[o.state]||o.state||'就绪';
  $('#otaState').textContent=name;
  $('#otaPct').textContent=(o.state==='downloading'||o.state==='applying')?(o.pct||0)+'%':'';
  $('#otaMsg').textContent=o.msg||'';
  var bar=$('#otaBar');
  bar.style.width=Math.max(0,Math.min(100,o.pct||0))+'%';
  bar.classList.toggle('err',o.state==='error');
  var btn=$('#otaCheck');
  btn.disabled=!!o.busy;
  btn.textContent=o.busy?'升级中…':'检查更新';
  $('#otaVer').textContent='v'+(S.fw||'—');
}

function render(){
  if(!S) return;
  var st=S;
  $('#fw').textContent='v'+(st.fw||'—');
  var pill=$('#statusPill');
  pill.textContent=st.bypass?'BYPASS':'ACTIVE';
  pill.className='pill '+(st.bypass?'off':'on');
  $('#presetPos').textContent=(st.index+1)+' / '+st.count;
  $('#toneAlert').hidden=!st.toneUpdate;
  var bb=$('#bypassBtn');
  bb.textContent=st.bypass?'已旁路':'旁路';
  bb.classList.toggle('active',!!st.bypass);
  renderPresets();
  renderChain();
  if(!masterBusy){
    var m=Math.round(st.master*100);
    $('#master').value=m;
    $('#masterVal').textContent=m+'%';
  }
  renderOta();
  $('#stats').textContent='CPU '+num(st.cpu)+'% · HEAP '+st.heap+' KB'+(st.over?' · OVR '+st.over:'');
  if(sheetSlot>=0) renderSheet();
}

function refresh(){
  return api('/api/state').then(function(s){
    S=s;
    DMAX=s.dmax||600;
    setConn(true);
    render();
  }).catch(function(){
    setConn(false);
  });
}

function selectPreset(i){
  if(!S||i===S.index) return;
  api('/api/preset',{index:i}).then(function(){
    S.index=i;
    renderPresets();
    toast('已切换音色');
    refresh();
  }).catch(function(){toast('切换失败');});
}

function toggleSlot(i){
  if(!S) return;
  var on=!S.on[i];
  S.on[i]=on?1:0;
  renderChain();
  if(sheetSlot===i) renderSheet();
  api('/api/slot',{slot:i,on:on}).catch(function(){
    toast('操作失败');
    refresh();
  });
}

function openSheet(i){
  sheetSlot=i;
  var m=SLOTS[i];
  $('#sheetTitle').textContent=m.name;
  $('#sheetDot').style.background=m.color;
  var rows=$('#sheetRows');
  rows.innerHTML='';
  m.params.forEach(function(p,pi){
    var row=document.createElement('div');
    row.className='prow';
    row.innerHTML='<div class="plabel"><span>'+p.n+'</span><b id="sv'+pi+'"></b></div>'+
      '<input type="range" min="0" max="1000" step="1" id="sl'+pi+'" aria-label="'+p.n+'">';
    var sl=row.querySelector('input');
    sl.addEventListener('input',function(){
      row.classList.add('touched');
      var v=Number(sl.value)/1000;
      $('#sv'+pi).textContent=p.f(v);
      queueSend('p'+i+'_'+pi,function(){
        return api('/api/param',{slot:i,param:pi,value:v});
      });
    });
    sl.addEventListener('change',function(){
      setTimeout(function(){row.classList.remove('touched');},500);
    });
    rows.appendChild(row);
  });
  $('#sheet').classList.add('show');
  $('#sheet').setAttribute('aria-hidden','false');
  renderSheet();
}

function renderSheet(){
  if(sheetSlot<0||!S) return;
  var on=!!S.on[sheetSlot];
  var pw=$('#sheetPower');
  pw.textContent=on?'ON':'OFF';
  pw.className='pill '+(on?'on':'off');
  SLOTS[sheetSlot].params.forEach(function(p,pi){
    var row=$('#sheetRows').children[pi];
    if(!row) return;
    var val=S.params[sheetSlot][pi];
    if(!row.classList.contains('touched')){
      $('#sv'+pi).textContent=p.f(val);
      row.querySelector('input').value=Math.round(val*1000);
    }
  });
}

function closeSheet(){
  $('#sheet').classList.remove('show');
  $('#sheet').setAttribute('aria-hidden','true');
  sheetSlot=-1;
}

function askConfirm(title,text,okText){
  $('#cfTitle').textContent=title;
  $('#cfText').textContent=text;
  $('#cfOk').textContent=okText;
  $('#confirm').classList.add('show');
  $('#confirm').setAttribute('aria-hidden','false');
  return new Promise(function(resolve){confirmResolve=resolve;});
}

function closeConfirm(result){
  $('#confirm').classList.remove('show');
  $('#confirm').setAttribute('aria-hidden','true');
  if(confirmResolve){
    var r=confirmResolve;
    confirmResolve=null;
    r(result);
  }
}

buildChain();

$('#bypassBtn').addEventListener('click',function(){
  if(!S) return;
  api('/api/bypass',{value:!S.bypass}).then(refresh).catch(function(){toast('操作失败');});
});

var master=$('#master');
master.addEventListener('input',function(){
  masterBusy=true;
  $('#masterVal').textContent=master.value+'%';
  var v=Number(master.value)/100;
  queueSend('master',function(){return api('/api/master',{value:v});});
});
master.addEventListener('change',function(){masterBusy=false;});

$('#sheetPower').addEventListener('click',function(){
  if(sheetSlot>=0) toggleSlot(sheetSlot);
});

$$('[data-close="sheet"]').forEach(function(el){
  el.addEventListener('click',closeSheet);
});

$('#confirmBackdrop').addEventListener('click',function(){closeConfirm(false);});
$('#cfCancel').addEventListener('click',function(){closeConfirm(false);});
$('#cfOk').addEventListener('click',function(){closeConfirm(true);});

function confirmResetTones(){
  askConfirm('恢复出厂音色',
    '将用固件内置的 4 个出厂音色覆盖当前保存的音色，你调过的内容会丢失。此操作不可撤销。',
    '确认恢复').then(function(ok){
    if(!ok) return;
    api('/api/tones/reset',{}).then(function(){
      S.toneUpdate=false;
      render();
      toast('已恢复出厂音色');
      setTimeout(refresh,900);
    }).catch(function(){toast('恢复失败');});
  });
}

$('#restoreBtn').addEventListener('click',confirmResetTones);
$('#resetTones').addEventListener('click',confirmResetTones);

$('#otaCheck').addEventListener('click',function(){
  api('/api/ota/start',{}).then(function(){
    toast('已开始检查更新');
    setTimeout(refresh,800);
  }).catch(function(e){
    toast(String(e.message||e).indexOf('409')>=0?'升级任务进行中':'无法开始升级');
  });
});

refresh();
setInterval(refresh,1500);
document.addEventListener('visibilitychange',function(){
  if(!document.hidden) refresh();
});
</script>
</body>
</html>)HTML";

esp_err_t spa_get(httpd_req_t* req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, kAppHtml, HTTPD_RESP_USE_STRLEN);
}

const char kManifest[] =
    "{\"name\":\"Guitar FX\",\"short_name\":\"GuitarFX\",\"start_url\":\"/\","
    "\"display\":\"standalone\",\"background_color\":\"#08090b\",\"theme_color\":\"#08090b\","
    "\"icons\":[{\"src\":\"/icon.svg\",\"sizes\":\"any\",\"type\":\"image/svg+xml\"}]}";

esp_err_t manifest_get(httpd_req_t* req) {
    httpd_resp_set_type(req, "application/manifest+json");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return httpd_resp_send(req, kManifest, HTTPD_RESP_USE_STRLEN);
}

const char kIconSvg[] =
    "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 192 192\">"
    "<rect width=\"192\" height=\"192\" rx=\"42\" fill=\"#0b0d10\"/>"
    "<rect x=\"24\" y=\"24\" width=\"144\" height=\"144\" rx=\"28\" fill=\"#12151a\" stroke=\"#2b2f38\"/>"
    "<circle cx=\"96\" cy=\"96\" r=\"46\" fill=\"none\" stroke=\"#34d399\" stroke-width=\"8\"/>"
    "<path d=\"M96 50v46l30 18\" fill=\"none\" stroke=\"#eef1f5\" stroke-width=\"8\" "
    "stroke-linecap=\"round\"/></svg>";

esp_err_t icon_get(httpd_req_t* req) {
    httpd_resp_set_type(req, "image/svg+xml");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return httpd_resp_send(req, kIconSvg, HTTPD_RESP_USE_STRLEN);
}

} // namespace

// ---------------------------------------------------------------------------
// 对外接口
// ---------------------------------------------------------------------------
void webui_set_handlers(const WebHandlers& handlers) { s_handlers = handlers; }

void webui_publish_state(const WebStateView& state) {
    portENTER_CRITICAL(&s_lock);
    s_state = state;
    portEXIT_CRITICAL(&s_lock);
}

void webui_register(httpd_handle_t server) {
    if (server == nullptr) return;

    struct Route {
        const char* uri;
        httpd_method_t method;
        esp_err_t (*handler)(httpd_req_t*);
    };
    static const Route routes[] = {
        {"/", HTTP_GET, spa_get},
        {"/manifest.webmanifest", HTTP_GET, manifest_get},
        {"/icon.svg", HTTP_GET, icon_get},
        {"/api/state", HTTP_GET, api_state},
        {"/api/preset", HTTP_POST, api_preset_post},
        {"/api/bypass", HTTP_POST, api_bypass_post},
        {"/api/master", HTTP_POST, api_master_post},
        {"/api/slot", HTTP_POST, api_slot_post},
        {"/api/param", HTTP_POST, api_param_post},
        {"/api/tones/reset", HTTP_POST, api_tones_reset_post},
        {"/api/ota/start", HTTP_POST, api_ota_start_post},
    };

    for (const Route& r : routes) {
        httpd_uri_t uri = {};
        uri.uri = r.uri;
        uri.method = r.method;
        uri.handler = r.handler;
        const esp_err_t err = httpd_register_uri_handler(server, &uri);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "register %s failed: %s", r.uri, esp_err_to_name(err));
        }
    }
    ESP_LOGI(TAG, "web app ready: / (mobile UI), /api/state, /setup (wifi)");
}