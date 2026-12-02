#include "board_sync.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

BoardClockOffsetBound::BoardClockOffsetBound(int64_t initial_bound_ns, int64_t time_ns,
                                             double drift_ppm)
    : bound_ns_(initial_bound_ns), bound_time_ns_(time_ns), drift_per_ns_(drift_ppm * 1e-6) {
    if (!(drift_ppm >= 0.0) || !std::isfinite(drift_ppm)) {
        throw std::runtime_error("clock drift must be a finite number >= 0 ppm");
    }
}

int64_t BoardClockOffsetBound::bound_at(int64_t time_ns) const {
    const int64_t elapsed_ns = std::max<int64_t>(0, time_ns - bound_time_ns_);
    const auto drift_ns =
        static_cast<int64_t>(std::ceil(static_cast<double>(elapsed_ns) * drift_per_ns_));
    return bound_ns_ + drift_ns;
}

void BoardClockOffsetBound::observe_event(int64_t trigger_ns, int64_t read_ns) {
    const int64_t time_ns = std::max(read_ns, bound_time_ns_);
    bound_ns_ = std::min(bound_at(time_ns), read_ns - trigger_ns);
    bound_time_ns_ = time_ns;
}

int64_t earliest_unread_trigger_ns(int64_t read_start_ns, int64_t offset_bound_ns,
                                   int64_t post_trigger_ns, int64_t latency_margin_ns) {
    return read_start_ns - offset_bound_ns - post_trigger_ns - latency_margin_ns;
}

TriggerMatcher::TriggerMatcher(int board_count, int64_t tolerance_ns)
    : tolerance_ns_(tolerance_ns) {
    if (board_count < 1) {
        throw std::runtime_error("TriggerMatcher needs at least one board");
    }
    if (tolerance_ns < 0) {
        throw std::runtime_error("trigger match tolerance must be >= 0");
    }
    boards_.resize(static_cast<std::size_t>(board_count));
    triggers_missing_.resize(static_cast<std::size_t>(board_count), 0u);
    offsets_.resize(static_cast<std::size_t>(board_count));
}

void TriggerMatcher::add(int board_index, uint32_t event_counter, int64_t trigger_ns) {
    BoardQueue& board = boards_.at(static_cast<std::size_t>(board_index));
    if (board.last_trigger_ns && trigger_ns < *board.last_trigger_ns) {
        throw std::runtime_error("board " + std::to_string(board_index) + " event " +
                                 std::to_string(event_counter) +
                                 " has its trigger before the previous event of that board");
    }
    board.last_trigger_ns = trigger_ns;
    board.triggers.push_back({event_counter, trigger_ns});
}

void TriggerMatcher::mark_read_until(int board_index, int64_t trigger_ns) {
    BoardQueue& board = boards_.at(static_cast<std::size_t>(board_index));
    board.read_until_ns = std::max(board.read_until_ns.value_or(trigger_ns), trigger_ns);
}

std::vector<TriggerMismatch> TriggerMatcher::take_decided() {
    return take(false);
}

std::vector<TriggerMismatch> TriggerMatcher::take_all() {
    return take(true);
}

std::vector<TriggerMismatch> TriggerMatcher::take(bool is_final) {
    std::vector<TriggerMismatch> mismatches;
    while (true) {
        std::optional<int64_t> earliest_ns;
        for (const BoardQueue& board : boards_) {
            if (!board.triggers.empty()) {
                const int64_t head_ns = board.triggers.front().trigger_ns;
                earliest_ns = std::min(earliest_ns.value_or(head_ns), head_ns);
            }
        }
        if (!earliest_ns) {
            return mismatches;
        }
        const int64_t window_end_ns = *earliest_ns + tolerance_ns_;
        std::vector<bool> has_trigger(boards_.size(), false);
        for (std::size_t index = 0; index < boards_.size(); ++index) {
            const BoardQueue& board = boards_[index];
            if (!board.triggers.empty()) {
                has_trigger[index] = board.triggers.front().trigger_ns <= window_end_ns;
                continue;
            }
            const bool can_still_deliver =
                !board.read_until_ns || *board.read_until_ns < window_end_ns;
            if (can_still_deliver && !is_final) {
                return mismatches;
            }
        }
        TriggerMismatch trigger;
        trigger.trigger_ns = *earliest_ns;
        trigger.event_counters.resize(boards_.size());
        std::vector<int64_t> trigger_times(boards_.size(), 0);
        for (std::size_t index = 0; index < boards_.size(); ++index) {
            if (has_trigger[index]) {
                trigger.event_counters[index] = boards_[index].triggers.front().event_counter;
                trigger_times[index] = boards_[index].triggers.front().trigger_ns;
                boards_[index].triggers.pop_front();
            }
        }
        const bool is_matched = std::all_of(has_trigger.begin(), has_trigger.end(),
                                            [](bool has) { return has; });
        if (is_matched) {
            ++triggers_matched_;
            for (std::size_t index = 0; index < boards_.size(); ++index) {
                const int64_t offset_ns = trigger_times[index] - trigger_times[0];
                TriggerOffsetSummary& summary = offsets_[index];
                summary.minimum_ns =
                    summary.count == 0u ? offset_ns : std::min(summary.minimum_ns, offset_ns);
                summary.maximum_ns =
                    summary.count == 0u ? offset_ns : std::max(summary.maximum_ns, offset_ns);
                summary.sum_ns += static_cast<double>(offset_ns);
                ++summary.count;
            }
        } else {
            ++triggers_mismatched_;
            for (std::size_t index = 0; index < boards_.size(); ++index) {
                if (!has_trigger[index]) {
                    ++triggers_missing_[index];
                }
            }
            mismatches.push_back(std::move(trigger));
        }
    }
}
