#include "audio_out.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "util.hpp"

namespace qqm {

AudioOut::~AudioOut() { shutdown(); }

bool AudioOut::init() {
    if (initialized_) return true;

    Result rc = audoutInitialize();
    if (R_FAILED(rc)) {
        logf("[audio] audoutInitialize failed 0x%x", rc);
        return false;
    }

    // audoutInitialize already opens DeviceOut and registers its release event.
    const u32 rate = audoutGetSampleRate();
    const u32 channels = audoutGetChannelCount();
    const auto format = audoutGetPcmFormat();
    const auto state = audoutGetDeviceState();
    logf("[audio] opened: rate=%u ch=%u fmt=%d state=%d", rate, channels, (int)format, (int)state);

    if (rate != kSampleRate || channels != kChannels) {
        logf("[audio] device does not match %u Hz / %u ch — 音频可能变速", kSampleRate, kChannels);
    }

    // 4 个 4096 字节的 0x1000 对齐缓冲
    for (uint32_t i = 0; i < kBufferCount; ++i) {
        void *raw = aligned_alloc(0x1000, kBufferBytes);
        if (!raw) {
            logf("[audio] memalign failed");
            freeBuffers();
            audoutExit();
            return false;
        }
        memset(raw, 0, kBufferBytes);
        buffers_[i].buffer = raw;
        buffers_[i].buffer_size = kBufferBytes;
    }
    released_ = 0;

    rc = audoutStartAudioOut();
    if (R_FAILED(rc)) {
        logf("[audio] audoutStartAudioOut failed 0x%x", rc);
        freeBuffers();
        audoutExit();
        return false;
    }

    initialized_ = true;
    return true;
}

void AudioOut::shutdown() {
    if (!initialized_) return;
    // libnx 没有 audoutCloseAudioOut：audout 是单一全局会话，
    // 停止播放后由 audoutExit() 关闭。
    audoutStopAudioOut();
    audoutExit();
    initialized_ = false;
    freeBuffers();
}

void AudioOut::freeBuffers() {
    for (auto &buffer : buffers_) {
        free(buffer.buffer);
        buffer = {};
    }
    in_use_.fill(false);
    released_ = 0;
}

void AudioOut::setVolume(float v) { volume_ = std::clamp(v, 0.0f, 1.0f); }

bool AudioOut::waitForBuffer(int timeout_ms) {
    if (!initialized_) return false;
    if (released_ < (int)kBufferCount) return true;
    return waitForRelease(timeout_ms);
}

bool AudioOut::waitForRelease(int timeout_ms) {
    if (!initialized_ || !released_) return false;
    AudioOutBuffer *rel = nullptr;
    u32 count = 0;
    const u64 timeout = (u64)timeout_ms * 1000000ULL;
    if (R_SUCCEEDED(audoutWaitPlayFinish(&rel, &count, timeout)) && count) {
        for (size_t i = 0; i < buffers_.size(); ++i) {
            if (&buffers_[i] == rel && in_use_[i]) {
                in_use_[i] = false;
                --released_;
                return true;
            }
        }
    }
    return false;
}

bool AudioOut::submit(const int16_t *frames, size_t frame_count) {
    if (!initialized_ || frame_count == 0) return false;
    if (frame_count > kFrameSamples) frame_count = kFrameSamples;

    size_t i = 0;
    while (i < kBufferCount && in_use_[i]) ++i;
    if (i == kBufferCount) return false;
    auto &ab = buffers_[i];
    int16_t *buf = static_cast<int16_t *>(ab.buffer);

    // 应用音量
    float vol = volume_.load();
    size_t samples = frame_count * kChannels;
    for (size_t i = 0; i < samples; ++i) {
        int32_t v = (int32_t)((float)frames[i] * vol);
        buf[i] = (int16_t)std::clamp(v, -32768, 32767);
    }
    // Submit only produced frames, without inserting silence after short chunks.
    ab.data_size = samples * sizeof(int16_t);
    Result rc = audoutAppendAudioOutBuffer(&ab);
    if (R_FAILED(rc)) {
        logf("[audio] append failed 0x%x", rc);
        return false;
    }
    in_use_[i] = true;
    ++released_;
    return true;
}

} // namespace qqm
