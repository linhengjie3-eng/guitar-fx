idf_component_register(
    SRCS
        "app_main.cpp"
        "audio_i2s.cpp"
        "adc_input.cpp"
        "ui.cpp"
        "ota.cpp"
        "webui.cpp"
    INCLUDE_DIRS
        "."
    REQUIRES
        guitar_fx
        driver
        esp_adc
        esp_timer
        esp_lcd
        esp_lcd_ili9341
        esp_lvgl_port
        nvs_flash
        spiffs
        # 联网 OTA：Wi-Fi + HTTP/HTTPS 下载 + 配网网页
        esp_wifi
        esp_netif
        esp_event
        esp_http_server
        esp_http_client
        esp_https_ota
        app_update
        bootloader_support
        esp_app_format
        mbedtls
)

# 把项目根目录 spiffs/ 下的 ir.wav 打包进 storage 分区
spiffs_create_partition_image(storage ../../../spiffs FLASH_IN_PROJECT)

# UI-only 模式：不初始化 I2S/音频，只跑 ILI9341 + LVGL + 按钮。
# 第一次先点亮屏幕用这个；接上 PCM1808/PCM5102A 后改成 0。
target_compile_definitions(${COMPONENT_LIB} PRIVATE FX_UI_ONLY=0)
