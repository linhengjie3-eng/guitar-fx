#pragma once
// ============================================================================
// 手机端 Web App（由设备自带 HTTP 服务托管，随固件 OTA 一起更新）
//
// 设计约定：
//   - 网页只做展示和交互，所有写操作都通过回调发到 app_main 的控制队列，
//     由唯一的 control_task 串行修改 preset / engine，避免跨任务竞态。
//   - 网页读取的状态来自 monitor_task 每 500ms 发布的一份快照，
//     HTTP 任务不会直接读 s_presets。
//   - 页面资源全部内嵌在固件里（无外部 CDN），设备热点没有外网也能用。
// ============================================================================
#include <cstdint>

#include "esp_http_server.h"

#include "fx_config.h"

constexpr size_t kWebMaxPresets = 4;

struct WebPresetView {
    char name[16];
    uint8_t enabled_mask;
};

// monitor_task 周期发布的只读快照。params 只包含“当前预设”的参数，
// 切预设后下一次发布就会更新。
struct WebStateView {
    char fw_version[32];
    uint8_t preset_index;
    uint8_t preset_count;
    bool bypassed;
    float master;
    uint32_t cpu_permille;
    uint32_t heap_kb;
    uint32_t overruns;
    uint32_t clip_count;
    bool tone_update; // 固件带了新的出厂音色，等待用户确认恢复
    WebPresetView presets[kWebMaxPresets];
    float params[fx::kNumSlots][fx::kMaxParamsPerSlot];
};

// 网页写操作的出口。实现方（app_main）只负责投递命令，不能阻塞。
struct WebHandlers {
    void (*on_select_preset)(uint8_t index);
    void (*on_bypass)(bool bypassed);
    void (*on_master)(float normalized);
    void (*on_slot_enabled)(uint8_t slot, bool enabled);
    void (*on_param)(uint8_t slot, uint8_t param, float normalized);
    void (*on_reset_tones)();
};

// 在 ota_init() 之前调用：注册网页写操作回调。
void webui_set_handlers(const WebHandlers& handlers);

// monitor_task 周期调用：发布状态快照（内部加锁，线程安全）。
void webui_publish_state(const WebStateView& state);

// 在 httpd 启动后调用：注册 /（Web App）、/api/*、manifest、icon。
void webui_register(httpd_handle_t server);