// ============================================================================
// ESP32-S3 验证板 UI：ILI9341 (320x240, SPI) + LVGL 9
//
// 视觉风格：纯黑背景 + 每个效果一个专属颜色，黑白灰 UI，不用橙红色块。
// 布局（320x240 横屏）：
//   ┌──────────────────────────────────────┐
//   │ ● GUITAR FX                 [ACTIVE] │
//   │ ┌──────────────────────────────────┐ │
//   │ │ PRESET                            │ │
//   │ │ S3 Rock                    P1/2   │ │
//   │ │ [GTE][EQ][DRV][CHR][DLY][RVB][CAB]│ │
//   │ └──────────────────────────────────┘ │
//   │ ┌──────────────────────────────────┐ │
//   │ │ CPU ███████████░░░░░  42%         │ │
//   │ │ HEAP 214KB              OVR 0     │ │
//   │ └──────────────────────────────────┘ │
//   │ MASTER ──────●────────────  72%      │
//   │ [◀]        [ BYPASS ]        [▶]     │
//   └──────────────────────────────────────┘
// ============================================================================
#include "ui.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "audio/param.h"
#include "bsp_pins.h"
#include "fx_config.h"
#include "ota.h"


// 1 = 只画 "LVGL OK" + 7 个色块（用于确认 LVGL 链路）
// 0 = 完整 UI
#define UI_MINIMAL_TEST 0

// 1 = 在 LVGL 初始化前，直接用 esp_lcd 刷红/绿/蓝/白/黑全屏色。
// 这是排查"屏幕紫色/花屏"的关键：如果色块能正常显示，说明 SPI/面板初始化没问题，
// 问题在 LVGL；如果仍然紫色，说明是接线、引脚或面板型号（ILI9341/ILI9488/ST7789）不对。
#define UI_PANEL_SELFTEST 0

namespace {

constexpr const char* TAG = "fx_ui";

// ---- 纯黑主题 ----
constexpr uint32_t kBg = 0x000000;
constexpr uint32_t kCard = 0x0A0A0A;
constexpr uint32_t kCardTop = 0x121212;
constexpr uint32_t kBorder = 0x2B2B2B;
constexpr uint32_t kText = 0xF5F5F5;
constexpr uint32_t kMuted = 0x8C8C8C;
constexpr uint32_t kTrack = 0x151515;
constexpr uint32_t kWhite = 0xFFFFFF;
constexpr uint32_t kGreen = 0x34D399;
constexpr uint32_t kAmber = 0xFBBF24;
constexpr uint32_t kRed = 0xF87171;
constexpr uint32_t kGray = 0x6B7280;
constexpr uint32_t kChipOff = 0x151519;
constexpr uint32_t kBtn = 0x101010;

// 7 个效果各自一个颜色
constexpr uint32_t kSlotColor[fx::kNumSlots] = {
    0x4ADE80, // Gate  绿
    0x22D3EE, // EQ    青
    0xFF6B3D, // Drive 橙红
    0xA78BFA, // Chorus 紫
    0x60A5FA, // Delay 蓝
    0xF472B6, // Reverb 粉
    0xFBBF24, // Cab   琥珀
};

#if LV_FONT_MONTSERRAT_28
#define FONT_BIG &lv_font_montserrat_28
#else
#define FONT_BIG &lv_font_montserrat_14
#endif
#if LV_FONT_MONTSERRAT_20
#define FONT_MED &lv_font_montserrat_20
#else
#define FONT_MED &lv_font_montserrat_14
#endif
#define FONT_SMALL &lv_font_montserrat_14

constexpr int kEditRows = 4;

struct Widgets {
    lv_obj_t* preset = nullptr;
    lv_obj_t* preset_index = nullptr;
    lv_obj_t* status_pill = nullptr;
    lv_obj_t* status_text = nullptr;
    lv_obj_t* clip_label = nullptr;
    lv_obj_t* chips[fx::kNumSlots] = {};
    lv_obj_t* chip_labels[fx::kNumSlots] = {};
    lv_obj_t* pedal_strip[fx::kNumSlots] = {};
    lv_obj_t* pedal_name[fx::kNumSlots] = {};
    lv_obj_t* master_slider = nullptr;
    lv_obj_t* master_value = nullptr;
    lv_obj_t* bypass_btn = nullptr;
    lv_obj_t* bypass_label = nullptr;

    // 参数编辑面板
    lv_obj_t* edit_overlay = nullptr;
    lv_obj_t* edit_card = nullptr;
    lv_obj_t* edit_title = nullptr;
    lv_obj_t* edit_on_btn = nullptr;
    lv_obj_t* edit_on_label = nullptr;
    lv_obj_t* edit_tap_btn = nullptr;
    lv_obj_t* edit_close_btn = nullptr;
    lv_obj_t* edit_row[kEditRows] = {};
    lv_obj_t* edit_name[kEditRows] = {};
    lv_obj_t* edit_value[kEditRows] = {};
    lv_obj_t* edit_slider[kEditRows] = {};

    // 固件更新（OTA）
    lv_obj_t* fw_btn = nullptr;
    lv_obj_t* ota_overlay = nullptr;
    lv_obj_t* ota_ver = nullptr;
    lv_obj_t* ota_state = nullptr;
    lv_obj_t* ota_msg = nullptr;
    lv_obj_t* ota_hint = nullptr;
    lv_obj_t* ota_bar = nullptr;
    lv_obj_t* ota_check_btn = nullptr;
    lv_obj_t* ota_config_btn = nullptr;
    lv_obj_t* ota_close_btn = nullptr;

    lv_display_t* display = nullptr;
};

Widgets s_ui;
UiHandlers s_handlers = {};
uint8_t s_last_mask = 0xFF;

const char* const kSlotNames[fx::kNumSlots] = {"GTE", "EQ", "DRV", "CHR", "DLY", "RVB", "CAB"};
const char* const kStatusOn = "ACTIVE";
const char* const kStatusOff = "BYPASS";

// ---------------------------------------------------------------------------
// 小工具
// ---------------------------------------------------------------------------
lv_obj_t* make_label(lv_obj_t* parent, const char* text, const lv_font_t* font, uint32_t color) {
    lv_obj_t* label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    return label;
}

lv_obj_t* make_card(lv_obj_t* parent, int x, int y, int w, int h) {
    lv_obj_t* card = lv_obj_create(parent);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, w, h);
    lv_obj_align(card, LV_ALIGN_TOP_LEFT, x, y);
    // 卡片用纯色：滑动时重绘区域不再逐像素算渐变，帧率更稳
    lv_obj_set_style_bg_color(card, lv_color_hex(kCard), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 12, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(kBorder), 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    return card;
}

lv_obj_t* make_touch_button(lv_obj_t* parent, int x, int y, int w, int h, bool primary) {
    lv_obj_t* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, w, h);
    lv_obj_align(btn, LV_ALIGN_TOP_LEFT, x, y);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_radius(btn, 10, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(kBtn), 0);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(primary ? 0xE5E7EB : kBorder), 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x2A2A33), LV_STATE_PRESSED);
    lv_obj_set_style_border_color(btn, lv_color_hex(kWhite), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(btn, 2, LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(btn, 4);
    return btn;
}

void style_pedal(size_t slot, bool on) {
    if (slot >= fx::kNumSlots || s_ui.chips[slot] == nullptr) return;
    lv_obj_t* card = s_ui.chips[slot];
    const uint32_t color = kSlotColor[slot];
    lv_obj_set_style_bg_color(card, lv_color_hex(on ? color : kChipOff), 0);
    lv_obj_set_style_bg_opa(card, on ? LV_OPA_20 : LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(on ? color : kBorder), 0);
    lv_obj_set_style_border_width(card, on ? 2 : 1, 0);
    if (s_ui.chip_labels[slot] != nullptr) {
        lv_obj_set_style_text_color(s_ui.chip_labels[slot], lv_color_hex(on ? kWhite : kMuted), 0);
    }
    if (s_ui.pedal_name[slot] != nullptr) {
        lv_obj_set_style_text_color(s_ui.pedal_name[slot], lv_color_hex(on ? kText : kMuted), 0);
    }
    if (s_ui.pedal_strip[slot] != nullptr) {
        lv_obj_set_style_bg_color(s_ui.pedal_strip[slot], lv_color_hex(on ? color : kBorder), 0);
    }
}

// ---------------------------------------------------------------------------
// 参数编辑面板的数据
// ---------------------------------------------------------------------------
const char* const kSlotFullNames[fx::kNumSlots] = {"GATE", "EQ", "DRIVE", "CHORUS", "DELAY", "REVERB", "CAB"};
const uint8_t kParamCount[fx::kNumSlots] = {2, 4, 3, 3, 4, 4, 3};
const char* const kParamNames[fx::kNumSlots][kEditRows] = {
    {"THRESH", "RELEASE", "", ""},
    {"LOW", "MID", "MID FREQ", "HIGH"},
    {"DRIVE", "TONE", "LEVEL", ""},
    {"RATE", "DEPTH", "MIX", ""},
    {"TIME", "FEEDBACK", "TONE", "MIX"},
    {"SIZE", "DAMP", "MIX", "PRE-DLY"},
    {"MIX", "HIGH CUT", "LOW CUT", ""},
};

float s_params[fx::kNumSlots][fx::kMaxParamsPerSlot] = {};
bool s_params_loaded = false;
uint8_t s_last_preset = 0xFF;
int s_edit_slot = -1;
bool s_panel_updating = false;

void open_edit_panel(uint8_t slot);
void close_edit_panel();
void refresh_edit_panel();

void open_ota_panel();
void close_ota_panel();
void build_ota_panel(lv_obj_t* parent);

// 把归一化值格式化成实际物理量，方便直接看数值
void update_edit_value_label(int row, float v) {
    if (s_edit_slot < 0 || row < 0 || row >= kEditRows || s_ui.edit_value[row] == nullptr) return;
    char buf[24];
    const uint8_t slot = static_cast<uint8_t>(s_edit_slot);
    switch (slot) {
    case fx::kSlotGate:
        if (row == 0) std::snprintf(buf, sizeof(buf), "%.0f dB", fx::mapLin(v, -60.0f, -10.0f));
        else std::snprintf(buf, sizeof(buf), "%.0f ms", fx::mapExp(v, 20.0f, 500.0f));
        break;
    case fx::kSlotEq:
        if (row == 2) std::snprintf(buf, sizeof(buf), "%.0f Hz", fx::mapExp(v, 200.0f, 5000.0f));
        else std::snprintf(buf, sizeof(buf), "%+.1f dB", fx::mapLin(v, -15.0f, 15.0f));
        break;
    case fx::kSlotDrive:
        if (row == 0) std::snprintf(buf, sizeof(buf), "%.1fx", fx::mapExp(v, 1.0f, 80.0f));
        else if (row == 1) std::snprintf(buf, sizeof(buf), "%.0f Hz", fx::mapExp(v, 500.0f, 9000.0f));
        else std::snprintf(buf, sizeof(buf), "%.2f", fx::mapLin(v, 0.0f, 2.0f));
        break;
    case fx::kSlotChorus:
        if (row == 0) std::snprintf(buf, sizeof(buf), "%.2f Hz", fx::mapExp(v, 0.1f, 6.0f));
        else if (row == 1) std::snprintf(buf, sizeof(buf), "%.1f ms", fx::mapLin(v, 0.0f, 7.0f));
        else std::snprintf(buf, sizeof(buf), "%.0f%%", v * 100.0f);
        break;
    case fx::kSlotDelay:
        if (row == 0) std::snprintf(buf, sizeof(buf), "%.0f ms", fx::mapExp(v, 20.0f, 1200.0f));
        else if (row == 1) std::snprintf(buf, sizeof(buf), "%.0f%%", v * 95.0f);
        else if (row == 2) std::snprintf(buf, sizeof(buf), "%.0f Hz", fx::mapExp(v, 400.0f, 9000.0f));
        else std::snprintf(buf, sizeof(buf), "%.0f%%", v * 100.0f);
        break;
    case fx::kSlotReverb:
        if (row == 3) std::snprintf(buf, sizeof(buf), "%.0f ms", fx::mapLin(v, 0.0f, 120.0f));
        else std::snprintf(buf, sizeof(buf), "%.0f%%", v * 100.0f);
        break;
    case fx::kSlotCab:
        if (row == 1) std::snprintf(buf, sizeof(buf), "%.0f Hz", fx::mapExp(v, 3000.0f, 12000.0f));
        else if (row == 2) std::snprintf(buf, sizeof(buf), "%.0f Hz", fx::mapExp(v, 60.0f, 250.0f));
        else std::snprintf(buf, sizeof(buf), "%.0f%%", v * 100.0f);
        break;
    default:
        std::snprintf(buf, sizeof(buf), "%.0f%%", v * 100.0f);
        break;
    }
    lv_label_set_text(s_ui.edit_value[row], buf);
}

void update_edit_on_state(bool on) {
    if (s_ui.edit_on_btn == nullptr || s_ui.edit_on_label == nullptr) return;
    const uint32_t color = on ? kSlotColor[s_edit_slot >= 0 ? s_edit_slot : 0] : kGray;
    lv_label_set_text(s_ui.edit_on_label, on ? "ON" : "OFF");
    lv_obj_set_style_text_color(s_ui.edit_on_label, lv_color_hex(color), 0);
    lv_obj_set_style_border_color(s_ui.edit_on_btn, lv_color_hex(color), 0);
    lv_obj_set_style_bg_color(s_ui.edit_on_btn, lv_color_hex(color), 0);
}

void refresh_edit_panel() {
    if (s_edit_slot < 0 || s_ui.edit_overlay == nullptr ||
        lv_obj_has_flag(s_ui.edit_overlay, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    s_panel_updating = true;
    for (int i = 0; i < kEditRows; ++i) {
        if (i >= kParamCount[s_edit_slot]) continue;
        if (lv_obj_has_state(s_ui.edit_slider[i], LV_STATE_PRESSED)) continue;
        const int32_t val = static_cast<int32_t>(s_params[s_edit_slot][i] * 100.0f + 0.5f);
        lv_slider_set_value(s_ui.edit_slider[i], val, LV_ANIM_OFF);
        update_edit_value_label(i, s_params[s_edit_slot][i]);
    }
    s_panel_updating = false;
}

void open_edit_panel(uint8_t slot) {
    if (slot >= fx::kNumSlots || s_ui.edit_overlay == nullptr) return;
    s_edit_slot = static_cast<int>(slot);
    lv_obj_clear_flag(s_ui.edit_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_ui.edit_overlay);
    lv_label_set_text(s_ui.edit_title, kSlotFullNames[slot]);
    lv_obj_set_style_text_color(s_ui.edit_title, lv_color_hex(kSlotColor[slot]), 0);
    if (s_ui.edit_tap_btn) {
        if (slot == fx::kSlotDelay) lv_obj_clear_flag(s_ui.edit_tap_btn, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_ui.edit_tap_btn, LV_OBJ_FLAG_HIDDEN);
    }
    update_edit_on_state(((s_last_mask >> slot) & 1u) != 0);

    s_panel_updating = true;
    for (int i = 0; i < kEditRows; ++i) {
        if (i < kParamCount[slot]) {
            lv_obj_clear_flag(s_ui.edit_row[i], LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(s_ui.edit_name[i], kParamNames[slot][i]);
            lv_obj_set_style_bg_color(s_ui.edit_slider[i], lv_color_hex(kSlotColor[slot]), LV_PART_INDICATOR);
            const int32_t val = static_cast<int32_t>(s_params[slot][i] * 100.0f + 0.5f);
            lv_slider_set_value(s_ui.edit_slider[i], val, LV_ANIM_OFF);
            update_edit_value_label(i, s_params[slot][i]);
        } else {
            lv_obj_add_flag(s_ui.edit_row[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    s_panel_updating = false;
}

void close_edit_panel() {
    if (s_ui.edit_overlay != nullptr) lv_obj_add_flag(s_ui.edit_overlay, LV_OBJ_FLAG_HIDDEN);
    s_edit_slot = -1;
}

void open_ota_panel() {
    if (s_ui.ota_overlay == nullptr) return;
    lv_obj_clear_flag(s_ui.ota_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_ui.ota_overlay);
}

void close_ota_panel() {
    if (s_ui.ota_overlay != nullptr) lv_obj_add_flag(s_ui.ota_overlay, LV_OBJ_FLAG_HIDDEN);
}

// ---------------------------------------------------------------------------
// 事件回调（LVGL 任务上下文，只发命令）
// ---------------------------------------------------------------------------
void on_prev_clicked(lv_event_t*) {
    if (s_handlers.on_prev) s_handlers.on_prev();
}
void on_next_clicked(lv_event_t*) {
    if (s_handlers.on_next) s_handlers.on_next();
}
void on_bypass_clicked(lv_event_t*) {
    if (s_handlers.on_bypass) s_handlers.on_bypass();
}
void on_master_changed(lv_event_t* e) {
    lv_obj_t* slider = static_cast<lv_obj_t*>(lv_event_get_target(e));
    const int32_t value = lv_slider_get_value(slider);
    if (s_handlers.on_master) s_handlers.on_master(static_cast<float>(value) / 100.0f);
}
void on_tap_clicked(lv_event_t*) {
    if (s_handlers.on_tap) s_handlers.on_tap();
}
void on_slot_clicked(lv_event_t* e) {
    lv_event_stop_bubbling(e); // 防止同时触发外层的“切换预设”
    const auto slot = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(e)));
    open_edit_panel(slot);
}

void on_scroller_clicked(lv_event_t* e) {
    // 点单块之间的空隙时，不要把点击冒泡成“切换预设”
    lv_event_stop_bubbling(e);
}

void on_edit_param_changed(lv_event_t* e) {
    if (s_panel_updating || s_edit_slot < 0) return;
    const int row = static_cast<int>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(e)));
    if (row < 0 || row >= kEditRows) return;
    lv_obj_t* slider = static_cast<lv_obj_t*>(lv_event_get_target(e));
    const float v = fx::clamp01(static_cast<float>(lv_slider_get_value(slider)) / 100.0f);
    s_params[s_edit_slot][row] = v;
    update_edit_value_label(row, v);
    if (s_handlers.on_param) {
        s_handlers.on_param(static_cast<uint8_t>(s_edit_slot), static_cast<uint8_t>(row), v);
    }
}

void on_edit_toggle(lv_event_t*) {
    if (s_edit_slot < 0) return;
    const uint8_t slot = static_cast<uint8_t>(s_edit_slot);
    const bool on = ((s_last_mask >> slot) & 1u) == 0;
    if (on) s_last_mask = static_cast<uint8_t>(s_last_mask | (1u << slot));
    else s_last_mask = static_cast<uint8_t>(s_last_mask & ~(1u << slot));
    style_pedal(slot, on);
    update_edit_on_state(on);
    if (s_handlers.on_slot_toggle) s_handlers.on_slot_toggle(slot);
}

void on_edit_close(lv_event_t*) { close_edit_panel(); }
void on_status_clicked(lv_event_t*) {
    if (s_handlers.on_bypass) s_handlers.on_bypass();
}
void on_preset_clicked(lv_event_t*) {
    if (s_handlers.on_next) s_handlers.on_next();
}
void on_fw_clicked(lv_event_t*) { open_ota_panel(); }
void on_ota_check_clicked(lv_event_t*) {
    if (s_handlers.on_ota_check) s_handlers.on_ota_check();
}
void on_ota_config_clicked(lv_event_t*) {
    if (s_handlers.on_ota_config) s_handlers.on_ota_config();
}
void on_ota_close_clicked(lv_event_t*) { close_ota_panel(); }

void build_edit_panel(lv_obj_t* parent);

// ---------------------------------------------------------------------------
// 构建界面（调用前需持有 LVGL 锁）
// ---------------------------------------------------------------------------
void build_ui() {
#if LVGL_VERSION_MAJOR >= 9
    lv_obj_t* scr = lv_screen_active();
#else
    lv_obj_t* scr = lv_scr_act();
#endif
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x05070C), 0);
    lv_obj_set_style_bg_grad_color(scr, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_grad_dir(scr, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);


#if UI_MINIMAL_TEST
    {
        lv_obj_t* lbl = lv_label_create(scr);
        lv_obj_set_style_text_font(lbl, FONT_BIG, 0);
        lv_obj_set_style_text_color(lbl, lv_color_hex(0xFFFFFF), 0);
        lv_label_set_text(lbl, "LVGL OK");
        lv_obj_align(lbl, LV_ALIGN_TOP_MID, 0, 20);

        const uint32_t colors[7] = {0x4ADE80, 0x22D3EE, 0xFF6B3D, 0xA78BFA, 0x60A5FA, 0xF472B6, 0xFBBF24};
        for (int i = 0; i < 7; ++i) {
            lv_obj_t* box = lv_obj_create(scr);
            lv_obj_remove_style_all(box);
            lv_obj_set_size(box, 36, 36);
            lv_obj_align(box, LV_ALIGN_TOP_LEFT, 12 + i * 42, 110);
            lv_obj_set_style_bg_color(box, lv_color_hex(colors[i]), 0);
            lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(box, 6, 0);
        }
        ESP_LOGI(TAG, "MINIMAL TEST: black + white text + 7 color boxes");
        return;
    }
#endif
    // ---- 顶部 ----
    // Montserrat 字体没有 U+25CF（●），用一个小圆对象代替，避免 LVGL 缺字告警
    lv_obj_t* dot = lv_obj_create(scr);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, 8, 8);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(kWhite), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_clear_flag(dot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(dot, LV_ALIGN_TOP_LEFT, 14, 10);
    lv_obj_t* title = make_label(scr, "GUITAR FX", FONT_MED, kText);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 32, 4);

    // 固件更新入口：点开 OTA 面板
    s_ui.fw_btn = make_touch_button(scr, 148, 3, 52, 24, false);
    lv_obj_t* fwLabel = make_label(s_ui.fw_btn, "FW", FONT_SMALL, kText);
    lv_obj_center(fwLabel);
    lv_obj_add_event_cb(s_ui.fw_btn, on_fw_clicked, LV_EVENT_CLICKED, nullptr);

    s_ui.status_pill = lv_obj_create(scr);
    lv_obj_remove_style_all(s_ui.status_pill);
    lv_obj_set_size(s_ui.status_pill, 76, 22);
    lv_obj_align(s_ui.status_pill, LV_ALIGN_TOP_RIGHT, -10, 3);
    lv_obj_set_style_radius(s_ui.status_pill, 11, 0);
    lv_obj_set_style_bg_color(s_ui.status_pill, lv_color_hex(kGreen), 0);
    lv_obj_set_style_bg_opa(s_ui.status_pill, LV_OPA_20, 0);
    lv_obj_set_style_border_width(s_ui.status_pill, 1, 0);
    lv_obj_set_style_border_color(s_ui.status_pill, lv_color_hex(kGreen), 0);
    lv_obj_set_style_bg_opa(s_ui.status_pill, LV_OPA_40, LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(s_ui.status_pill, 4);
    lv_obj_clear_flag(s_ui.status_pill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_ui.status_pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_ui.status_pill, on_status_clicked, LV_EVENT_CLICKED, nullptr);
    s_ui.status_text = make_label(s_ui.status_pill, kStatusOn, FONT_SMALL, kGreen);
    lv_obj_center(s_ui.status_text);

    // 输出削顶指示：音频线程累计 clipCount，ui_poll 检测到变化时闪 1.2s
    s_ui.clip_label = make_label(scr, "CLIP", FONT_SMALL, 0xE85D5D);
    lv_obj_align(s_ui.clip_label, LV_ALIGN_TOP_RIGHT, -96, 8);
    lv_obj_add_flag(s_ui.clip_label, LV_OBJ_FLAG_HIDDEN);

    // ---- 预设卡片（点一下切到下一个预设） ----
    lv_obj_t* presetCard = make_card(scr, 10, 34, 300, 126);
    lv_obj_add_flag(presetCard, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(presetCard, on_preset_clicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* caption = make_label(presetCard, "PRESET / SWIPE FX", FONT_SMALL, kMuted);
    lv_obj_align(caption, LV_ALIGN_TOP_LEFT, 12, 8);

    s_ui.preset = make_label(presetCard, "S3 Rock", FONT_BIG, kText);
    lv_obj_align(s_ui.preset, LV_ALIGN_TOP_LEFT, 12, 24);

    s_ui.preset_index = make_label(presetCard, "P1/2", FONT_SMALL, kMuted);
    lv_obj_align(s_ui.preset_index, LV_ALIGN_TOP_RIGHT, -12, 10);

    // 单块选择器：横向滑动，点一下打开对应效果的参数面板
    lv_obj_t* scroller = lv_obj_create(presetCard);
    lv_obj_remove_style_all(scroller);
    lv_obj_set_size(scroller, 276, 56);
    lv_obj_align(scroller, LV_ALIGN_TOP_LEFT, 12, 62);
    lv_obj_set_flex_flow(scroller, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(scroller, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(scroller, 8, 0);
    lv_obj_set_scroll_dir(scroller, LV_DIR_HOR);
    // 不用 snap：LVGL 在 snap 模式下会禁止边缘 overscroll，拉到头就没有回弹
    lv_obj_set_scroll_snap_x(scroller, LV_SCROLL_SNAP_NONE);
    lv_obj_add_flag(scroller, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_add_flag(scroller, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_set_scrollbar_mode(scroller, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_add_flag(scroller, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scroller, on_scroller_clicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_set_style_bg_color(scroller, lv_color_hex(kBorder), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(scroller, LV_OPA_COVER, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(scroller, 2, LV_PART_SCROLLBAR);

    for (size_t i = 0; i < fx::kNumSlots; ++i) {
        lv_obj_t* pedal = lv_obj_create(scroller);
        lv_obj_remove_style_all(pedal);
        lv_obj_set_size(pedal, 72, 52);
        lv_obj_set_style_radius(pedal, 8, 0);
        lv_obj_set_style_bg_color(pedal, lv_color_hex(kChipOff), 0);
        lv_obj_set_style_bg_opa(pedal, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(pedal, 1, 0);
        lv_obj_set_style_border_color(pedal, lv_color_hex(kBorder), 0);
        lv_obj_set_style_bg_opa(pedal, LV_OPA_60, LV_STATE_PRESSED);
        lv_obj_set_style_border_color(pedal, lv_color_hex(kWhite), LV_STATE_PRESSED);
        lv_obj_set_style_border_width(pedal, 2, LV_STATE_PRESSED);
        lv_obj_set_ext_click_area(pedal, 4);
        lv_obj_clear_flag(pedal, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(pedal, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(pedal, on_slot_clicked, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(static_cast<uintptr_t>(i)));

        lv_obj_t* strip = lv_obj_create(pedal);
        lv_obj_remove_style_all(strip);
        lv_obj_set_size(strip, 52, 3);
        lv_obj_align(strip, LV_ALIGN_TOP_MID, 0, 6);
        lv_obj_set_style_radius(strip, 2, 0);
        lv_obj_set_style_bg_color(strip, lv_color_hex(kBorder), 0);
        lv_obj_set_style_bg_opa(strip, LV_OPA_COVER, 0);
        lv_obj_clear_flag(strip, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t* abbr = make_label(pedal, kSlotNames[i], FONT_MED, kMuted);
        lv_obj_align(abbr, LV_ALIGN_TOP_MID, 0, 10);

        lv_obj_t* name = make_label(pedal, kSlotFullNames[i], FONT_SMALL, kMuted);
        lv_obj_align(name, LV_ALIGN_TOP_MID, 0, 33);

        s_ui.chips[i] = pedal;
        s_ui.chip_labels[i] = abbr;
        s_ui.pedal_strip[i] = strip;
        s_ui.pedal_name[i] = name;
        style_pedal(i, false);
    }

    // ---- 主音量卡片 ----
    lv_obj_t* masterCard = make_card(scr, 10, 166, 300, 36);
    lv_obj_t* masterCap = make_label(masterCard, "MASTER", FONT_SMALL, kMuted);
    lv_obj_align(masterCap, LV_ALIGN_TOP_LEFT, 12, 4);

    s_ui.master_value = make_label(masterCard, "80%", FONT_MED, kText);
    lv_obj_align(s_ui.master_value, LV_ALIGN_TOP_RIGHT, -12, 0);

    s_ui.master_slider = lv_slider_create(masterCard);
    lv_obj_set_size(s_ui.master_slider, 276, 8);
    lv_obj_align(s_ui.master_slider, LV_ALIGN_TOP_LEFT, 12, 24);
    lv_slider_set_range(s_ui.master_slider, 0, 100);
    lv_slider_set_value(s_ui.master_slider, 80, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_ui.master_slider, lv_color_hex(kTrack), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_ui.master_slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_ui.master_slider, 4, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_ui.master_slider, lv_color_hex(kWhite), LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_ui.master_slider, 4, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_ui.master_slider, lv_color_hex(kWhite), LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_ui.master_slider, 2, LV_PART_KNOB);
    lv_obj_set_style_width(s_ui.master_slider, 18, LV_PART_KNOB);
    lv_obj_set_style_height(s_ui.master_slider, 18, LV_PART_KNOB);
    lv_obj_set_ext_click_area(s_ui.master_slider, 12);
    lv_obj_add_event_cb(s_ui.master_slider, on_master_changed, LV_EVENT_VALUE_CHANGED, nullptr);

    // ---- 底部按钮 ----
    lv_obj_t* prevBtn = make_touch_button(scr, 10, 206, 46, 32, false);
    lv_obj_t* prevLabel = make_label(prevBtn, LV_SYMBOL_LEFT, FONT_MED, kText);
    lv_obj_center(prevLabel);
    lv_obj_add_event_cb(prevBtn, on_prev_clicked, LV_EVENT_CLICKED, nullptr);

    s_ui.bypass_btn = make_touch_button(scr, 62, 206, 196, 32, true);
    s_ui.bypass_label = make_label(s_ui.bypass_btn, LV_SYMBOL_POWER "  BYPASS", FONT_MED, kText);
    lv_obj_center(s_ui.bypass_label);
    lv_obj_add_event_cb(s_ui.bypass_btn, on_bypass_clicked, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* nextBtn = make_touch_button(scr, 264, 206, 46, 32, false);
    lv_obj_t* nextLabel = make_label(nextBtn, LV_SYMBOL_RIGHT, FONT_MED, kText);
    lv_obj_center(nextLabel);
    lv_obj_add_event_cb(nextBtn, on_next_clicked, LV_EVENT_CLICKED, nullptr);

    build_edit_panel(scr);
    build_ota_panel(scr);
}

// ---------------------------------------------------------------------------
// 固件更新面板（OTA）：点顶部 FW 打开
// 注意：LVGL 自带 Montserrat 字体没有中文，界面文字统一用英文，中文说明在串口日志/文档里。
// ---------------------------------------------------------------------------
void build_ota_panel(lv_obj_t* parent) {
    s_ui.ota_overlay = lv_obj_create(parent);
    lv_obj_remove_style_all(s_ui.ota_overlay);
    lv_obj_set_size(s_ui.ota_overlay, FX_LCD_H_RES, FX_LCD_V_RES);
    lv_obj_align(s_ui.ota_overlay, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_bg_color(s_ui.ota_overlay, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_ui.ota_overlay, LV_OPA_80, 0);
    lv_obj_clear_flag(s_ui.ota_overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_ui.ota_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_ui.ota_overlay, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t* card = make_card(s_ui.ota_overlay, 12, 12, 296, 216);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card, on_scroller_clicked, LV_EVENT_CLICKED, nullptr); // 吸收点击

    lv_obj_t* title = make_label(card, "FIRMWARE UPDATE", FONT_MED, kText);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 12, 8);

    s_ui.ota_ver = make_label(card, "v1.0.0", FONT_SMALL, kMuted);
    lv_obj_align(s_ui.ota_ver, LV_ALIGN_TOP_RIGHT, -12, 11);

    s_ui.ota_state = make_label(card, "READY", FONT_SMALL, kGreen);
    lv_obj_set_width(s_ui.ota_state, 272);
    lv_obj_align(s_ui.ota_state, LV_ALIGN_TOP_LEFT, 12, 34);

    s_ui.ota_bar = lv_bar_create(card);
    lv_obj_set_size(s_ui.ota_bar, 272, 8);
    lv_obj_align(s_ui.ota_bar, LV_ALIGN_TOP_LEFT, 12, 56);
    lv_bar_set_range(s_ui.ota_bar, 0, 100);
    lv_bar_set_value(s_ui.ota_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_ui.ota_bar, lv_color_hex(kTrack), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_ui.ota_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_ui.ota_bar, 4, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_ui.ota_bar, lv_color_hex(kGreen), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_ui.ota_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_ui.ota_bar, 4, LV_PART_INDICATOR);

    s_ui.ota_msg = make_label(card, "Reading status...", FONT_SMALL, kText);
    lv_obj_set_width(s_ui.ota_msg, 272);
    lv_label_set_long_mode(s_ui.ota_msg, LV_LABEL_LONG_WRAP);
    lv_obj_align(s_ui.ota_msg, LV_ALIGN_TOP_LEFT, 12, 70);

    // 这一行平时显示安全说明；进入配网模式时改显示热点名和密码（只在本地屏幕）
    s_ui.ota_hint = make_label(
        card, "Safe: written to the spare slot, verified before switching.\nPower loss keeps the old firmware.",
        FONT_SMALL, kGray);
    lv_obj_set_width(s_ui.ota_hint, 272);
    lv_label_set_long_mode(s_ui.ota_hint, LV_LABEL_LONG_WRAP);
    lv_obj_align(s_ui.ota_hint, LV_ALIGN_TOP_LEFT, 12, 132);

    s_ui.ota_check_btn = make_touch_button(card, 12, 176, 84, 30, true);
    lv_obj_t* checkLbl = make_label(s_ui.ota_check_btn, "CHECK", FONT_SMALL, kText);
    lv_obj_center(checkLbl);
    lv_obj_add_event_cb(s_ui.ota_check_btn, on_ota_check_clicked, LV_EVENT_CLICKED, nullptr);

    s_ui.ota_config_btn = make_touch_button(card, 104, 176, 84, 30, false);
    lv_obj_t* cfgLbl = make_label(s_ui.ota_config_btn, "CONFIG", FONT_SMALL, kText);
    lv_obj_center(cfgLbl);
    lv_obj_add_event_cb(s_ui.ota_config_btn, on_ota_config_clicked, LV_EVENT_CLICKED, nullptr);

    s_ui.ota_close_btn = make_touch_button(card, 196, 176, 88, 30, false);
    lv_obj_t* closeLbl = make_label(s_ui.ota_close_btn, "CLOSE", FONT_SMALL, kText);
    lv_obj_center(closeLbl);
    lv_obj_add_event_cb(s_ui.ota_close_btn, on_ota_close_clicked, LV_EVENT_CLICKED, nullptr);
}

// ---------------------------------------------------------------------------
// 参数编辑面板：点击效果块弹出，每个参数一条可拖动滑条
// ---------------------------------------------------------------------------
void build_edit_panel(lv_obj_t* parent) {
    s_ui.edit_overlay = lv_obj_create(parent);
    lv_obj_remove_style_all(s_ui.edit_overlay);
    lv_obj_set_size(s_ui.edit_overlay, FX_LCD_H_RES, FX_LCD_V_RES);
    lv_obj_align(s_ui.edit_overlay, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_bg_color(s_ui.edit_overlay, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_ui.edit_overlay, LV_OPA_70, 0);
    lv_obj_clear_flag(s_ui.edit_overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_ui.edit_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_ui.edit_overlay, LV_OBJ_FLAG_HIDDEN);

    s_ui.edit_card = make_card(s_ui.edit_overlay, 14, 14, 292, 212);
    lv_obj_add_flag(s_ui.edit_card, LV_OBJ_FLAG_CLICKABLE);

    s_ui.edit_title = make_label(s_ui.edit_card, "DRIVE", FONT_MED, kText);
    lv_obj_align(s_ui.edit_title, LV_ALIGN_TOP_LEFT, 12, 6);

    // Delay 面板专用 TAP 按钮，打拍子设置延迟时间；其他效果面板隐藏
    s_ui.edit_tap_btn = lv_obj_create(s_ui.edit_card);
    lv_obj_remove_style_all(s_ui.edit_tap_btn);
    lv_obj_set_size(s_ui.edit_tap_btn, 44, 22);
    lv_obj_align(s_ui.edit_tap_btn, LV_ALIGN_TOP_LEFT, 96, 6);
    lv_obj_set_style_radius(s_ui.edit_tap_btn, 11, 0);
    lv_obj_set_style_bg_color(s_ui.edit_tap_btn, lv_color_hex(kSlotColor[fx::kSlotDelay]), 0);
    lv_obj_set_style_bg_opa(s_ui.edit_tap_btn, LV_OPA_20, 0);
    lv_obj_set_style_border_width(s_ui.edit_tap_btn, 1, 0);
    lv_obj_set_style_border_color(s_ui.edit_tap_btn, lv_color_hex(kSlotColor[fx::kSlotDelay]), 0);
    lv_obj_clear_flag(s_ui.edit_tap_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_ui.edit_tap_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(s_ui.edit_tap_btn, 4);
    lv_obj_add_event_cb(s_ui.edit_tap_btn, on_tap_clicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* tapLabel = make_label(s_ui.edit_tap_btn, "TAP", FONT_SMALL, kSlotColor[fx::kSlotDelay]);
    lv_obj_center(tapLabel);

    s_ui.edit_on_btn = lv_obj_create(s_ui.edit_card);
    lv_obj_remove_style_all(s_ui.edit_on_btn);
    lv_obj_set_size(s_ui.edit_on_btn, 56, 22);
    lv_obj_align(s_ui.edit_on_btn, LV_ALIGN_TOP_RIGHT, -34, 6);
    lv_obj_set_style_radius(s_ui.edit_on_btn, 11, 0);
    lv_obj_set_style_bg_color(s_ui.edit_on_btn, lv_color_hex(kGreen), 0);
    lv_obj_set_style_bg_opa(s_ui.edit_on_btn, LV_OPA_20, 0);
    lv_obj_set_style_border_width(s_ui.edit_on_btn, 1, 0);
    lv_obj_set_style_border_color(s_ui.edit_on_btn, lv_color_hex(kGreen), 0);
    lv_obj_clear_flag(s_ui.edit_on_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_ui.edit_on_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(s_ui.edit_on_btn, 4);
    lv_obj_add_event_cb(s_ui.edit_on_btn, on_edit_toggle, LV_EVENT_CLICKED, nullptr);
    s_ui.edit_on_label = make_label(s_ui.edit_on_btn, "ON", FONT_SMALL, kGreen);
    lv_obj_center(s_ui.edit_on_label);

    s_ui.edit_close_btn = make_touch_button(s_ui.edit_card, 262, 5, 22, 22, false);
    lv_obj_set_style_radius(s_ui.edit_close_btn, 11, 0);
    lv_obj_set_ext_click_area(s_ui.edit_close_btn, 4);
    lv_obj_t* closeLabel = make_label(s_ui.edit_close_btn, "X", FONT_SMALL, kText);
    lv_obj_center(closeLabel);
    lv_obj_add_event_cb(s_ui.edit_close_btn, on_edit_close, LV_EVENT_CLICKED, nullptr);

    for (int i = 0; i < kEditRows; ++i) {
        lv_obj_t* row = lv_obj_create(s_ui.edit_card);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, 268, 32);
        lv_obj_align(row, LV_ALIGN_TOP_LEFT, 12, 40 + i * 36);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        s_ui.edit_row[i] = row;

        s_ui.edit_name[i] = make_label(row, kParamNames[0][i], FONT_SMALL, kMuted);
        lv_obj_align(s_ui.edit_name[i], LV_ALIGN_TOP_LEFT, 0, 8);

        s_ui.edit_value[i] = make_label(row, "0%", FONT_SMALL, kText);
        lv_obj_align(s_ui.edit_value[i], LV_ALIGN_TOP_RIGHT, 0, 8);

        s_ui.edit_slider[i] = lv_slider_create(row);
        lv_obj_set_size(s_ui.edit_slider[i], 132, 10);
        lv_obj_align(s_ui.edit_slider[i], LV_ALIGN_TOP_LEFT, 78, 12);
        lv_slider_set_range(s_ui.edit_slider[i], 0, 100);
        lv_slider_set_value(s_ui.edit_slider[i], 0, LV_ANIM_OFF);
        lv_obj_set_style_bg_color(s_ui.edit_slider[i], lv_color_hex(kTrack), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(s_ui.edit_slider[i], LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(s_ui.edit_slider[i], 4, LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_ui.edit_slider[i], lv_color_hex(kSlotColor[i]), LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(s_ui.edit_slider[i], LV_OPA_COVER, LV_PART_INDICATOR);
        lv_obj_set_style_radius(s_ui.edit_slider[i], 4, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(s_ui.edit_slider[i], lv_color_hex(kWhite), LV_PART_KNOB);
        lv_obj_set_style_bg_opa(s_ui.edit_slider[i], LV_OPA_COVER, LV_PART_KNOB);
        lv_obj_set_style_radius(s_ui.edit_slider[i], LV_RADIUS_CIRCLE, LV_PART_KNOB);
        lv_obj_set_style_pad_all(s_ui.edit_slider[i], 2, LV_PART_KNOB);
        lv_obj_set_style_width(s_ui.edit_slider[i], 18, LV_PART_KNOB);
        lv_obj_set_style_height(s_ui.edit_slider[i], 18, LV_PART_KNOB);
        lv_obj_set_ext_click_area(s_ui.edit_slider[i], 10);
        lv_obj_add_event_cb(s_ui.edit_slider[i], on_edit_param_changed, LV_EVENT_VALUE_CHANGED,
                            reinterpret_cast<void*>(static_cast<uintptr_t>(i)));
    }
}

// ---------------------------------------------------------------------------
// 面板自检：完全绕开 LVGL，直接用 esp_lcd 刷纯色。
// SPI 屏幕按 RGB565 大端接收，而 C 数组是小端，所以发送前手动交换高低字节。
// 这一步能判断"紫色屏"到底出在面板/接线，还是 LVGL 配置。
// ---------------------------------------------------------------------------
#if UI_PANEL_SELFTEST
void panel_fill_color(esp_lcd_panel_io_handle_t io, esp_lcd_panel_handle_t panel, uint16_t rgb565) {
    constexpr int kLines = 10;
    static uint16_t strip[FX_LCD_H_RES * kLines];
    const uint16_t swapped = static_cast<uint16_t>((rgb565 >> 8) | (rgb565 << 8));
    for (size_t i = 0; i < FX_LCD_H_RES * kLines; ++i) strip[i] = swapped;

    for (int y = 0; y < FX_LCD_V_RES; y += kLines) {
        const int y2 = (y + kLines > FX_LCD_V_RES) ? FX_LCD_V_RES : (y + kLines);
        esp_lcd_panel_draw_bitmap(panel, 0, y, FX_LCD_H_RES, y2, strip);
        // draw_bitmap 是异步的，必须等这一条刷完再复用 strip，否则会撕裂
        esp_lcd_panel_io_tx_param(io, -1, nullptr, 0);
    }
}

void panel_selftest(esp_lcd_panel_io_handle_t io, esp_lcd_panel_handle_t panel) {
    struct Step {
        uint16_t color;
        const char* name;
    };
    const Step steps[] = {
        {0xF800, "RED"}, {0x07E0, "GREEN"}, {0x001F, "BLUE"}, {0xFFFF, "WHITE"}, {0x0000, "BLACK"},
    };
    for (const Step& s : steps) {
        ESP_LOGI(TAG, "panel selftest -> %s", s.name);
        panel_fill_color(io, panel, s.color);
        vTaskDelay(pdMS_TO_TICKS(600));
    }
    ESP_LOGI(TAG, "panel selftest done (若颜色顺序不对：红蓝反了改 BGR/RGB，底片反了改 invert_color)");
}
#endif // UI_PANEL_SELFTEST

#if LV_USE_LOG
// LVGL 9 的日志回调签名是 (level, buf)，直接转进 ESP_LOGW 方便在串口看
void lvgl_log_cb(int8_t level, const char* buf) { ESP_LOGW("lvgl", "[%d] %s", level, buf); }
#endif

// ---------------------------------------------------------------------------
// 初始化硬件 + LVGL
// ---------------------------------------------------------------------------
void init_display() {
    spi_bus_config_t busCfg = {};
    busCfg.mosi_io_num = FX_LCD_MOSI;
    busCfg.miso_io_num = FX_LCD_MISO;
    busCfg.sclk_io_num = FX_LCD_SCLK;
    busCfg.quadwp_io_num = -1;
    busCfg.quadhd_io_num = -1;
    busCfg.max_transfer_sz = FX_LCD_H_RES * 40 * sizeof(uint16_t) + 64;
    ESP_ERROR_CHECK(spi_bus_initialize(FX_LCD_SPI_HOST, &busCfg, SPI_DMA_CH_AUTO));
    // LCD MISO 上拉：不接 SDO 时读回 0xFF，读面板 ID 不会悬空
    gpio_pullup_en(FX_LCD_MISO);
    ESP_LOGI(TAG, "spi bus ok (host=%d, sclk=%d mosi=%d miso=%d)",
             FX_LCD_SPI_HOST, FX_LCD_SCLK, FX_LCD_MOSI, FX_LCD_MISO);

    // 背光先关，等面板初始化完成再点亮，避免上电瞬间看到未初始化的紫色/花屏
    gpio_config_t blCfg = {};
    blCfg.pin_bit_mask = 1ULL << FX_LCD_BL;
    blCfg.mode = GPIO_MODE_OUTPUT;
    gpio_config(&blCfg);
    gpio_set_level(FX_LCD_BL, 0);

    // ILI9341 面板
    esp_lcd_panel_io_handle_t ioHandle = nullptr;
    esp_lcd_panel_io_spi_config_t ioCfg = {};
    ioCfg.cs_gpio_num = FX_LCD_CS;
    ioCfg.dc_gpio_num = FX_LCD_DC;
    ioCfg.spi_mode = 0;
    ioCfg.pclk_hz = FX_LCD_SPI_HZ;
    ioCfg.trans_queue_depth = 10;
    ioCfg.lcd_cmd_bits = 8;
    ioCfg.lcd_param_bits = 8;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(
        reinterpret_cast<esp_lcd_spi_bus_handle_t>(static_cast<intptr_t>(FX_LCD_SPI_HOST)), &ioCfg, &ioHandle));

    esp_lcd_panel_handle_t panel = nullptr;
    esp_lcd_panel_dev_config_t panelCfg = {};
    panelCfg.reset_gpio_num = FX_LCD_RST;
    panelCfg.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR; // 红蓝反了就改成 RGB
    panelCfg.bits_per_pixel = 16;
    ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(ioHandle, &panelCfg, &panel));
    ESP_LOGI(TAG, "panel created");

    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel, false)); // 底片感/整个屏反色就改 true
    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel, true));        // 横屏
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel, false, false)); // 左右反/上下反调这两个参数
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));
    ESP_LOGI(TAG, "panel reset+init+disp_on ok");

    // 读面板 ID（需要 LCD MISO 接线；读到 FF FF FF FF 通常是 MISO 没接或引脚不对）
    {
        uint8_t id[4] = {0};
        const esp_err_t err = esp_lcd_panel_io_rx_param(ioHandle, 0x04, id, sizeof(id));
        ESP_LOGI(TAG, "panel id read: err=%d bytes=%02X %02X %02X %02X", err, id[0], id[1], id[2], id[3]);
    }

    gpio_set_level(FX_LCD_BL, 1);
    ESP_LOGI(TAG, "backlight on (gpio=%d)", FX_LCD_BL);

#if UI_PANEL_SELFTEST
    panel_selftest(ioHandle, panel);
#endif

    // LVGL port
    lvgl_port_cfg_t portCfg = ESP_LVGL_PORT_INIT_CONFIG();
    portCfg.task_priority = 2;
    portCfg.task_stack = 8192;
    portCfg.task_affinity = 0;
    portCfg.timer_period_ms = 2;
    ESP_ERROR_CHECK(lvgl_port_init(&portCfg));
#if LV_USE_LOG
    lv_log_register_print_cb(lvgl_log_cb);
#endif
    ESP_LOGI(TAG, "lvgl_port_init ok");

    lvgl_port_display_cfg_t dispCfg = {};
    dispCfg.io_handle = ioHandle;
    dispCfg.panel_handle = panel;
    // 单缓冲 + 32 行：界面只刷新局部区域，够用；把内部 RAM 优先留给音频
    // （双缓冲 80 行要 ~102KB，音频的 delay/reverb 分配不出来会直接崩）
    dispCfg.buffer_size = FX_LCD_H_RES * 32;
    dispCfg.double_buffer = false;
    dispCfg.hres = FX_LCD_H_RES;
    dispCfg.vres = FX_LCD_V_RES;
    dispCfg.monochrome = false;
    dispCfg.color_format = LV_COLOR_FORMAT_RGB565;
    // 与 panel 层的 swap/mirror 保持一致，否则 esp_lvgl_port 会覆盖成竖屏 -> 花屏
    dispCfg.rotation.swap_xy = true;
    dispCfg.rotation.mirror_x = false;
    dispCfg.rotation.mirror_y = false;
    dispCfg.flags.buff_dma = true;
    dispCfg.flags.buff_spiram = false;
    // LVGL RGB565 是小端，SPI 屏幕要大端；false 会导致颜色错乱（红蓝/绿色不对）
    dispCfg.flags.swap_bytes = true;
    s_ui.display = lvgl_port_add_disp(&dispCfg);
    if (s_ui.display == nullptr) {
        ESP_LOGE(TAG, "lvgl_port_add_disp failed");
        return;
    }
    ESP_LOGI(TAG, "lvgl display added: %dx%d, buffer=%d px x1, swap_bytes=1, spi=%dMHz",
             FX_LCD_H_RES, FX_LCD_V_RES, FX_LCD_H_RES * 32, FX_LCD_SPI_HZ / 1000000);
}

// ---------------------------------------------------------------------------
// XPT2046 触摸：独立 SPI3（LCD 用 SPI2），接线和标定见 bsp_pins.h。
//   T_CLK -> GPIO39, T_DIN -> GPIO40, T_OUT -> GPIO41, T_CS -> GPIO42
// ---------------------------------------------------------------------------
#if FX_TOUCH_ENABLE
spi_device_handle_t s_touch_spi = nullptr;
int16_t s_touch_last_x = 0;
int16_t s_touch_last_y = 0;
bool s_touch_was_pressed = false;

// 发命令 + 读 12bit 结果（XPT2046 在 8bit 命令后输出 12bit，左对齐）
uint16_t xpt2046_read(uint8_t cmd) {
    uint8_t tx[3] = {cmd, 0, 0};
    uint8_t rx[3] = {0, 0, 0};
    spi_transaction_t t = {};
    t.length = 8 * sizeof(tx);
    t.tx_buffer = tx;
    t.rx_buffer = rx;
    if (spi_device_transmit(s_touch_spi, &t) != ESP_OK) return 0;
    return static_cast<uint16_t>(((rx[1] << 8) | rx[2]) >> 3);
}

// XPT2046 切通道后第一次转换可能还是上一通道，先丢一次；再取 3 次中位数滤波。
// 单次采样在 2.8" 小屏上抖动可达几个像素，中位数能明显减少“点不准”。
uint16_t xpt2046_read_filtered(uint8_t cmd) {
    (void)xpt2046_read(cmd); // dummy conversion
    uint16_t a = xpt2046_read(cmd);
    uint16_t b = xpt2046_read(cmd);
    uint16_t c = xpt2046_read(cmd);
    if (a > b) { const uint16_t t = a; a = b; b = t; }
    if (b > c) { const uint16_t t = b; b = c; c = t; }
    if (a > b) { const uint16_t t = a; a = b; b = t; }
    return b;
}

int32_t touch_map(int32_t v, int32_t in_min, int32_t in_max, int32_t out_max) {
    if (in_max == in_min) return 0;
    int32_t out = (v - in_min) * out_max / (in_max - in_min);
    if (out < 0) out = 0;
    if (out > out_max) out = out_max;
    return out;
}

void touch_read_cb(lv_indev_t*, lv_indev_data_t* data) {
    data->state = LV_INDEV_STATE_RELEASED;
    if (s_touch_spi == nullptr) return;

#if FX_TOUCH_USE_IRQ
    if (gpio_get_level(FX_TOUCH_IRQ) != 0) return; // 高电平 = 没按
#endif

    const uint16_t raw_x = xpt2046_read_filtered(0x90); // X 通道
    const uint16_t raw_y = xpt2046_read_filtered(0xD0); // Y 通道

    // 没接线/没按下时读数会接近 0 或 4095，直接忽略，避免幽灵点击
    const bool valid = raw_x >= 100 && raw_x <= 4000 && raw_y >= 100 && raw_y <= 4000;

    int32_t x = 0;
    int32_t y = 0;
    if (valid) {
#if FX_TOUCH_SWAP_XY
        x = touch_map(raw_y, FX_TOUCH_RAW_Y_MIN, FX_TOUCH_RAW_Y_MAX, FX_LCD_H_RES - 1);
        y = touch_map(raw_x, FX_TOUCH_RAW_X_MIN, FX_TOUCH_RAW_X_MAX, FX_LCD_V_RES - 1);
#else
        x = touch_map(raw_x, FX_TOUCH_RAW_X_MIN, FX_TOUCH_RAW_X_MAX, FX_LCD_H_RES - 1);
        y = touch_map(raw_y, FX_TOUCH_RAW_Y_MIN, FX_TOUCH_RAW_Y_MAX, FX_LCD_V_RES - 1);
#endif

#if FX_TOUCH_MIRROR_X
        x = FX_LCD_H_RES - 1 - x;
#endif
#if FX_TOUCH_MIRROR_Y
        y = FX_LCD_V_RES - 1 - y;
#endif
    }

    if (!valid) {
        s_touch_was_pressed = false;
        return;
    }

    // 1px 死区：手指按住不动时抑制抖动，慢速移动不受影响
    if (s_touch_was_pressed && std::abs(x - s_touch_last_x) <= 1 &&
        std::abs(y - s_touch_last_y) <= 1) {
        x = s_touch_last_x;
        y = s_touch_last_y;
    }
    s_touch_last_x = x;
    s_touch_last_y = y;
    s_touch_was_pressed = true;

    data->point.x = static_cast<int16_t>(x);
    data->point.y = static_cast<int16_t>(y);
    data->state = LV_INDEV_STATE_PRESSED;
}
#endif // FX_TOUCH_ENABLE

void init_touch() {
#if FX_TOUCH_ENABLE
    if (s_ui.display == nullptr) return;

    // 触摸走独立 SPI3，和 LCD 的 SPI2 完全分开，接线不用一分二
    spi_bus_config_t touchBus = {};
    touchBus.mosi_io_num = FX_TOUCH_MOSI;
    touchBus.miso_io_num = FX_TOUCH_MISO;
    touchBus.sclk_io_num = FX_TOUCH_SCLK;
    touchBus.quadwp_io_num = -1;
    touchBus.quadhd_io_num = -1;
    touchBus.max_transfer_sz = 16;
    esp_err_t err = spi_bus_initialize(FX_TOUCH_SPI_HOST, &touchBus, SPI_DMA_DISABLED);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "touch spi bus init failed: %s (检查 GPIO%d/%d/%d)",
                 esp_err_to_name(err), FX_TOUCH_SCLK, FX_TOUCH_MOSI, FX_TOUCH_MISO);
        return;
    }
    gpio_pullup_en(FX_TOUCH_MISO); // 没接触摸时读回 0xFF，避免幽灵点击

    spi_device_interface_config_t devCfg = {};
    devCfg.clock_speed_hz = FX_TOUCH_SPI_HZ;
    devCfg.mode = 0;
    devCfg.spics_io_num = FX_TOUCH_CS;
    devCfg.queue_size = 1;
    err = spi_bus_add_device(FX_TOUCH_SPI_HOST, &devCfg, &s_touch_spi);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "touch spi add failed: %s (接好 T_CS=GPIO%d 后重试)", esp_err_to_name(err), FX_TOUCH_CS);
        return;
    }

#if FX_TOUCH_USE_IRQ
    gpio_config_t irqCfg = {};
    irqCfg.pin_bit_mask = 1ULL << FX_TOUCH_IRQ;
    irqCfg.mode = GPIO_MODE_INPUT;
    irqCfg.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&irqCfg);
#endif

    lv_indev_t* indev = lv_indev_create();
    if (indev == nullptr) {
        ESP_LOGE(TAG, "lv_indev_create failed");
        return;
    }
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, touch_read_cb);
    lv_indev_set_display(indev, s_ui.display);
    ESP_LOGI(TAG, "XPT2046 touch ready (cs=%d, swap=%d, mirror=%d/%d)",
             FX_TOUCH_CS, FX_TOUCH_SWAP_XY, FX_TOUCH_MIRROR_X, FX_TOUCH_MIRROR_Y);
#endif
}

} // namespace

// ---------------------------------------------------------------------------
// 对外接口
// ---------------------------------------------------------------------------
void ui_set_handlers(const UiHandlers& handlers) {
    s_handlers = handlers;
}

void ui_init() {
    init_display();
    if (s_ui.display == nullptr) return;

    ESP_LOGI(TAG, "build_ui: minimal=%d, waiting for lvgl lock", UI_MINIMAL_TEST);
    if (lvgl_port_lock(0)) {
        init_touch(); // 创建 indev 必须在 LVGL 锁内
        build_ui();
        lvgl_port_unlock();
        ESP_LOGI(TAG, "build_ui done");
    } else {
        ESP_LOGE(TAG, "lvgl_port_lock timeout, UI not built");
    }
    ESP_LOGI(TAG, "ILI9341 + LVGL UI ready (%dx%d)", FX_LCD_H_RES, FX_LCD_V_RES);
}

void ui_poll(const UiState& state) {
    if (s_ui.display == nullptr) return;
    if (!lvgl_port_lock(0)) return;

    // 预设切换或首次加载时同步参数缓存；拖动滑条期间不会被覆盖
    if (state.params != nullptr && (!s_params_loaded || state.preset_index != s_last_preset)) {
        std::memcpy(s_params, state.params, sizeof(s_params));
        s_params_loaded = true;
        s_last_preset = state.preset_index;
        refresh_edit_panel();
    }

    if (state.preset_name != nullptr && s_ui.preset != nullptr) {
        lv_label_set_text(s_ui.preset, state.preset_name);
    }
    if (s_ui.preset_index != nullptr) {
        lv_label_set_text_fmt(s_ui.preset_index, "P%u/%u",
                              static_cast<unsigned>(state.preset_index + 1),
                              static_cast<unsigned>(state.preset_count));
    }

    // 状态药丸：生效绿 / 旁路灰
    if (s_ui.status_text != nullptr && s_ui.status_pill != nullptr) {
        const uint32_t color = state.bypassed ? kGray : kGreen;
        lv_label_set_text(s_ui.status_text, state.bypassed ? kStatusOff : kStatusOn);
        lv_obj_set_style_text_color(s_ui.status_text, lv_color_hex(color), 0);
        lv_obj_set_style_border_color(s_ui.status_pill, lv_color_hex(color), 0);
        lv_obj_set_style_bg_color(s_ui.status_pill, lv_color_hex(color), 0);
    }

    // 效果链指示灯
    if (state.enabled_mask != s_last_mask) {
        s_last_mask = state.enabled_mask;
        for (size_t i = 0; i < fx::kNumSlots; ++i) {
            const bool on = ((state.enabled_mask >> i) & 1u) != 0u;
            style_pedal(i, on);
        }
        if (s_edit_slot >= 0) {
            update_edit_on_state(((state.enabled_mask >> s_edit_slot) & 1u) != 0u);
        }
    }

    // 旁路按钮：生效白边白字，旁路灰边灰字
    if (s_ui.bypass_btn != nullptr && s_ui.bypass_label != nullptr) {
        const uint32_t color = state.bypassed ? kGray : kText;
        lv_obj_set_style_border_color(s_ui.bypass_btn, lv_color_hex(color), 0);
        lv_obj_set_style_text_color(s_ui.bypass_label, lv_color_hex(color), 0);
    }

    // 主音量（用户正在拖动时不要抢）
    if (s_ui.master_slider != nullptr && !lv_obj_has_state(s_ui.master_slider, LV_STATE_PRESSED)) {
        const int32_t v = static_cast<int32_t>(state.master * 100.0f + 0.5f);
        lv_slider_set_value(s_ui.master_slider, v, LV_ANIM_OFF);
        if (s_ui.master_value != nullptr) {
            lv_label_set_text_fmt(s_ui.master_value, "%d%%", static_cast<int>(v));
        }
    }

    // 输出削顶提示
    if (s_ui.clip_label != nullptr) {
        static uint32_t s_last_clip = 0;
        static uint32_t s_clip_hide_at = 0;
        const uint32_t now = lv_tick_get();
        if (state.clip_count != s_last_clip) {
            s_last_clip = state.clip_count;
            s_clip_hide_at = now + 1200;
            lv_obj_clear_flag(s_ui.clip_label, LV_OBJ_FLAG_HIDDEN);
        } else if (s_clip_hide_at != 0 && static_cast<int32_t>(now - s_clip_hide_at) >= 0) {
            s_clip_hide_at = 0;
            lv_obj_add_flag(s_ui.clip_label, LV_OBJ_FLAG_HIDDEN);
        }
    }

    // 固件更新面板：打开时才轮询 OTA 状态
    if (s_ui.ota_overlay != nullptr &&
        !lv_obj_has_flag(s_ui.ota_overlay, LV_OBJ_FLAG_HIDDEN)) {
        OtaStatus ota = {};
        ota_get_status(&ota);

        if (s_ui.ota_ver != nullptr) {
            lv_label_set_text_fmt(s_ui.ota_ver, "v%s", ota.version);
        }

        const char* scene = "READY";
        uint32_t color = kGreen;
        switch (ota.state) {
        case OtaState::kIdle:
            scene = "READY";
            color = kGreen;
            break;
        case OtaState::kPortal:
            scene = "CONFIG PORTAL";
            color = kAmber;
            break;
        case OtaState::kConnecting:
            scene = "CONNECTING";
            color = kAmber;
            break;
        case OtaState::kChecking:
            scene = "CHECKING";
            color = kAmber;
            break;
        case OtaState::kDownloading:
            scene = "DOWNLOADING";
            color = kAmber;
            break;
        case OtaState::kApplying:
            scene = "APPLYING";
            color = kAmber;
            break;
        case OtaState::kUpToDate:
            scene = "UP TO DATE";
            color = kGreen;
            break;
        case OtaState::kError:
            scene = "ERROR";
            color = kRed;
            break;
        }

        char line[64];
        if (ota.ssid[0] != '\0') {
            std::snprintf(line, sizeof(line), "%s  |  %s", scene, ota.ssid);
        } else {
            std::snprintf(line, sizeof(line), "%s", scene);
        }
        if (s_ui.ota_state != nullptr) {
            lv_label_set_text(s_ui.ota_state, line);
            lv_obj_set_style_text_color(s_ui.ota_state, lv_color_hex(color), 0);
        }
        if (s_ui.ota_bar != nullptr) {
            int32_t pct = ota.progress;
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            lv_bar_set_value(s_ui.ota_bar, pct, LV_ANIM_OFF);
            lv_obj_set_style_bg_color(s_ui.ota_bar,
                                      lv_color_hex(ota.state == OtaState::kError ? kRed : kGreen),
                                      LV_PART_INDICATOR);
        }
        if (s_ui.ota_msg != nullptr) {
            lv_label_set_text(s_ui.ota_msg, ota.message);
        }
        // 配网热点密码只显示在本机屏幕上，不写日志、不经网页返回
        if (s_ui.ota_hint != nullptr) {
            if (ota.state == OtaState::kPortal) {
                char ap[96];
                std::snprintf(ap, sizeof(ap), "Setup AP: %s\nPassword: %s",
                              ota_ap_ssid(), ota_ap_password());
                lv_label_set_text(s_ui.ota_hint, ap);
                lv_obj_set_style_text_color(s_ui.ota_hint, lv_color_hex(kText), 0);
            } else if (state.tone_update) {
                lv_label_set_text(
                    s_ui.ota_hint,
                    "New factory tones are available.\n"
                    "Open the phone app at 192.168.4.1 to restore them.");
                lv_obj_set_style_text_color(s_ui.ota_hint, lv_color_hex(kAmber), 0);
            } else {
                lv_label_set_text(
                    s_ui.ota_hint,
                    "Safe: written to the spare slot, verified before switching.\n"
                    "Power loss keeps the old firmware.");
                lv_obj_set_style_text_color(s_ui.ota_hint, lv_color_hex(kGray), 0);
            }
        }
    }

    lvgl_port_unlock();
}

void ui_refresh_params() {
    if (s_ui.display == nullptr) return;
    if (!lvgl_port_lock(0)) return;
    refresh_edit_panel();
    lvgl_port_unlock();
}
