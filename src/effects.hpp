#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace qqm {
// Track gain in ID3 TXXX (Latin-1/UTF-8), Vorbis comments or MP4 freeform metadata.
inline float trackGain(const unsigned char *p, size_t n) {
    if (!n) return 1;
    std::string tags((const char *)p, std::min<size_t>(n, 128*1024));
    for (char &c : tags) if (c >= 'A' && c <= 'Z') c += 32;
    auto i = tags.find("replaygain_track_gain");
    if (i == std::string::npos) return 1;
    i += 21;
    if (tags.compare(i+std::min<size_t>(4,tags.size()-i),4,"data") == 0) i += 16;
    else if (i < tags.size() && (tags[i] == '=' || !tags[i])) ++i;
    if (i >= tags.size()) return 1;
    char *end = nullptr;
    float db = std::strtof(tags.c_str()+i, &end);
    if (end == tags.c_str()+i || !std::isfinite(db)) return 1;
    return std::pow(10.f, std::clamp(db,-24.f,12.f)/20.f);
}

// Two single-pole filters at 180 Hz and 3 kHz on the 48 kHz output bus.
struct Effects {
    float low[2]{}, high[2]{};
    void apply(int16_t *pcm, size_t frames, int preset, float gain) {
        if (!preset && gain == 1) return;
        for (size_t i=0; i<frames*2; ++i) {
            int c = i & 1;
            float x = pcm[i];
            low[c] += .02329f*(x-low[c]);
            high[c] += .32477f*(x-high[c]);
            if (preset == 1) x += .5f*low[c];
            if (preset == 2) x = .75f*x + .5f*(high[c]-low[c]);
            if (preset == 3) x += .4f*(x-high[c]);
            pcm[i] = (int16_t)std::clamp(x*gain,-32768.f,32767.f);
        }
    }
};
}
