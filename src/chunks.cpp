#include "chunks.hpp"

#include "util.hpp"

#include <algorithm>
#include <cmath>

TimeTagUnwrapper::TimeTagUnwrapper(int64_t acquisition_start_ns)
    : ref_read_ns_(acquisition_start_ns) {}

uint64_t TimeTagUnwrapper::unwrap(uint32_t raw_ttt, int64_t read_ns) {
    constexpr int64_t wrap = static_cast<int64_t>(kTriggerTimeTagWrapTicks);
    const int64_t low = static_cast<int64_t>(raw_ttt) & (wrap - 1);

    // PC time since the reference event. A wall clock that stepped backwards
    // counts as no time passed; the monotonic check below still holds.
    const int64_t dt_ns = std::max<int64_t>(0, read_ns - ref_read_ns_);
    const int64_t expected =
        static_cast<int64_t>(ref_ticks_) + dt_ns / static_cast<int64_t>(kTriggerTimeTagTickNs);

    // Candidate low + n * wrap nearest to the expected tick count.
    const int64_t num = expected - low + wrap / 2;
    const int64_t n = num > 0 ? num / wrap : 0;
    uint64_t ticks = static_cast<uint64_t>(low) + static_cast<uint64_t>(n) * kTriggerTimeTagWrapTicks;

    // Events arrive in trigger order, so time cannot go backwards.
    if (have_prev_) {
        while (ticks < ref_ticks_) {
            ticks += kTriggerTimeTagWrapTicks;
        }
    }
    ref_ticks_ = ticks;
    ref_read_ns_ = read_ns;
    have_prev_ = true;
    return ticks;
}

ChunkLimits chunk_limits(double chunk_duration_s, double chunk_max_mb) {
    ChunkLimits limits;
    limits.duration_ns = std::llround(chunk_duration_s * 1e9);
    limits.max_bytes = static_cast<uint64_t>(std::llround(chunk_max_mb * 1e6));
    return limits;
}

bool is_chunk_full(const ChunkLimits& limits, int64_t first_waveform_start_ns,
                   int64_t waveform_start_ns, uint64_t chunk_bytes, uint64_t event_bytes) {
    if (chunk_bytes == 0u) {
        return false;
    }
    const bool is_too_long = waveform_start_ns - first_waveform_start_ns >= limits.duration_ns;
    const bool is_too_large = chunk_bytes + event_bytes > limits.max_bytes;
    return is_too_long || is_too_large;
}
