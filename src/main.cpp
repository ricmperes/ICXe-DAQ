#include "bridge.hpp"
#include "config.hpp"
#include "digitizer.hpp"
#include "self_test.hpp"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void usage(std::ostream& out) {
    out << "usage:\n"
           "  icxe-daq info  --config <file> [--board NAME]\n"
           "  icxe-daq run   --config <file> [--board NAME] [--max-events N] [--duration S]\n"
           "  icxe-daq scope --config <file> [--board NAME] --channel N [--duration S]\n"
           "  icxe-daq reg   --config <file> [--board NAME] --address 0xADDR [--value 0xVALUE]\n"
           "  icxe-daq bridge --config <file> --output N [--io-level nim|ttl] [--level high|low]\n"
           "  icxe-daq --self-test [--config <file>]\n"
           "run reads every board of the config together, or only the one given with --board.\n"
           "For the other commands --board picks one entry of the config's boards list; it can\n"
           "be left out when the config lists only one board. --duration S replaces duration_s\n"
           "of the config (seconds, > 0) for this run. bridge shows the V4718 front-panel\n"
           "outputs; with --io-level it switches all bridge I/Os to NIM or TTL; with --level it\n"
           "sets OUT N to follow software and switches it high or low.\n";
}

bool is_flag(const std::string& s, const char* name) {
    return s == name;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            usage(std::cerr);
            return 2;
        }
        const std::string cmd = argv[1];
        if (cmd == "--help" || cmd == "-h" || cmd == "help") {
            usage(std::cout);
            return 0;
        }

        std::string config;
        std::string board_name;
        uint64_t max_events = 0;
        bool max_events_set = false;
        std::optional<double> duration_s;
        int channel = -1;
        bool channel_set = false;
        bool self_test = cmd == "--self-test" || cmd == "self-test";
        const bool info = cmd == "info";
        const bool run = cmd == "run";
        const bool scope = cmd == "scope";
        const bool reg = cmd == "reg";
        const bool bridge = cmd == "bridge";
        int bridge_output = -1;
        std::optional<bool> bridge_level;
        std::optional<bool> bridge_is_nim;
        std::optional<uint32_t> reg_address;
        std::optional<uint32_t> reg_value;
        if (!self_test && !info && !run && !scope && !reg && !bridge) {
            usage(std::cerr);
            return 2;
        }

        for (int i = 2; i < argc; ++i) {
            const std::string arg = argv[i];
            if (is_flag(arg, "--config")) {
                if (i + 1 >= argc) {
                    throw std::runtime_error("--config needs a file");
                }
                config = argv[++i];
            } else if (is_flag(arg, "--board")) {
                if (self_test) {
                    throw std::runtime_error("--board is not valid for the self-test");
                }
                if (i + 1 >= argc) {
                    throw std::runtime_error("--board needs a board name");
                }
                board_name = argv[++i];
            } else if (is_flag(arg, "--max-events")) {
                if (!run) {
                    throw std::runtime_error("--max-events is only valid for run");
                }
                if (i + 1 >= argc) {
                    throw std::runtime_error("--max-events needs a number");
                }
                const std::string text = argv[++i];
                std::size_t idx = 0;
                const unsigned long long n = std::stoull(text, &idx, 10);
                if (idx != text.size() || n < 1) {
                    throw std::runtime_error("--max-events must be an integer >= 1");
                }
                max_events = static_cast<uint64_t>(n);
                max_events_set = true;
            } else if (is_flag(arg, "--duration")) {
                if (!run && !scope) {
                    throw std::runtime_error("--duration is only valid for run and scope");
                }
                if (i + 1 >= argc) {
                    throw std::runtime_error("--duration needs a number of seconds");
                }
                duration_s = parse_duration_option(argv[++i]);
            } else if (is_flag(arg, "--channel")) {
                if (!scope) {
                    throw std::runtime_error("--channel is only valid for scope");
                }
                if (i + 1 >= argc) {
                    throw std::runtime_error("--channel needs a number");
                }
                const std::string text = argv[++i];
                std::size_t idx = 0;
                const int n = std::stoi(text, &idx, 10);
                if (idx != text.size() || n < 0 || n > 15) {
                    throw std::runtime_error("--channel must be 0..15");
                }
                channel = n;
                channel_set = true;
            } else if (is_flag(arg, "--address") || is_flag(arg, "--value")) {
                if (!reg) {
                    throw std::runtime_error(arg + " is only valid for reg");
                }
                if (i + 1 >= argc) {
                    throw std::runtime_error(arg + " needs a number");
                }
                const uint32_t v = parse_u32_auto(argv[++i], arg.c_str());
                if (arg == "--address") {
                    if (v % 4u != 0u || v > 0xfffcu) {
                        throw std::runtime_error("--address must be a multiple of 4 in 0x0000..0xFFFC");
                    }
                    reg_address = v;
                } else {
                    reg_value = v;
                }
            } else if (is_flag(arg, "--io-level")) {
                if (!bridge) {
                    throw std::runtime_error("--io-level is only valid for bridge");
                }
                if (i + 1 >= argc) {
                    throw std::runtime_error("--io-level needs nim or ttl");
                }
                const std::string text = argv[++i];
                if (text != "nim" && text != "ttl") {
                    throw std::runtime_error("--io-level must be nim or ttl");
                }
                bridge_is_nim = text == "nim";
            } else if (is_flag(arg, "--output") || is_flag(arg, "--level")) {
                if (!bridge) {
                    throw std::runtime_error(arg + " is only valid for bridge");
                }
                if (i + 1 >= argc) {
                    throw std::runtime_error(arg + " needs a value");
                }
                const std::string text = argv[++i];
                if (arg == "--output") {
                    if (text.size() != 1u || text[0] < '0' || text[0] > '3') {
                        throw std::runtime_error("--output must be 0..3");
                    }
                    bridge_output = text[0] - '0';
                } else if (text == "high" || text == "low") {
                    bridge_level = text == "high";
                } else {
                    throw std::runtime_error("--level must be high or low");
                }
            } else if (is_flag(arg, "--help") || arg == "-h") {
                usage(std::cout);
                return 0;
            } else {
                throw std::runtime_error("unknown argument " + arg);
            }
        }

        if (self_test) {
            if (config.empty()) {
                if (std::filesystem::exists("config/default.json")) {
                    config = "config/default.json";
                } else if (std::filesystem::exists("../config/default.json")) {
                    config = "../config/default.json";
                } else {
                    throw std::runtime_error("pass --config config/default.json");
                }
            }
            return run_self_test(config);
        }
        if (config.empty()) {
            throw std::runtime_error("pass --config <file>");
        }
        const RunConfig run_config = load_config(config);
        if (bridge) {
            if (bridge_output < 0) {
                throw std::runtime_error("bridge requires --output N (0..3)");
            }
            command_bridge(run_config.boards.front().connection, bridge_output, bridge_is_nim,
                           bridge_level);
            return 0;
        }
        if (run) {
            std::vector<Config> boards;
            if (board_name.empty()) {
                boards = run_config.boards;
            } else {
                boards.push_back(select_board(run_config, board_name));
            }
            for (Config& board : boards) {
                board = with_duration_option(board, duration_s);
            }
            command_run(boards, config, max_events_set ? max_events : 0);
            return 0;
        }
        const Config cfg = with_duration_option(select_board(run_config, board_name), duration_s);
        if (info) {
            command_info(cfg);
            return 0;
        }
        if (reg) {
            if (!reg_address) {
                throw std::runtime_error("reg requires --address 0xADDR");
            }
            command_reg(cfg, *reg_address, reg_value);
            return 0;
        }
        if (!channel_set) {
            throw std::runtime_error("scope requires --channel N");
        }
        command_scope(cfg, channel);
        return 0;
    } catch (const StopRequested&) {
        std::fprintf(stderr, "icxe-daq: stopped\n");
        return 0;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "icxe-daq: %s\n", ex.what());
        return 1;
    }
}
