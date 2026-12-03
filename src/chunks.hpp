#pragma once

#include <cstdint>

// Turns the raw trigger time tag into a 64-bit tick count (8 ns ticks since
// the acquisition start) that does not wrap.
//
// The board counter wraps every 2^31 ticks (about 17.2 s; bit 31 is ignored).
// Only the low 31 bits are used. The number of wraps is chosen with the PC
// clock: the event must lie close to
//     previous event ticks + (PC read time - previous PC read time) / 8 ns,
// and candidates are 17.2 s apart. This stays correct for any gap between
// triggers, as long as readout lag and clock drift between two consecutive
// events stay well below half a wrap (about 8.6 s).
class TimeTagUnwrapper {
public:
    // acquisition_start_ns: PC Unix time taken just before acquisition started.
    explicit TimeTagUnwrapper(int64_t acquisition_start_ns);

    // read_ns: PC Unix time taken when the event was read from the board.
    uint64_t unwrap(uint32_t raw_ttt, int64_t read_ns);

private:
    int64_t ref_read_ns_;
    uint64_t ref_ticks_ = 0;
    bool have_prev_ = false;
};

// When a chunk (waveform file) is closed: chunk_duration_s and chunk_max_mb of the config.
struct ChunkLimits {
    int64_t duration_ns = 0;
    uint64_t max_bytes = 0;
};

ChunkLimits chunk_limits(double chunk_duration_s, double chunk_max_mb);

// True when the next event must open a new chunk: its waveform starts chunk duration or
// later after the first waveform of the current chunk, or adding its bytes would make the
// chunk larger than the limit. A chunk always takes at least one event.
bool is_chunk_full(const ChunkLimits& limits, int64_t first_waveform_start_ns,
                   int64_t waveform_start_ns, uint64_t chunk_bytes, uint64_t event_bytes);
