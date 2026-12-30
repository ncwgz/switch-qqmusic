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

// Shared by the profile, UI and audio worker. Levels 0..10, bands -12..12 dB.
struct SoundSettings {
    bool enabled = false;
    enum { Clarity, Room, Width, Dynamics, Bass, Count };
    int8_t level[Count]{};
    static constexpr int hz[] = {31,63,125,250,500,1000,2000,4000,8000,16000};
    int8_t db[10]{};
};

// 48 kHz stereo. Work in floating point PCM units until after the linked limiter.
class Effects {
    struct Peak {
        // Normalized peaking biquad, implemented as dry + bandpass.
        double b = 0, a1 = 0, a2 = 0, z1[2]{}, z2[2]{};
        double targetB = 0, target1 = 0, target2 = 0;
        int last = 100, ramp = 0;
        void tune(int hz, int db) {
            if (db == last) return;
            double w = 6.283185307179586*hz/48000;
            double a = std::pow(10., db/40.);
            double alpha = std::sin(w)/(2*1.4);
            double norm = 1/(1+alpha/a);
            targetB = alpha*(a-1/a)*norm;
            target1 = -2*std::cos(w)*norm;
            target2 = (1-alpha/a)*norm;
            if (last == 100) { b = targetB; a1 = target1; a2 = target2; }
            else ramp = 480;
            last = db;
        }
        void filter(float *p) {
            if (ramp) {
                b += (targetB-b)/ramp;
                a1 += (target1-a1)/ramp;
                a2 += (target2-a2)/ramp;
                --ramp;
            } else if (!last) return;
            for (int c=0;c<2;++c) {
                double x = p[c], y = b*x+z1[c];
                z1[c] = z2[c]-a1*y;
                z2[c] = -b*x-a2*y;
                p[c] += y;
                if (!ramp && !last) z1[c] = z2[c] = 0;
            }
        }
    } band[10];

    // Four damped delay lines with orthogonal feedback for stereo reflections.
    std::vector<float> delay = std::vector<float>(4*2048);
    int pos[4]{};
    float damp[4]{};
    void room(float *p, float wet) {
        constexpr int length[] = {1217,1451,1669,1999};
        float sum = 0;
        for (int i=0;i<4;++i) {
            damp[i] += .4f*(delay[2048*i+pos[i]]-damp[i]);
            sum += damp[i];
        }
        for (int i=0;i<4;++i) {
            delay[2048*i+pos[i]] = wet*p[i%2]+.67f*(.5f*sum-damp[i]);
            if (++pos[i] == length[i]) pos[i] = 0;
        }
        p[0] += .22f*wet*(damp[0]+damp[2]);
        p[1] += .22f*wet*(damp[1]+damp[3]);
    }
    float low[2]{}, mid[2]{}, amount[SoundSettings::Count]{};
    float envelope = 0, limit = 1, mix = 0;
    bool started = false;
public:
    void apply(const float *in, int16_t *out, size_t frames, const SoundSettings &s, float fade) {
        using S = SoundSettings;
        if (!started) {
            mix = s.enabled;
            for (int k=0;k<S::Count;++k) amount[k] = .1f*s.level[k];
            started = true;
        }
        // Clear old tails on re-entry after bypass, without allocating in the loop.
        if (s.enabled && mix == 0) {
            std::fill(delay.begin(),delay.end(),0.f);
            for (auto &v : damp) v = 0;
            for (auto &eq : band) eq = {};
            low[0] = low[1] = mid[0] = mid[1] = envelope = 0;
            limit = 1;
            for (int k=0;k<S::Count;++k) amount[k] = .1f*s.level[k];
        }
        for (int k=0;k<10;++k) band[k].tune(S::hz[k],s.db[k]);
        for (size_t i=0;i<frames;++i,in+=2,out+=2) {
            float p[2] = {in[0],in[1]};
            mix += std::clamp(float(s.enabled)-mix,-1.f/480,1.f/480);
            if (mix > 0) {
                for (int k=0;k<S::Count;++k)
                    amount[k] += .005f*(.1f*s.level[k]-amount[k]);
                for (auto &eq : band) eq.filter(p);
                for (int c=0;c<2;++c) {
                    low[c] += .015585f*(p[c]-low[c]); // 120 Hz
                    mid[c] += .3679f*(p[c]-mid[c]); // 3.5 kHz
                    p[c] += amount[S::Bass]*low[c]+.85f*amount[S::Clarity]*(p[c]-mid[c]);
                }
                float side = .35f*amount[S::Width]*(p[0]-p[1]);
                p[0] += side;
                p[1] -= side;
                room(p,amount[S::Room]);
                float peak = std::max(std::abs(p[0]),std::abs(p[1]));
                envelope += (peak>envelope ? .004f : .00015f)*(peak-envelope);
                // Boost quiet passages up to 8 dB, falling to unity at full scale.
                float boost = 1+amount[S::Dynamics]*(std::min(2.5f,
                    std::sqrt(32768.f/std::clamp(envelope,1.f,32768.f)))-1);
                limit = std::min(limit+.0002f*(1-limit),32000.f/std::max(32000.f,peak*boost));
                for (int c=0;c<2;++c) p[c] = in[c]*(1-mix)+mix*(p[c]*boost*limit);
            }
            for (int c=0;c<2;++c)
                out[c] = int16_t(std::clamp(p[c]*fade,-32768.f,32767.f));
        }
    }
};
}
