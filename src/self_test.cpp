#include "self_test.hpp"

#include "board_status.hpp"
#include "board_sync.hpp"
#include "bridge_registers.hpp"
#include "buffers.hpp"
#include "chunks.hpp"
#include "coincidence.hpp"
#include "config.hpp"
#include "icx3.hpp"
#include "merge.hpp"
#include "run_registry.hpp"
#include "util.hpp"
#include "writer.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <thread>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

int g_fails = 0;

void check(bool cond, const char* expr, const char* file, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expr);
        ++g_fails;
    }
}

#define CHECK(cond) check(static_cast<bool>(cond), #cond, __FILE__, __LINE__)

template <class F>
bool throws_with(F&& fn, const std::string& fragment) {
    try {
        fn();
    } catch (const std::exception& ex) {
        return std::string(ex.what()).find(fragment) != std::string::npos;
    }
    return false;
}

void test_utc_stamp() {
    const std::time_t before = std::time(nullptr);
    const UtcStamp s = utc_now_stamp();
    const std::time_t after = std::time(nullptr);
    const int64_t sec = s.unix_ns / 1000000000LL;
    CHECK(sec >= static_cast<int64_t>(before) && sec <= static_cast<int64_t>(after));
    CHECK(s.iso.size() == 30 && s.iso.back() == 'Z');
    // The string is the same reading, to the ns.
    const std::time_t t = static_cast<std::time_t>(sec);
    std::tm tm{};
    gmtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &tm);
    char fraction[16];
    std::snprintf(fraction, sizeof(fraction), ".%09lldZ",
                  static_cast<long long>(s.unix_ns % 1000000000LL));
    CHECK(s.iso == std::string(buf) + fraction);
    // Reference values from Python's datetime.
    CHECK(utc_text_from_ns(0) == "1970-01-01T00:00:00.000000000Z");
    CHECK(utc_text_from_ns(1795779707385123456LL) == "2026-11-27T11:41:47.385123456Z");
    CHECK(utc_text_from_ns(1795779707000000001LL) == "2026-11-27T11:41:47.000000001Z");
}

void test_run_registry(const fs::path& dir) {
    CHECK(format_run_id(1) == "000001" && format_run_id(42) == "000042");
    CHECK(format_run_id(1234567) == "1234567");
    CHECK(throws_with([] { format_run_id(0); }, "run number must be"));
    CHECK(floor_to_ms(1795779707385999999LL) == 1795779707385LL);
    CHECK(ceil_to_ms(1795779707385000001LL) == 1795779707386LL);
    CHECK(ceil_to_ms(1795779707385000000LL) == 1795779707385LL);
    std::mt19937_64 generator(20261127u);
    for (int trial = 0; trial < 5000; ++trial) {
        const int64_t ns = static_cast<int64_t>(generator() % 4000000000000000000ULL);
        CHECK(floor_to_ms(ns) * 1000000 <= ns && ns < (floor_to_ms(ns) + 1) * 1000000);
        CHECK(ceil_to_ms(ns) * 1000000 >= ns && ns > (ceil_to_ms(ns) - 1) * 1000000);
        CHECK(utc_text_from_ns(ns).size() == 30u);
    }

    const fs::path output = dir / "run-registry";
    fs::remove_all(output);
    const RunDirectory first = create_run_directory(output);
    CHECK(first.run_number == 1 && first.run_id == "000001" && fs::is_directory(first.path));
    CHECK(create_run_directory(output).run_id == "000002");
    std::ifstream counter_in(output / "last_run_number");
    std::string counter_text;
    counter_in >> counter_text;
    CHECK(counter_text == "2");
    fs::remove(output / "last_run_number");
    CHECK(create_run_directory(output).run_id == "000003");
    fs::create_directory(output / "000010");
    fs::create_directory(output / "overlap_on_20261127T093731Z");
    CHECK(create_run_directory(output).run_id == "000011");
    {
        std::ofstream counter_out(output / "last_run_number");
        counter_out << "20\n";
    }
    CHECK(create_run_directory(output).run_id == "000021");
    {
        std::ofstream counter_out(output / "last_run_number");
        counter_out << "twenty\n";
    }
    CHECK(throws_with([&] { create_run_directory(output); }, "not a run number"));
    {
        std::ofstream counter_out(output / "last_run_number");
        counter_out << "21\n";
    }
    CHECK(highest_run_number_on_disk(output) == 21);

    // Programs starting at the same time get different run IDs (flock on the counter).
    std::vector<std::thread> threads;
    std::vector<std::vector<int>> numbers(8);
    for (std::size_t worker = 0; worker < numbers.size(); ++worker) {
        threads.emplace_back([&, worker] {
            for (int run = 0; run < 10; ++run) {
                numbers[worker].push_back(create_run_directory(output).run_number);
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    std::set<int> unique;
    for (const std::vector<int>& worker_numbers : numbers) {
        unique.insert(worker_numbers.begin(), worker_numbers.end());
    }
    CHECK(unique.size() == 80u && *unique.begin() == 22 && *unique.rbegin() == 101);

    StraxRunInfo info;
    info.run_id = "000042";
    info.run_number = 42;
    info.start_ns = 1795779707385123456LL;
    info.run_mode = "overlap_on";
    info.tags = {"bench", "afg"};
    info.comments = {"self-test"};
    info.daq = {{"run_directory", "000042"}, {"is_finished", false}};
    const json open_run = strax_run_metadata(info);
    CHECK(open_run["name"] == "000042" && open_run["number"] == 42);
    CHECK(open_run["start"]["$date"] == 1795779707385LL);
    CHECK(open_run["start_utc"] == "2026-11-27T11:41:47.385123456Z");
    CHECK(open_run["end"].is_null() && open_run["end_utc"].is_null());
    CHECK(open_run["mode"] == "overlap_on" && open_run["tags"] == json({"bench", "afg"}));
    info.end_ns = 1795779717408462786LL;
    const json finished = strax_run_metadata(info);
    CHECK(finished["end"]["$date"] == 1795779717409LL);
    CHECK(finished["end_utc"] == "2026-11-27T11:41:57.408462786Z");
    CHECK(finished["end_unix_time_ns"] == 1795779717408462786LL);
    const fs::path written = write_strax_run_metadata(output, info);
    CHECK(written == output / "run_metadata" / "000042-metadata.json");
    CHECK(!fs::exists(output / "run_metadata" / "000042-metadata.json.tmp"));
    std::ifstream written_in(written);
    CHECK(json::parse(written_in) == finished);
}

void test_chunks() {
    constexpr int64_t s = 1000000000LL;  // ns per second
    constexpr uint64_t wrap = kTriggerTimeTagWrapTicks;
    const int64_t acq = 1700000000LL * s;

    // Unwrapping: true tick count -> raw 32-bit tag, read 2 ms later on the PC.
    {
        TimeTagUnwrapper u(acq);
        const uint64_t truth[] = {
            100,                     // first event, no wrap yet
            1000,                    // close after
            wrap - 10,               // just before the first wrap
            wrap + 5,                // just after it
            5 * wrap + 777,          // 4 wraps of silence (~69 s, slow trigger)
            5 * wrap + 900,
            40 * wrap + 3,           // ~10 min later
        };
        for (uint64_t t : truth) {
            const uint32_t raw = static_cast<uint32_t>(t & 0xffffffffull);  // board keeps 32 bits
            const int64_t read = acq + static_cast<int64_t>(t) * 8 + 2000000;
            CHECK(u.unwrap(raw, read) == t);
        }
    }
    // Bit 31 used as a roll-over flag instead of a counter bit: same result.
    {
        TimeTagUnwrapper u(acq);
        const uint64_t t = 3 * wrap + 42;
        const uint32_t raw = 0x80000000u | 42u;
        CHECK(u.unwrap(raw, acq + static_cast<int64_t>(t) * 8 + 1000000) == t);
    }
    // Events read in one block share one read time.
    {
        TimeTagUnwrapper u(acq);
        const int64_t read = acq + static_cast<int64_t>(wrap + 200) * 8 + 500000;
        CHECK(u.unwrap(static_cast<uint32_t>(wrap - 100), read) == wrap - 100);
        CHECK(u.unwrap(100u, read) == wrap + 100);
        CHECK(u.unwrap(200u, read) == wrap + 200);
    }

}

void test_event_times() {
    constexpr int64_t s = 1000000000LL;
    const int64_t acq = 1700000000LL * s;
    // Record 2500, pre 750, post 1750: a full event starts pre-trigger before its trigger.
    CHECK(board_trigger_ns(acq, 1000) == acq + 8000);
    CHECK(board_event_start_ns(acq, 1000, 1750, 2500) == acq + 1000 * 8 - 750 * 2);
    // A trigger right at the start: the waveform begins before the acquisition start.
    CHECK(board_event_start_ns(acq, 0, 20, 1020) == acq - 1000 * 2);
    // Overlap bench test: a trigger dt after a full event gives an event of dt / 2 ns
    // samples that starts where the full event ends (dt 4096 ns -> 2048, 2144 ns -> 1072).
    const int64_t full_end = board_event_start_ns(acq, 1000, 1750, 2500) + 2500 * 2;
    CHECK(board_event_start_ns(acq, 1000 + 4096 / 8, 1750, 2048) == full_end);
    CHECK(board_event_start_ns(acq, 1000 + 2144 / 8, 1750, 1072) == full_end);
    // Same rule for any spacing on the 8 ns tick grid shorter than the record.
    std::mt19937 generator(20261125u);
    std::uniform_int_distribution<uint64_t> first_tick(0, 1u << 30);
    std::uniform_int_distribution<uint32_t> spacing_ticks(1, 2500 * 2 / 8 - 1);
    for (int trial = 0; trial < 2000; ++trial) {
        const uint64_t first = first_tick(generator);
        const uint32_t spacing = spacing_ticks(generator);
        const uint32_t short_count = spacing * 8 / 2;
        const int64_t first_end = board_event_start_ns(acq, first, 1750, 2500) + 2500 * 2;
        CHECK(board_event_start_ns(acq, first + spacing, 1750, short_count) == first_end);
    }
}

void test_common_sample_count() {
    uint32_t sizes[16] = {};
    sizes[0] = 2500;
    sizes[2] = 2500;
    sizes[5] = 7;
    CHECK(common_sample_count(sizes, 0x5u) == 2500);
    CHECK(common_sample_count(sizes, 0x20u) == 7);
    CHECK(throws_with([&] { common_sample_count(sizes, 0x25u); },
                      "channel 5 has 7 samples, channel 0 has 2500"));
    CHECK(throws_with([&] { common_sample_count(sizes, 0x3u); }, "channel 1 is enabled"));
    CHECK(throws_with([&] { common_sample_count(sizes, 0x0u); }, "selects no channel"));
    CHECK(throws_with([&] { common_sample_count(sizes, 0x10001u); }, "above channel 15"));

    std::mt19937 generator(20261125u);
    std::uniform_int_distribution<uint32_t> mask_draw(1u, 0xffffu);
    std::uniform_int_distribution<uint32_t> size_draw(1u, 5120u);
    std::uniform_int_distribution<int> channel_draw(0, 15);
    for (int trial = 0; trial < 2000; ++trial) {
        const uint32_t mask = mask_draw(generator);
        const uint32_t size = size_draw(generator);
        uint32_t random_sizes[16] = {};
        for (int channel = 0; channel < 16; ++channel) {
            random_sizes[channel] = (mask & (1u << channel)) != 0u ? size : size_draw(generator);
        }
        CHECK(common_sample_count(random_sizes, mask) == size);

        const int broken = channel_draw(generator);
        if ((mask & (1u << broken)) != 0u && popcount_u32(mask) > 1) {
            random_sizes[broken] = size + 1u;
            CHECK(throws_with([&] { common_sample_count(random_sizes, mask); },
                              "samples, channel"));
        }
    }
}

void test_sample_count_summary() {
    SampleCountSummary empty(2500);
    CHECK(!empty.minimum().has_value() && !empty.maximum().has_value());
    CHECK(empty.events_shorter_than_record() == 0);

    SampleCountSummary summary(2500);
    for (uint32_t count : {2500u, 1000u, 2500u, 1500u, 2600u}) {
        summary.add(count);
    }
    CHECK(*summary.minimum() == 1000u);
    CHECK(*summary.maximum() == 2600u);
    CHECK(summary.events_shorter_than_record() == 2);
    CHECK(summary.events_longer_than_record() == 1);
}

void test_buffers() {
    const BufferChoice a = choose_buffer(1020, std::nullopt);
    CHECK(a.k == 10);
    CHECK(a.nb == 1024);
    CHECK(a.samples_per_buffer == 5120 - 10);
    CHECK(!a.override_used);

    const BufferChoice exact = choose_buffer(5110, std::nullopt);
    CHECK(exact.k == 10);
    CHECK(exact.samples_per_buffer == 5110);

    const BufferChoice next = choose_buffer(5120, std::nullopt);
    CHECK(next.k == 9);
    CHECK(next.nb == 512);
    CHECK(next.samples_per_buffer == 10000 - 10);

    const BufferChoice mid = choose_buffer(10000, std::nullopt);
    CHECK(mid.k == 8);
    CHECK(mid.samples_per_buffer == 20000 - 10);

    const BufferChoice full = choose_buffer(5120000 - 10, std::nullopt);
    CHECK(full.k == 0);
    CHECK(full.nb == 1);
    CHECK(full.samples_per_buffer == 5120000 - 10);

    CHECK(throws_with([] { choose_buffer(1024, std::nullopt); }, "multiple of 10"));
    CHECK(throws_with([] { choose_buffer(1001, std::nullopt); }, "multiple of 10"));
    CHECK(throws_with([] { choose_buffer(0, std::nullopt); }, "multiple of 10"));
    CHECK(throws_with([] { choose_buffer(5120000, std::nullopt); }, "does not fit"));

    const BufferChoice over = choose_buffer(1020, 1024);
    CHECK(over.override_used);
    CHECK(over.k == 10);

    const BufferChoice one = choose_buffer(1020, 1);
    CHECK(one.k == 0);
    CHECK(one.nb == 1);
    CHECK(one.override_used);

    CHECK(throws_with([] { choose_buffer(6000, 1024); }, "does not fit"));
    CHECK(throws_with([] { choose_buffer(1020, 3); }, "power of two"));

    CHECK(post_trigger_percent(1020, 200) == 80);
    uint32_t pre = 0;
    uint32_t post = 0;
    actual_pre_post(1020, 80, pre, post);
    CHECK(post == 816);
    CHECK(pre == 204);
    CHECK(post_trigger_percent(1000, 0) == 100);
    CHECK(post_trigger_percent(1000, 1000) == 0);
}

void test_coincidence() {
    const uint32_t enabled = 0x7u;
    PairSpec both;
    both.channels = {0, 1};
    both.logic = PairLogic::And;
    const CoincidenceProgram one = build_coincidence({both}, 0, 48, enabled);
    CHECK(one.pair_mask == 0x1u);
    CHECK(one.window_steps == 6);
    CHECK(one.majority == 0);
    CHECK(one.register_810c == (1u | (6u << 20)));
    CHECK(one.pairs.size() == 1);
    CHECK(one.pairs[0].address == 0x1084u);
    CHECK(one.pairs[0].logic_bits == 0u);
    CHECK(one.participant_mask == 0x3u);

    PairSpec second;
    second.channels = {2, 3};
    second.logic = PairLogic::Or;
    const CoincidenceProgram two = build_coincidence({both, second}, 1, 16, 0xfu);
    CHECK(two.pair_mask == 0x3u);
    CHECK(two.register_810c == (0x3u | (2u << 20) | (1u << 24)));
    CHECK(two.pairs[1].address == 0x1284u);
    CHECK(two.pairs[1].logic_bits == 3u);

    PairSpec even;
    even.channels = {0};
    even.logic = PairLogic::Even;
    CHECK(throws_with([&] { build_coincidence({even, both}, 0, 8, enabled); }, "two pairs"));
    CHECK(throws_with([&] { build_coincidence({both}, 1, 48, enabled); }, "greater than"));
    CHECK(throws_with([&] { build_coincidence({both, second}, 2, 48, 0xfu); }, "greater than"));

    PairSpec bad;
    bad.channels = {0, 2};
    bad.logic = PairLogic::And;
    CHECK(throws_with([&] { build_coincidence({bad}, 0, 48, enabled); }, "adjacent"));
    CHECK(throws_with([&] { build_coincidence({both}, 0, 50, enabled); }, "window_ns"));
    CHECK(threshold_adc(true, 1000.0, 100) == 1100);
    CHECK(threshold_adc(false, 1000.0, 100) == 900);
    CHECK(throws_with([] { threshold_adc(false, 50.0, 100); }, "14-bit"));
    CHECK(nominal_dac(0) == 65535u);
    CHECK(nominal_dac(100) == 0u);
    CHECK(nominal_dac(15) > nominal_dac(85));
}

RunConfig load_json(const fs::path& path, const json& config) {
    {
        std::ofstream out(path);
        out << config.dump(2);
    }
    return load_config(path.string());
}

template <class F>
bool load_fails_with(const fs::path& path, const json& config, F&& change,
                     const std::string& fragment) {
    json changed = config;
    change(changed);
    return throws_with([&] { load_json(path, changed); }, fragment);
}

// All 16 channels; the channels in enabled_mask are enabled. Global channel numbers
// first_global_channel to first_global_channel + 15.
json full_channels(uint32_t enabled_mask, int first_global_channel) {
    json channels = json::array();
    for (int index = 0; index < 16; ++index) {
        channels.push_back({{"index", index},
                            {"global_channel", first_global_channel + index},
                            {"enabled", (enabled_mask & (1u << index)) != 0u},
                            {"polarity", "negative"},
                            {"target_percent", 85},
                            {"threshold", 30},
                            {"dynamic_range", "2Vpp"}});
    }
    return channels;
}

json full_board(const std::string& name, const std::string& base, uint32_t serial,
                const std::string& clock, int first_global_channel) {
    return {{"name", name},
            {"vme_base_address", base},
            {"serial", serial},
            {"clock_source", clock},
            {"channels", full_channels(0x5u, first_global_channel)},
            {"coincidence", nullptr},
            {"trigger_request_channels", json::array()},
            {"register_writes", json::array()}};
}

// Complete config with every key; boards B1 to B4 through the V4718.
json full_config() {
    return {{"run_mode", "fixture"},
            {"tags", {"bench"}},
            {"comments", {"self-test fixture"}},
            {"channel_map", {{"tpc", {0, 99}}, {"external", {100, 199}}, {"aqmon", {200, 299}}}},
            {"output_directory", "data"},
            {"duration_s", 0},
            {"chunk_duration_s", 5},
            {"chunk_max_mb", 500},
            {"record_length", 2500},
            {"pre_trigger_samples", 750},
            {"n_buffers", nullptr},
            {"max_events_blt", 32},
            {"connection",
             {{"link_type", "optical"},
              {"link_num", 0},
              {"conet_node", 0},
              {"use_vme_base_address", true}}},
            {"baseline",
             {{"apply_on_start", true},
              {"tolerance_lsb", 5},
              {"max_iterations", 12},
              {"triggers_per_step", 8}}},
            {"trigger", {{"type", "external"}, {"io_level", "NIM"}, {"rate_hz", nullptr}}},
            {"trigger_requests", nullptr},
            {"analog_monitor", nullptr},
            {"register_writes", json::array()},
            {"accept_overlapping_triggers", true},
            {"start_signal", {{"bridge_output", 3}}},
            {"protected_serials", {30176}},
            {"boards",
             {full_board("B1", "0x32100000", 30165, "internal", 0),
              full_board("B2", "0x32110000", 30166, "external", 16),
              full_board("B3", "0x32120000", 30167, "external", 32),
              full_board("B4", "0x32130000", 30168, "external", 48)}}};
}

// One board on its own optical port (open base 0).
json single_board_config() {
    json config = full_config();
    config["connection"]["use_vme_base_address"] = false;
    config["boards"] = json::array({full_board("B1", "0x32140000", 30165, "internal", 0)});
    return config;
}

void test_config(const fs::path& dir) {
    const fs::path path = dir / "config_fixture.json";
    const RunConfig run = load_json(path, single_board_config());
    CHECK(run.boards.size() == 1);
    CHECK(run.protected_serials.size() == 1 && run.protected_serials[0] == 30176u);
    const Config& cfg = select_board(run, "");
    CHECK(&cfg == &select_board(run, "B1"));
    CHECK(throws_with([&] { select_board(run, "B2"); }, "no board named B2"));
    CHECK(cfg.board_name == "B1");
    CHECK(cfg.expected_serial == 30165u);
    CHECK(cfg.clock_source == ClockSource::Internal);
    CHECK(cfg.connection.link_type == "optical");
    CHECK(cfg.connection.vme_base_address == 0x32140000u);
    CHECK(!cfg.connection.use_vme_base_address);
    CHECK(open_base_address(cfg.connection) == 0u);
    CHECK(link_type_implemented(cfg.connection.link_type));
    CHECK(cfg.record_length == 2500);
    CHECK(cfg.pre_trigger_samples == 750);
    CHECK(cfg.post_trigger_percent == 70);
    CHECK(cfg.buffer.nb == 1024);
    CHECK(cfg.run_mode == "fixture");
    CHECK(cfg.tags == std::vector<std::string>{"bench"});
    CHECK(cfg.comments == std::vector<std::string>{"self-test fixture"});
    CHECK(cfg.chunk_duration_s == 5.0 && cfg.chunk_max_mb == 500.0);
    CHECK(cfg.channel_map.size() == 3);
    CHECK(cfg.channels[3].global_channel == 3 && cfg.channels[3].detector == "tpc");
    CHECK(cfg.max_events_blt == 32);
    CHECK(cfg.output_directory == "data");
    CHECK(cfg.trigger == TriggerType::External);
    CHECK(cfg.io_level == IoLevel::Nim);
    CHECK(cfg.rate_hz == 0.0);
    CHECK(cfg.channels.size() == 16);
    CHECK(cfg.channel_mask == 0x5u);
    CHECK(cfg.channels[3].range == DynamicRange::Vpp2 && !cfg.channels[3].enabled);
    CHECK(!cfg.coincidence.has_value());
    CHECK(cfg.baseline.apply_on_start && cfg.baseline.triggers_per_step == 8);
    CHECK(cfg.accept_overlapping_triggers);
    CHECK(!cfg.trigger_requests.configured);
    CHECK(!cfg.analog_monitor.configured);
    CHECK(cfg.register_writes.empty());

    const json base = single_board_config();
    CHECK(load_fails_with(path, base, [](json& c) { c["connection"]["link_type"] = "banana"; },
                          "unknown link_type"));
    json later = base;
    later["connection"]["link_type"] = "eth_v4718";
    CHECK(!link_type_implemented(load_json(path, later).boards[0].connection.link_type));
    json with_base = base;
    with_base["connection"]["use_vme_base_address"] = true;
    CHECK(open_base_address(load_json(path, with_base).boards[0].connection) == 0x32140000u);
}

// No hidden defaults: removing any single key makes the config invalid.
void test_every_key_required(const fs::path& dir) {
    const fs::path path = dir / "missing_key.json";
    json config = full_config();
    config["trigger_requests"] = {{"width_ns", 1000}, {"trg_out", false}};
    config["analog_monitor"] = {{"mode", "majority"}, {"level_volts", nullptr}};
    config["register_writes"] = json::array({{{"address", "0x8000"}, {"value", 0}, {"mask", 64}}});
    for (json& board : config["boards"]) {
        board["trigger_request_channels"] = {0};
    }
    config["boards"][2]["coincidence"] = {
        {"majority", 0},
        {"window_ns", 48},
        {"pairs", json::array({{{"channels", {0}}, {"logic", "even"}}})}};
    CHECK(load_json(path, config).boards.size() == 4);

    int checked = 0;
    const auto check_removal = [&](const std::string& where, const auto& locate) {
        json probe = config;
        json& object = locate(probe);
        std::vector<std::string> keys;
        for (const auto& item : object.items()) {
            keys.push_back(item.key());
        }
        for (const std::string& key : keys) {
            json removed = config;
            locate(removed).erase(key);
            const bool rejected = throws_with([&] { load_json(path, removed); }, "");
            if (!rejected) {
                std::fprintf(stderr, "FAIL key %s in %s is not required\n", key.c_str(),
                             where.c_str());
                ++g_fails;
            }
            ++checked;
        }
    };
    check_removal("the config", [](json& c) -> json& { return c; });
    check_removal("connection", [](json& c) -> json& { return c["connection"]; });
    check_removal("baseline", [](json& c) -> json& { return c["baseline"]; });
    check_removal("trigger", [](json& c) -> json& { return c["trigger"]; });
    check_removal("trigger_requests", [](json& c) -> json& { return c["trigger_requests"]; });
    check_removal("analog_monitor", [](json& c) -> json& { return c["analog_monitor"]; });
    check_removal("register_writes[0]", [](json& c) -> json& { return c["register_writes"][0]; });
    check_removal("board B3", [](json& c) -> json& { return c["boards"][2]; });
    check_removal("B3 coincidence", [](json& c) -> json& { return c["boards"][2]["coincidence"]; });
    check_removal("B3 channel 5", [](json& c) -> json& { return c["boards"][2]["channels"][5]; });
    check_removal("start_signal", [](json& c) -> json& { return c["start_signal"]; });
    CHECK(checked == 22 + 4 + 4 + 3 + 2 + 2 + 3 + 8 + 3 + 7 + 1);

    CHECK(load_fails_with(path, config, [](json& c) { c["boards"][1]["channels"].erase(15); },
                          "board B2: channels must list all 16 channels"));
    CHECK(load_fails_with(path, config,
                          [](json& c) { c["boards"][1]["channels"][15]["index"] = 14; },
                          "board B2: duplicate channel index 14"));
    CHECK(load_fails_with(path, config,
                          [](json& c) { c["boards"][1]["channels"][4]["threshold"] = -1; },
                          "board B2: channel 4: threshold must be >= 0"));
    CHECK(load_fails_with(path, config, [](json& c) { c["baseline"]["typo"] = 1; },
                          "unknown key \"typo\" in baseline"));
    CHECK(load_fails_with(path, config,
                          [](json& c) { c["boards"][0]["channels"][0]["gain"] = 1; },
                          "unknown key \"gain\" in channel"));
}

void test_run_config(const fs::path& dir) {
    const fs::path path = dir / "run_config.json";
    json config = full_config();
    config["trigger_requests"] = {{"width_ns", 1000}, {"trg_out", false}};
    config["register_writes"] =
        json::array({{{"address", "0x8000"}, {"value", "0x0"}, {"mask", "0x40"}}});
    for (json& board : config["boards"]) {
        board["trigger_request_channels"] = {0, 2};
    }
    config["boards"][1]["trigger_request_channels"] = {2};
    config["boards"][1]["register_writes"] =
        json::array({{{"address", "0x1070"}, {"value", 125}, {"mask", "0xFF"}}});
    config["boards"][2]["coincidence"] = {
        {"majority", 0},
        {"window_ns", 48},
        {"pairs", json::array({{{"channels", {0}}, {"logic", "even"}}})}};
    const RunConfig run = load_json(path, config);
    CHECK(run.boards.size() == 4);
    const char* names[] = {"B1", "B2", "B3", "B4"};
    for (std::size_t i = 0; i < run.boards.size(); ++i) {
        const Config& board = run.boards[i];
        CHECK(board.board_name == names[i]);
        CHECK(board.expected_serial == 30165u + i);
        CHECK(board.connection.vme_base_address == 0x32100000u + 0x10000u * i);
        CHECK(open_base_address(board.connection) == board.connection.vme_base_address);
        CHECK(board.clock_source == (i == 0 ? ClockSource::Internal : ClockSource::External));
        CHECK(board.channel_mask == 0x5u);
        CHECK(board.record_length == 2500u);
        CHECK(board.accept_overlapping_triggers);
        CHECK(board.trigger_requests.width_steps == 125u);
        CHECK(board.trigger_requests.channel_mask == (i == 1 ? 0x4u : 0x5u));
        CHECK(board.register_writes.size() == (i == 1 ? 2u : 1u));
        CHECK(board.register_writes[0].address == 0x8000u);
        CHECK(board.coincidence.has_value() == (i == 2));
        CHECK(&select_board(run, names[i]) == &board);
    }
    CHECK(run.boards[1].register_writes.size() == 2u &&
          run.boards[1].register_writes[1].address == 0x1070u);
    CHECK(throws_with([&] { select_board(run, ""); }, "several boards (B1, B2, B3, B4)"));

    const json base = full_config();
    CHECK(load_fails_with(path, base, [](json& c) { c["boards"][1]["name"] = "B1"; },
                          "board name B1 appears twice"));
    CHECK(load_fails_with(path, base, [](json& c) { c["boards"][1]["serial"] = 30165; },
                          "serial 30165 appears twice"));
    CHECK(load_fails_with(path, base,
                          [](json& c) { c["boards"][1]["vme_base_address"] = "0x32100000"; },
                          "appears twice"));
    CHECK(load_fails_with(path, base, [](json& c) { c["boards"][3]["serial"] = 30176; },
                          "protected_serials"));
    CHECK(load_fails_with(path, base, [](json& c) { c["boards"][1]["clock_source"] = "internal"; },
                          "exactly one board with clock_source internal"));
    CHECK(load_fails_with(path, base, [](json& c) { c["boards"][0]["clock_source"] = "external"; },
                          "found 0"));
    CHECK(load_fails_with(path, base,
                          [](json& c) { c["connection"]["use_vme_base_address"] = false; },
                          "use_vme_base_address true"));
    json one = base;
    one["boards"] = json::array({full_board("B2", "0x32110000", 30166, "external", 16)});
    CHECK(load_json(path, one).boards.size() == 1);

    CHECK(load_fails_with(path, base, [](json& c) { c["channels"] = json::array(); },
                          "belongs into each entry"));
    CHECK(load_fails_with(path, base, [](json& c) { c["banana"] = 1; }, "unknown key \"banana\""));
    CHECK(load_fails_with(path, base, [](json& c) { c["dynamic_range"] = "2Vpp"; },
                          "unknown key \"dynamic_range\""));
    CHECK(load_fails_with(path, base,
                          [](json& c) { c["connection"]["vme_base_address"] = "0x0"; },
                          "belongs into each entry"));
    CHECK(load_fails_with(path, base, [](json& c) { c["trigger"]["coincidence"] = nullptr; },
                          "\"coincidence\" in trigger"));
    CHECK(load_fails_with(path, base,
                          [](json& c) {
                              c["trigger_requests"] = {
                                  {"width_ns", 0}, {"trg_out", false}, {"channels", {0}}};
                          },
                          "trigger_request_channels"));
    CHECK(load_fails_with(path, base,
                          [](json& c) { c["boards"][1]["trigger_request_channels"] = {0}; },
                          "board B2: trigger_request_channels must be [] while trigger_requests"));
    CHECK(load_fails_with(path, config,
                          [](json& c) { c["boards"][1]["trigger_request_channels"] = {1}; },
                          "board B2: trigger_request_channels must be enabled channels"));
    CHECK(load_fails_with(path, config,
                          [](json& c) {
                              c["boards"][1]["trigger_request_channels"] = json::array();
                          },
                          "board B2: trigger_request_channels must be a non-empty array"));
    CHECK(load_fails_with(path, base, [](json& c) { c["boards"] = json::array(); },
                          "\"boards\" must be a non-empty array"));
    CHECK(load_fails_with(path, base, [](json& c) { c["boards"][0]["dynamic_range"] = "2Vpp"; },
                          "board B1: unknown key \"dynamic_range\""));
    CHECK(load_fails_with(path, base,
                          [](json& c) { c["boards"][1]["channels"][2]["index"] = 16; },
                          "board B2: channel index must be 0..15"));
    CHECK(load_fails_with(path, base, [](json& c) { c["boards"][0]["clock_source"] = "master"; },
                          "clock_source must be"));
    CHECK(load_fails_with(path, base, [](json& c) { c["accept_overlapping_triggers"] = 1; },
                          "missing boolean \"accept_overlapping_triggers\""));
    CHECK(load_fails_with(path, base, [](json& c) { c["trigger"]["type"] = "rate"; },
                          "rate trigger requires rate_hz > 0"));
    json rate = base;
    rate["trigger"]["type"] = "rate";
    rate["trigger"]["rate_hz"] = 10;
    CHECK(load_json(path, rate).boards[0].rate_hz == 10.0);

    // Random board lists: distinct names, serials and base addresses load in order; copying
    // one of these fields from one board to another is always rejected.
    std::mt19937 generator(20261127u);
    for (int trial = 0; trial < 200; ++trial) {
        const int board_count = std::uniform_int_distribution<int>(1, 8)(generator);
        const int master = std::uniform_int_distribution<int>(0, board_count - 1)(generator);
        std::vector<int> slots(16);
        for (int slot = 0; slot < 16; ++slot) {
            slots[slot] = slot;
        }
        std::shuffle(slots.begin(), slots.end(), generator);
        json random_config = base;
        random_config["boards"] = json::array();
        for (int i = 0; i < board_count; ++i) {
            const uint32_t slot = static_cast<uint32_t>(slots[i]);
            random_config["boards"].push_back(
                full_board("board_" + std::to_string(slot), hex32(0x32000000u + 0x10000u * slot),
                           20000u + 7u * slot, i == master ? "internal" : "external",
                           16 * static_cast<int>(slot)));
        }
        const RunConfig random_run = load_json(path, random_config);
        CHECK(static_cast<int>(random_run.boards.size()) == board_count);
        for (int i = 0; i < board_count; ++i) {
            const json& entry = random_config["boards"][i];
            CHECK(select_board(random_run, entry["name"].get<std::string>()).expected_serial ==
                  entry["serial"].get<uint32_t>());
        }
        if (board_count > 1) {
            const int copy_from = std::uniform_int_distribution<int>(0, board_count - 1)(generator);
            int copy_to = std::uniform_int_distribution<int>(0, board_count - 2)(generator);
            copy_to += copy_to >= copy_from ? 1 : 0;
            const char* fields[] = {"name", "vme_base_address", "serial"};
            const char* field = fields[std::uniform_int_distribution<int>(0, 2)(generator)];
            CHECK(load_fails_with(
                path, random_config,
                [&](json& c) { c["boards"][copy_to][field] = c["boards"][copy_from][field]; },
                "appears twice"));
        }
    }
}

void test_bench_keys(const fs::path& dir) {
    const fs::path path = dir / "bench_keys.json";
    json base = single_board_config();
    base["boards"][0]["channels"] = full_channels(0x7u, 0);
    const auto load_changed = [&](const auto& change) {
        json changed = base;
        change(changed);
        return load_json(path, changed).boards[0];
    };
    const auto with_requests = [](int width_ns, bool trg_out, const json& channels) {
        return [=](json& c) {
            c["trigger_requests"] = {{"width_ns", width_ns}, {"trg_out", trg_out}};
            c["boards"][0]["trigger_request_channels"] = channels;
        };
    };

    const Config tr = load_changed(with_requests(1000, false, {0, 1, 2}));
    CHECK(tr.trigger_requests.configured);
    CHECK(tr.trigger_requests.width_ns == 1000u);
    CHECK(tr.trigger_requests.width_steps == 125u);
    CHECK(tr.trigger_requests.channel_mask == 0x7u);
    CHECK(!tr.trigger_requests.trg_out);

    const Config one = load_changed(with_requests(0, true, {1}));
    CHECK(one.trigger_requests.channel_mask == 0x2u);
    CHECK(one.trigger_requests.width_steps == 0u);
    CHECK(one.trigger_requests.trg_out);

    CHECK(throws_with([&] { load_changed(with_requests(1001, false, {0})); }, "multiple of 8"));
    CHECK(throws_with([&] { load_changed(with_requests(2048, false, {0})); }, "at most 2040"));
    CHECK(load_changed(with_requests(2040, false, {0})).trigger_requests.width_steps == 255u);
    CHECK(throws_with([&] { load_changed(with_requests(1000, false, {5})); }, "enabled channels"));

    CHECK(!load_changed([](json& c) { c["accept_overlapping_triggers"] = false; })
               .accept_overlapping_triggers);

    const Config maj = load_changed(
        [](json& c) { c["analog_monitor"] = {{"mode", "majority"}, {"level_volts", nullptr}}; });
    CHECK(maj.analog_monitor.configured);
    CHECK(maj.analog_monitor.mode == MonitorMode::Majority);
    CHECK(monitor_mode_bits(MonitorMode::Majority) == 0u);
    CHECK(monitor_mode_bits(MonitorMode::Test) == 1u);
    CHECK(monitor_mode_bits(MonitorMode::BufferOccupancy) == 3u);
    CHECK(monitor_mode_bits(MonitorMode::VoltageLevel) == 4u);

    const auto with_monitor = [](const char* mode, const json& level) {
        return [=](json& c) { c["analog_monitor"] = {{"mode", mode}, {"level_volts", level}}; };
    };
    CHECK(load_changed(with_monitor("voltage_level", 0.25)).analog_monitor.level_code == 1024u);
    CHECK(throws_with([&] { load_changed(with_monitor("voltage_level", 2.0)); }, "level_volts"));
    CHECK(throws_with([&] { load_changed(with_monitor("majority", 0.25)); },
                      "level_volts must be null"));
    CHECK(throws_with([&] { load_changed(with_monitor("sawtooth", nullptr)); },
                      "analog_monitor.mode"));

    const Config raw = load_changed([](json& c) {
        c["register_writes"] =
            json::array({{{"address", "0x1070"}, {"value", 125}, {"mask", "0xFFFFFFFF"}},
                         {{"address", 4228}, {"value", "0x4"}, {"mask", "0x4"}}});
    });
    CHECK(raw.register_writes.size() == 2);
    CHECK(raw.register_writes[0].address == 0x1070u);
    CHECK(raw.register_writes[0].value == 125u);
    CHECK(raw.register_writes[0].mask == 0xffffffffu);
    CHECK(raw.register_writes[1].address == 0x1084u);
    CHECK(raw.register_writes[1].mask == 0x4u);
    CHECK(throws_with(
        [&] {
            load_changed([](json& c) {
                c["register_writes"] =
                    json::array({{{"address", "0x1071"}, {"value", 1}, {"mask", 1}}});
            });
        },
        "multiple of 4"));
}

bool has_problem_with(const std::vector<std::string>& problems, const std::string& fragment) {
    return std::any_of(problems.begin(), problems.end(), [&](const std::string& problem) {
        return problem.find(fragment) != std::string::npos;
    });
}

void test_status_check_schedule() {
    CHECK(next_status_check_time(1.0, 1.0, 1.0) == 2.0);
    CHECK(next_status_check_time(1.0, 1.3, 1.0) == 2.0);
    CHECK(next_status_check_time(2.0, 3.5, 1.0) == 4.5);

    // Run of 10 s as in 2c.3 with a file change at 5 s: the check runs once per due time,
    // at 1 s, 2 s, ..., 9 s (and 10 s when the loop gets there before the duration stop).
    double due_s = 1.0;
    int checks = 0;
    for (double run_time_s = 0.0; run_time_s < 10.0; run_time_s += 0.0003) {
        if (run_time_s >= due_s) {
            due_s = next_status_check_time(due_s, run_time_s, 1.0);
            ++checks;
        }
    }
    CHECK(checks == 9 || checks == 10);

    std::mt19937 generator(20261127u);
    std::uniform_real_distribution<double> any_time(0.0, 1e5);
    std::uniform_real_distribution<double> any_delay(0.0, 5.0);
    for (int trial = 0; trial < 5000; ++trial) {
        const double due = any_time(generator);
        const double checked = due + any_delay(generator);
        const double next = next_status_check_time(due, checked, 1.0);
        CHECK(next > checked);
        CHECK(next <= checked + 1.0);
        CHECK(checked - due >= 1.0 || next == due + 1.0);
    }
}

void test_channel_map_and_run_info(const fs::path& dir) {
    const fs::path path = dir / "channel_map.json";
    const json base = full_config();
    const RunConfig run = load_json(path, base);
    CHECK(run.channel_map.size() == 3);
    CHECK(run.boards[3].channels[15].global_channel == 63);
    CHECK(run.boards[3].channels[15].detector == "tpc");

    json mixed = base;
    mixed["boards"][3]["channels"][14]["global_channel"] = 100;
    mixed["boards"][3]["channels"][15]["global_channel"] = 215;
    const RunConfig mixed_run = load_json(path, mixed);
    CHECK(mixed_run.boards[3].channels[14].detector == "external");
    CHECK(mixed_run.boards[3].channels[15].detector == "aqmon");

    CHECK(load_fails_with(path, base,
                          [](json& c) { c["boards"][1]["channels"][2]["global_channel"] = 5; },
                          "global_channel 5 is used by B1 channel 5 and B2 channel 2"));
    CHECK(load_fails_with(path, base,
                          [](json& c) { c["boards"][0]["channels"][0]["global_channel"] = 300; },
                          "global_channel 300 is in no range of channel_map"));
    CHECK(load_fails_with(path, base,
                          [](json& c) { c["boards"][0]["channels"][0]["global_channel"] = -1; },
                          "global_channel must be 0..32767"));
    CHECK(load_fails_with(path, base, [](json& c) { c["channel_map"]["aqmon"] = {150, 250}; },
                          "overlap"));
    CHECK(load_fails_with(path, base, [](json& c) { c["channel_map"]["aqmon"] = {250, 200}; },
                          "first <= last"));
    CHECK(load_fails_with(path, base, [](json& c) { c["channel_map"]["aqmon"] = 200; },
                          "channel_map.aqmon must be [first, last]"));
    CHECK(load_fails_with(path, base, [](json& c) { c["channel_map"] = json::object(); },
                          "channel_map must be an object"));
    CHECK(load_fails_with(path, base, [](json& c) { c["tags"] = {"bench,test"}; },
                          "contains a comma"));
    CHECK(load_fails_with(path, base, [](json& c) { c["tags"] = {""}; },
                          "tags entries must be non-empty strings"));
    CHECK(load_fails_with(path, base, [](json& c) { c["comments"] = "one comment"; },
                          "comments must be a list of strings"));
    CHECK(load_fails_with(path, base, [](json& c) { c["run_mode"] = "bad mode"; },
                          "run_mode must be"));
    CHECK(load_fails_with(path, base, [](json& c) { c["chunk_duration_s"] = 0; },
                          "chunk_duration_s must be > 0"));
    CHECK(load_fails_with(path, base, [](json& c) { c["chunk_max_mb"] = 0.5; },
                          "chunk_max_mb must be >= 1"));
    CHECK(run.boards[2].start_bridge_output == 3);
    json software_start = single_board_config();
    software_start["start_signal"] = nullptr;
    CHECK(!load_json(path, software_start).boards[0].start_bridge_output);
    CHECK(load_fails_with(path, base, [](json& c) { c["start_signal"] = nullptr; },
                          "several boards need start_signal"));
    CHECK(load_fails_with(path, base, [](json& c) { c["start_signal"]["bridge_output"] = 4; },
                          "start_signal.bridge_output must be 0..3"));
    CHECK(load_fails_with(path, base, [](json& c) { c["start_signal"] = 3; },
                          "start_signal must be null"));
    CHECK(load_fails_with(path, base, [](json& c) { c["start_signal"]["level"] = "nim"; },
                          "unknown key \"level\" in start_signal"));
    json empty_lists = base;
    empty_lists["tags"] = json::array();
    empty_lists["comments"] = json::array();
    CHECK(load_json(path, empty_lists).boards[0].tags.empty());

    // Random channel maps: detector_of agrees with a direct search over all numbers.
    std::mt19937 generator(20261127u);
    for (int trial = 0; trial < 300; ++trial) {
        std::vector<DetectorRange> ranges;
        int next_free = std::uniform_int_distribution<int>(0, 50)(generator);
        const int range_count = std::uniform_int_distribution<int>(1, 5)(generator);
        for (int i = 0; i < range_count; ++i) {
            const int width = std::uniform_int_distribution<int>(1, 120)(generator);
            ranges.push_back({"d" + std::to_string(i), next_free, next_free + width - 1});
            next_free += width + std::uniform_int_distribution<int>(0, 30)(generator);
        }
        std::shuffle(ranges.begin(), ranges.end(), generator);
        for (int channel = 0; channel < next_free + 10; ++channel) {
            std::optional<std::string> expected;
            for (const DetectorRange& range : ranges) {
                if (range.first <= channel && channel <= range.last) {
                    expected = range.detector;
                }
            }
            CHECK(detector_of(ranges, channel) == expected);
        }
    }
}

void test_chunk_limits() {
    const ChunkLimits limits = chunk_limits(5.0, 500.0);
    CHECK(limits.duration_ns == 5000000000LL && limits.max_bytes == 500000000u);
    CHECK(!is_chunk_full(limits, 0, 9000000000LL, 0, 1000));
    CHECK(!is_chunk_full(limits, 0, 4999999999LL, 1000, 1000));
    CHECK(is_chunk_full(limits, 0, 5000000000LL, 1000, 1000));
    CHECK(!is_chunk_full(limits, 0, 1, 499999000u, 1000));
    CHECK(is_chunk_full(limits, 0, 1, 499999001u, 1000));
    CHECK(!is_chunk_full(limits, 0, 1, 0, 900000000u));

    std::mt19937 generator(20261127u);
    std::uniform_int_distribution<int64_t> any_offset(0, 10000000000LL);
    std::uniform_int_distribution<uint64_t> any_bytes(0, 1000000000u);
    for (int trial = 0; trial < 5000; ++trial) {
        const int64_t first = any_offset(generator);
        const int64_t start = first + any_offset(generator);
        const uint64_t chunk_bytes = any_bytes(generator);
        const uint64_t event_bytes = any_bytes(generator) / 100u;
        const bool expected = chunk_bytes > 0u && (start - first >= limits.duration_ns ||
                                                   chunk_bytes + event_bytes > limits.max_bytes);
        CHECK(is_chunk_full(limits, first, start, chunk_bytes, event_bytes) == expected);
    }
}

ChannelWaveform make_waveform(uint16_t board, int16_t channel, int64_t time_ns,
                              uint32_t sample_count, uint32_t counter) {
    ChannelWaveform waveform;
    waveform.board_index = board;
    waveform.global_channel = channel;
    waveform.board_channel = static_cast<uint16_t>(channel % 16);
    waveform.event_counter = counter;
    waveform.trigger_time_ticks = static_cast<uint64_t>(time_ns / 8);
    waveform.time_ns = time_ns;
    for (uint32_t index = 0; index < sample_count; ++index) {
        waveform.samples.push_back(static_cast<int16_t>(channel * 100 + index));
    }
    return waveform;
}

bool same_waveform(const ChannelWaveform& left, const ChannelWaveform& right) {
    return left.board_index == right.board_index && left.global_channel == right.global_channel &&
           left.board_channel == right.board_channel &&
           left.event_counter == right.event_counter &&
           left.trigger_time_ticks == right.trigger_time_ticks &&
           left.time_ns == right.time_ns && left.n_events == right.n_events &&
           left.samples == right.samples;
}

void test_icx3(const fs::path& dir) {
    ChannelWaveform waveform = make_waveform(3, 215, 1795779707385123456LL, 5, 42);
    waveform.samples = {-8192, -1, 0, 1, 16383};
    waveform.n_events = 2;
    const std::string bytes = encode_icx3(waveform);
    CHECK(bytes.size() == 40u + 10u && icx3_bytes(waveform) == bytes.size());
    CHECK(bytes.compare(0, 4, "ICX3") == 0);
    CHECK(static_cast<uint8_t>(bytes[4]) == 40u && bytes[5] == 0);
    CHECK(static_cast<uint8_t>(bytes[8]) == 215u);
    CHECK(static_cast<uint8_t>(bytes[32]) == 5u && static_cast<uint8_t>(bytes[36]) == 2u);
    const std::vector<ChannelWaveform> back = decode_icx3(bytes);
    CHECK(back.size() == 1u && same_waveform(back[0], waveform));
    CHECK(waveform_end_ns(waveform) == waveform.time_ns + 10);

    CHECK(throws_with([&] { decode_icx3(bytes.substr(0, 39)); }, "truncated ICX3 header"));
    CHECK(throws_with([&] { decode_icx3(bytes.substr(0, 49)); }, "truncated ICX3 samples"));
    CHECK(throws_with([&] { decode_icx3("ICX2" + bytes.substr(4)); }, "no ICX3 magic"));
    std::string longer_header = bytes.substr(0, 40) + "abcd" + bytes.substr(40);
    longer_header[4] = 44;
    CHECK(decode_icx3(longer_header).size() == 1u && decode_icx3(longer_header)[0].samples ==
                                                         waveform.samples);
    ChannelWaveform empty = waveform;
    empty.samples.clear();
    CHECK(throws_with([&] { encode_icx3(empty); }, "needs 1..2^32-1 samples"));

    std::mt19937 generator(20261127u);
    std::uniform_int_distribution<int> any_sample(-32768, 32767);
    std::vector<ChannelWaveform> written;
    std::string file_bytes;
    for (int trial = 0; trial < 300; ++trial) {
        ChannelWaveform random_waveform = make_waveform(
            static_cast<uint16_t>(generator() % 8u), static_cast<int16_t>(generator() % 32768u),
            static_cast<int64_t>(generator()) * 1000003LL, 1u + generator() % 300u, generator());
        random_waveform.n_events = 1u + generator() % 4u;
        for (int16_t& sample : random_waveform.samples) {
            sample = static_cast<int16_t>(any_sample(generator));
        }
        file_bytes += encode_icx3(random_waveform);
        written.push_back(random_waveform);
    }
    const std::vector<ChannelWaveform> decoded = decode_icx3(file_bytes);
    CHECK(decoded.size() == written.size());
    for (std::size_t index = 0; index < decoded.size() && index < written.size(); ++index) {
        CHECK(same_waveform(decoded[index], written[index]));
    }

    const fs::path run = dir / "icx3-run";
    fs::remove_all(run);
    fs::create_directories(run);
    {
        Icx3ChunkWriter writer(run);
        writer.write(written[0], false);
        writer.write(written[1], false);
        CHECK(fs::exists(run / "wf_00000.bin.tmp") && !fs::exists(run / "wf_00000.bin"));
        writer.write(written[2], true);
        CHECK(fs::exists(run / "wf_00000.bin") && !fs::exists(run / "wf_00000.bin.tmp"));
        CHECK(fs::exists(run / "wf_00001.bin.tmp"));
        CHECK(writer.waveforms_written() == 3u && writer.filenames().size() == 2u);
    }
    CHECK(fs::exists(run / "wf_00001.bin") && !fs::exists(run / "wf_00001.bin.tmp"));
    const std::vector<ChannelWaveform> first_file = read_icx3_file(run / "wf_00000.bin");
    CHECK(first_file.size() == 2u && same_waveform(first_file[1], written[1]));
    CHECK(read_icx3_file(run / "wf_00001.bin").size() == 1u);
}

BoardEvent make_event(uint32_t counter, int64_t start_ns, uint32_t sample_count,
                      const std::vector<int16_t>& global_channels) {
    BoardEvent event;
    event.event_counter = counter;
    event.trigger_time_ticks = static_cast<uint64_t>(start_ns / 8);
    event.start_ns = start_ns;
    for (const int16_t channel : global_channels) {
        ChannelSamples samples;
        samples.board_channel = static_cast<uint16_t>(channel % 16);
        samples.global_channel = channel;
        for (uint32_t index = 0; index < sample_count; ++index) {
            samples.samples.push_back(static_cast<int16_t>((counter % 1000u) * 10u + index % 10u));
        }
        event.channels.push_back(samples);
    }
    return event;
}

bool is_time_ordered(const std::vector<ChannelWaveform>& waveforms) {
    for (std::size_t index = 1; index < waveforms.size(); ++index) {
        const ChannelWaveform& previous = waveforms[index - 1];
        const ChannelWaveform& current = waveforms[index];
        if (current.time_ns < previous.time_ns ||
            (current.time_ns == previous.time_ns &&
             current.global_channel <= previous.global_channel)) {
            return false;
        }
    }
    return true;
}

void test_waveform_merger() {
    // One board, two separate events: nothing is released before the board is read past them.
    {
        WaveformMerger merger(1);
        merger.add_event(0, make_event(0, 1000, 100, {0, 1}));
        merger.add_event(0, make_event(1, 5000, 100, {0, 1}));
        const std::vector<ChannelWaveform> first = merger.take_ready();
        CHECK(first.size() == 2u && first[0].global_channel == 0 && first[1].global_channel == 1);
        CHECK(first.size() == 2u && first[0].time_ns == 1000 && first[0].samples.size() == 100u);
        CHECK(merger.take_ready().empty());
        merger.mark_read_until(0, 5201);
        const std::vector<ChannelWaveform> second = merger.take_ready();
        CHECK(second.size() == 2u && second[0].time_ns == 5000);
        CHECK(merger.waveforms_held() == 0u);
    }
    // Overlapping trigger: the short event starts where the full one ends and is joined.
    {
        WaveformMerger merger(1);
        merger.add_event(0, make_event(7, 1000, 2500, {3}));
        merger.add_event(0, make_event(8, 6000, 1000, {3}));
        merger.mark_read_until(0, 8000);
        CHECK(merger.take_ready().empty());
        merger.mark_read_until(0, 8001);
        const std::vector<ChannelWaveform> joined = merger.take_ready();
        CHECK(joined.size() == 1u);
        if (joined.size() == 1u) {
            CHECK(joined[0].samples.size() == 3500u && joined[0].n_events == 2u);
            CHECK(joined[0].event_counter == 7u && joined[0].time_ns == 1000);
            CHECK(joined[0].samples.size() > 2500u &&
                  joined[0].samples[2500] == static_cast<int16_t>(80));
        }
        CHECK(merger.events_added() == 2u && merger.events_joined() == 1u);
    }
    // A gap of one sample is not joined.
    {
        WaveformMerger merger(1);
        merger.add_event(0, make_event(0, 1000, 10, {0}));
        merger.add_event(0, make_event(1, 1022, 10, {0}));
        const std::vector<ChannelWaveform> all = merger.take_all();
        CHECK(all.size() == 2u && all[0].n_events == 1u && all[1].n_events == 1u);
    }
    // Two boards: a lagging board holds back the other board's later waveforms.
    {
        WaveformMerger merger(2);
        merger.add_event(0, make_event(0, 1000, 10, {0}));
        merger.add_event(0, make_event(1, 9000, 10, {0}));
        merger.mark_read_until(0, 20000);
        CHECK(merger.take_ready().empty());
        merger.add_event(1, make_event(0, 1004, 10, {16}));
        merger.mark_read_until(1, 3000);
        const std::vector<ChannelWaveform> ready = merger.take_ready();
        CHECK(ready.size() == 2u && ready[0].global_channel == 0 && ready[1].global_channel == 16);
        merger.mark_read_until(1, 20000);
        const std::vector<ChannelWaveform> rest = merger.take_ready();
        CHECK(rest.size() == 1u && rest[0].time_ns == 9000);
    }
    // Same start time on two boards: ordered by global channel.
    {
        WaveformMerger merger(2);
        merger.add_event(1, make_event(0, 1000, 10, {20, 21}));
        merger.add_event(0, make_event(0, 1000, 10, {2, 3}));
        const std::vector<ChannelWaveform> all = merger.take_all();
        CHECK(all.size() == 4u && is_time_ordered(all) && all[0].global_channel == 2);
    }
    {
        WaveformMerger merger(1);
        merger.add_event(0, make_event(0, 5000, 10, {0}));
        CHECK(throws_with([&] { merger.add_event(0, make_event(1, 4000, 10, {0})); },
                          "starts before the previous event"));
        CHECK(throws_with([&] { merger.add_event(0, BoardEvent{}); }, "event without channels"));
        CHECK(throws_with([] { WaveformMerger none(0); }, "at least one board"));
    }

    // Random runs: boards with gaps and chains of overlapping events, read in random polls.
    // The released stream must be sorted and equal to the events joined offline.
    std::mt19937 generator(20261127u);
    for (int trial = 0; trial < 300; ++trial) {
        const int board_count = 1 + static_cast<int>(generator() % 5u);
        std::vector<std::vector<BoardEvent>> events(static_cast<std::size_t>(board_count));
        std::vector<ChannelWaveform> expected;
        int64_t run_end_ns = 0;
        for (int board = 0; board < board_count; ++board) {
            const int16_t first_channel = static_cast<int16_t>(16 * board);
            const std::vector<int16_t> channels = {first_channel,
                                                   static_cast<int16_t>(first_channel + 5)};
            int64_t start_ns = 1000 + static_cast<int64_t>(generator() % 5000u);
            uint32_t counter = 0;
            const int event_count = static_cast<int>(generator() % 40u);
            std::vector<ChannelWaveform> open;
            for (int index = 0; index < event_count; ++index) {
                const bool is_overlap = index > 0 && generator() % 3u == 0u;
                const uint32_t sample_count = is_overlap ? 1u + generator() % 50u : 100u;
                if (!is_overlap && index > 0) {
                    start_ns += 2 + 2 * static_cast<int64_t>(generator() % 2000u);
                }
                const BoardEvent event = make_event(counter, start_ns, sample_count, channels);
                if (is_overlap) {
                    for (std::size_t channel = 0; channel < open.size(); ++channel) {
                        open[channel].samples.insert(open[channel].samples.end(),
                                                     event.channels[channel].samples.begin(),
                                                     event.channels[channel].samples.end());
                        ++open[channel].n_events;
                    }
                } else {
                    expected.insert(expected.end(), open.begin(), open.end());
                    open.clear();
                    for (const ChannelSamples& samples : event.channels) {
                        ChannelWaveform waveform;
                        waveform.board_index = static_cast<uint16_t>(board);
                        waveform.global_channel = samples.global_channel;
                        waveform.board_channel = samples.board_channel;
                        waveform.event_counter = counter;
                        waveform.trigger_time_ticks = event.trigger_time_ticks;
                        waveform.time_ns = start_ns;
                        waveform.samples = samples.samples;
                        open.push_back(waveform);
                    }
                }
                events[static_cast<std::size_t>(board)].push_back(event);
                start_ns = event_end_ns(event);
                run_end_ns = std::max(run_end_ns, start_ns);
                ++counter;
            }
            expected.insert(expected.end(), open.begin(), open.end());
        }
        std::sort(expected.begin(), expected.end(), [](const auto& left, const auto& right) {
            return left.time_ns != right.time_ns ? left.time_ns < right.time_ns
                                                 : left.global_channel < right.global_channel;
        });

        WaveformMerger merger(board_count);
        std::vector<std::size_t> next(static_cast<std::size_t>(board_count), 0u);
        std::vector<ChannelWaveform> released;
        for (int64_t poll_ns = 0; poll_ns <= run_end_ns + 20000;
             poll_ns += 1 + static_cast<int64_t>(generator() % 20000u)) {
            for (int board = 0; board < board_count; ++board) {
                if (generator() % 4u == 0u) {
                    continue;
                }
                const auto& board_events = events[static_cast<std::size_t>(board)];
                std::size_t& position = next[static_cast<std::size_t>(board)];
                while (position < board_events.size() &&
                       board_events[position].start_ns < poll_ns) {
                    merger.add_event(board, board_events[position]);
                    ++position;
                }
                merger.mark_read_until(board, poll_ns);
            }
            const std::vector<ChannelWaveform> ready = merger.take_ready();
            released.insert(released.end(), ready.begin(), ready.end());
        }
        for (int board = 0; board < board_count; ++board) {
            const auto& board_events = events[static_cast<std::size_t>(board)];
            for (std::size_t position = next[static_cast<std::size_t>(board)];
                 position < board_events.size(); ++position) {
                merger.add_event(board, board_events[position]);
            }
        }
        const std::vector<ChannelWaveform> rest = merger.take_all();
        released.insert(released.end(), rest.begin(), rest.end());
        CHECK(is_time_ordered(released));
        CHECK(released.size() == expected.size());
        bool is_equal = released.size() == expected.size();
        for (std::size_t index = 0; is_equal && index < released.size(); ++index) {
            is_equal = same_waveform(released[index], expected[index]);
        }
        CHECK(is_equal);
    }
}

void test_chunk_cutter() {
    const ChunkLimits limits = chunk_limits(1e-6, 500.0);  // 1000 ns per chunk
    // Overlapping waveforms of two channels: no boundary until a gap of all channels.
    {
        ChunkCutter cutter(0, 100, limits, 2);
        CHECK(cutter.add(make_waveform(0, 0, 200, 100, 0)));
        CHECK(!cutter.add(make_waveform(1, 16, 300, 1000, 0)));
        CHECK(!cutter.add(make_waveform(0, 0, 1500, 100, 1)));
        CHECK(cutter.add(make_waveform(0, 0, 2300, 100, 2)));
        CHECK(cutter.close(5000) == 5000);
        const auto& chunks = cutter.chunks();
        CHECK(chunks.size() == 2u);
        CHECK(chunks[0].start_ns == 100 && *chunks[0].end_ns == 2300);
        CHECK(chunks[1].start_ns == 2300 && *chunks[1].end_ns == 5000);
        CHECK(chunks[0].n_waveforms == 3u && chunks[0].last_waveform_end_ns == 2300);
        CHECK(chunks[0].first_event_counter[0] == 0u && chunks[0].last_event_counter[0] == 1u);
        CHECK(chunks[0].first_event_counter[1] == 0u && !chunks[1].first_event_counter[1]);
    }
    // Joined waveforms count all their events; close_at_last_waveform ignores the stop time.
    {
        ChunkCutter cutter(0, 0, limits, 1);
        ChannelWaveform joined = make_waveform(0, 0, 50, 300, 10);
        joined.n_events = 3;
        cutter.add(joined);
        CHECK(cutter.chunks()[0].last_event_counter[0] == 12u);
        CHECK(cutter.close_at_last_waveform(99999) == 650);
        ChunkCutter empty(0, 0, limits, 1);
        CHECK(empty.close_at_last_waveform(7) == 7 && empty.chunks().empty());
    }
    // The first chunk never starts before the run start.
    {
        ChunkCutter cutter(1000, 1005, limits, 1);
        cutter.add(make_waveform(0, 0, 400, 10, 0));
        CHECK(cutter.chunks()[0].start_ns == 1000);
    }

    // Random streams: chunks without gaps, every waveform inside its chunk, boundaries only
    // in gaps of all channels, and no chunk is cut later than needed by more than one gap.
    std::mt19937 generator(20261127u);
    for (int trial = 0; trial < 300; ++trial) {
        const ChunkLimits random_limits =
            chunk_limits(1e-6 * (1 + generator() % 20u), 0.001 * (1 + generator() % 50u));
        std::vector<ChannelWaveform> stream;
        int64_t time_ns = 10000;
        for (int index = 0; index < 400; ++index) {
            time_ns += 2 * static_cast<int64_t>(generator() % 400u);
            stream.push_back(make_waveform(static_cast<uint16_t>(generator() % 3u),
                                           static_cast<int16_t>(index % 7), time_ns,
                                           1u + generator() % 300u, static_cast<uint32_t>(index)));
        }
        ChunkCutter cutter(0, 10000, random_limits, 3);
        std::vector<int> chunk_of;
        int current = -1;
        for (const ChannelWaveform& waveform : stream) {
            if (cutter.add(waveform)) {
                ++current;
            }
            chunk_of.push_back(current);
        }
        cutter.close(time_ns + 1000);
        const auto& chunks = cutter.chunks();
        CHECK(static_cast<int>(chunks.size()) == current + 1);
        uint64_t total = 0;
        for (std::size_t index = 0; index < chunks.size(); ++index) {
            total += chunks[index].n_waveforms;
            CHECK(chunks[index].end_ns.has_value());
            if (index + 1 < chunks.size()) {
                CHECK(*chunks[index].end_ns == chunks[index + 1].start_ns);
            }
        }
        CHECK(total == stream.size());
        for (std::size_t index = 0; index < stream.size(); ++index) {
            const ChunkRecord& chunk = chunks[static_cast<std::size_t>(chunk_of[index])];
            CHECK(stream[index].time_ns >= chunk.start_ns);
            CHECK(waveform_end_ns(stream[index]) <= *chunk.end_ns);
        }
    }
}

void test_bridge_registers() {
    // Defaults from UM8305: 0x09 = OUT0 DSn, OUT1 AS, OUT2 DTK (0x0210); 0x0A = OUT3 BERR (0x3).
    CHECK(bridge_mux_register(0) == 0x09u && bridge_mux_register(2) == 0x09u);
    CHECK(bridge_mux_register(3) == 0x0Au);
    CHECK(bridge_output_function(0x0210u, 0) == 0x0u && bridge_output_function(0x0210u, 1) == 0x1u);
    CHECK(bridge_output_function(0x0210u, 2) == 0x2u && bridge_output_function(0x3u, 3) == 0x3u);
    CHECK(with_bridge_output_function(0x0210u, 1, 0x9u) == 0x0290u);
    CHECK(with_bridge_output_function(0x0210u, 2, 0x9u) == 0x0910u);
    CHECK(with_bridge_output_function(0x3u, 3, 0x9u) == 0x9u);
    CHECK(with_bridge_output_level(0x0u, 3, true) == 0x8u);
    CHECK(with_bridge_output_level(0xFu, 3, false) == 0x7u);
    CHECK(bridge_output_function_name(0x0u) == "data strobe (DSn)");
    CHECK(bridge_output_function_name(0x9u) == "register set status");
    CHECK(throws_with([] { bridge_mux_register(4); }, "output must be 0..3"));
    CHECK(throws_with([] { with_bridge_output_function(0u, 0, 0x10u); }, "4 bits"));
    // NIM/TTL: software selection (bit 6) uses bit 7; hardware selection uses the dip switch.
    CHECK(are_bridge_ios_nim(0x4Cu, 0x0u));
    CHECK(!are_bridge_ios_nim(0xCCu, 0x0u));
    CHECK(are_bridge_ios_nim(0x0Cu, 0x0u));
    CHECK(!are_bridge_ios_nim(0x0Cu, 0x2000u));
    // DAQ PC value 2026-12-01: 0x8F (dip switch, TTL) -> software NIM 0x4F.
    CHECK(with_bridge_io_level(0x8Fu, true) == 0x4Fu);
    CHECK(are_bridge_ios_nim(with_bridge_io_level(0x8Fu, true), 0x2802u));
    CHECK(with_bridge_io_level(0x4Fu, false) == 0xCFu);
    CHECK(!are_bridge_ios_nim(with_bridge_io_level(0x4Fu, false), 0x0u));

    // Random register values: changing one output never changes the bits of another.
    std::mt19937 generator(20261127u);
    for (int trial = 0; trial < 5000; ++trial) {
        const uint32_t mux = generator() & 0xFFFFu;
        const uint32_t status_set = generator() & 0xFFFFu;
        const int output = static_cast<int>(generator() % 4u);
        const uint32_t function = generator() % 16u;
        const bool is_high = (generator() & 1u) != 0u;
        const uint32_t new_mux = with_bridge_output_function(mux, output, function);
        CHECK(bridge_output_function(new_mux, output) == function);
        for (int other = 0; other < 3; ++other) {
            if (bridge_mux_register(other) == bridge_mux_register(output) && other != output) {
                CHECK(bridge_output_function(new_mux, other) == bridge_output_function(mux, other));
            }
        }
        const uint32_t untouched_mask = output == 3 ? ~0xFu : ~(0xFu << (4 * output));
        CHECK((new_mux & untouched_mask) == (mux & untouched_mask));
        const uint32_t new_set = with_bridge_output_level(status_set, output, is_high);
        CHECK(((new_set >> output) & 1u) == (is_high ? 1u : 0u));
        CHECK((new_set & ~(1u << output)) == (status_set & ~(1u << output)));
        const bool is_nim = (generator() & 1u) != 0u;
        const uint32_t status = generator() & 0xFFFFu;
        const uint32_t new_level = with_bridge_io_level(mux, is_nim);
        CHECK(are_bridge_ios_nim(new_level, status) == is_nim);
        CHECK((new_level & ~0xC0u) == (mux & ~0xC0u));
    }
}

void test_duration_option(const fs::path& dir) {
    CHECK(parse_duration_option("10") == 10.0);
    CHECK(parse_duration_option("2.5") == 2.5);
    CHECK(parse_duration_option("1e3") == 1000.0);
    for (const std::string bad : {"", "0", "-1", "10s", "ten", "nan", "inf", " 10", "1e999"}) {
        CHECK(throws_with([&] { parse_duration_option(bad); }, "--duration must be"));
    }

    const RunConfig run = load_json(dir / "duration_fixture.json", single_board_config());
    const Config& from_file = select_board(run, "B1");
    CHECK(from_file.duration_s == 0.0 && !from_file.duration_s_from_command_line);
    const Config unchanged = with_duration_option(from_file, std::nullopt);
    CHECK(unchanged.duration_s == 0.0 && !unchanged.duration_s_from_command_line);
    const Config ten_seconds = with_duration_option(from_file, 10.0);
    CHECK(ten_seconds.duration_s == 10.0 && ten_seconds.duration_s_from_command_line == 10.0);
    CHECK(ten_seconds.record_length == from_file.record_length);
    CHECK(ten_seconds.board_name == from_file.board_name);

    std::mt19937 generator(20261127u);
    std::uniform_real_distribution<double> any_seconds(1e-3, 1e6);
    for (int trial = 0; trial < 1000; ++trial) {
        const double seconds = any_seconds(generator);
        char text[64];
        std::snprintf(text, sizeof(text), "%.17g", seconds);
        CHECK(parse_duration_option(text) == seconds);
        CHECK(throws_with([&] { parse_duration_option("-" + std::string(text)); },
                          "--duration must be"));
        CHECK(with_duration_option(from_file, seconds).duration_s == seconds);
    }
}

void test_board_status() {
    // Values read on the bench in step 2b.
    const AcquisitionStatus master = decode_acquisition_status(0x180u);
    CHECK(!master.is_clock_external && master.is_pll_lock_kept && master.is_board_ready);
    CHECK(!master.is_running && !master.are_channels_shut_down);
    CHECK(!master.is_s_in_high);
    const AcquisitionStatus s_in_high = decode_acquisition_status(0x8184u);
    CHECK(s_in_high.is_s_in_high && s_in_high.is_running && s_in_high.is_board_ready);
    CHECK(status_problems(master, {ClockSource::Internal, true, false}).empty());
    const std::vector<std::string> master_as_slave =
        status_problems(master, {ClockSource::External, false, false});
    CHECK(master_as_slave.size() == 1 &&
          has_problem_with(master_as_slave, "clock source is internal"));

    const AcquisitionStatus slave = decode_acquisition_status(0x1A0u);
    CHECK(slave.is_clock_external && slave.is_pll_lock_kept && slave.is_board_ready);
    CHECK(status_problems(slave, {ClockSource::External, true, false}).empty());

    const AcquisitionStatus b3 = decode_acquisition_status(0x801A0u);
    CHECK(b3.are_channels_shut_down && b3.overheated_mezzanines == 0u);
    const std::vector<std::string> b3_problems =
        status_problems(b3, {ClockSource::External, false, false});
    CHECK(b3_problems.size() == 1 && has_problem_with(b3_problems, "shutdown"));

    const AcquisitionStatus hot = decode_acquisition_status(0xA801A4u);
    CHECK(hot.is_running && hot.overheated_mezzanines == 0xAu);
    CHECK(overheated_channels_text(hot.overheated_mezzanines) == "channels 4-7, 12-15");
    CHECK(has_problem_with(status_problems(hot, {ClockSource::External, false, true}),
                           "over-temperature on channels 4-7, 12-15"));
    CHECK(has_problem_with(status_problems(decode_acquisition_status(0x120u),
                                           {ClockSource::External, false, false}),
                           "PLL lost its lock"));
    CHECK(has_problem_with(status_problems(decode_acquisition_status(0xA0u),
                                           {ClockSource::External, true, false}),
                           "not ready"));
    CHECK(has_problem_with(status_problems(decode_acquisition_status(0x1A0u),
                                           {ClockSource::External, false, true}),
                           "stopped its acquisition"));
    CHECK(status_problems(decode_acquisition_status(0x1A4u), {ClockSource::External, true, true})
              .empty());

    const BoardFailureStatus failure = decode_board_failure_status(0x70u);
    CHECK(failure.has_pll_lock_loss && failure.has_temperature_failure &&
          failure.has_adc_power_down);
    CHECK(failure_problems(failure).size() == 3);
    CHECK(!decode_board_failure_status(0x0u).has_temperature_failure);
    CHECK(failure_problems(decode_board_failure_status(0x0u)).empty());

    // B1 and B3 after shutting themselves down, 2c.3 (0x8104=0x80180 / 0x801A0, 0x8178=0x40),
    // against B2 running (0x1A0, 0x0).
    const BoardFailureStatus adcs_off = decode_board_failure_status(0x40u);
    CHECK(adcs_off.has_adc_power_down && !adcs_off.has_temperature_failure &&
          !adcs_off.has_pll_lock_loss);
    const std::vector<std::string> b1_problems = health_problems(
        decode_acquisition_status(0x80180u), adcs_off, {ClockSource::Internal, false, false});
    CHECK(b1_problems.size() == 2 && has_problem_with(b1_problems, "shutdown") &&
          has_problem_with(b1_problems, "latched") &&
          has_problem_with(b1_problems, "ADCs are powered down"));
    CHECK(health_problems(decode_acquisition_status(0x801A0u), adcs_off,
                          {ClockSource::External, false, false})
              .size() == 2);
    CHECK(health_problems(decode_acquisition_status(0x1A0u), decode_board_failure_status(0x0u),
                          {ClockSource::External, true, false})
              .empty());

    CHECK(decode_adc_temperature(0x2Du) == 45);
    CHECK(decode_adc_temperature(0xC0u) == -64);
    CHECK(decode_adc_temperature(0x7Fu) == 127);
    CHECK(decode_adc_temperature(0xFFFFFF2Du) == 45);

    const std::vector<uint32_t> protected_serials = {30176};
    CHECK(!identity_problem({"B1", 30165, "04.29", "00.05"}, 30165, protected_serials));
    const auto wrong = identity_problem({"B2", 30167, "04.29", "00.05"}, 30166, protected_serials);
    CHECK(wrong && wrong->find("reports serial 30167, the config expects 30166") !=
                       std::string::npos);
    const auto other_team =
        identity_problem({"B4", 30176, "04.29", "00.05"}, 30176, protected_serials);
    CHECK(other_team && other_team->find("protected_serials") != std::string::npos);

    std::vector<BoardIdentity> boards = {{"B1", 30165, "04.29 - Build 8716", "00.05 - Build 9130"},
                                         {"B2", 30166, "04.29 - Build 8716", "00.05 - Build 9130"}};
    CHECK(!firmware_mismatch(boards));
    CHECK(!firmware_mismatch({}));
    boards.push_back({"B3", 30167, "04.29 - Build 8716", "00.05 - Build 9000"});
    const auto mismatch = firmware_mismatch(boards);
    CHECK(mismatch && mismatch->find("B3") != std::string::npos);

    // Random register values: every decoded flag equals its bit, and each problem appears
    // exactly when its condition holds.
    std::mt19937 generator(20261127u);
    std::uniform_int_distribution<uint32_t> any_value;
    for (int trial = 0; trial < 5000; ++trial) {
        const uint32_t raw = any_value(generator);
        const AcquisitionStatus status = decode_acquisition_status(raw);
        CHECK(status.raw == raw);
        CHECK(status.is_running == (((raw >> 2) & 1u) != 0u));
        CHECK(status.is_memory_full == (((raw >> 4) & 1u) != 0u));
        CHECK(status.is_clock_external == (((raw >> 5) & 1u) != 0u));
        CHECK(status.is_pll_lock_kept == (((raw >> 7) & 1u) != 0u));
        CHECK(status.is_board_ready == (((raw >> 8) & 1u) != 0u));
        CHECK(status.are_channels_shut_down == (((raw >> 19) & 1u) != 0u));
        CHECK(status.overheated_mezzanines == ((raw >> 20) & 0xfu));
        const StatusExpectation expectation{
            (trial % 2) == 0 ? ClockSource::Internal : ClockSource::External, (trial % 3) == 0,
            (trial % 5) == 0};
        const std::vector<std::string> problems = status_problems(status, expectation);
        const bool wants_external = expectation.clock_source == ClockSource::External;
        const std::size_t expected_count =
            (status.overheated_mezzanines != 0u ? 1u : 0u) +
            (status.are_channels_shut_down ? 1u : 0u) +
            (status.is_clock_external != wants_external ? 1u : 0u) +
            (!status.is_pll_lock_kept ? 1u : 0u) +
            (expectation.requires_board_ready && !status.is_board_ready ? 1u : 0u) +
            (expectation.requires_running && !status.is_running ? 1u : 0u);
        CHECK(problems.size() == expected_count);
        CHECK(has_problem_with(problems, "clock source") ==
              (status.is_clock_external != wants_external));
        const BoardFailureStatus random_failure = decode_board_failure_status(raw);
        CHECK(random_failure.raw == raw);
        CHECK(random_failure.has_pll_lock_loss == (((raw >> 4) & 1u) != 0u));
        CHECK(random_failure.has_temperature_failure == (((raw >> 5) & 1u) != 0u));
        CHECK(random_failure.has_adc_power_down == (((raw >> 6) & 1u) != 0u));
        const std::size_t expected_failure_count =
            (random_failure.has_pll_lock_loss ? 1u : 0u) +
            (random_failure.has_temperature_failure ? 1u : 0u) +
            (random_failure.has_adc_power_down ? 1u : 0u);
        CHECK(failure_problems(random_failure).size() == expected_failure_count);
        CHECK(health_problems(status, random_failure, expectation).size() ==
              expected_count + expected_failure_count);
        const int temperature = decode_adc_temperature(raw);
        CHECK(temperature >= -128 && temperature <= 127);
        CHECK((static_cast<uint32_t>(temperature) & 0xffu) == (raw & 0xffu));
    }
}

void test_board_clock_offset_bound() {
    constexpr int64_t s = 1000000000LL;
    const int64_t acq = 1700000000LL * s;
    {
        BoardClockOffsetBound bound(200000, acq, 100.0);
        CHECK(bound.bound_at(acq) == 200000);
        CHECK(bound.bound_at(acq + s) == 300000);
        CHECK(bound.bound_at(acq - s) == 200000);
        bound.observe_event(acq + s - 30000, acq + s);
        CHECK(bound.bound_at(acq + s) == 30000);
        CHECK(bound.bound_at(acq + 2 * s) == 130000);
        bound.observe_event(acq + 2 * s - 500000, acq + 2 * s);
        CHECK(bound.bound_at(acq + 2 * s) == 130000);
        CHECK(throws_with([&] { BoardClockOffsetBound(0, acq, -1.0); }, "drift"));
    }
    CHECK(earliest_unread_trigger_ns(acq, 1000, 3500, 1000000) == acq - 1000 - 3500 - 1000000);

    // Random boards: offset(t) = start delay + drift * (t - acq), |drift| < 100 ppm. Events
    // are read after their trigger; the bound must never fall below the true offset, and
    // an event not yet in memory at an empty read must not trigger before the returned time.
    std::mt19937 generator(20261202u);
    std::uniform_int_distribution<int64_t> any_delay(0, 500000);
    std::uniform_real_distribution<double> any_drift_ppm(-99.0, 99.0);
    std::uniform_int_distribution<int64_t> any_gap(1000, 20000000);
    std::uniform_int_distribution<int64_t> any_read_lag(0, 2000000);
    std::uniform_int_distribution<int64_t> any_board_latency(0, 1000000);
    constexpr int64_t kPostNs = 3500;
    constexpr int64_t kMarginNs = 1000000;
    int bound_failures = 0;
    int loose_failures = 0;
    int unread_failures = 0;
    for (int trial = 0; trial < 300; ++trial) {
        const int64_t delay = any_delay(generator);
        const double drift = any_drift_ppm(generator) * 1e-6;
        const auto offset_at = [&](int64_t time_ns) {
            return delay + std::llround(drift * static_cast<double>(time_ns - acq));
        };
        BoardClockOffsetBound bound(delay, acq, 100.0);
        std::vector<int64_t> true_triggers;
        int64_t trigger = acq + delay;
        for (int event = 0; event < 200; ++event) {
            trigger += any_gap(generator);
            true_triggers.push_back(trigger);
        }
        for (const int64_t true_trigger : true_triggers) {
            const int64_t read_ns = true_trigger + kPostNs + any_read_lag(generator);
            bound.observe_event(true_trigger - offset_at(true_trigger), read_ns);
            const int64_t later = read_ns + any_gap(generator);
            if (bound.bound_at(read_ns) < offset_at(read_ns) ||
                bound.bound_at(later) < offset_at(later)) {
                ++bound_failures;
            }
            if (bound.bound_at(read_ns) > offset_at(read_ns) + kPostNs + 2000000 + 1000) {
                ++loose_failures;
            }
        }
        BoardClockOffsetBound replay(delay, acq, 100.0);
        std::size_t next_unread = 0;
        for (int64_t read_start = acq; read_start < true_triggers.back();
             read_start += any_gap(generator)) {
            while (next_unread < true_triggers.size()) {
                const int64_t true_trigger = true_triggers[next_unread];
                const int64_t in_memory_ns =
                    true_trigger + kPostNs + any_board_latency(generator);
                if (in_memory_ns > read_start) {
                    break;
                }
                replay.observe_event(true_trigger - offset_at(true_trigger), read_start);
                ++next_unread;
            }
            const int64_t limit = earliest_unread_trigger_ns(
                read_start, replay.bound_at(read_start), kPostNs, kMarginNs);
            for (std::size_t index = next_unread; index < true_triggers.size(); ++index) {
                const int64_t true_trigger = true_triggers[index];
                if (true_trigger - offset_at(true_trigger) < limit) {
                    ++unread_failures;
                }
            }
        }
    }
    CHECK(bound_failures == 0);
    CHECK(loose_failures == 0);
    CHECK(unread_failures == 0);
}

void test_trigger_matcher() {
    {
        TriggerMatcher matcher(3, 100, 10);
        for (const int64_t time : {1000, 2000, 3000}) {
            matcher.add(0, static_cast<uint32_t>(time / 1000 - 1), time);
            matcher.add(1, static_cast<uint32_t>(time / 1000 - 1), time + 8);
        }
        matcher.add(2, 0, 1000);
        matcher.add(2, 1, 3000);
        const std::vector<TriggerMismatch> mismatches = matcher.take_decided();
        for (int board = 0; board < 3; ++board) {
            matcher.mark_read_until(board, 10000);
        }
        CHECK(matcher.take_decided().empty());
        CHECK(mismatches.size() == 1u);
        CHECK(mismatches[0].trigger_ns == 2000);
        CHECK(mismatches[0].event_counters[0] == 1u && mismatches[0].event_counters[1] == 1u);
        CHECK(!mismatches[0].event_counters[2]);
        CHECK(matcher.triggers_matched() == 2u && matcher.triggers_mismatched() == 1u);
        CHECK(matcher.triggers_missing() == std::vector<uint64_t>({0, 0, 1}));
        const TriggerOffsetSummary& second = matcher.offsets_to_first_board()[1];
        CHECK(second.count == 2u && second.minimum_ns == 8 && second.maximum_ns == 8);
        CHECK(matcher.offsets_to_first_board()[2].maximum_ns == 0);
        CHECK(matcher.first_offsets()[1] == std::vector<int64_t>({8, 8}));
        CHECK(matcher.first_offsets()[0] == std::vector<int64_t>({0, 0}));
    }
    {
        TriggerMatcher matcher(2, 100, 10);
        matcher.add(0, 7, 1000);
        CHECK(matcher.take_decided().empty());
        matcher.mark_read_until(1, 900);
        CHECK(matcher.take_decided().empty());
        matcher.mark_read_until(1, 1100);
        const std::vector<TriggerMismatch> missing_on_second = matcher.take_decided();
        CHECK(missing_on_second.size() == 1u && missing_on_second[0].event_counters[0] == 7u);
        matcher.add(1, 8, 5000);
        CHECK(matcher.take_decided().empty());
        CHECK(matcher.take_all().size() == 1u);
        CHECK(matcher.triggers_missing() == std::vector<uint64_t>({1, 1}));
        CHECK(throws_with([&] { matcher.add(1, 9, 4000); }, "before the previous event"));
    }
    CHECK(throws_with([] { TriggerMatcher(0, 100, 10); }, "at least one board"));

    // Random runs: boards miss triggers at random and are read in random order. Every
    // trigger missed by some boards must be reported once, at its time, with the right
    // boards; every other trigger is matched.
    std::mt19937 generator(20261203u);
    std::uniform_int_distribution<int> any_board_count(1, 4);
    std::uniform_int_distribution<int64_t> any_spacing(1000, 50000);
    std::uniform_int_distribution<int64_t> any_jitter(0, 24);
    std::uniform_int_distribution<int64_t> any_board_offset(0, 40);
    std::uniform_int_distribution<int64_t> any_read_step(0, 200000);
    std::bernoulli_distribution is_missed(0.05);
    int failures = 0;
    for (int trial = 0; trial < 300; ++trial) {
        const int board_count = any_board_count(generator);
        std::vector<int64_t> board_offsets;
        for (int board = 0; board < board_count; ++board) {
            board_offsets.push_back(any_board_offset(generator));
        }
        std::vector<int64_t> triggers;
        std::vector<std::vector<bool>> has_trigger;
        std::vector<std::vector<std::pair<uint32_t, int64_t>>> board_events(
            static_cast<std::size_t>(board_count));
        int64_t time = 0;
        for (int index = 0; index < 400; ++index) {
            time += any_spacing(generator);
            std::vector<bool> seen;
            for (int board = 0; board < board_count; ++board) {
                seen.push_back(!is_missed(generator));
            }
            if (std::none_of(seen.begin(), seen.end(), [](bool is_seen) { return is_seen; })) {
                continue;
            }
            triggers.push_back(time);
            for (int board = 0; board < board_count; ++board) {
                if (seen[static_cast<std::size_t>(board)]) {
                    auto& events = board_events[static_cast<std::size_t>(board)];
                    events.emplace_back(static_cast<uint32_t>(events.size()),
                                        time + board_offsets[static_cast<std::size_t>(board)] +
                                            any_jitter(generator));
                }
            }
            has_trigger.push_back(seen);
        }
        TriggerMatcher matcher(board_count, 100, 10);
        std::vector<TriggerMismatch> reported;
        std::vector<std::size_t> next_event(static_cast<std::size_t>(board_count), 0);
        std::vector<int64_t> read_until(static_cast<std::size_t>(board_count), 0);
        std::uniform_int_distribution<int> any_board(0, board_count - 1);
        while (true) {
            const auto board = static_cast<std::size_t>(any_board(generator));
            read_until[board] += any_read_step(generator);
            const auto& events = board_events[board];
            while (next_event[board] < events.size() &&
                   events[next_event[board]].second < read_until[board]) {
                matcher.add(static_cast<int>(board), events[next_event[board]].first,
                            events[next_event[board]].second);
                ++next_event[board];
            }
            matcher.mark_read_until(static_cast<int>(board), read_until[board]);
            for (TriggerMismatch& mismatch : matcher.take_decided()) {
                reported.push_back(std::move(mismatch));
            }
            if (*std::min_element(read_until.begin(), read_until.end()) > time + 1000) {
                break;
            }
        }
        for (TriggerMismatch& mismatch : matcher.take_all()) {
            reported.push_back(std::move(mismatch));
        }
        std::vector<uint64_t> expected_missing(static_cast<std::size_t>(board_count), 0);
        std::size_t expected_mismatches = 0;
        std::size_t report_index = 0;
        for (std::size_t index = 0; index < triggers.size(); ++index) {
            const std::vector<bool>& seen = has_trigger[index];
            if (std::all_of(seen.begin(), seen.end(), [](bool is_seen) { return is_seen; })) {
                continue;
            }
            ++expected_mismatches;
            for (std::size_t board = 0; board < seen.size(); ++board) {
                expected_missing[board] += seen[board] ? 0u : 1u;
            }
            if (report_index >= reported.size()) {
                ++failures;
                continue;
            }
            const TriggerMismatch& mismatch = reported[report_index++];
            if (mismatch.trigger_ns < triggers[index] ||
                mismatch.trigger_ns > triggers[index] + 64) {
                ++failures;
            }
            for (std::size_t board = 0; board < seen.size(); ++board) {
                if (mismatch.event_counters[board].has_value() != seen[board]) {
                    ++failures;
                }
            }
        }
        if (reported.size() != expected_mismatches ||
            matcher.triggers_mismatched() != expected_mismatches ||
            matcher.triggers_matched() != triggers.size() - expected_mismatches ||
            matcher.triggers_missing() != expected_missing) {
            ++failures;
        }
    }
    CHECK(failures == 0);
}

void test_start_alignment() {
    CHECK(most_common_offsets({{0, 0, 0}, {16, 16, 32}, {}, {0, 16}}) ==
          std::vector<int64_t>({0, 16, 0, 0}));
    {
        TriggerMatcher matcher(2, 100, 2);
        for (int index = 0; index < 4; ++index) {
            matcher.add(0, static_cast<uint32_t>(index), 1000 * (index + 1));
            matcher.add(1, static_cast<uint32_t>(index), 1000 * (index + 1) + 16);
        }
        matcher.take_all();
        CHECK(matcher.first_offsets()[1].size() == 2u);
    }
    const auto make_event = [](uint32_t counter, int64_t start_ns) {
        BoardEvent event;
        event.event_counter = counter;
        event.start_ns = start_ns;
        ChannelSamples channel;
        channel.samples.assign(10, 0);
        event.channels.push_back(channel);
        return event;
    };
    {
        WaveformMerger merger(2);
        StartAlignment alignment(2, merger);
        CHECK(throws_with([&] { alignment.offsets_ns(); }, "not decided"));
        alignment.add_event(0, make_event(0, 1000));
        alignment.add_event(1, make_event(0, 1016));
        alignment.mark_read_until(0, 5000);
        alignment.mark_read_until(1, 5016);
        CHECK(merger.events_added() == 0u && alignment.held_bytes() == 40u);
        CHECK(throws_with([&] { alignment.decide({0}); }, "one start offset per board"));
        alignment.decide({0, 16});
        CHECK(merger.events_added() == 2u && alignment.held_bytes() == 0u);
        alignment.add_event(1, make_event(1, 6016));
        const std::vector<ChannelWaveform> ready = merger.take_ready();
        CHECK(ready.size() == 2u && ready[0].time_ns == 1000 && ready[1].time_ns == 1000);
        const std::vector<ChannelWaveform> rest = merger.take_all();
        CHECK(rest.size() == 1u && rest[0].time_ns == 6000);
        CHECK(throws_with([&] { alignment.decide({0, 0}); }, "already decided"));
    }
    // Read-until marks are corrected too: board 1 (offset +16) read until 1010 on its own
    // axis is read until 994 on board 0's axis, so board 0's waveform at 1000 must wait for
    // board 1's next event at raw 1012 (corrected 996).
    {
        WaveformMerger merger(2);
        StartAlignment alignment(2, merger);
        alignment.decide({0, 16});
        alignment.add_event(0, make_event(0, 1000));
        alignment.mark_read_until(0, 5000);
        alignment.mark_read_until(1, 1010);
        CHECK(merger.take_ready().empty());
        alignment.add_event(1, make_event(0, 1012));
        alignment.mark_read_until(1, 5016);
        const std::vector<ChannelWaveform> ready = merger.take_ready();
        CHECK(ready.size() == 2u && ready[0].time_ns == 996 && ready[0].board_index == 1u);
    }

    // Random runs: boards start up to two 16 ns steps apart, 3 % of triggers are latched one
    // step later on a board. After the first 10 common triggers decide the offsets, every
    // waveform must sit on board 0's time axis: its trigger (start + pre-trigger) equals the
    // true trigger plus board 0's offset, or one step more for a late-latched trigger.
    std::mt19937 generator(20261205u);
    std::uniform_int_distribution<int> any_board_count(2, 4);
    std::uniform_int_distribution<int> any_step(0, 2);
    std::bernoulli_distribution is_latched_late(0.03);
    std::uniform_int_distribution<int64_t> any_spacing(10000, 2000000);
    std::uniform_int_distribution<int64_t> any_read_step(0, 3000000);
    constexpr int64_t kPreNs = 1500;
    int misplaced = 0;
    int incomplete = 0;
    for (int trial = 0; trial < 200; ++trial) {
        const int board_count = any_board_count(generator);
        std::vector<int64_t> board_offsets;
        for (int board = 0; board < board_count; ++board) {
            board_offsets.push_back(16 * any_step(generator));
        }
        std::vector<int64_t> true_triggers;
        std::vector<std::vector<int64_t>> board_triggers(static_cast<std::size_t>(board_count));
        int64_t time = 1000000;
        for (int index = 0; index < 200; ++index) {
            time += any_spacing(generator);
            true_triggers.push_back(time);
            for (int board = 0; board < board_count; ++board) {
                board_triggers[static_cast<std::size_t>(board)].push_back(
                    time + board_offsets[static_cast<std::size_t>(board)] +
                    (is_latched_late(generator) ? 16 : 0));
            }
        }
        WaveformMerger merger(board_count);
        StartAlignment alignment(board_count, merger);
        TriggerMatcher matcher(board_count, 100, 10);
        std::vector<ChannelWaveform> released;
        std::vector<std::size_t> next_event(static_cast<std::size_t>(board_count), 0);
        std::vector<int64_t> read_until(static_cast<std::size_t>(board_count), 0);
        std::uniform_int_distribution<int> any_board(0, board_count - 1);
        const auto feed = [&](std::size_t board) {
            const auto& triggers = board_triggers[board];
            while (next_event[board] < triggers.size() &&
                   triggers[next_event[board]] < read_until[board]) {
                const auto counter = static_cast<uint32_t>(next_event[board]);
                const int64_t trigger = triggers[next_event[board]];
                matcher.add(static_cast<int>(board), counter, trigger);
                alignment.add_event(static_cast<int>(board), make_event(counter, trigger - kPreNs));
                ++next_event[board];
            }
            matcher.mark_read_until(static_cast<int>(board), read_until[board]);
            alignment.mark_read_until(static_cast<int>(board), read_until[board] - kPreNs);
        };
        while (*std::min_element(read_until.begin(), read_until.end()) < time + 100000) {
            const auto board = static_cast<std::size_t>(any_board(generator));
            read_until[board] += any_read_step(generator);
            feed(board);
            matcher.take_decided();
            if (!alignment.is_decided() && matcher.triggers_matched() >= 10u) {
                alignment.decide(most_common_offsets(matcher.first_offsets()));
            }
            for (ChannelWaveform& waveform : merger.take_ready()) {
                released.push_back(std::move(waveform));
            }
        }
        for (ChannelWaveform& waveform : merger.take_all()) {
            released.push_back(std::move(waveform));
        }
        if (released.size() != 200u * static_cast<std::size_t>(board_count)) {
            ++incomplete;
        }
        for (std::size_t index = 1; index < released.size(); ++index) {
            if (released[index].time_ns < released[index - 1].time_ns) {
                ++misplaced;
            }
        }
        for (const ChannelWaveform& waveform : released) {
            const int64_t shift =
                waveform.time_ns + kPreNs - true_triggers[waveform.event_counter] -
                board_offsets[0];
            if (shift != 0 && shift != 16) {
                ++misplaced;
            }
        }
    }
    CHECK(misplaced == 0);
    CHECK(incomplete == 0);
}

// The readout rule of a multi-board run without hardware: boards share the triggers (some
// close enough to overlap), their clock lags the PC by a start delay plus drift, an event
// reaches the memory up to 1 ms after its window, and blocks hold at most 32 events. After a
// block that empties a board, the run marks it read until earliest_unread_trigger_ns -
// pre-trigger. The waveforms released by the merger must come out in time order, complete,
// and joined where events overlap.
void test_multiboard_readout_order() {
    constexpr int64_t s = 1000000000LL;
    const int64_t acq = 1700000000LL * s;
    constexpr int64_t kPreNs = 1500;
    constexpr int64_t kPostNs = 3500;
    constexpr int kBlockEvents = 32;
    std::mt19937 generator(20261204u);
    std::uniform_int_distribution<int> any_board_count(1, 4);
    std::uniform_int_distribution<int64_t> any_far_spacing(1000, 400000);
    std::uniform_int_distribution<int64_t> any_close_spacing(250, 600);
    std::bernoulli_distribution is_close(0.2);
    std::uniform_int_distribution<int64_t> any_delay(0, 200000);
    std::uniform_real_distribution<double> any_drift_ppm(-99.0, 99.0);
    std::uniform_int_distribution<int64_t> any_latency(0, 1000000);
    std::uniform_int_distribution<int64_t> any_poll_step(0, 3000000);
    int order_failures = 0;
    int count_failures = 0;
    for (int trial = 0; trial < 200; ++trial) {
        const int board_count = any_board_count(generator);
        const int64_t delay = any_delay(generator);
        const double drift = any_drift_ppm(generator) * 1e-6;
        const auto true_time = [&](int64_t axis_ns) {
            return axis_ns + delay + std::llround(drift * static_cast<double>(axis_ns - acq));
        };
        struct SimulatedEvent {
            BoardEvent event;
            int64_t trigger_ns = 0;
            int64_t in_memory_ns = 0;
        };
        std::vector<std::vector<SimulatedEvent>> board_events(
            static_cast<std::size_t>(board_count));
        std::vector<int64_t> chain_count(static_cast<std::size_t>(board_count), 0);
        int64_t trigger_ticks = 10;
        for (int index = 0; index < 300; ++index) {
            trigger_ticks += is_close(generator) ? any_close_spacing(generator)
                                                 : any_far_spacing(generator);
            const int64_t trigger_ns = acq + trigger_ticks * 8;
            for (int board = 0; board < board_count; ++board) {
                auto& events = board_events[static_cast<std::size_t>(board)];
                int64_t start_ns = trigger_ns - kPreNs;
                const int64_t end_ns = trigger_ns + kPostNs;
                const bool overlaps =
                    !events.empty() && start_ns < event_end_ns(events.back().event);
                if (overlaps) {
                    start_ns = event_end_ns(events.back().event);
                } else {
                    ++chain_count[static_cast<std::size_t>(board)];
                }
                SimulatedEvent simulated;
                simulated.event.event_counter = static_cast<uint32_t>(events.size());
                simulated.event.trigger_time_ticks = static_cast<uint64_t>(trigger_ticks);
                simulated.event.start_ns = start_ns;
                ChannelSamples channel;
                channel.board_channel = 0;
                channel.global_channel = static_cast<int16_t>(16 * board);
                channel.samples.assign(static_cast<std::size_t>((end_ns - start_ns) / 2),
                                       static_cast<int16_t>(index));
                simulated.event.channels.push_back(channel);
                simulated.trigger_ns = trigger_ns;
                simulated.in_memory_ns = true_time(end_ns) + any_latency(generator);
                events.push_back(std::move(simulated));
            }
        }
        WaveformMerger merger(board_count);
        std::vector<BoardClockOffsetBound> bounds;
        for (int board = 0; board < board_count; ++board) {
            bounds.emplace_back(delay + 50000, acq + delay + 50000, 100.0);
        }
        std::vector<std::size_t> next_event(static_cast<std::size_t>(board_count), 0);
        std::vector<ChannelWaveform> released;
        const auto release = [&](std::vector<ChannelWaveform> waveforms) {
            for (ChannelWaveform& waveform : waveforms) {
                released.push_back(std::move(waveform));
            }
        };
        const int64_t last_in_memory_ns = [&] {
            int64_t latest = 0;
            for (const auto& events : board_events) {
                for (const SimulatedEvent& simulated : events) {
                    latest = std::max(latest, simulated.in_memory_ns);
                }
            }
            return latest;
        }();
        for (int64_t pc_ns = acq + delay + 50000; pc_ns <= last_in_memory_ns + 2000000;
             pc_ns += any_poll_step(generator)) {
            for (int board = 0; board < board_count; ++board) {
                const auto index = static_cast<std::size_t>(board);
                const auto& events = board_events[index];
                int events_in_block = 0;
                while (events_in_block < kBlockEvents && next_event[index] < events.size() &&
                       events[next_event[index]].in_memory_ns <= pc_ns) {
                    const SimulatedEvent& simulated = events[next_event[index]];
                    bounds[index].observe_event(simulated.trigger_ns, pc_ns + 1000);
                    merger.add_event(board, simulated.event);
                    ++next_event[index];
                    ++events_in_block;
                }
                if (events_in_block < kBlockEvents) {
                    const int64_t trigger_limit = earliest_unread_trigger_ns(
                        pc_ns, bounds[index].bound_at(pc_ns), kPostNs, 1000000);
                    merger.mark_read_until(board, trigger_limit - kPreNs);
                }
            }
            release(merger.take_ready());
        }
        for (int board = 0; board < board_count; ++board) {
            const auto index = static_cast<std::size_t>(board);
            for (; next_event[index] < board_events[index].size(); ++next_event[index]) {
                merger.add_event(board, board_events[index][next_event[index]].event);
            }
        }
        release(merger.take_all());
        for (std::size_t index = 1; index < released.size(); ++index) {
            const ChannelWaveform& previous = released[index - 1];
            const ChannelWaveform& current = released[index];
            if (current.time_ns < previous.time_ns ||
                (current.time_ns == previous.time_ns &&
                 current.global_channel < previous.global_channel)) {
                ++order_failures;
            }
        }
        int64_t expected_waveforms = 0;
        for (const int64_t chains : chain_count) {
            expected_waveforms += chains;
        }
        uint64_t events_in_waveforms = 0;
        for (const ChannelWaveform& waveform : released) {
            events_in_waveforms += waveform.n_events;
        }
        if (static_cast<int64_t>(released.size()) != expected_waveforms ||
            events_in_waveforms != 300u * static_cast<uint64_t>(board_count)) {
            ++count_failures;
        }
    }
    CHECK(order_failures == 0);
    CHECK(count_failures == 0);
}

void test_scope_frame() {
    const std::vector<int16_t> samples = {5, -1, 7, 8, 9};
    const std::string frame = encode_scope_frame(samples.data(), 4);
    CHECK(frame.size() == 8 + 8);
    CHECK(frame[0] == 'S' && frame[1] == 'C' && frame[2] == 'P' && frame[3] == '1');
    CHECK(static_cast<uint8_t>(frame[4]) == 4);
    CHECK(static_cast<uint8_t>(frame[5]) == 0);
    CHECK(static_cast<uint8_t>(frame[8]) == 5);
    CHECK(static_cast<uint8_t>(frame[10]) == 0xff && static_cast<uint8_t>(frame[11]) == 0xff);
}

}  // namespace

int run_self_test(const std::string& config_path) {
    const fs::path project_dir = fs::path(config_path).parent_path().parent_path();
    const fs::path dir = project_dir / "build" / "selftest-data";
    fs::create_directories(dir);
    try {
        test_utc_stamp();
        test_run_registry(dir);
        test_buffers();
        test_chunks();
        test_event_times();
        test_board_clock_offset_bound();
        test_trigger_matcher();
        test_multiboard_readout_order();
        test_start_alignment();
        test_common_sample_count();
        test_sample_count_summary();
        test_board_status();
        test_status_check_schedule();
        test_coincidence();
        test_config(dir);
        test_every_key_required(dir);
        test_run_config(dir);
        test_duration_option(dir);
        test_channel_map_and_run_info(dir);
        test_chunk_limits();
        test_icx3(dir);
        test_waveform_merger();
        test_chunk_cutter();
        test_bridge_registers();
        test_bench_keys(dir);
        test_scope_frame();
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "FAIL exception: %s\n", ex.what());
        ++g_fails;
    }
    if (g_fails != 0) {
        std::fprintf(stderr, "self-test: FAILED %d\n", g_fails);
        return 1;
    }
    std::cout << "self-test: ok\n";
    return 0;
}
