#pragma once
// PM4 command packets: the command stream format of AMD GCN GPUs, which PS4 command buffers use.
//
// Facts from AMD's public GCN documentation (PM4 packet format and IT opcodes of the Southern /
// Sea Islands programming guides). Only the values the driver handles are listed.

#include <cstdint>

namespace ps4::gnm::pm4 {

// Packet header: bits 31:30 type. Type 3: bits 29:16 body length in dwords minus one,
// bits 15:8 opcode, bit 1 shader type (1 = compute), bit 0 predicate.
inline constexpr uint32_t type(uint32_t header) { return header >> 30; }
inline constexpr uint32_t body_dwords(uint32_t header) { return ((header >> 16) & 0x3FFFu) + 1; }
inline constexpr uint32_t opcode(uint32_t header) { return (header >> 8) & 0xFFu; }
inline constexpr uint32_t make_type3(uint32_t op, uint32_t body) {
    return (3u << 30) | (((body - 1) & 0x3FFFu) << 16) | ((op & 0xFFu) << 8);
}
/// Type 2: a one-dword filler.
inline constexpr uint32_t kType2Filler = 0x80000000u;

// IT opcodes (type-3 packets).
inline constexpr uint32_t kNop = 0x10;
inline constexpr uint32_t kIndirectBufferConst = 0x33;
inline constexpr uint32_t kWriteData = 0x37;
inline constexpr uint32_t kWaitRegMem = 0x3C;
inline constexpr uint32_t kIndirectBuffer = 0x3F;
inline constexpr uint32_t kEventWrite = 0x46;
inline constexpr uint32_t kEventWriteEop = 0x47;
inline constexpr uint32_t kReleaseMem = 0x49;
inline constexpr uint32_t kAcquireMem = 0x58;
inline constexpr uint32_t kSetConfigReg = 0x68;
inline constexpr uint32_t kSetContextReg = 0x69;
inline constexpr uint32_t kSetShReg = 0x76;
inline constexpr uint32_t kSetUconfigReg = 0x79;

// Register spaces: SET_*_REG offsets are relative to these dword register indexes.
inline constexpr uint32_t kConfigRegBase = 0x2000;
inline constexpr uint32_t kShRegBase = 0x2C00;
inline constexpr uint32_t kContextRegBase = 0xA000;
inline constexpr uint32_t kUconfigRegBase = 0xC000;

// WRITE_DATA control (dword 1): DST_SEL bits 11:8.
inline constexpr uint32_t kWriteDstRegister = 0;
inline constexpr uint32_t kWriteDstMemorySync = 1;
inline constexpr uint32_t kWriteDstTcL2 = 2;
inline constexpr uint32_t kWriteDstGds = 3;
inline constexpr uint32_t kWriteDstMemoryAsync = 5;

// WAIT_REG_MEM control: FUNCTION bits 2:0, MEM_SPACE bit 4 (1 = memory).
enum class Compare : uint32_t { Always = 0, Less = 1, LessEqual = 2, Equal = 3, NotEqual = 4, GreaterEqual = 5, Greater = 6 };

// EVENT_WRITE_EOP / RELEASE_MEM: DATA_SEL bits 31:29 and INT_SEL bits 25:24 (EOP) / 26:24 (RELEASE_MEM).
inline constexpr uint32_t kDataSelNone = 0;
inline constexpr uint32_t kDataSelLow32 = 1;
inline constexpr uint32_t kDataSel64 = 2;
inline constexpr uint32_t kDataSelGpuClock = 3;
inline constexpr uint32_t kIntSelNone = 0;

}  // namespace ps4::gnm::pm4
