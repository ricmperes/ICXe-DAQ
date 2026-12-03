#pragma once

#include "merge.hpp"

#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

// Pure logic for reading several boards together (step 2c.4); no CAEN calls.
//
// Time axis of a board: trigger time = acquisition_start_ns + trigger_time_ticks * 8 ns.
// The board starts a little after acquisition_start_ns (the PC time just before the start
// level went high) and its clock drifts against the PC clock, so this axis lags the true
// time by an offset that is unknown but bounded from above: an event is read after its
// trigger, so offset <= read time - trigger time on the axis.

// Smallest of these bounds, widened by the largest drift since it was taken.
class BoardClockOffsetBound {
public:
    // initial_bound_ns: bound valid at time_ns, e.g. (PC time the board was seen running) -
    // acquisition_start_ns. drift_ppm: largest drift between board and PC clock.
    BoardClockOffsetBound(int64_t initial_bound_ns, int64_t time_ns, double drift_ppm);

    // An event with this trigger time (board axis) was read at read_ns (PC time after the
    // read returned).
    void observe_event(int64_t trigger_ns, int64_t read_ns);

    // Upper bound of the offset at time_ns (not before the last observation).
    int64_t bound_at(int64_t time_ns) const;

private:
    int64_t bound_ns_;
    int64_t bound_time_ns_;
    double drift_per_ns_;
};

// A read that started at read_start_ns (PC time) and returned less than a full block
// emptied the board memory. An event is stored only after its post-trigger window, so an
// event the board can still deliver has its trigger (board axis) at or after the returned
// time. latency_margin_ns covers the board's time from the end of the window to the memory.
int64_t earliest_unread_trigger_ns(int64_t read_start_ns, int64_t offset_bound_ns,
                                   int64_t post_trigger_ns, int64_t latency_margin_ns);

// A trigger that some boards recorded and others did not.
struct TriggerMismatch {
    // Trigger time (board axis, Unix ns) of the first board that has it.
    int64_t trigger_ns = 0;
    // Per board: its event counter for this trigger, or empty when it has no such event.
    std::vector<std::optional<uint32_t>> event_counters;
};

// Trigger time of each board relative to the first board, over the matched triggers.
struct TriggerOffsetSummary {
    uint64_t count = 0;
    int64_t minimum_ns = 0;
    int64_t maximum_ns = 0;
    double sum_ns = 0;
};

// With a common external trigger every board records the same triggers. Matches the
// events of all boards by trigger time: events of different boards within tolerance_ns
// of the earliest one are the same trigger. A trigger is decided only when no board can
// still deliver an event for it.
class TriggerMatcher {
public:
    // offsets_kept: how many of the first matched triggers keep their per-board offsets
    // (first_offsets), for the start offset of each board.
    TriggerMatcher(int board_count, int64_t tolerance_ns, std::size_t offsets_kept);

    // Events of one board in readout order (trigger times not decreasing).
    void add(int board_index, uint32_t event_counter, int64_t trigger_ns);
    // No later event of this board has its trigger before trigger_ns.
    void mark_read_until(int board_index, int64_t trigger_ns);

    // Triggers that are decided now; returns those not seen by every board.
    std::vector<TriggerMismatch> take_decided();
    // End of the run: decides every trigger left.
    std::vector<TriggerMismatch> take_all();

    uint64_t triggers_matched() const { return triggers_matched_; }
    uint64_t triggers_mismatched() const { return triggers_mismatched_; }
    // Per board: triggers of other boards that this board does not have.
    const std::vector<uint64_t>& triggers_missing() const { return triggers_missing_; }
    // Per board: its trigger time minus that of board 0, over matched triggers.
    const std::vector<TriggerOffsetSummary>& offsets_to_first_board() const {
        return offsets_;
    }
    // Per board: trigger time minus that of board 0 for the first matched triggers.
    const std::vector<std::vector<int64_t>>& first_offsets() const { return first_offsets_; }

private:
    struct BoardTrigger {
        uint32_t event_counter = 0;
        int64_t trigger_ns = 0;
    };
    struct BoardQueue {
        std::deque<BoardTrigger> triggers;
        std::optional<int64_t> last_trigger_ns;
        std::optional<int64_t> read_until_ns;
    };

    std::vector<TriggerMismatch> take(bool is_final);

    std::vector<BoardQueue> boards_;
    int64_t tolerance_ns_;
    uint64_t triggers_matched_ = 0;
    uint64_t triggers_mismatched_ = 0;
    std::vector<uint64_t> triggers_missing_;
    std::vector<TriggerOffsetSummary> offsets_;
    std::size_t offsets_kept_;
    std::vector<std::vector<int64_t>> first_offsets_;
};

// Start offset of each board to board 0 from the first matched triggers: the most common
// trigger time difference (ties: the smaller one). A board started one clock step before
// board 0 shows +16 ns on (almost) every trigger; a single trigger latched one step later
// on one board does not change the most common value. 0 for a board without values.
std::vector<int64_t> most_common_offsets(const std::vector<std::vector<int64_t>>& offsets);

// Boards started together by S-IN can still start one clock step apart (the start level
// reaches them between their clock edges), so a board's whole time axis can be shifted by
// a multiple of 16 ns for one run. StartAlignment holds the events of all boards until the
// start offsets are known, then passes them to the merger with start_ns - offset, and
// passes later events and read-until marks through with the same correction.
class StartAlignment {
public:
    StartAlignment(int board_count, WaveformMerger& merger);

    void add_event(int board_index, BoardEvent event);
    // Read-until mark on the board's own (uncorrected) time axis.
    void mark_read_until(int board_index, int64_t start_ns);
    // Sets the offsets (one per board) and passes on everything held, in readout order.
    void decide(const std::vector<int64_t>& offsets_ns);

    bool is_decided() const { return offsets_ns_.has_value(); }
    const std::vector<int64_t>& offsets_ns() const;
    // Sample bytes of the events still held.
    uint64_t held_bytes() const { return held_bytes_; }

private:
    WaveformMerger& merger_;
    std::vector<std::vector<BoardEvent>> held_events_;
    std::vector<std::optional<int64_t>> held_marks_;
    std::optional<std::vector<int64_t>> offsets_ns_;
    uint64_t held_bytes_ = 0;
};
