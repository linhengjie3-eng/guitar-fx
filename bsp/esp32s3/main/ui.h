#pragma once
// ============================================================================
// UI 接口（ILI9341 + LVGL 9，带 XPT2046 触摸）
//
// 线程约定：
//   - LVGL 任务由 esp_lvgl_port 创建在 core 0（低优先级）
//   - 音频任务在 core 1（最高优先级），绝不碰 LVGL
//   - 按钮/触摸回调不直接操作 engine，而是向“控制队列”发命令，
//     由唯一的控制任务串行调用 engine.setXxx()/queuePreset()
//   - ui_poll() 由监控任务（core 0）调用，内部用 lvgl_port_lock 保护
// ============================================================================
#include <cstdint>

struct UiHandlers {
    void (*on_prev)();
    void (*on_next)();
    void (*on_bypass)();
    void (*on_master)(float normalized); // 0..1
    void (*on_slot_toggle)(uint8_t slot);
    void (*on_param)(uint8_t slot, uint8_t param, float normalized); // 0..1
    void (*on_tap)(); // Delay 面板里的 TAP 按钮
    void (*on_ota_check)();  // 固件更新面板：CHECK（联网检查/下载）
    void (*on_ota_config)(); // 固件更新面板：CONFIG（打开配网热点）
};

struct UiState {
    const char* preset_name;
    bool bypassed;
    uint32_t cpu_permille; // CPU 负载（‰），550 = 55%
    uint32_t heap_kb;
    uint32_t overruns;
    float master;         // 0..1
    uint8_t enabled_mask; // bit i = 效果链第 i 个插槽启用
    uint8_t preset_index; // 从 0 开始
    uint8_t preset_count;
    const float* params;  // 当前预设参数，按 [slot][kMaxParamsPerSlot] 扁平存放，可为空
    uint32_t clip_count;  // 输出触顶累计次数，用于闪 CLIP 指示
    bool tone_update;     // 固件里带了新的出厂音色，等待用户确认恢复
};

void ui_set_handlers(const UiHandlers& handlers);
void ui_init();                    // 初始化 ILI9341 + LVGL（非音频线程）
void ui_poll(const UiState& state); // 周期性刷新界面
void ui_refresh_params();           // 外部改了参数（如 TAP）后，刷新打开的参数面板
