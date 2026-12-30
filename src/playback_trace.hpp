#pragma once
#include "stream.hpp"
#include "util.hpp"
#include <algorithm>

namespace qqm {

// Owned by the decoding worker. Measure submission gaps, not inferred hardware
// underruns: queuedBuffers counts outstanding buffers, including unclaimed returns.
struct PlaybackTrace {
    StreamSource *source;
    double previous = 0, report = 0;
    double decode = 0, mix = 0, dsp = 0, wait = 0, submit = 0, gap = 0;
    unsigned retries = 0, gaps = 0;
    size_t low = SIZE_MAX;

    void reset() { *this = PlaybackTrace{source}; }

    void output(double now, int64_t pos, int outstanding, bool enabled) {
        const double interval = previous ? now-previous : 0;
        previous = now;
        gap = std::max(gap,interval);
        if (interval >= .045) ++gaps;
        // Sample the atomic offsets without acquiring the lock being measured.
        size_t consumed = source ? source->tell() : 0;
        size_t bytes = source ? source->received() : 0;
        size_t ahead = bytes>consumed ? bytes-consumed : 0;
        low = std::min(low,ahead);
        if (report && now-report<1 && interval<.045) return;
        playbackTrace("audio event=%s pos_ms=%lld window_ms=%.0f stream=%d done=%d ahead_B=%zu min_ahead_B=%zu "
                      "outstanding=%d fx=%d gap_max_ms=%.2f gaps45=%u decode_max_ms=%.2f mix_max_ms=%.2f "
                      "dsp_max_ms=%.2f wait_max_ms=%.2f retries=%u submit_max_ms=%.2f",
                      interval>=.045 ? "gap" : "sample",(long long)pos,report ? (now-report)*1000 : 0.,
                      int(source!=nullptr),int(source && source->done()),ahead,low,outstanding,int(enabled),
                      gap*1000,gaps,decode*1000,mix*1000,dsp*1000,wait*1000,retries,submit*1000);
        reset();
        previous = report = now;
    }
};

} // namespace qqm
