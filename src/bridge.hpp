#pragma once

#include "config.hpp"

#include <optional>

// bridge command: shows the V4718 front-panel outputs. With is_nim, switches all front-panel
// I/Os to NIM or TTL by software (I/O LEVEL register). With is_high, sets one output to
// "register set status" (it then follows software) and switches it high or low, writing only
// that output's bits of the multiplexer and I/O STATUS SET registers.
void command_bridge(const ConnectionConfig& connection, int output, std::optional<bool> is_nim,
                    std::optional<bool> is_high);
