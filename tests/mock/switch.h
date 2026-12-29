#pragma once
#include <cassert>
#include <cstdint>
#include <vector>

using u32 = uint32_t;
using u64 = uint64_t;
using Result = int;
#define R_FAILED(rc) ((rc) != 0)
#define R_SUCCEEDED(rc) ((rc) == 0)
struct AudioOutBuffer {
    AudioOutBuffer *next;
    void *buffer;
    u64 buffer_size, data_size, data_offset;
};

inline bool opened = false;
inline std::vector<AudioOutBuffer *> queued;
inline Result audoutInitialize() { assert(!opened); opened = true; return 0; }
inline void audoutExit() { assert(opened); opened = false; queued.clear(); }
inline u32 audoutGetSampleRate() { return 48000; }
inline u32 audoutGetChannelCount() { return 2; }
inline int audoutGetPcmFormat() { return 2; }
inline int audoutGetDeviceState() { return 1; }
inline Result audoutStartAudioOut() { assert(opened); return 0; }
inline Result audoutStopAudioOut() { assert(opened); return 0; }
inline Result audoutAppendAudioOutBuffer(AudioOutBuffer *ab) {
    assert(opened && ab->buffer_size == 4096 && uintptr_t(ab->buffer) % 4096 == 0);
    for (const auto *other : queued) assert(ab != other && ab->buffer != other->buffer);
    queued.push_back(ab);
    return 0;
}
inline Result audoutWaitPlayFinish(AudioOutBuffer **ab, u32 *count, u64 timeout) {
    if (!timeout || queued.empty()) return 1;
    *ab = queued.front();
    *count = 1;
    queued.erase(queued.begin());
    return 0;
}
