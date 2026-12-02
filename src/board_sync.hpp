#pragma once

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
    TriggerMatcher(int board_count, int64_t tolerance_ns);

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
};
