#include "bridge.hpp"

#include "bridge_registers.hpp"
#include "util.hpp"

#include <CAENVMElib.h>

#include <cstdio>
#include <stdexcept>
#include <string>

namespace {

void check_vme(CVErrorCodes result, const std::string& what) {
    if (result != cvSuccess) {
        throw std::runtime_error(what + ": " + CAENVME_DecodeError(result) + " (" +
                                 std::to_string(static_cast<int>(result)) + ")");
    }
}

// Handle on the V4718's own registers (not the VME bus) over the A5818 optical link.
class V4718Registers {
public:
    explicit V4718Registers(const ConnectionConfig& connection) {
        const uint32_t link = static_cast<uint32_t>(connection.link_num);
        check_vme(CAENVME_Init2(cvPCIE_A5818_V4718_LOCAL, &link,
                                static_cast<short>(connection.conet_node), &handle_),
                  "open V4718 registers (A5818 link " + std::to_string(connection.link_num) +
                      ", CONET node " + std::to_string(connection.conet_node) + ")");
    }

    ~V4718Registers() { CAENVME_End(handle_); }

    V4718Registers(const V4718Registers&) = delete;
    V4718Registers& operator=(const V4718Registers&) = delete;

    uint32_t read(uint32_t address) const {
        unsigned int value = 0;
        check_vme(CAENVME_ReadRegister(handle_, static_cast<CVRegisters>(address), &value),
                  "read V4718 register " + hex32(address));
        return value;
    }

    void write(uint32_t address, uint32_t value) const {
        check_vme(CAENVME_WriteRegister(handle_, static_cast<CVRegisters>(address), value),
                  "write V4718 register " + hex32(address));
    }

private:
    int32_t handle_ = -1;
};

void print_outputs(const V4718Registers& bridge) {
    const uint32_t status = bridge.read(kBridgeStatusRegister);
    const uint32_t io_level = bridge.read(kBridgeIoLevelRegister);
    const uint32_t polarity = bridge.read(kBridgeIoPolarityRegister);
    const uint32_t mux_0_to_2 = bridge.read(kBridgeOut0To2MuxRegister);
    const uint32_t mux_3 = bridge.read(kBridgeOut3MuxRegister);
    const uint32_t io_status = bridge.read(kBridgeIoStatusReadRegister);
    const uint32_t status_set = bridge.read(kBridgeIoStatusSetRegister);
    std::printf("status_0x00: %s\n", hex32(status).c_str());
    std::printf("io_level_0x07: %s (register asks for %s)\n", hex32(io_level).c_str(),
                are_bridge_ios_nim(io_level, status) ? "NIM" : "TTL");
    std::printf("io_level_dip_switch: %s (status bit 13; on the DAQ PC bridge this is the level "
                "the outputs really have, 0x07 does not change it)\n",
                ((status >> 13) & 1u) != 0u ? "TTL" : "NIM");
    std::printf("io_polarity_0x08: %s\n", hex32(polarity).c_str());
    std::printf("out_mux_0x09: %s\n", hex32(mux_0_to_2).c_str());
    std::printf("out_mux_0x0A: %s\n", hex32(mux_3).c_str());
    std::printf("io_status_set_0x0C: %s\n", hex32(status_set).c_str());
    for (int output = 0; output < kBridgeOutputCount; ++output) {
        const uint32_t mux = output == 3 ? mux_3 : mux_0_to_2;
        const uint32_t function = bridge_output_function(mux, output);
        std::printf("OUT%d: function %s, polarity %s, now %s\n", output,
                    bridge_output_function_name(function).c_str(),
                    ((polarity >> output) & 1u) != 0u ? "inverted" : "direct",
                    ((io_status >> output) & 1u) != 0u ? "high" : "low");
    }
    std::fflush(stdout);
}

}  // namespace

void command_bridge(const ConnectionConfig& connection, int output, std::optional<bool> is_nim,
                    std::optional<bool> is_high) {
    const V4718Registers bridge(connection);
    if (is_nim) {
        const uint32_t io_level = bridge.read(kBridgeIoLevelRegister);
        const uint32_t new_io_level = with_bridge_io_level(io_level, *is_nim);
        bridge.write(kBridgeIoLevelRegister, new_io_level);
        std::printf("I/O level register: %s -> %s (register 0x07: %s -> %s)\n",
                    are_bridge_ios_nim(io_level, bridge.read(kBridgeStatusRegister)) ? "NIM"
                                                                                   : "TTL",
                    *is_nim ? "NIM" : "TTL", hex32(io_level).c_str(),
                    hex32(new_io_level).c_str());
    }
    if (is_high) {
        const uint32_t mux_register = bridge_mux_register(output);
        const uint32_t mux = bridge.read(mux_register);
        const uint32_t new_mux =
            with_bridge_output_function(mux, output, kBridgeFunctionRegisterSetStatus);
        if (new_mux != mux) {
            std::printf("OUT%d function: %s -> %s (register %s: %s -> %s)\n", output,
                        bridge_output_function_name(bridge_output_function(mux, output)).c_str(),
                        bridge_output_function_name(kBridgeFunctionRegisterSetStatus).c_str(),
                        hex32(mux_register).c_str(), hex32(mux).c_str(), hex32(new_mux).c_str());
            bridge.write(mux_register, new_mux);
        }
        const uint32_t status_set = bridge.read(kBridgeIoStatusSetRegister);
        bridge.write(kBridgeIoStatusSetRegister,
                     with_bridge_output_level(status_set, output, *is_high));
        std::printf("OUT%d set %s\n", output, *is_high ? "high" : "low");
    }
    print_outputs(bridge);
}
