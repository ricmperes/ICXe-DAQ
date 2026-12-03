#pragma once

#include "config.hpp"

#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <vector>

// Thrown when SIGINT/SIGTERM arrives before a run directory exists.
struct StopRequested : std::exception {
    const char* what() const noexcept override { return "stopped"; }
};

void command_info(const Config& cfg);
// Runs every board in boards together (one or several; several need the S-IN start) and
// writes one run directory. max_events > 0 stops the run once a board has read that many.
void command_run(const std::vector<Config>& boards, const std::string& config_path,
                 uint64_t max_events);
void command_scope(const Config& cfg, int channel);
// Reads one register, or writes value and reads it back. No reset, no programming.
void command_reg(const Config& cfg, uint32_t address, std::optional<uint32_t> value);
