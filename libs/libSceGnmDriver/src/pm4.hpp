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

// IT opcodes (type-3 packets), as in the Linux amdgpu CIK header (cikd.h).
inline constexpr uint32_t kClearState = 0x12;
inline constexpr uint32_t kIndexBufferSize = 0x13;   // body: index count
inline constexpr uint32_t kDispatchIndirect = 0x16;  // body: argument offset, initiator
inline constexpr uint32_t kDrawIndexIndirect = 0x25;
inline constexpr uint32_t kIndexBase = 0x26;         // body: address lo, address hi
inline constexpr uint32_t kDrawIndex2 = 0x27;        // body: max size, base lo, base hi, count, initiator
inline constexpr uint32_t kContextControl = 0x28;
inline constexpr uint32_t kNumInstances = 0x2F;      // body: instance count
inline constexpr uint32_t kDrawIndexOffset2 = 0x35;  // body: max size, offset, count, initiator
inline constexpr uint32_t kPfpSyncMe = 0x42;
inline constexpr uint32_t kSurfaceSync = 0x43;
inline constexpr uint32_t kNop = 0x10;
inline constexpr uint32_t kSetBase = 0x11;  // body: base index, address lo, address hi
inline constexpr uint32_t kBaseIndirectArgs = 1;  // where DRAW_INDIRECT / DISPATCH_INDIRECT read arguments
inline constexpr uint32_t kDispatchDirect = 0x15;  // body: groups x, y, z, initiator (bit 0: compute shader enable)
inline constexpr uint32_t kDrawIndirect = 0x24;  // body: data offset, base-vertex reg, start-instance reg, initiator
inline constexpr uint32_t kIndexType = 0x2A;  // body: 0 = 16-bit, 1 = 32-bit indices
inline constexpr uint32_t kDrawIndexAuto = 0x2D;
inline constexpr uint32_t kIndirectBufferConst = 0x33;
// Constant engine (CE) packets and the CE / DE counters that keep it in step with the draw
// engine (AMD's Sea Islands PM4 packet reference).
inline constexpr uint32_t kLoadConstRam = 0x80;         // body: address lo, hi, dwords [14:0], CE RAM byte offset [15:0]
inline constexpr uint32_t kWriteConstRam = 0x81;        // body: CE RAM byte offset [15:0], data...
inline constexpr uint32_t kDumpConstRam = 0x83;         // body: CE RAM byte offset [15:0], dwords [14:0], address lo, hi
inline constexpr uint32_t kIncrementCeCounter = 0x84;
inline constexpr uint32_t kIncrementDeCounter = 0x85;
inline constexpr uint32_t kWaitOnCeCounter = 0x86;      // DE: until the CE counter is past the DE counter
inline constexpr uint32_t kWaitOnDeCounterDiff = 0x88;  // CE: until CE counter - DE counter < body[0]
inline constexpr uint32_t kCeRamBytes = 48 * 1024;
inline constexpr uint32_t kWriteData = 0x37;
inline constexpr uint32_t kWaitRegMem = 0x3C;
inline constexpr uint32_t kIndirectBuffer = 0x3F;
inline constexpr uint32_t kEventWrite = 0x46;
inline constexpr uint32_t kEventWriteEop = 0x47;
inline constexpr uint32_t kEventWriteEos = 0x48;  // body: event, address lo, address hi | COMMAND << 29, data
inline constexpr uint32_t kEosStoreData = 2;      // COMMAND 2: store the 32-bit data dword (1: GDS data)
inline constexpr uint32_t kReleaseMem = 0x49;
inline constexpr uint32_t kDmaData = 0x50;
inline constexpr uint32_t kAcquireMem = 0x58;
inline constexpr uint32_t kSetConfigReg = 0x68;
inline constexpr uint32_t kSetContextReg = 0x69;
inline constexpr uint32_t kSetShReg = 0x76;
inline constexpr uint32_t kSetQueueReg = 0x78;  // body: queue id [31:16], register [15:0], values
inline constexpr uint32_t kSetUconfigReg = 0x79;

// DRAW_INDEX_AUTO body: index count, then the draw initiator (SOURCE_SELECT 2: auto index).
inline constexpr uint32_t kDrawInitiatorDma = 0;        // VGT_DRAW_INITIATOR source: indices fetched from memory
inline constexpr uint32_t kDrawInitiatorAutoIndex = 2;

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

// DMA_DATA (layout as in the Linux amdgpu CIK header): control dword SRC_SEL bits 30:29,
// DST_SEL bits 21:20, CP_SYNC bit 31; command dword BYTE_COUNT bits 20:0, SAS bit 26 / DAS
// bit 27 (1 = register space), SAIC bit 28 / DAIC bit 29 (taken as 1 = no address increment).
inline constexpr uint32_t kDmaSrcAddress = 0, kDmaSrcGds = 1, kDmaSrcData = 2, kDmaSrcAddressL2 = 3;
inline constexpr uint32_t kDmaDstAddress = 0, kDmaDstGds = 1, kDmaDstAddressL2 = 3;

/// CP_DMA_READ_TAGS (byte address 0x3022C, dword register 0xC08B). A DMA from memory into this
/// register, without destination increment, only makes the command processor read the memory:
/// it prefetches it into the GPU's L2 cache.
inline constexpr uint64_t kCpDmaReadTagsByte = 0x3022C;

/// Global data share: on-chip memory shared by all queues (shader counters, append buffers).
inline constexpr uint32_t kGdsBytes = 64 * 1024;

// WAIT_REG_MEM control: FUNCTION bits 2:0, MEM_SPACE bit 4 (1 = memory).
enum class Compare : uint32_t { Always = 0, Less = 1, LessEqual = 2, Equal = 3, NotEqual = 4, GreaterEqual = 5, Greater = 6 };

// EVENT_WRITE_EOP / RELEASE_MEM: DATA_SEL bits 31:29 and INT_SEL bits 25:24 (EOP) / 26:24 (RELEASE_MEM).
inline constexpr uint32_t kDataSelNone = 0;
inline constexpr uint32_t kDataSelLow32 = 1;
inline constexpr uint32_t kDataSel64 = 2;
inline constexpr uint32_t kDataSelGpuCounter = 3;     // "send 64bit GPU counter value"
inline constexpr uint32_t kDataSelSystemCounter = 4;  // "send 64bit sys counter value"
// The counters' rates are our model (not in our references): the GPU counter at the PS4 GPU's
// 800 MHz core clock, the system counter at a 100 MHz reference clock.
inline constexpr uint64_t kGpuCounterHz = 800000000;
inline constexpr uint64_t kSystemCounterHz = 100000000;
inline constexpr uint32_t kIntSelNone = 0;

// Interrupt sources, as Gnm equeue event ids: compute pipe p's RELEASE_MEM raises p, the
// graphics ring's end of pipe raises 0x40.
inline constexpr uint32_t kInterruptCompute0 = 0x00;
inline constexpr uint32_t kInterruptGfxEop = 0x40;

// ---- Driver-private packets ----------------------------------------------------
// Commands that only this driver's command processor executes, written by sceGnm* functions
// into title command buffers: a NOP whose body is [kDriverTag, command]. Real hardware would
// skip them as NOPs; their meaning is our own definition.
inline constexpr uint32_t kDriverTag = 0x6C723470u;  // "p4rl"
inline constexpr uint32_t kDriverPacketDwords = 3;    // header + tag + command
enum class DriverCommand : uint32_t {
    ResetComputeState = 1,   // compute (SH) registers to their defaults
    ResetGraphicsState = 2,  // graphics SH + context registers to their defaults
    ResetContextState = 3,   // context registers to their defaults
};

// Shader-stage registers (dword register indexes; GFX7 values as in the Linux amdgpu header
// gfx_7_2_d.h).
inline constexpr uint32_t kComputePgmLo = 0x2E0C;        // + COMPUTE_PGM_HI
inline constexpr uint32_t kComputePgmRsrc1 = 0x2E12;     // + COMPUTE_PGM_RSRC2
inline constexpr uint32_t kComputeNumThreadX = 0x2E07;   // + Y, Z
inline constexpr uint32_t kSpiShaderPgmLoLs = 0x2D48;  // + HI_LS, RSRC1_LS, RSRC2_LS follow
inline constexpr uint32_t kSpiShaderPgmLoGs = 0x2C88;  // + HI_GS, RSRC1_GS, RSRC2_GS follow
inline constexpr uint32_t kVgtGsOutPrimType = 0xA29B;
inline constexpr uint32_t kVgtGsInstanceCnt = 0xA2E4;
inline constexpr uint32_t kVgtStrmoutConfig = 0xA2E5;
inline constexpr uint32_t kSpiShaderPgmLoEs = 0x2CC8;  // + HI_ES, RSRC1_ES, RSRC2_ES follow
inline constexpr uint32_t kSpiShaderPgmLoHs = 0x2D08;  // + HI_HS, RSRC1_HS, RSRC2_HS follow
inline constexpr uint32_t kVgtHosMaxTessLevel = 0xA286;  // + VGT_HOS_MIN_TESS_LEVEL
inline constexpr uint32_t kVgtLsHsConfig = 0xA2D6;
inline constexpr uint32_t kVgtTfParam = 0xA2DB;
inline constexpr uint32_t kVgtShaderStagesEn = 0xA2D5;  // LS_EN [1:0], HS_EN [2], ES_EN [4:3], GS_EN [5], VS_EN [7:6]
inline constexpr uint32_t kSpiShaderPgmLoVs = 0x2C48;  // + HI_VS, RSRC1_VS, RSRC2_VS follow
inline constexpr uint32_t kSpiVsOutConfig = 0xA1B1;
inline constexpr uint32_t kSpiShaderPosFormat = 0xA1C3;
inline constexpr uint32_t kPaClVsOutCntl = 0xA207;
inline constexpr uint32_t kSpiShaderPgmLoPs = 0x2C08;  // + HI_PS, RSRC1_PS, RSRC2_PS follow
inline constexpr uint32_t kSpiShaderZFormat = 0xA1C4;  // + SPI_SHADER_COL_FORMAT
inline constexpr uint32_t kSpiPsInputEna = 0xA1B3;     // + SPI_PS_INPUT_ADDR
inline constexpr uint32_t kSpiPsInControl = 0xA1B6;
inline constexpr uint32_t kSpiBarycCntl = 0xA1B8;
inline constexpr uint32_t kDbShaderControl = 0xA203;
// IA_MULTI_VGT_PARAM: PRIMGROUP_SIZE [15:0] (minus one), PARTIAL_VS_WAVE_ON [16],
// SWITCH_ON_EOP [17], PARTIAL_ES_WAVE_ON [18], SWITCH_ON_EOI [19], WD_SWITCH_ON_EOP [20].
// How the hardware splits work between its geometry engines: nothing a draw's result depends on.
inline constexpr uint32_t kIaMultiVgtParam = 0xA2AA;
inline constexpr uint32_t kCbShaderMask = 0xA08F;

// Register ranges the driver commands reset (dword register indexes, inclusive begin, exclusive end).
inline constexpr uint32_t kComputeShRegBegin = 0x2E00, kComputeShRegEnd = 0x2E80;
inline constexpr uint32_t kGraphicsShRegBegin = 0x2C00, kGraphicsShRegEnd = 0x2E00;
inline constexpr uint32_t kContextRegBegin = 0xA000, kContextRegEnd = 0xA400;

}  // namespace ps4::gnm::pm4
