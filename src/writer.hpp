#pragma once

#include <cstdint>
#include <optional>
#include <string>

// Samples per channel of one board event. channel_sizes[ch] is the sample
// count of channel ch (0..15). Every channel in channel_mask must hold the same,
// non-zero count. With overlapping triggers accepted (0x8000 bit 1) the count
// can be smaller than the record length, so it is taken from the event.
uint32_t common_sample_count(const uint32_t* channel_sizes, uint32_t channel_mask);

// Sample counts seen in a run, for the metadata.
class SampleCountSummary {
public:
    explicit SampleCountSummary(uint32_t record_length);

    void add(uint32_t sample_count);

    uint64_t events_shorter_than_record() const { return events_shorter_; }
    uint64_t events_longer_than_record() const { return events_longer_; }
    std::optional<uint32_t> minimum() const { return minimum_; }
    std::optional<uint32_t> maximum() const { return maximum_; }

private:
    uint32_t record_length_;
    uint64_t events_shorter_ = 0;
    uint64_t events_longer_ = 0;
    std::optional<uint32_t> minimum_;
    std::optional<uint32_t> maximum_;
};

// magic SCP1, uint32 n_samples, int16 samples. No run files.
std::string encode_scope_frame(const int16_t* samples, uint32_t n_samples);
