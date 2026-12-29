// g++ -std=c++17 -Itests/mock -Isrc tests/audio.cpp src/audio_out.cpp src/util.cpp -o /tmp/qqm-audio-test
#include "audio_out.hpp"
#include <cassert>
#include <iostream>

int main() {
    qqm::AudioOut audio;
    int16_t silence[2048]{};
    for (int run = 0; run < 2; ++run) {
        assert(audio.init() && audio.init());
        for (int i = 0; i < 4; ++i) assert(audio.submit(silence, 1024));
        assert(!audio.waitForBuffer(0) && !audio.submit(silence, 1));
        auto *first = queued.front();
        assert(audio.waitForBuffer(60) && audio.submit(silence, 90));
        assert(queued.back() == first && first->data_size == 360);
        for (int i = 0; i < 4; ++i) assert(audio.waitForRelease(50));
        assert(audio.queuedBuffers() == 0);
        audio.shutdown();
        assert(!opened);
    }
    std::cout << "Audio queue tests passed\n";
}
