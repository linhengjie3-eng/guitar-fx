// ============================================================================
// 联网固件升级（OTA）实现
//
// 线程模型：
//   - ota_init()/ota_start() 只创建任务，不阻塞调用方（UI 任务）
//   - 下载任务负责 STA 连接 + esp_https_ota 全程
//   - httpd 配网服务在独立任务里跑
//   - 状态用 portMUX 保护的快照，UI 轮询读取
// ============================================================================
#include "ota.h"

#include "webui.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cctype>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

namespace {

constexpr const char* TAG = "ota";

constexpr const char* kNvsNamespace = "ota";
constexpr int kStaTimeoutMs = 20000;
constexpr int kHttpTimeoutMs = 15000;

constexpr EventBits_t kBitConnected = BIT0;

portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
OtaStatus s_status = {OtaState::kIdle, 0, "Starting...", {0}, {0}};
bool s_busy = false;

bool s_wifi_ready = false;
bool s_wifi_started = false;
bool s_httpd_ready = false;
EventGroupHandle_t s_wifi_events = nullptr;
SemaphoreHandle_t s_net_mutex = nullptr; // 保护 wi-fi / httpd 的一次性初始化

char s_ssid[33] = {0};
char s_pass[65] = {0};
char s_url[192] = {0};
char s_ap_ssid[33] = {0};
// 每台设备独立的配网热点口令：由硬件随机数生成后存 NVS。
// 只通过本机 LCD 面板展示给“能看到设备的人”，不写日志、不经网页/OTA 状态接口返回。
char s_ap_pass[17] = {0};
esp_timer_handle_t s_boot_guard = nullptr;

const char* const kPortalSsid = "GuitarFX"; // 实际 SSID 会加 MAC 后两位

// 把 src 拷进定长缓冲并保证以 '\0' 结尾（超长截断），避免 -Werror=stringop-truncation
void copy_str(char* dst, size_t cap, const char* src) {
    if (cap == 0) return;
    size_t n = std::strlen(src);
    if (n >= cap) n = cap - 1;
    std::memcpy(dst, src, n);
    dst[n] = '\0';
}

// 开机看门狗：新固件若在初始化阶段卡死（没有走到 ota_mark_valid），
// 60 秒后自动重启，让 bootloader 按 rollback 配置回滚到旧固件。
void boot_guard_cb(void*) {
    ESP_LOGE(TAG, "boot guard: init did not finish in time, restarting");
    esp_restart();
}

// ---------------------------------------------------------------------------
// 状态快照
// ---------------------------------------------------------------------------
void set_state(OtaState state, int progress, const char* fmt, ...) {
    char msg[sizeof(s_status.message)];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    portENTER_CRITICAL(&s_lock);
    s_status.state = state;
    s_status.progress = progress;
    std::memcpy(s_status.message, msg, sizeof(s_status.message));
    s_status.message[sizeof(s_status.message) - 1] = '\0';
    std::memcpy(s_status.ssid, s_ssid, sizeof(s_status.ssid));
    s_status.ssid[sizeof(s_status.ssid) - 1] = '\0';
    portEXIT_CRITICAL(&s_lock);
}

void log_and_state(OtaState state, int progress, const char* fmt, ...) {
    char msg[sizeof(s_status.message)];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    ESP_LOGI(TAG, "%s", msg);
    set_state(state, progress, "%s", msg);
}

// ---------------------------------------------------------------------------
// NVS 配置
// ---------------------------------------------------------------------------
void load_cfg() {
    nvs_handle_t h;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &h) != ESP_OK) return;

    size_t len = sizeof(s_ssid);
    if (nvs_get_str(h, "ssid", s_ssid, &len) != ESP_OK) s_ssid[0] = '\0';
    len = sizeof(s_pass);
    if (nvs_get_str(h, "pass", s_pass, &len) != ESP_OK) s_pass[0] = '\0';
    len = sizeof(s_url);
    if (nvs_get_str(h, "url", s_url, &len) != ESP_OK) s_url[0] = '\0';
    nvs_close(h);
}

// 生成/读取每台设备独有的配网热点口令。
// 目的：避免所有设备共用同一个默认口令，导致附近的人连进配网门户改固件地址。
// 口令只用于本机热点认证 + 本地 LCD 展示，不进入日志或 HTTP 响应。
void gen_ap_password() {
    static const char kAlphabet[] =
        "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789";
    constexpr size_t kLen = 12;
    for (size_t i = 0; i < kLen; ++i) {
        s_ap_pass[i] = kAlphabet[esp_random() % (sizeof(kAlphabet) - 1)];
    }
    s_ap_pass[kLen] = '\0';
}

void ensure_ap_password() {
    nvs_handle_t h;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &h) == ESP_OK) {
        size_t len = sizeof(s_ap_pass);
        const esp_err_t err = nvs_get_str(h, "apass", s_ap_pass, &len);
        if (err != ESP_OK || std::strlen(s_ap_pass) < 8) {
            gen_ap_password();
            nvs_set_str(h, "apass", s_ap_pass);
            nvs_commit(h);
        }
        nvs_close(h);
    } else if (s_ap_pass[0] == '\0') {
        gen_ap_password();
    }
}

bool save_cfg(const char* ssid, const char* pass, const char* url) {
    nvs_handle_t h;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &h) != ESP_OK) return false;

    bool ok = true;
    // 空字符串在 NVS 里不是合法字符串值，用 erase 表示“没有配置”
    esp_err_t e = ssid[0] ? nvs_set_str(h, "ssid", ssid) : nvs_erase_key(h, "ssid");
    if (e != ESP_OK && e != ESP_ERR_NVS_NOT_FOUND) ok = false;
    e = pass[0] ? nvs_set_str(h, "pass", pass) : nvs_erase_key(h, "pass");
    if (e != ESP_OK && e != ESP_ERR_NVS_NOT_FOUND) ok = false;
    ok = (nvs_set_str(h, "url", url) == ESP_OK) && ok;
    ok = (nvs_commit(h) == ESP_OK) && ok;
    nvs_close(h);
    return ok;
}

// ---------------------------------------------------------------------------
// Wi-Fi：STA + 常开配网热点（APSTA）
// ---------------------------------------------------------------------------
void wifi_event_handler(void*, esp_event_base_t base, int32_t id, void* data) {
    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_START:
            ESP_LOGI(TAG, "sta started");
            break;
        case WIFI_EVENT_STA_DISCONNECTED:
            ESP_LOGW(TAG, "sta disconnected");
            if (s_wifi_events != nullptr) xEventGroupClearBits(s_wifi_events, kBitConnected);
            break;
        case WIFI_EVENT_AP_START:
            ESP_LOGI(TAG, "softap started: %s", s_ap_ssid);
            break;
        default:
            break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        auto* ev = static_cast<ip_event_got_ip_t*>(data);
        if (ev != nullptr) {
            ESP_LOGI(TAG, "sta got ip: " IPSTR, IP2STR(&ev->ip_info.ip));
        }
        if (s_wifi_events != nullptr) xEventGroupSetBits(s_wifi_events, kBitConnected);
    }
}

void wifi_init_once() {
    if (s_wifi_ready) return;
    if (s_net_mutex != nullptr) xSemaphoreTake(s_net_mutex, portMAX_DELAY);
    if (s_wifi_ready) {
        if (s_net_mutex != nullptr) xSemaphoreGive(s_net_mutex);
        return;
    }

    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(err);
    }
    esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    s_wifi_events = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, nullptr, nullptr));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, nullptr, nullptr));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));

    // 常开 SoftAP：随时可以重新配网
    if (s_ap_pass[0] == '\0') ensure_ap_password();
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    std::snprintf(s_ap_ssid, sizeof(s_ap_ssid), "%s-%02X%02X", kPortalSsid, mac[4], mac[5]);

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));

    wifi_config_t ap = {};
    copy_str(reinterpret_cast<char*>(ap.ap.ssid), sizeof(ap.ap.ssid), s_ap_ssid);
    ap.ap.ssid_len = static_cast<uint8_t>(std::strlen(s_ap_ssid));
    copy_str(reinterpret_cast<char*>(ap.ap.password), sizeof(ap.ap.password), s_ap_pass);
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.ap.channel = 1;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));

    s_wifi_ready = true;
    ESP_LOGI(TAG, "wifi init ok, softap=%s (password shown on device screen)", s_ap_ssid);
    if (s_net_mutex != nullptr) xSemaphoreGive(s_net_mutex);
}

void ensure_wifi_started() {
    if (s_net_mutex != nullptr) xSemaphoreTake(s_net_mutex, portMAX_DELAY);
    if (!s_wifi_started) {
        ESP_ERROR_CHECK(esp_wifi_start());
        s_wifi_started = true;
    }
    if (s_net_mutex != nullptr) xSemaphoreGive(s_net_mutex);
}

bool wifi_sta_connect(int timeoutMs) {
    wifi_init_once();
    if (s_ssid[0] == '\0') return false;
    ensure_wifi_started();

    if ((xEventGroupGetBits(s_wifi_events) & kBitConnected) != 0) return true;

    wifi_config_t sta = {};
    copy_str(reinterpret_cast<char*>(sta.sta.ssid), sizeof(sta.sta.ssid), s_ssid);
    copy_str(reinterpret_cast<char*>(sta.sta.password), sizeof(sta.sta.password), s_pass);
    sta.sta.threshold.authmode = (s_pass[0] != '\0') ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    sta.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));

    // 最多两轮，每轮 10 秒；路由器刚上电时给它一点时间
    const int perTry = timeoutMs / 2;
    for (int attempt = 0; attempt < 2; ++attempt) {
        xEventGroupClearBits(s_wifi_events, kBitConnected);
        const esp_err_t err = esp_wifi_connect();
        if (err != ESP_OK && err != ESP_ERR_WIFI_CONN) {
            ESP_LOGW(TAG, "wifi_connect: %s", esp_err_to_name(err));
        }
        const EventBits_t bits = xEventGroupWaitBits(
            s_wifi_events, kBitConnected, pdFALSE, pdTRUE, pdMS_TO_TICKS(perTry));
        if ((bits & kBitConnected) != 0) return true;
        ESP_LOGW(TAG, "wifi connect attempt %d timeout", attempt + 1);
    }

    esp_wifi_disconnect();
    return false;
}

// ---------------------------------------------------------------------------
// 配网门户（HTTP）
// ---------------------------------------------------------------------------
void html_escape_append(char* dst, size_t cap, const char* src) {
    size_t n = std::strlen(dst);
    for (; *src != '\0' && n + 8 < cap; ++src) {
        switch (*src) {
        case '&':
            std::memcpy(dst + n, "&amp;", 5);
            n += 5;
            break;
        case '<':
            std::memcpy(dst + n, "&lt;", 4);
            n += 4;
            break;
        case '>':
            std::memcpy(dst + n, "&gt;", 4);
            n += 4;
            break;
        case '"':
            std::memcpy(dst + n, "&quot;", 6);
            n += 6;
            break;
        default:
            dst[n++] = *src;
            break;
        }
    }
    dst[n] = '\0';
}

int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void url_decode(const char* in, char* out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; in[i] != '\0' && o + 1 < cap; ++i) {
        if (in[i] == '+') {
            out[o++] = ' ';
        } else if (in[i] == '%' && hex_val(in[i + 1]) >= 0 && hex_val(in[i + 2]) >= 0) {
            out[o++] = static_cast<char>((hex_val(in[i + 1]) << 4) | hex_val(in[i + 2]));
            i += 2;
        } else {
            out[o++] = in[i];
        }
    }
    out[o] = '\0';
}

bool form_get(const char* body, const char* key, char* out, size_t cap) {
    const size_t klen = std::strlen(key);
    const char* p = body;
    while (p != nullptr && *p != '\0') {
        const char* amp = std::strchr(p, '&');
        const char* eq = std::strchr(p, '=');
        if (eq != nullptr && (amp == nullptr || eq < amp)) {
            if (static_cast<size_t>(eq - p) == klen && std::strncmp(p, key, klen) == 0) {
                const char* val = eq + 1;
                size_t vlen = (amp != nullptr) ? static_cast<size_t>(amp - val) : std::strlen(val);
                char tmp[256];
                if (vlen >= sizeof(tmp)) vlen = sizeof(tmp) - 1;
                std::memcpy(tmp, val, vlen);
                tmp[vlen] = '\0';
                url_decode(tmp, out, cap);
                return true;
            }
        }
        p = (amp != nullptr) ? amp + 1 : nullptr;
    }
    return false;
}

esp_err_t root_get_handler(httpd_req_t* req) {
    static char page[4096];
    std::strcpy(page,
        "<!doctype html><html><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>Guitar FX 配网</title><style>"
        "body{font-family:system-ui,sans-serif;background:#0b0b0d;color:#eee;margin:0;padding:24px}"
        ".card{max-width:420px;margin:0 auto;background:#151518;border:1px solid #333;border-radius:14px;padding:20px}"
        "h1{font-size:20px;margin:0 0 6px}p{color:#9aa;font-size:13px;line-height:1.5}"
        "label{display:block;margin:14px 0 6px;font-size:13px;color:#bbb}"
        "input{width:100%;box-sizing:border-box;padding:10px;border-radius:8px;border:1px solid #333;"
        "background:#0b0b0d;color:#fff;font-size:15px}"
        "button{width:100%;margin-top:18px;padding:12px;border:0;border-radius:9px;background:#34d399;"
        "color:#04120c;font-size:15px;font-weight:600}"
        ".small{font-size:12px;color:#6b7280;margin-top:14px}</style></head><body><div class='card'>"
        "<h1>Guitar FX 网络配置</h1>"
        "<p>当前固件版本：<b>v ");
    html_escape_append(page, sizeof(page), ota_fw_version());
    std::strncat(page, "</b></p>", sizeof(page) - std::strlen(page) - 1);
    std::strncat(page,
        "<p>填写 Wi-Fi 和固件地址，保存后设备会自动重启并联网。"
        "SSID 留空则直接通过本机热点升级（固件服务器放在连着本热点的电脑上）。</p>"
        "<form method='POST' action='/save'>"
        "<label>Wi-Fi 名称 (SSID，可留空)</label><input name='ssid' maxlength='32' value='",
        sizeof(page) - std::strlen(page) - 1);
    html_escape_append(page, sizeof(page), s_ssid);
    std::strncat(page, "'>", sizeof(page) - std::strlen(page) - 1);

    std::strncat(page, "<label>Wi-Fi 密码</label><input name='pass' type='password' maxlength='64' value='",
                 sizeof(page) - std::strlen(page) - 1);
    html_escape_append(page, sizeof(page), s_pass);
    std::strncat(page, "'>", sizeof(page) - std::strlen(page) - 1);

    std::strncat(page,
                 "<label>固件包 URL（.bin，支持 http/https）</label>"
                 "<input name='url' maxlength='190' required placeholder='http://192.168.1.10:8000/guitar_fx_esp32s3.bin' value='",
                 sizeof(page) - std::strlen(page) - 1);
    html_escape_append(page, sizeof(page), s_url);
    std::strncat(page, "'>", sizeof(page) - std::strlen(page) - 1);

    if (std::strncmp(s_url, "http://", 7) == 0) {
        std::strncat(page,
            "<p class='small' style='color:#f59e0b'>当前是 HTTP 明文地址。"
            "正式使用建议换成 https://，防止固件在传输途中被替换。</p>",
            sizeof(page) - std::strlen(page) - 1);
    }

    std::strncat(page,
        "<button type='submit'>保存并重启</button></form>"
        "<p class='small'><a href='/' style='color:#34d399;font-weight:600'>返回音色控制</a>"
        " &nbsp;·&nbsp; <a href='/ota/start' style='color:#34d399;font-weight:600'>立即检查并升级固件 (OTA)</a>"
        " &nbsp;·&nbsp; <a href='/ota/status' style='color:#9aa'>查看升级状态</a></p>"
        "<p class='small'>测试方法：在电脑上把 build/guitar_fx_esp32s3.bin 放到 HTTP 服务器，"
        "例如在 build 目录运行 python -m http.server 8000，然后这里填 "
        "http://电脑IP:8000/guitar_fx_esp32s3.bin</p>"
        "</div></body></html>",
        sizeof(page) - std::strlen(page) - 1);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, page, HTTPD_RESP_USE_STRLEN);
}

void reboot_task(void*) {
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
    vTaskDelete(nullptr);
}

// 网页上“立即升级”：不依赖触摸屏，也方便远程/自动化测试
esp_err_t ota_start_handler(httpd_req_t* req) {
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    if (ota_busy()) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "OTA already running. Check /ota/status.");
    }
    ota_start();
    return httpd_resp_sendstr(req, "OTA started. Open /ota/status or watch the screen.");
}

esp_err_t ota_status_handler(httpd_req_t* req) {
    OtaStatus st = {};
    ota_get_status(&st);
    char buf[320];
    std::snprintf(buf, sizeof(buf),
                  "state=%d\nprogress=%d\nversion=%s\nssid=%s\nmessage=%s\n",
                  static_cast<int>(st.state), st.progress, st.version,
                  st.ssid[0] ? st.ssid : "(none)", st.message);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, buf);
}

esp_err_t save_post_handler(httpd_req_t* req) {
    // 升级过程中不要改配置，避免把正在下载/写入的任务打断
    if (ota_busy()) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "升级进行中，请等待完成后再修改配置");
    }
    char body[512] = {0};
    size_t total = 0;
    while (total < sizeof(body) - 1) {
        const int got = httpd_req_recv(req, body + total, sizeof(body) - 1 - total);
        if (got <= 0) break;
        total += static_cast<size_t>(got);
    }
    body[total] = '\0';

    char ssid[33] = {0};
    char pass[65] = {0};
    char url[192] = {0};
    form_get(body, "ssid", ssid, sizeof(ssid));
    form_get(body, "pass", pass, sizeof(pass));
    form_get(body, "url", url, sizeof(url));

    if (url[0] == '\0') {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "固件 URL 不能为空");
    }
    // SSID 留空：设备不连外部 Wi-Fi，直接从本机热点（192.168.4.x）下载。
    // 适合把新固件放在连着本机热点的电脑上做本地升级/测试。
    if (std::strncmp(url, "http://", 7) != 0 && std::strncmp(url, "https://", 8) != 0) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "固件 URL 必须以 http:// 或 https:// 开头");
    }

    if (!save_cfg(ssid, pass, url)) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "保存失败，请重试");
    }

    // 更新内存中的值，网页下次打开能看到
    copy_str(s_ssid, sizeof(s_ssid), ssid);
    copy_str(s_pass, sizeof(s_pass), pass);
    copy_str(s_url, sizeof(s_url), url);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr(req, "<h3>已保存，设备正在重启…</h3><p>重启后会自动连接 Wi-Fi。</p>");
    xTaskCreate(reboot_task, "ota_reboot", 2048, nullptr, 4, nullptr);
    return ESP_OK;
}

void start_httpd() {
    if (s_httpd_ready) return;
    if (s_net_mutex != nullptr) xSemaphoreTake(s_net_mutex, portMAX_DELAY);
    if (s_httpd_ready) {
        if (s_net_mutex != nullptr) xSemaphoreGive(s_net_mutex);
        return;
    }
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.lru_purge_enable = true;
    // Web App + JSON API + 配网接口一共 15 个路由；JSON 状态在 8KB 栈上组装
    cfg.max_uri_handlers = 16;
    cfg.stack_size = 8192;
    httpd_handle_t server = nullptr;
    if (httpd_start(&server, &cfg) != ESP_OK) {
        ESP_LOGW(TAG, "httpd start failed");
        if (s_net_mutex != nullptr) xSemaphoreGive(s_net_mutex);
        return;
    }
    httpd_uri_t root = {};
    root.uri = "/setup";
    root.method = HTTP_GET;
    root.handler = root_get_handler;
    httpd_register_uri_handler(server, &root);

    httpd_uri_t save = {};
    save.uri = "/save";
    save.method = HTTP_POST;
    save.handler = save_post_handler;
    httpd_register_uri_handler(server, &save);

    httpd_uri_t ota_start_uri = {};
    ota_start_uri.uri = "/ota/start";
    ota_start_uri.method = HTTP_GET;
    ota_start_uri.handler = ota_start_handler;
    httpd_register_uri_handler(server, &ota_start_uri);

    httpd_uri_t ota_status_uri = {};
    ota_status_uri.uri = "/ota/status";
    ota_status_uri.method = HTTP_GET;
    ota_status_uri.handler = ota_status_handler;
    httpd_register_uri_handler(server, &ota_status_uri);

    // 手机 Web App：/（音色控制）、/api/*、manifest、icon
    webui_register(server);

    s_httpd_ready = true;
    ESP_LOGI(TAG, "web ui: http://192.168.4.1  (wifi setup: /setup)");
    if (s_net_mutex != nullptr) xSemaphoreGive(s_net_mutex);
}

void start_portal_internal() {
    wifi_init_once();
    ensure_wifi_started();
    start_httpd();
}

// ---------------------------------------------------------------------------
// OTA 下载
// ---------------------------------------------------------------------------
// 解析 "1.2.3" 这类版本号；解不出来返回 false（调用方退回字符串比较）
bool parse_version(const char* s, int out[3]) {
    out[0] = out[1] = out[2] = 0;
    if (s == nullptr || *s == '\0') return false;
    const char* p = s;
    int idx = 0;
    while (*p != '\0' && idx < 3) {
        if (!std::isdigit(static_cast<unsigned char>(*p))) break;
        long v = 0;
        while (std::isdigit(static_cast<unsigned char>(*p))) {
            v = v * 10 + (*p - '0');
            if (v > 999999) v = 999999;
            ++p;
        }
        out[idx++] = static_cast<int>(v);
        if (*p == '.') {
            ++p;
        } else {
            break;
        }
    }
    return idx > 0;
}

int version_cmp(const char* a, const char* b) {
    int va[3] = {0, 0, 0};
    int vb[3] = {0, 0, 0};
    if (parse_version(a, va) && parse_version(b, vb)) {
        for (int i = 0; i < 3; ++i) {
            if (va[i] != vb[i]) return va[i] < vb[i] ? -1 : 1;
        }
        return 0;
    }
    const int c = std::strcmp(a, b);
    return c < 0 ? -1 : (c > 0 ? 1 : 0);
}

void run_ota() {
    if (std::strncmp(s_url, "http://", 7) != 0 && std::strncmp(s_url, "https://", 8) != 0) {
        log_and_state(OtaState::kError, 0, "Invalid URL. Use http:// or https://");
        return;
    }
    // 下载期间关闭 Wi-Fi 省电，避免长时间停顿导致下载超时
    esp_wifi_set_ps(WIFI_PS_NONE);

    esp_http_client_config_t http = {};
    http.url = s_url;
    http.timeout_ms = kHttpTimeoutMs;
    http.keep_alive_enable = true;
    http.buffer_size = 4096;
    http.crt_bundle_attach = esp_crt_bundle_attach;

    esp_https_ota_config_t ota_cfg = {};
    ota_cfg.http_config = &http;

    esp_https_ota_handle_t handle = nullptr;
    set_state(OtaState::kChecking, 0, "Connecting to firmware server...");
    esp_err_t err = esp_https_ota_begin(&ota_cfg, &handle);
    if (err != ESP_OK) {
        log_and_state(OtaState::kError, 0, "Server error (%s). Current firmware unchanged.",
                      esp_err_to_name(err));
        return;
    }

    esp_app_desc_t new_desc = {};
    err = esp_https_ota_get_img_desc(handle, &new_desc);
    if (err != ESP_OK) {
        esp_https_ota_abort(handle);
        log_and_state(OtaState::kError, 0, "Bad image header (%s)", esp_err_to_name(err));
        return;
    }

    const esp_app_desc_t* cur = esp_app_get_description();

    // 1) 工程名必须一致，防止误刷别的项目的固件
    if (std::strncmp(new_desc.project_name, cur->project_name,
                     sizeof(new_desc.project_name)) != 0) {
        esp_https_ota_abort(handle);
        log_and_state(OtaState::kError, 0, "Wrong firmware package (project mismatch)");
        return;
    }
    // 2) 版本号必须有效
    if (new_desc.version[0] == '\0') {
        esp_https_ota_abort(handle);
        log_and_state(OtaState::kError, 0, "Firmware has no version, refused");
        return;
    }

    const int cmp = version_cmp(new_desc.version, cur->version);
    if (cmp == 0) {
        esp_https_ota_abort(handle);
        log_and_state(OtaState::kUpToDate, 100, "Already up to date: %s", cur->version);
        return;
    }
    // 3) 不允许降级：避免把设备刷回有漏洞/有 bug 的旧版本
    if (cmp < 0) {
        esp_https_ota_abort(handle);
        log_and_state(OtaState::kError, 0, "Downgrade blocked: %s -> %s",
                      cur->version, new_desc.version);
        return;
    }

    ESP_LOGI(TAG, "upgrade: %s -> %s", cur->version, new_desc.version);
    set_state(OtaState::kDownloading, 0, "New version %s, downloading...", new_desc.version);

    while (true) {
        err = esp_https_ota_perform(handle);
        if (err != ESP_ERR_HTTPS_OTA_IN_PROGRESS) break;

        const int read = esp_https_ota_get_image_len_read(handle);
        const int total = esp_https_ota_get_image_size(handle);
        int pct = 0;
        if (total > 0) {
            pct = static_cast<int>((static_cast<int64_t>(read) * 100) / total);
            if (pct > 99) pct = 99;
        }
        set_state(OtaState::kDownloading, pct, "Downloading %d / %d KB", read / 1024, total / 1024);
    }

    if (err != ESP_OK || !esp_https_ota_is_complete_data_received(handle)) {
        esp_https_ota_abort(handle);
        log_and_state(OtaState::kError, 0, "Download interrupted (%s). Still on current firmware.",
                      esp_err_to_name(err));
        return;
    }

    set_state(OtaState::kApplying, 100, "Verifying and switching partition...");
    err = esp_https_ota_finish(handle);
    if (err != ESP_OK) {
        log_and_state(OtaState::kError, 0, "Write/verify failed (%s). Current firmware unchanged.",
                      esp_err_to_name(err));
        return;
    }

    // finish 内部已调用 esp_ota_set_boot_partition，此时才真正切到新分区。
    // 新固件若启动失败，bootloader 会依据 rollback 配置回滚。
    log_and_state(OtaState::kApplying, 100, "Update OK. Rebooting into new firmware...");
    vTaskDelay(pdMS_TO_TICKS(1800));
    esp_restart();
}

void ota_task(void*) {
    load_cfg();
    if (s_url[0] == '\0') {
        start_portal_internal();
        set_state(OtaState::kPortal, 0, "No firmware URL. Open 192.168.4.1 and set it.");
        s_busy = false;
        vTaskDelete(nullptr);
        return;
    }

    if (s_ssid[0] != '\0') {
        set_state(OtaState::kConnecting, 0, "Connecting Wi-Fi: %s", s_ssid);
        if (!wifi_sta_connect(kStaTimeoutMs)) {
            log_and_state(OtaState::kError, 0, "Wi-Fi failed. Tap CONFIG to re-setup.");
            s_busy = false;
            vTaskDelete(nullptr);
            return;
        }
    } else {
        // 没有 SSID：直接从本机热点所在网段下载（服务器放在连着热点的电脑上）
        start_portal_internal();
        set_state(OtaState::kChecking, 0, "No SSID: downloading via device AP...");
    }

    run_ota();

    s_busy = false;
    vTaskDelete(nullptr);
}

void portal_task(void*) {
    start_portal_internal();
    set_state(OtaState::kPortal, 0,
              "Join AP %s, open 192.168.4.1 (password on screen)", s_ap_ssid);
    vTaskDelete(nullptr);
}

void boot_net_task(void*) {
    s_busy = true; // 开机联网期间忽略 CHECK，避免两处同时操作 Wi-Fi
    start_portal_internal();
    if (s_ssid[0] != '\0') {
        set_state(OtaState::kConnecting, 0, "Connecting Wi-Fi: %s", s_ssid);
        if (wifi_sta_connect(kStaTimeoutMs)) {
            set_state(OtaState::kIdle, 0, "Wi-Fi OK: %s. Tap CHECK to update.", s_ssid);
        } else {
            set_state(OtaState::kPortal, 0,
                      "Wi-Fi failed. Join AP %s to re-setup (password on screen).", s_ap_ssid);
        }
    } else {
        set_state(OtaState::kPortal, 0,
                  "Join AP %s, open 192.168.4.1 (password on screen)", s_ap_ssid);
    }
    s_busy = false;
    vTaskDelete(nullptr);
}

} // namespace

// ---------------------------------------------------------------------------
// 对外接口
// ---------------------------------------------------------------------------
void ota_init() {
    std::memset(&s_status, 0, sizeof(s_status));
    s_status.state = OtaState::kIdle;
    std::snprintf(s_status.version, sizeof(s_status.version), "%s", esp_app_get_description()->version);
    std::strcpy(s_status.message, "Starting...");
    s_net_mutex = xSemaphoreCreateMutex(); // 允许并发调用初始化（开机任务 + UI CONFIG）

    load_cfg();
    ensure_ap_password(); // 提前生成，保证 UI 面板随时能显示热点信息
    std::memcpy(s_status.ssid, s_ssid, sizeof(s_status.ssid));
    s_status.ssid[sizeof(s_status.ssid) - 1] = '\0';

    ESP_LOGI(TAG, "fw version=%s, ssid=%s, url=%s",
             s_status.version, s_ssid[0] ? s_ssid : "(not set)", s_url[0] ? s_url : "(not set)");
    xTaskCreate(boot_net_task, "ota_boot", 6144, nullptr, 3, nullptr);
}

void ota_start() {
    if (s_busy) {
        ESP_LOGW(TAG, "ota already running");
        return;
    }
    s_busy = true;
    if (xTaskCreate(ota_task, "ota_task", 8192, nullptr, 5, nullptr) != pdPASS) {
        s_busy = false;
        set_state(OtaState::kError, 0, "Failed to create update task (out of memory)");
    }
}

void ota_start_portal() {
    // 幂等：Wi-Fi/HTTP 已经在跑就只更新状态，否则顺带补启动
    xTaskCreate(portal_task, "ota_portal", 4096, nullptr, 3, nullptr);
}

void ota_get_status(OtaStatus* out) {
    if (out == nullptr) return;
    portENTER_CRITICAL(&s_lock);
    *out = s_status;
    portEXIT_CRITICAL(&s_lock);
}

bool ota_busy() { return s_busy; }

const char* ota_fw_version() { return esp_app_get_description()->version; }

const char* ota_ap_ssid() { return s_ap_ssid; }
const char* ota_ap_password() { return s_ap_pass; }

void ota_boot_guard_start() {
    if (s_boot_guard != nullptr) return;
    esp_timer_create_args_t args = {};
    args.callback = &boot_guard_cb;
    args.name = "ota_boot_guard";
    if (esp_timer_create(&args, &s_boot_guard) != ESP_OK) {
        s_boot_guard = nullptr;
        return;
    }
    esp_timer_start_once(s_boot_guard, 60ULL * 1000ULL * 1000ULL);
    ESP_LOGI(TAG, "boot guard armed (60s)");
}

void ota_mark_valid() {
    if (s_boot_guard != nullptr) {
        esp_timer_stop(s_boot_guard);
        esp_timer_delete(s_boot_guard);
        s_boot_guard = nullptr;
    }
    const esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "ota: app marked valid (rollback cancelled)");
    } else {
        ESP_LOGI(TAG, "ota: mark valid skipped: %s", esp_err_to_name(err));
    }
}