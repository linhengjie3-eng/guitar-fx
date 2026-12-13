# 把工程根目录的 src/ 作为 ESP-IDF 组件编译
#
# 目录关系：
#   guitar-fx/bsp/esp32s3/components/guitar_fx/  <- 本文件
#   guitar-fx/src/                               <- 与硬件无关的 DSP/引擎/预设
set(FX_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../..")

idf_component_register(
    SRCS
        "${FX_ROOT}/src/audio/audio_engine.cpp"
        "${FX_ROOT}/src/audio/effect_chain.cpp"
        "${FX_ROOT}/src/preset/preset.cpp"
    INCLUDE_DIRS
        "${FX_ROOT}/src"
    PRIV_REQUIRES
        esp_timer
)

# ESP32-S3 优化：单声道 + 缩短延迟缓冲 + 降低 IR 抽头数
# 如不需要可删除或改回默认值
target_compile_definitions(${COMPONENT_LIB} PUBLIC
    FX_MONO=1
    FX_DELAY_MAX_MS=320.0f
    FX_CAB_DEFAULT_TAPS=128
)
