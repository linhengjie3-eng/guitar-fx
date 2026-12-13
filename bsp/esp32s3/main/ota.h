#pragma once
// ============================================================================
// 联网固件升级（OTA）
//
// 工作方式：
//   1. 开机后设备同时开启 Wi-Fi STA + 配网热点 GuitarFX-XXXX。
//      手机连热点后打开 http://192.168.4.1 是音色控制 App，
//      Wi-Fi/固件地址在 http://192.168.4.1/setup 填写。
//   2. UI 上点 FW -> CHECK：设备连 Wi-Fi，从 URL 下载 .bin 到“备用 OTA 分区”。
//   3. 下载完整、校验通过后才切换启动分区，然后重启进入新固件。
//
// 为什么断电/卡死不会变砖：
//   - 新固件永远写在“非当前运行”的 ota_0/ota_1 分区，当前固件完全不动；
//   - 只有 esp_https_ota_finish() 校验通过才写 otadata 切换启动分区；
//   - 新固件启动后必须调用 ota_mark_valid()，否则 bootloader 会在重启后自动
//     回滚到旧分区（CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE）。
// ============================================================================
#include <cstdint>

enum class OtaState : uint8_t {
    kIdle = 0,     // 空闲（已配置 Wi-Fi 或等待用户点 CHECK）
    kPortal,       // 配网热点可用，等待用户填表
    kConnecting,   // 正在连 Wi-Fi
    kChecking,     // 已连上，正在读取固件头
    kDownloading,  // 下载中
    kApplying,     // 校验/切换分区/重启
    kUpToDate,     // 已是最新版本
    kError,        // 出错（原固件不受影响）
};

struct OtaStatus {
    OtaState state;
    int progress;     // 0..100
    char message[128]; // 给用户看的提示
    char version[32];  // 当前运行固件版本
    char ssid[33];     // 已保存的 Wi-Fi SSID（可能为空）
};

// 初始化：读取 NVS 配置，后台启动 Wi-Fi/配网热点。需在 nvs_flash_init() 之后调用。
void ota_init();

// UI 的 CHECK：连接 Wi-Fi 并检查/下载新固件（后台任务，不阻塞 UI）。
void ota_start();

// UI 的 CONFIG：确保配网热点已开启，并提示连接方式。
void ota_start_portal();

// 供 UI 轮询的状态快照（线程安全，可在任意任务调用）。
void ota_get_status(OtaStatus* out);

// 是否有升级任务正在跑。
bool ota_busy();

// 当前固件版本（v1.0.0 这种字符串）。
const char* ota_fw_version();

// 配网热点信息：只给本机 LCD 面板显示用，不要写日志或通过 HTTP 返回。
const char* ota_ap_ssid();
const char* ota_ap_password();

// 新固件启动成功后调用，取消回滚。要在初始化基本完成后调用。
void ota_mark_valid();

// 开机看门狗：在 app_main 一开始调用。如果 60 秒内没有调用 ota_mark_valid()，
// 说明新固件初始化卡死，自动重启让 bootloader 回滚到旧固件。
void ota_boot_guard_start();