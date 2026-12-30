#pragma once
#include <cassert>
#include <thread>
#include <chrono>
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
inline size_t submittedFrames = 0;
inline bool paceAudio = false;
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
    submittedFrames += ab->data_size/4;
    queued.push_back(ab);
    return 0;
}
inline Result audoutWaitPlayFinish(AudioOutBuffer **ab, u32 *count, u64 timeout) {
    if (!timeout || queued.empty()) return 1;
    if (paceAudio) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    *ab = queued.front();
    *count = 1;
    queued.erase(queued.begin());
    return 0;
}

// Playback integration tests run both workers with normal host scheduling.
#include <thread>
#include <chrono>
struct Thread {
    void (*entry)(void *);
    void *data;
    std::thread worker;
};
inline Result threadCreate(Thread *t, void (*fn)(void *), void *data, void *, size_t, int, int) {
    t->entry = fn;
    t->data = data;
    return 0;
}
inline Result threadStart(Thread *t) { t->worker = std::thread(t->entry, t->data); return 0; }
inline Result threadWaitForExit(Thread *t) { t->worker.join(); return 0; }
inline Result threadClose(Thread *) { return 0; }
inline void svcSleepThread(u64 ns) { std::this_thread::sleep_for(std::chrono::nanoseconds(ns)); }
