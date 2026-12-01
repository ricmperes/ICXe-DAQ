#pragma once

#include "config.hpp"

#include <cstdint>
#include <optional>

// Handle on the V4718's own registers (not the VME bus) over the A5818 optical link.
class V4718Registers {
public:
    explicit V4718Registers(const ConnectionConfig& connection);
    ~V4718Registers();

    V4718Registers(const V4718Registers&) = delete;
    V4718Registers& operator=(const V4718Registers&) = delete;

    uint32_t read(uint32_t address) const;
    void write(uint32_t address, uint32_t value) const;

private:
    int32_t handle_ = -1;
};

// The common start level for the S-IN inputs of all boards, from one V4718 output.
// Construction checks that the bridge I/Os are NIM (dip switch), makes the output follow
// software ("register set status") and sets it low. Destruction sets it low again, so an
// error never leaves the boards running.
class BridgeStartOutput {
public:
    BridgeStartOutput(const ConnectionConfig& connection, int output);
    ~BridgeStartOutput();

    BridgeStartOutput(const BridgeStartOutput&) = delete;
    BridgeStartOutput& operator=(const BridgeStartOutput&) = delete;

    void set(bool is_high) const;
    int output() const { return output_; }

private:
    V4718Registers bridge_;
    int output_;
};

// bridge command: shows the V4718 front-panel outputs. With is_nim, switches all front-panel
// I/Os to NIM or TTL by software (I/O LEVEL register). With is_high, sets one output to
// "register set status" (it then follows software) and switches it high or low, writing only
// that output's bits of the multiplexer and I/O STATUS SET registers.
void command_bridge(const ConnectionConfig& connection, int output, std::optional<bool> is_nim,
                    std::optional<bool> is_high);
