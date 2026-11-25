// libSceGnmDriver: functions that write packets into title command buffers.
//
// Each returns the number of dwords written; titles advance their write pointer by it.

#include <stdexcept>
#include <string>

#include "pm4.hpp"
#include "ps4/libSceGnmDriver.h"

namespace {

uint32_t write_driver_packet(const char* fn, uint32_t* cmd, uint32_t num_dwords, ps4::gnm::pm4::DriverCommand c) {
    namespace pm4 = ps4::gnm::pm4;
    if (cmd == nullptr) throw std::invalid_argument(std::string(fn) + ": null command buffer");
    if (num_dwords < pm4::kDriverPacketDwords) {
        throw std::invalid_argument(std::string(fn) + ": " + std::to_string(num_dwords) +
                                    " dwords of space, " + std::to_string(pm4::kDriverPacketDwords) + " needed");
    }
    cmd[0] = pm4::make_type3(pm4::kNop, pm4::kDriverPacketDwords - 1);
    cmd[1] = pm4::kDriverTag;
    cmd[2] = static_cast<uint32_t>(c);
    return pm4::kDriverPacketDwords;
}

}  // namespace

namespace ps4::libSceGnmDriver {

uint32_t sceGnmDispatchInitDefaultHardwareState(uint32_t* cmd, uint32_t num_dwords) {
    return write_driver_packet("sceGnmDispatchInitDefaultHardwareState", cmd, num_dwords,
                               gnm::pm4::DriverCommand::ResetComputeState);
}

uint32_t sceGnmDrawInitDefaultHardwareState350(uint32_t* cmd, uint32_t num_dwords) {
    return write_driver_packet("sceGnmDrawInitDefaultHardwareState350", cmd, num_dwords,
                               gnm::pm4::DriverCommand::ResetGraphicsState);
}

uint32_t sceGnmDrawInitToDefaultContextState400(uint32_t* cmd, uint32_t num_dwords) {
    return write_driver_packet("sceGnmDrawInitToDefaultContextState400", cmd, num_dwords,
                               gnm::pm4::DriverCommand::ResetContextState);
}

}  // namespace ps4::libSceGnmDriver

// ---- Guest entry points -------------------------------------------------------
namespace gd = ps4::libSceGnmDriver;

extern "C" {

PS4_API uint32_t PS4_SYSV_ABI sceGnmDispatchInitDefaultHardwareState(uint32_t* cmd, uint32_t num_dwords) {
    return ps4::guest_call<&gd::sceGnmDispatchInitDefaultHardwareState>("sceGnmDispatchInitDefaultHardwareState",
                                                                        cmd, num_dwords);
}
PS4_REGISTER_NID("nF6bFRUBRAU", "sceGnmDispatchInitDefaultHardwareState", sceGnmDispatchInitDefaultHardwareState);

PS4_API uint32_t PS4_SYSV_ABI sceGnmDrawInitDefaultHardwareState350(uint32_t* cmd, uint32_t num_dwords) {
    return ps4::guest_call<&gd::sceGnmDrawInitDefaultHardwareState350>("sceGnmDrawInitDefaultHardwareState350", cmd,
                                                                       num_dwords);
}
PS4_REGISTER_NID("yb2cRhagD1I", "sceGnmDrawInitDefaultHardwareState350", sceGnmDrawInitDefaultHardwareState350);

PS4_API uint32_t PS4_SYSV_ABI sceGnmDrawInitToDefaultContextState400(uint32_t* cmd, uint32_t num_dwords) {
    return ps4::guest_call<&gd::sceGnmDrawInitToDefaultContextState400>("sceGnmDrawInitToDefaultContextState400",
                                                                        cmd, num_dwords);
}
PS4_REGISTER_NID("im2ZuItabu4", "sceGnmDrawInitToDefaultContextState400", sceGnmDrawInitToDefaultContextState400);

}  // extern "C"
