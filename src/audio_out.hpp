#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <array>

#include <switch.h>

namespace qqm {

// 基于 libnx audout（devkitPro 官方推荐、稳定）的音频输出后端：
// 固定 48 kHz / 立体声 / s16，4 个 1024 帧缓冲轮转，总容量约 85 ms。
class AudioOut {
public:
    static constexpr uint32_t kSampleRate = 48000;
    static constexpr uint32_t kChannels = 2;
    static constexpr uint32_t kFrameSamples = 1024;
    static constexpr uint32_t kBufferCount = 4;
    static constexpr size_t kBufferBytes = kFrameSamples * kChannels * sizeof(int16_t);

    AudioOut() = default;
    ~AudioOut();

    AudioOut(const AudioOut &) = delete;
    AudioOut &operator=(const AudioOut &) = delete;

    bool init();
    void shutdown();
    bool ready() const { return initialized_; }

    void setVolume(float v);
    float volume() const { return volume_.load(); }

    // 检查是否有空闲缓冲；若无，短暂等待。
    bool waitForBuffer(int timeout_ms = 40);

    bool waitForRelease(int timeout_ms);

    // 把立体声 s16（内部应用音量）写入一个空闲缓冲并提交
    bool submit(const int16_t *frames, size_t frame_count);

    // 当前在队列中的缓冲数（0 表示音轨已吃完）
    int queuedBuffers() const { return released_; }

private:
    void freeBuffers();

    bool initialized_ = false;
    std::atomic<float> volume_{0.75f};
    int released_ = 0;
    // libnx uses the descriptor's address as its release token.
    std::array<AudioOutBuffer, kBufferCount> buffers_{};
    std::array<bool, kBufferCount> in_use_{};
};

} // namespace qqm
