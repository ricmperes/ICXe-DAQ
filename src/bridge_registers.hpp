#pragma once

#include <cstdint>
#include <string>

// V4718 front-panel outputs (UM8305 rev. 5, ch. 8 and "Internal Registers"). Pure register
// arithmetic, no CAEN calls, so it can be tested without hardware.

inline constexpr uint32_t kBridgeStatusRegister = 0x00;
inline constexpr uint32_t kBridgeIoLevelRegister = 0x07;
inline constexpr uint32_t kBridgeIoPolarityRegister = 0x08;
inline constexpr uint32_t kBridgeOut0To2MuxRegister = 0x09;
inline constexpr uint32_t kBridgeOut3MuxRegister = 0x0A;
inline constexpr uint32_t kBridgeIoStatusReadRegister = 0x0B;
inline constexpr uint32_t kBridgeIoStatusSetRegister = 0x0C;

// Output function 1001: the output follows its bit in the I/O STATUS SET register (0x0C).
inline constexpr uint32_t kBridgeFunctionRegisterSetStatus = 0x9;
inline constexpr int kBridgeOutputCount = 4;

// Multiplexer register of an output: 0x09 for OUT0..OUT2, 0x0A for OUT3.
uint32_t bridge_mux_register(int output);

// Function code (4 bits) of an output in its multiplexer register value.
uint32_t bridge_output_function(uint32_t mux_value, int output);

// Multiplexer register value with only this output's 4 bits replaced by function.
uint32_t with_bridge_output_function(uint32_t mux_value, int output, uint32_t function);

// I/O STATUS SET value with only this output's bit set (high) or cleared (low).
uint32_t with_bridge_output_level(uint32_t status_set_value, int output, bool is_high);

// Name of an output function code, e.g. "data strobe (DSn)" or "register set status".
std::string bridge_output_function_name(uint32_t function);

// I/O LEVEL value with software selection (bit 6 = 1) and the level in bit 7 (0 = NIM,
// 1 = TTL); all other bits as in io_level_value. Applies to all front-panel I/Os.
uint32_t with_bridge_io_level(uint32_t io_level_value, bool is_nim);

// Whether the front-panel I/Os are NIM: from the I/O LEVEL register when its level selection
// is software (bit 6 = 1, bit 7 = level), else from the dip switch in the STATUS register
// (bit 13).
bool are_bridge_ios_nim(uint32_t io_level_value, uint32_t status_value);
