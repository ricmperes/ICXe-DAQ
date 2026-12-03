#include "bridge_registers.hpp"

#include <stdexcept>

namespace {

void require_output(int output) {
    if (output < 0 || output >= kBridgeOutputCount) {
        throw std::runtime_error("V4718 output must be 0..3, got " + std::to_string(output));
    }
}

int nibble_shift(int output) {
    return output == 3 ? 0 : 4 * output;
}

}  // namespace

uint32_t bridge_mux_register(int output) {
    require_output(output);
    return output == 3 ? kBridgeOut3MuxRegister : kBridgeOut0To2MuxRegister;
}

uint32_t bridge_output_function(uint32_t mux_value, int output) {
    require_output(output);
    return (mux_value >> nibble_shift(output)) & 0xfu;
}

uint32_t with_bridge_output_function(uint32_t mux_value, int output, uint32_t function) {
    require_output(output);
    if (function > 0xfu) {
        throw std::runtime_error("V4718 output function is 4 bits");
    }
    const int shift = nibble_shift(output);
    return (mux_value & ~(0xfu << shift)) | (function << shift);
}

uint32_t with_bridge_output_level(uint32_t status_set_value, int output, bool is_high) {
    require_output(output);
    const uint32_t bit = 1u << output;
    return is_high ? (status_set_value | bit) : (status_set_value & ~bit);
}

std::string bridge_output_function_name(uint32_t function) {
    switch (function) {
        case 0x0:
            return "data strobe (DSn)";
        case 0x1:
            return "address strobe (AS)";
        case 0x2:
            return "data acknowledge (DTK)";
        case 0x3:
            return "bus error (BERR)";
        case 0x4:
            return "coincidence";
        case 0x5:
            return "pulser A";
        case 0x6:
            return "pulser B";
        case 0x7:
            return "counter end gate";
        case 0x8:
            return "location monitor";
        case 0x9:
            return "register set status";
        case 0xA:
            return "device grant VME bus";
        default:
            return "reserved (" + std::to_string(function) + ")";
    }
}

uint32_t with_bridge_io_level(uint32_t io_level_value, bool is_nim) {
    const uint32_t software_selection = 1u << 6;
    const uint32_t ttl_level = 1u << 7;
    const uint32_t value = io_level_value | software_selection;
    return is_nim ? (value & ~ttl_level) : (value | ttl_level);
}

bool are_bridge_ios_nim(uint32_t io_level_value, uint32_t status_value) {
    const bool is_software_selection = ((io_level_value >> 6) & 1u) != 0u;
    if (is_software_selection) {
        return ((io_level_value >> 7) & 1u) == 0u;
    }
    return ((status_value >> 13) & 1u) == 0u;
}
