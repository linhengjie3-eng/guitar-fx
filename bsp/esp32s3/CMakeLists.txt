cmake_minimum_required(VERSION 3.16)

# 固件版本：OTA 靠它判断“有没有新版本”。
# 每次发布新固件（尤其是改了音色）时：
#   1) 改这里的 PROJECT_VER，例如 1.0.0 -> 1.1.0
#   2) 改 main/fx_presets.h 里的 kFactoryPresetRevision（+1）
set(PROJECT_VER "1.1.0")

# ESP32-S3 工程入口（ESP-IDF 5.x）
# 构建：
#   idf.py set-target esp32s3
#   idf.py build flash monitor
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(guitar_fx_esp32s3)
