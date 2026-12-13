#pragma once
// ============================================================================
// 极简 WAV 写入器（PC 离线测试用）：48kHz / 16bit / 立体声 PCM
// 只依赖标准 C 库，方便在 PC 上把处理结果写成文件试听。
// ============================================================================
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace pc {

class WavWriter {
public:
    ~WavWriter() { close(); }

    bool open(const char* path, uint32_t sampleRate, uint16_t channels) {
        close();
        file_ = std::fopen(path, "wb");
        if (file_ == nullptr) return false;
        sampleRate_ = sampleRate;
        channels_ = channels;
        dataBytes_ = 0;
        writeHeader(0);
        return true;
    }

    // 非交错（planar）数据：chans[ch][i]
    void writePlanar(const float* const* chans, size_t frames) {
        if (file_ == nullptr) return;
        for (size_t i = 0; i < frames; ++i) {
            for (uint16_t c = 0; c < channels_; ++c) {
                writeSample(chans[c][i]);
            }
        }
        dataBytes_ += static_cast<uint32_t>(frames * channels_ * sizeof(int16_t));
    }

    // 交错数据：{ L0, R0, L1, R1, ... }
    void writeInterleaved(const float* data, size_t frames) {
        if (file_ == nullptr) return;
        const size_t count = frames * channels_;
        for (size_t i = 0; i < count; ++i) writeSample(data[i]);
        dataBytes_ += static_cast<uint32_t>(count * sizeof(int16_t));
    }

    void close() {
        if (file_ == nullptr) return;
        std::fseek(file_, 0, SEEK_SET);
        writeHeader(dataBytes_);
        std::fclose(file_);
        file_ = nullptr;
    }

    bool isOpen() const { return file_ != nullptr; }

private:
    void writeSample(float x) {
        if (x > 1.0f) x = 1.0f;
        if (x < -1.0f) x = -1.0f;
        const int16_t s = static_cast<int16_t>(std::lrintf(x * 32767.0f));
        std::fwrite(&s, sizeof(s), 1, file_);
    }

    void writeLE16(uint16_t v) {
        const uint8_t b[2] = {static_cast<uint8_t>(v & 0xFFu), static_cast<uint8_t>((v >> 8) & 0xFFu)};
        std::fwrite(b, 1, 2, file_);
    }

    void writeLE32(uint32_t v) {
        const uint8_t b[4] = {static_cast<uint8_t>(v & 0xFFu), static_cast<uint8_t>((v >> 8) & 0xFFu),
                              static_cast<uint8_t>((v >> 16) & 0xFFu), static_cast<uint8_t>((v >> 24) & 0xFFu)};
        std::fwrite(b, 1, 4, file_);
    }

    void writeHeader(uint32_t dataBytes) {
        std::fwrite("RIFF", 1, 4, file_);
        writeLE32(36u + dataBytes);
        std::fwrite("WAVE", 1, 4, file_);

        std::fwrite("fmt ", 1, 4, file_);
        writeLE32(16u);                                            // fmt chunk size
        writeLE16(1u);                                             // PCM
        writeLE16(channels_);                                      // channels
        writeLE32(sampleRate_);                                    // sample rate
        writeLE32(sampleRate_ * channels_ * 2u);                   // byte rate
        writeLE16(static_cast<uint16_t>(channels_ * 2u));          // block align
        writeLE16(16u);                                            // bits per sample

        std::fwrite("data", 1, 4, file_);
        writeLE32(dataBytes);
    }

    std::FILE* file_ = nullptr;
    uint32_t sampleRate_ = 48000;
    uint16_t channels_ = 2;
    uint32_t dataBytes_ = 0;
};

} // namespace pc
