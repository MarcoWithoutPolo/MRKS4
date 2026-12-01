// libSceGnmDriver: functions that write packets into title command buffers.
//
// Each returns the number of dwords written; titles advance their write pointer by it.

#include <cstdio>
#include <stdexcept>
#include <initializer_list>
#include <string>

#include "pm4.hpp"
#include "ps4/libSceGnmDriver.h"
#include "ps4/libSceVideoOut.h"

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

/// Appends PM4 packets to a title command buffer of a fixed size, then pads it with one NOP.
class PacketWriter {
public:
    PacketWriter(const char* fn, uint32_t* cmd, uint32_t size) : fn_(fn), cmd_(cmd), size_(size) {
        if (cmd == nullptr) throw std::invalid_argument(std::string(fn) + ": null command buffer");
    }
    void set_regs(uint32_t op, uint32_t base, uint32_t first, std::initializer_list<uint32_t> values) {
        namespace pm4 = ps4::gnm::pm4;
        need(2 + static_cast<uint32_t>(values.size()));
        cmd_[used_++] = pm4::make_type3(op, 1 + static_cast<uint32_t>(values.size()));
        cmd_[used_++] = first - base;
        for (uint32_t v : values) cmd_[used_++] = v;
    }
    void packet(uint32_t op, std::initializer_list<uint32_t> body, bool predicate = false) {
        need(1 + static_cast<uint32_t>(body.size()));
        cmd_[used_++] = ps4::gnm::pm4::make_type3(op, static_cast<uint32_t>(body.size())) | (predicate ? 1u : 0u);
        for (uint32_t v : body) cmd_[used_++] = v;
    }
    void sh(uint32_t first, std::initializer_list<uint32_t> values) {
        set_regs(ps4::gnm::pm4::kSetShReg, ps4::gnm::pm4::kShRegBase, first, values);
    }
    void context(uint32_t first, std::initializer_list<uint32_t> values) {
        set_regs(ps4::gnm::pm4::kSetContextReg, ps4::gnm::pm4::kContextRegBase, first, values);
    }
    /// Pads the rest of the buffer with a NOP (at least 2 dwords left, or none).
    void finish() {
        namespace pm4 = ps4::gnm::pm4;
        const uint32_t left = size_ - used_;
        if (left == 1) throw std::invalid_argument(std::string(fn_) + ": 1 dword left over, cannot pad with a NOP");
        if (left >= 2) {
            cmd_[used_] = pm4::make_type3(pm4::kNop, left - 1);
            for (uint32_t k = 1; k < left; ++k) cmd_[used_ + k] = 0;
        }
        used_ = size_;
    }

private:
    void need(uint32_t dwords) const {
        if (used_ + dwords > size_) {
            throw std::invalid_argument(std::string(fn_) + ": " + std::to_string(size_) + " dwords of space are too few");
        }
    }
    const char* fn_;
    uint32_t* cmd_;
    uint32_t size_;
    uint32_t used_ = 0;
};

// A title's debug marker: one NOP filling the `num_dwords` it reserved, whose body is a zero
// dword (never the driver tag, so the command processor skips it) and then the label's bytes,
// cut short if they do not fit. The label is for tools reading command buffers; it has no
// effect on what is drawn.
int32_t write_marker(const char* fn, uint32_t* cmd, uint32_t num_dwords, const char* label) {
    namespace pm4 = ps4::gnm::pm4;
    if (cmd == nullptr) throw std::invalid_argument(std::string(fn) + ": null command buffer");
    if (num_dwords < 2) throw std::invalid_argument(std::string(fn) + ": " + std::to_string(num_dwords) + " dwords of space, 2 needed");
    cmd[0] = pm4::make_type3(pm4::kNop, num_dwords - 1);
    for (uint32_t k = 1; k < num_dwords; ++k) cmd[k] = 0;
    if (label != nullptr) {
        auto* bytes = reinterpret_cast<unsigned char*>(cmd + 2);
        const std::size_t room = (num_dwords - 2) * 4u;
        for (std::size_t i = 0; i + 1 < room && label[i] != 0; ++i) bytes[i] = static_cast<unsigned char>(label[i]);
    }
    return PS4_OK;
}

constexpr uint32_t kWaitMemoryEqual = 0x10u | 3u;  // WAIT_REG_MEM: MEM_SPACE memory, FUNCTION equal
constexpr uint32_t kWaitPollInterval = 10;

}  // namespace

namespace ps4::libSceGnmDriver {

namespace {
// A shader modifier: RSRC1 fields the fetch shader needs (VGPRS, SGPRS, VGPR_COMP_CNT), each
// raised to at least the modifier's (see sceGnmSetVsShader). Other bits are not understood.
uint32_t modified_rsrc1(const char* fn, uint32_t rsrc1, uint32_t modifier) {
    constexpr uint32_t kVgprs = 0x3Fu, kSgprs = 0xFu << 6, kCompCnt = 3u << 24;
    if ((modifier & ~(kVgprs | kSgprs | kCompCnt)) != 0) {
        char text[112];
        std::snprintf(text, sizeof text, "%s: shader modifier 0x%08x has bits not modelled yet", fn, modifier);
        throw std::runtime_error(text);
    }
    for (const uint32_t field : {kVgprs, kSgprs, kCompCnt}) {
        if ((modifier & field) > (rsrc1 & field)) rsrc1 = (rsrc1 & ~field) | (modifier & field);
    }
    return rsrc1;
}
}  // namespace

int32_t sceGnmSetLsShader(uint32_t* cmd, uint32_t num_dwords, const LsStageRegisters* regs, uint32_t modifier) {
    namespace pm4 = gnm::pm4;
    if (regs == nullptr) throw std::invalid_argument("sceGnmSetLsShader: null registers");
    const uint32_t rsrc1 = modified_rsrc1("sceGnmSetLsShader", regs->spi_shader_pgm_rsrc1, modifier);
    PacketWriter w("sceGnmSetLsShader", cmd, num_dwords);
    w.sh(pm4::kSpiShaderPgmLoLs, {regs->spi_shader_pgm_lo, regs->spi_shader_pgm_hi, rsrc1, regs->spi_shader_pgm_rsrc2});
    w.finish();
    return PS4_OK;
}

int32_t sceGnmSetEsShader(uint32_t* cmd, uint32_t num_dwords, const EsStageRegisters* regs, uint32_t modifier) {
    namespace pm4 = gnm::pm4;
    if (regs == nullptr) throw std::invalid_argument("sceGnmSetEsShader: null registers");
    const uint32_t rsrc1 = modified_rsrc1("sceGnmSetEsShader", regs->spi_shader_pgm_rsrc1, modifier);
    PacketWriter w("sceGnmSetEsShader", cmd, num_dwords);
    w.sh(pm4::kSpiShaderPgmLoEs, {regs->spi_shader_pgm_lo, regs->spi_shader_pgm_hi, rsrc1, regs->spi_shader_pgm_rsrc2});
    w.finish();
    return PS4_OK;
}

int32_t sceGnmSetGsShader(uint32_t* cmd, uint32_t num_dwords, const GsStageRegisters* regs) {
    namespace pm4 = gnm::pm4;
    if (regs == nullptr) throw std::invalid_argument("sceGnmSetGsShader: null registers");
    static bool said = false;
    if (!said) {
        said = true;
        std::fprintf(stderr, "[ps4] sceGnmSetGsShader: first call: %u dwords; program 0x%x:%x, rsrc1 0x%x, rsrc2 0x%x, STRMOUT_CONFIG 0x%x, OUT_PRIM_TYPE 0x%x, INSTANCE_CNT 0x%x\n",
                     num_dwords, regs->spi_shader_pgm_hi, regs->spi_shader_pgm_lo, regs->spi_shader_pgm_rsrc1, regs->spi_shader_pgm_rsrc2,
                     regs->vgt_strmout_config, regs->vgt_gs_out_prim_type, regs->vgt_gs_instance_cnt);
    }
    PacketWriter w("sceGnmSetGsShader", cmd, num_dwords);
    w.sh(pm4::kSpiShaderPgmLoGs, {regs->spi_shader_pgm_lo, regs->spi_shader_pgm_hi, regs->spi_shader_pgm_rsrc1, regs->spi_shader_pgm_rsrc2});
    w.context(pm4::kVgtStrmoutConfig, {regs->vgt_strmout_config});
    w.context(pm4::kVgtGsOutPrimType, {regs->vgt_gs_out_prim_type});
    w.context(pm4::kVgtGsInstanceCnt, {regs->vgt_gs_instance_cnt});
    w.finish();
    return PS4_OK;
}

int32_t sceGnmSetHsShader(uint32_t* cmd, uint32_t num_dwords, const HsStageRegisters* regs, uint32_t ls_hs_config) {
    namespace pm4 = gnm::pm4;
    if (regs == nullptr) throw std::invalid_argument("sceGnmSetHsShader: null registers");
    static bool said = false;
    if (!said) {
        said = true;
        std::fprintf(stderr, "[ps4] sceGnmSetHsShader: first call: %u dwords; program 0x%x:%x, rsrc1 0x%x, rsrc2 0x%x, TF_PARAM 0x%x, tess levels 0x%x / 0x%x; LS_HS_CONFIG 0x%x\n",
                     num_dwords, regs->spi_shader_pgm_hi, regs->spi_shader_pgm_lo, regs->spi_shader_pgm_rsrc1, regs->spi_shader_pgm_rsrc2,
                     regs->vgt_tf_param, regs->vgt_hos_max_tess_level, regs->vgt_hos_min_tess_level, ls_hs_config);
    }
    PacketWriter w("sceGnmSetHsShader", cmd, num_dwords);
    w.sh(pm4::kSpiShaderPgmLoHs, {regs->spi_shader_pgm_lo, regs->spi_shader_pgm_hi, regs->spi_shader_pgm_rsrc1, regs->spi_shader_pgm_rsrc2});
    w.context(pm4::kVgtTfParam, {regs->vgt_tf_param});
    w.context(pm4::kVgtHosMaxTessLevel, {regs->vgt_hos_max_tess_level, regs->vgt_hos_min_tess_level});
    w.context(pm4::kVgtLsHsConfig, {ls_hs_config});
    w.finish();
    return PS4_OK;
}

int32_t sceGnmSetVsShader(uint32_t* cmd, uint32_t num_dwords, const VsStageRegisters* regs, uint32_t modifier) {
    namespace pm4 = gnm::pm4;
    if (regs == nullptr) throw std::invalid_argument("sceGnmSetVsShader: null registers");
    const uint32_t rsrc1 = modified_rsrc1("sceGnmSetVsShader", regs->spi_shader_pgm_rsrc1, modifier);
    PacketWriter w("sceGnmSetVsShader", cmd, num_dwords);
    w.sh(pm4::kSpiShaderPgmLoVs, {regs->spi_shader_pgm_lo, regs->spi_shader_pgm_hi, rsrc1, regs->spi_shader_pgm_rsrc2});
    w.context(pm4::kSpiVsOutConfig, {regs->spi_vs_out_config});
    w.context(pm4::kSpiShaderPosFormat, {regs->spi_shader_pos_format});
    w.context(pm4::kPaClVsOutCntl, {regs->pa_cl_vs_out_cntl});
    w.finish();
    return PS4_OK;
}

int32_t sceGnmSetPsShader350(uint32_t* cmd, uint32_t num_dwords, const PsStageRegisters* regs) {
    namespace pm4 = gnm::pm4;
    // No registers: the pixel stage is off (a depth-only draw, as God of War's shadow passes).
    // The same registers are written, all zero: program address 0 (the command processor and
    // renderer draw with no pixel shader), no colour or depth exports, no colour channel written.
    static const PsStageRegisters kDisabled{};
    if (regs == nullptr) regs = &kDisabled;
    PacketWriter w("sceGnmSetPsShader350", cmd, num_dwords);
    w.sh(pm4::kSpiShaderPgmLoPs, {regs->spi_shader_pgm_lo, regs->spi_shader_pgm_hi, regs->spi_shader_pgm_rsrc1,
                                  regs->spi_shader_pgm_rsrc2});
    w.context(pm4::kSpiShaderZFormat, {regs->spi_shader_z_format, regs->spi_shader_col_format});
    w.context(pm4::kSpiPsInputEna, {regs->spi_ps_input_ena, regs->spi_ps_input_addr});
    w.context(pm4::kSpiPsInControl, {regs->spi_ps_in_control});
    w.context(pm4::kSpiBarycCntl, {regs->spi_baryc_cntl});
    w.context(pm4::kDbShaderControl, {regs->db_shader_control});
    w.context(pm4::kCbShaderMask, {regs->cb_shader_mask});
    w.finish();
    return PS4_OK;
}

int32_t sceGnmDrawIndexAuto(uint32_t* cmd, uint32_t num_dwords, uint32_t index_count, uint32_t flags) {
    namespace pm4 = gnm::pm4;
    if ((flags & ~kDrawFlagPredicate) != 0) {
        throw std::runtime_error("sceGnmDrawIndexAuto: draw flags " + std::to_string(flags) + " are not modelled yet");
    }
    PacketWriter w("sceGnmDrawIndexAuto", cmd, num_dwords);
    w.packet(pm4::kDrawIndexAuto, {index_count, pm4::kDrawInitiatorAutoIndex}, (flags & kDrawFlagPredicate) != 0);
    w.finish();
    return PS4_OK;
}

int32_t sceGnmSetCsShaderWithModifier(uint32_t* cmd, uint32_t num_dwords, const CsStageRegisters* regs,
                                      uint32_t modifier) {
    namespace pm4 = gnm::pm4;
    if (regs == nullptr) throw std::invalid_argument("sceGnmSetCsShaderWithModifier: null registers");
    if (modifier != 0) throw std::runtime_error("sceGnmSetCsShaderWithModifier: shader modifiers are not modelled yet");
    PacketWriter w("sceGnmSetCsShaderWithModifier", cmd, num_dwords);
    w.sh(pm4::kComputePgmLo, {regs->compute_pgm_lo, regs->compute_pgm_hi});
    w.sh(pm4::kComputePgmRsrc1, {regs->compute_pgm_rsrc1, regs->compute_pgm_rsrc2});
    w.sh(pm4::kComputeNumThreadX, {regs->compute_num_thread_x, regs->compute_num_thread_y, regs->compute_num_thread_z});
    w.finish();
    return PS4_OK;
}

int32_t sceGnmDrawIndex(uint32_t* cmd, uint32_t num_dwords, uint32_t index_count, const void* index_address,
                        uint32_t flags, uint32_t mode) {
    namespace pm4 = gnm::pm4;
    if ((flags & ~kDrawFlagPredicate) != 0) {
        throw std::runtime_error("sceGnmDrawIndex: draw flags " + std::to_string(flags) + " are not modelled yet");
    }
    if (mode != kDrawIndexFromBuffer && mode != kDrawIndexInline) {
        throw std::runtime_error("sceGnmDrawIndex: mode " + std::to_string(mode) + " is not modelled yet");
    }
    if (index_address == nullptr) throw std::invalid_argument("sceGnmDrawIndex: null index address");
    const auto address = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(index_address));
    PacketWriter w("sceGnmDrawIndex", cmd, num_dwords);
    // DRAW_INDEX_2: max index count, index base, index count, initiator (DMA index source = 0).
    w.packet(pm4::kDrawIndex2, {index_count, static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32),
                                index_count, 0u},
             (flags & kDrawFlagPredicate) != 0);
    w.finish();
    return PS4_OK;
}

int32_t sceGnmDrawIndexOffset(uint32_t* cmd, uint32_t num_dwords, uint32_t index_offset, uint32_t index_count, uint32_t flags) {
    namespace pm4 = gnm::pm4;
    if ((flags & ~kDrawFlagPredicate) != 0) {
        throw std::runtime_error("sceGnmDrawIndexOffset: draw flags " + std::to_string(flags) + " are not modelled yet");
    }
    PacketWriter w("sceGnmDrawIndexOffset", cmd, num_dwords);
    // DRAW_INDEX_OFFSET_2: max index count (the offset plus the count reach no further), the
    // offset into the index buffer, the count, initiator (DMA index source = 0).
    w.packet(pm4::kDrawIndexOffset2, {index_offset + index_count, index_offset, index_count, 0u}, (flags & kDrawFlagPredicate) != 0);
    w.finish();
    return PS4_OK;
}

namespace {

// DRAW_INDIRECT / DRAW_INDEX_INDIRECT: same body, the initiator says where indices come from.
int32_t write_indirect_draw(const char* fn, uint32_t op, uint32_t initiator, uint32_t* cmd, uint32_t num_dwords,
                            uint32_t data_offset, uint32_t shader_stage, uint8_t vertex_offset_sgpr,
                            uint8_t instance_offset_sgpr, uint32_t flags) {
    if ((flags & ~kDrawFlagPredicate) != 0) {
        throw std::runtime_error(std::string(fn) + ": draw flags " + std::to_string(flags) + " are not modelled yet");
    }
    if (shader_stage > 0xFF) throw std::invalid_argument(std::string(fn) + ": shader stage " + std::to_string(shader_stage));
    PacketWriter w(fn, cmd, num_dwords);
    // The register fields carry (stage << 8 | user SGPR); only this driver's processor reads them.
    w.packet(op,
             {data_offset, (shader_stage << 8) | vertex_offset_sgpr, (shader_stage << 8) | instance_offset_sgpr,
              initiator},
             (flags & kDrawFlagPredicate) != 0);
    w.finish();
    return PS4_OK;
}

}  // namespace

int32_t sceGnmDrawIndirect(uint32_t* cmd, uint32_t num_dwords, uint32_t data_offset, uint32_t shader_stage,
                           uint8_t vertex_offset_sgpr, uint8_t instance_offset_sgpr, uint32_t flags) {
    return write_indirect_draw("sceGnmDrawIndirect", gnm::pm4::kDrawIndirect, gnm::pm4::kDrawInitiatorAutoIndex, cmd,
                               num_dwords, data_offset, shader_stage, vertex_offset_sgpr, instance_offset_sgpr, flags);
}

int32_t sceGnmDrawIndexIndirect(uint32_t* cmd, uint32_t num_dwords, uint32_t data_offset, uint32_t shader_stage,
                                uint8_t vertex_offset_sgpr, uint8_t instance_offset_sgpr, uint32_t flags) {
    return write_indirect_draw("sceGnmDrawIndexIndirect", gnm::pm4::kDrawIndexIndirect, gnm::pm4::kDrawInitiatorDma, cmd,
                               num_dwords, data_offset, shader_stage, vertex_offset_sgpr, instance_offset_sgpr, flags);
}

int32_t sceGnmDispatchDirect(uint32_t* cmd, uint32_t num_dwords, uint32_t groups_x, uint32_t groups_y,
                             uint32_t groups_z, uint32_t flags) {
    namespace pm4 = gnm::pm4;
    if ((flags & ~kDrawFlagPredicate) != 0) {
        throw std::runtime_error("sceGnmDispatchDirect: dispatch flags " + std::to_string(flags) + " are not modelled yet");
    }
    PacketWriter w("sceGnmDispatchDirect", cmd, num_dwords);
    w.packet(pm4::kDispatchDirect, {groups_x, groups_y, groups_z, 1u}, (flags & kDrawFlagPredicate) != 0);
    w.finish();
    return PS4_OK;
}

int32_t sceGnmDispatchIndirect(uint32_t* cmd, uint32_t num_dwords, uint32_t data_offset, uint32_t flags) {
    namespace pm4 = gnm::pm4;
    if ((flags & ~kDrawFlagPredicate) != 0) {
        throw std::runtime_error("sceGnmDispatchIndirect: dispatch flags " + std::to_string(flags) + " are not modelled yet");
    }
    if ((data_offset & 3u) != 0) throw std::invalid_argument("sceGnmDispatchIndirect: argument offset " + std::to_string(data_offset) + " is not dword-aligned");
    PacketWriter w("sceGnmDispatchIndirect", cmd, num_dwords);
    // DISPATCH_INDIRECT: the group counts are at the SET_BASE address (indirect arguments) +
    // the offset, then the dispatch initiator.
    w.packet(pm4::kDispatchIndirect, {data_offset, 1u}, (flags & kDrawFlagPredicate) != 0);
    w.finish();
    return PS4_OK;
}

int32_t sceGnmDispatchIndirectOnMec(uint32_t* cmd, uint32_t num_dwords, uint64_t args_address, uint32_t flags) {
    namespace pm4 = gnm::pm4;
    if ((flags & ~kDrawFlagPredicate) != 0) {
        throw std::runtime_error("sceGnmDispatchIndirectOnMec: dispatch flags " + std::to_string(flags) + " are not modelled yet");
    }
    if (args_address == 0 || (args_address & 3u) != 0 || (args_address >> 48) != 0) {
        char text[160];
        std::snprintf(text, sizeof text, "sceGnmDispatchIndirectOnMec: argument address 0x%llx is not a dword-aligned address the packet can carry (48 bits)",
                      static_cast<unsigned long long>(args_address));
        throw std::invalid_argument(text);
    }
    PacketWriter w("sceGnmDispatchIndirectOnMec", cmd, num_dwords);
    // A compute engine's DISPATCH_INDIRECT names the group counts' address itself (no
    // SET_BASE): address low, high, then the dispatch initiator.
    w.packet(pm4::kDispatchIndirect, {static_cast<uint32_t>(args_address), static_cast<uint32_t>(args_address >> 32), 1u},
             (flags & kDrawFlagPredicate) != 0);
    w.finish();
    return PS4_OK;
}

int32_t sceGnmSetVgtControl(uint32_t* cmd, uint32_t num_dwords, uint32_t prim_group_size_minus_one,
                            uint32_t partial_vs_wave_mode, uint32_t wd_switch_only_on_eop_mode) {
    namespace pm4 = gnm::pm4;
    if (prim_group_size_minus_one > 0xFFFFu || partial_vs_wave_mode > 1 || wd_switch_only_on_eop_mode > 1) {
        throw std::invalid_argument("sceGnmSetVgtControl: primitive group size - 1 " + std::to_string(prim_group_size_minus_one) +
                                    ", partial VS wave mode " + std::to_string(partial_vs_wave_mode) + ", WD switch mode " +
                                    std::to_string(wd_switch_only_on_eop_mode) + " out of range");
    }
    PacketWriter w("sceGnmSetVgtControl", cmd, num_dwords);
    w.context(pm4::kIaMultiVgtParam, {prim_group_size_minus_one | partial_vs_wave_mode << 16 | wd_switch_only_on_eop_mode << 20});
    w.finish();
    return PS4_OK;
}

int32_t sceGnmUpdateVsShader(uint32_t* cmd, uint32_t num_dwords, const VsStageRegisters* regs, uint32_t modifier) {
    return sceGnmSetVsShader(cmd, num_dwords, regs, modifier);
}

int32_t sceGnmUpdatePsShader350(uint32_t* cmd, uint32_t num_dwords, const PsStageRegisters* regs) {
    return sceGnmSetPsShader350(cmd, num_dwords, regs);
}

int32_t sceGnmUpdatePsShader(uint32_t* cmd, uint32_t num_dwords, const PsStageRegisters* regs) {
    return sceGnmSetPsShader350(cmd, num_dwords, regs);
}

int32_t sceGnmSetPsShader(uint32_t* cmd, uint32_t num_dwords, const PsStageRegisters* regs) {
    return sceGnmSetPsShader350(cmd, num_dwords, regs);
}

int32_t sceGnmInsertWaitFlipDone(uint32_t* cmd, uint32_t num_dwords, int32_t video_out_handle,
                                 uint32_t display_buffer_index) {
    namespace pm4 = gnm::pm4;
    volatile uint32_t* label =
        libSceVideoOut::flip_pending_label(video_out_handle, static_cast<int32_t>(display_buffer_index));
    if (label == nullptr) {
        throw std::invalid_argument("sceGnmInsertWaitFlipDone: video out handle " + std::to_string(video_out_handle) +
                                    " buffer " + std::to_string(display_buffer_index) + " does not exist");
    }
    const auto address = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(label));
    PacketWriter w("sceGnmInsertWaitFlipDone", cmd, num_dwords);
    // Wait until the label is 0: no flip to this buffer is pending any more.
    w.packet(pm4::kWaitRegMem, {kWaitMemoryEqual, static_cast<uint32_t>(address),
                                static_cast<uint32_t>(address >> 32), 0, 0xFFFFFFFFu, kWaitPollInterval});
    w.finish();
    return PS4_OK;
}

int32_t sceGnmComputeWaitOnAddress(uint32_t* cmd, uint32_t num_dwords, uint64_t address, uint32_t mask, uint32_t compare,
                                   uint32_t reference) {
    namespace pm4 = gnm::pm4;
    // No prototype in our references: the arguments are taken in the order of the compute
    // command buffer's wait-on-address (address, mask, compare function, reference value), and
    // each is checked so that another order fails loudly here instead of waiting on garbage.
    if (address == 0 || address % 4 != 0 || (address >> 48) != 0) {
        throw std::invalid_argument("sceGnmComputeWaitOnAddress: address 0x" + std::to_string(address) +
                                    " is not a 4-byte aligned GPU address (arguments: " + std::to_string(num_dwords) + " dwords, mask " +
                                    std::to_string(mask) + ", compare " + std::to_string(compare) + ", reference " +
                                    std::to_string(reference) + ")");
    }
    if (compare > 6) throw std::invalid_argument("sceGnmComputeWaitOnAddress: compare function " + std::to_string(compare));
    PacketWriter w("sceGnmComputeWaitOnAddress", cmd, num_dwords);
    // WAIT_REG_MEM: MEM_SPACE memory [4], FUNCTION [2:0]; address; reference; mask; poll interval.
    w.packet(pm4::kWaitRegMem, {0x10u | compare, static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32), reference,
                                mask, kWaitPollInterval});
    w.finish();
    return PS4_OK;
}

int32_t sceGnmSetCsShader(uint32_t* cmd, uint32_t num_dwords, const CsStageRegisters* regs) {
    return sceGnmSetCsShaderWithModifier(cmd, num_dwords, regs, 0);
}

int32_t sceGnmInsertPushMarker(uint32_t* cmd, uint32_t num_dwords, const char* label) {
    return write_marker("sceGnmInsertPushMarker", cmd, num_dwords, label);
}

int32_t sceGnmInsertSetMarker(uint32_t* cmd, uint32_t num_dwords, const char* label) {
    return write_marker("sceGnmInsertSetMarker", cmd, num_dwords, label);
}

int32_t sceGnmInsertPopMarker(uint32_t* cmd, uint32_t num_dwords) {
    return write_marker("sceGnmInsertPopMarker", cmd, num_dwords, nullptr);
}

uint32_t sceGnmDispatchInitDefaultHardwareState(uint32_t* cmd, uint32_t num_dwords) {
    return write_driver_packet("sceGnmDispatchInitDefaultHardwareState", cmd, num_dwords,
                               gnm::pm4::DriverCommand::ResetComputeState);
}

uint32_t sceGnmDrawInitDefaultHardwareState350(uint32_t* cmd, uint32_t num_dwords) {
    return write_driver_packet("sceGnmDrawInitDefaultHardwareState350", cmd, num_dwords,
                               gnm::pm4::DriverCommand::ResetGraphicsState);
}

// The SDK 2.00 name of the same call (Bloodborne): the same arguments and packet.
uint32_t sceGnmDrawInitDefaultHardwareState200(uint32_t* cmd, uint32_t num_dwords) {
    return write_driver_packet("sceGnmDrawInitDefaultHardwareState200", cmd, num_dwords,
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

PS4_API uint32_t PS4_SYSV_ABI sceGnmDrawInitDefaultHardwareState200(uint32_t* cmd, uint32_t num_dwords) {
    return ps4::guest_call<&gd::sceGnmDrawInitDefaultHardwareState200>("sceGnmDrawInitDefaultHardwareState200", cmd,
                                                                       num_dwords);
}
PS4_REGISTER_NID("0H2vBYbTLHI", "sceGnmDrawInitDefaultHardwareState200", sceGnmDrawInitDefaultHardwareState200);

PS4_API uint32_t PS4_SYSV_ABI sceGnmDrawInitToDefaultContextState400(uint32_t* cmd, uint32_t num_dwords) {
    return ps4::guest_call<&gd::sceGnmDrawInitToDefaultContextState400>("sceGnmDrawInitToDefaultContextState400",
                                                                        cmd, num_dwords);
}
PS4_REGISTER_NID("im2ZuItabu4", "sceGnmDrawInitToDefaultContextState400", sceGnmDrawInitToDefaultContextState400);

PS4_API int32_t PS4_SYSV_ABI sceGnmSetVsShader(uint32_t* cmd, uint32_t num_dwords, const gd::VsStageRegisters* regs,
                                               uint32_t modifier) {
    return ps4::guest_call<&gd::sceGnmSetVsShader>("sceGnmSetVsShader", cmd, num_dwords, regs, modifier);
}
PS4_REGISTER_NID("gAhCn6UiU4Y", "sceGnmSetVsShader", sceGnmSetVsShader);
PS4_API int32_t PS4_SYSV_ABI sceGnmSetLsShader(uint32_t* cmd, uint32_t num_dwords, const gd::LsStageRegisters* regs,
                                               uint32_t modifier) {
    return ps4::guest_call<&gd::sceGnmSetLsShader>("sceGnmSetLsShader", cmd, num_dwords, regs, modifier);
}
PS4_REGISTER_NID("vckdzbQ46SI", "sceGnmSetLsShader", sceGnmSetLsShader);
PS4_API int32_t PS4_SYSV_ABI sceGnmSetEsShader(uint32_t* cmd, uint32_t num_dwords, const gd::EsStageRegisters* regs,
                                               uint32_t modifier) {
    return ps4::guest_call<&gd::sceGnmSetEsShader>("sceGnmSetEsShader", cmd, num_dwords, regs, modifier);
}
PS4_REGISTER_NID("FUHG8sQ3R58", "sceGnmSetEsShader", sceGnmSetEsShader);
PS4_API int32_t PS4_SYSV_ABI sceGnmSetGsShader(uint32_t* cmd, uint32_t num_dwords, const gd::GsStageRegisters* regs) {
    return ps4::guest_call<&gd::sceGnmSetGsShader>("sceGnmSetGsShader", cmd, num_dwords, regs);
}
PS4_REGISTER_NID("UJwNuMBcUAk", "sceGnmSetGsShader", sceGnmSetGsShader);
PS4_API int32_t PS4_SYSV_ABI sceGnmSetHsShader(uint32_t* cmd, uint32_t num_dwords, const gd::HsStageRegisters* regs,
                                               uint32_t ls_hs_config) {
    return ps4::guest_call<&gd::sceGnmSetHsShader>("sceGnmSetHsShader", cmd, num_dwords, regs, ls_hs_config);
}
PS4_REGISTER_NID("VJNjFtqiF5w", "sceGnmSetHsShader", sceGnmSetHsShader);

PS4_API int32_t PS4_SYSV_ABI sceGnmSetPsShader350(uint32_t* cmd, uint32_t num_dwords,
                                                  const gd::PsStageRegisters* regs) {
    return ps4::guest_call<&gd::sceGnmSetPsShader350>("sceGnmSetPsShader350", cmd, num_dwords, regs);
}
PS4_REGISTER_NID("5uFKckiJYRM", "sceGnmSetPsShader350", sceGnmSetPsShader350);

PS4_API int32_t PS4_SYSV_ABI sceGnmSetPsShader(uint32_t* cmd, uint32_t num_dwords, const gd::PsStageRegisters* regs) {
    return ps4::guest_call<&gd::sceGnmSetPsShader>("sceGnmSetPsShader", cmd, num_dwords, regs);
}
PS4_REGISTER_NID("bQVd5YzCal0", "sceGnmSetPsShader", sceGnmSetPsShader);

PS4_API int32_t PS4_SYSV_ABI sceGnmUpdatePsShader(uint32_t* cmd, uint32_t num_dwords, const gd::PsStageRegisters* regs) {
    return ps4::guest_call<&gd::sceGnmUpdatePsShader>("sceGnmUpdatePsShader", cmd, num_dwords, regs);
}
PS4_REGISTER_NID("4MgRw-bVNQU", "sceGnmUpdatePsShader", sceGnmUpdatePsShader);

PS4_API int32_t PS4_SYSV_ABI sceGnmDrawIndexAuto(uint32_t* cmd, uint32_t num_dwords, uint32_t index_count,
                                                 uint32_t flags) {
    return ps4::guest_call<&gd::sceGnmDrawIndexAuto>("sceGnmDrawIndexAuto", cmd, num_dwords, index_count, flags);
}
PS4_REGISTER_NID("GGsn7jMTxw4", "sceGnmDrawIndexAuto", sceGnmDrawIndexAuto);

PS4_API int32_t PS4_SYSV_ABI sceGnmInsertWaitFlipDone(uint32_t* cmd, uint32_t num_dwords, int32_t video_out_handle,
                                                      uint32_t display_buffer_index) {
    return ps4::guest_call<&gd::sceGnmInsertWaitFlipDone>("sceGnmInsertWaitFlipDone", cmd, num_dwords,
                                                          video_out_handle, display_buffer_index);
}
PS4_REGISTER_NID("1qXLHIpROPE", "sceGnmInsertWaitFlipDone", sceGnmInsertWaitFlipDone);

PS4_API int32_t PS4_SYSV_ABI sceGnmSetCsShader(uint32_t* cmd, uint32_t num_dwords, const gd::CsStageRegisters* regs) {
    return ps4::guest_call<&gd::sceGnmSetCsShader>("sceGnmSetCsShader", cmd, num_dwords, regs);
}
PS4_REGISTER_NID("KXltnCwEJHQ", "sceGnmSetCsShader", sceGnmSetCsShader);

PS4_API int32_t PS4_SYSV_ABI sceGnmComputeWaitOnAddress(uint32_t* cmd, uint32_t num_dwords, uint64_t address, uint32_t mask,
                                                        uint32_t compare, uint32_t reference) {
    return ps4::guest_call<&gd::sceGnmComputeWaitOnAddress>("sceGnmComputeWaitOnAddress", cmd, num_dwords, address, mask, compare,
                                                            reference);
}
PS4_REGISTER_NID("ffrNQOshows", "sceGnmComputeWaitOnAddress", sceGnmComputeWaitOnAddress);

PS4_API int32_t PS4_SYSV_ABI sceGnmInsertPushMarker(uint32_t* cmd, uint32_t num_dwords, const char* label) {
    return ps4::guest_call<&gd::sceGnmInsertPushMarker>("sceGnmInsertPushMarker", cmd, num_dwords, label);
}
PS4_REGISTER_NID("W1Etj-jlW7Y", "sceGnmInsertPushMarker", sceGnmInsertPushMarker);

PS4_API int32_t PS4_SYSV_ABI sceGnmInsertSetMarker(uint32_t* cmd, uint32_t num_dwords, const char* label) {
    return ps4::guest_call<&gd::sceGnmInsertSetMarker>("sceGnmInsertSetMarker", cmd, num_dwords, label);
}
PS4_REGISTER_NID("jiItzS6+22g", "sceGnmInsertSetMarker", sceGnmInsertSetMarker);

PS4_API int32_t PS4_SYSV_ABI sceGnmInsertPopMarker(uint32_t* cmd, uint32_t num_dwords) {
    return ps4::guest_call<&gd::sceGnmInsertPopMarker>("sceGnmInsertPopMarker", cmd, num_dwords);
}
PS4_REGISTER_NID("7qZVNgEu+SY", "sceGnmInsertPopMarker", sceGnmInsertPopMarker);

PS4_API int32_t PS4_SYSV_ABI sceGnmUpdateVsShader(uint32_t* cmd, uint32_t num_dwords, const gd::VsStageRegisters* regs,
                                                  uint32_t modifier) {
    return ps4::guest_call<&gd::sceGnmUpdateVsShader>("sceGnmUpdateVsShader", cmd, num_dwords, regs, modifier);
}
PS4_REGISTER_NID("V31V01UiScY", "sceGnmUpdateVsShader", sceGnmUpdateVsShader);

PS4_API int32_t PS4_SYSV_ABI sceGnmUpdatePsShader350(uint32_t* cmd, uint32_t num_dwords,
                                                     const gd::PsStageRegisters* regs) {
    return ps4::guest_call<&gd::sceGnmUpdatePsShader350>("sceGnmUpdatePsShader350", cmd, num_dwords, regs);
}
PS4_REGISTER_NID("mLVL7N7BVBg", "sceGnmUpdatePsShader350", sceGnmUpdatePsShader350);

PS4_API int32_t PS4_SYSV_ABI sceGnmSetCsShaderWithModifier(uint32_t* cmd, uint32_t num_dwords,
                                                           const gd::CsStageRegisters* regs, uint32_t modifier) {
    return ps4::guest_call<&gd::sceGnmSetCsShaderWithModifier>("sceGnmSetCsShaderWithModifier", cmd, num_dwords, regs,
                                                               modifier);
}
PS4_REGISTER_NID("Kx-h-nWQJ8A", "sceGnmSetCsShaderWithModifier", sceGnmSetCsShaderWithModifier);

PS4_API int32_t PS4_SYSV_ABI sceGnmDispatchDirect(uint32_t* cmd, uint32_t num_dwords, uint32_t groups_x,
                                                  uint32_t groups_y, uint32_t groups_z, uint32_t flags) {
    return ps4::guest_call<&gd::sceGnmDispatchDirect>("sceGnmDispatchDirect", cmd, num_dwords, groups_x, groups_y,
                                                      groups_z, flags);
}
PS4_REGISTER_NID("0BzLGljcwBo", "sceGnmDispatchDirect", sceGnmDispatchDirect);

PS4_API int32_t PS4_SYSV_ABI sceGnmDispatchIndirect(uint32_t* cmd, uint32_t num_dwords, uint32_t data_offset, uint32_t flags) {
    return ps4::guest_call<&gd::sceGnmDispatchIndirect>("sceGnmDispatchIndirect", cmd, num_dwords, data_offset, flags);
}
PS4_REGISTER_NID("Z43vKp5k7r0", "sceGnmDispatchIndirect", sceGnmDispatchIndirect);

PS4_API int32_t PS4_SYSV_ABI sceGnmDispatchIndirectOnMec(uint32_t* cmd, uint32_t num_dwords, uint64_t args_address, uint32_t flags) {
    return ps4::guest_call<&gd::sceGnmDispatchIndirectOnMec>("sceGnmDispatchIndirectOnMec", cmd, num_dwords, args_address, flags);
}
PS4_REGISTER_NID("wED4ZXCFJT0", "sceGnmDispatchIndirectOnMec", sceGnmDispatchIndirectOnMec);

PS4_API int32_t PS4_SYSV_ABI sceGnmSetVgtControl(uint32_t* cmd, uint32_t num_dwords, uint32_t prim_group_size_minus_one,
                                                 uint32_t partial_vs_wave_mode, uint32_t wd_switch_only_on_eop_mode) {
    return ps4::guest_call<&gd::sceGnmSetVgtControl>("sceGnmSetVgtControl", cmd, num_dwords, prim_group_size_minus_one,
                                                    partial_vs_wave_mode, wd_switch_only_on_eop_mode);
}
PS4_REGISTER_NID("cFCp0NX8wf0", "sceGnmSetVgtControl", sceGnmSetVgtControl);

PS4_API int32_t PS4_SYSV_ABI sceGnmDrawIndirect(uint32_t* cmd, uint32_t num_dwords, uint32_t data_offset,
                                                uint32_t shader_stage, uint8_t vertex_offset_sgpr,
                                                uint8_t instance_offset_sgpr, uint32_t flags) {
    return ps4::guest_call<&gd::sceGnmDrawIndirect>("sceGnmDrawIndirect", cmd, num_dwords, data_offset, shader_stage,
                                                    vertex_offset_sgpr, instance_offset_sgpr, flags);
}
PS4_REGISTER_NID("4v+otIIdjqg", "sceGnmDrawIndirect", sceGnmDrawIndirect);

PS4_API int32_t PS4_SYSV_ABI sceGnmDrawIndexIndirect(uint32_t* cmd, uint32_t num_dwords, uint32_t data_offset,
                                                     uint32_t shader_stage, uint8_t vertex_offset_sgpr,
                                                     uint8_t instance_offset_sgpr, uint32_t flags) {
    return ps4::guest_call<&gd::sceGnmDrawIndexIndirect>("sceGnmDrawIndexIndirect", cmd, num_dwords, data_offset,
                                                         shader_stage, vertex_offset_sgpr, instance_offset_sgpr, flags);
}
PS4_REGISTER_NID("ED9-Fjr8Ta4", "sceGnmDrawIndexIndirect", sceGnmDrawIndexIndirect);

PS4_API int32_t PS4_SYSV_ABI sceGnmDrawIndex(uint32_t* cmd, uint32_t num_dwords, uint32_t index_count,
                                             const void* index_address, uint32_t flags, uint32_t mode) {
    return ps4::guest_call<&gd::sceGnmDrawIndex>("sceGnmDrawIndex", cmd, num_dwords, index_count, index_address, flags,
                                                 mode);
}
PS4_REGISTER_NID("HlTPoZ-oY7Y", "sceGnmDrawIndex", sceGnmDrawIndex);
PS4_API int32_t PS4_SYSV_ABI sceGnmDrawIndexOffset(uint32_t* cmd, uint32_t num_dwords, uint32_t index_offset, uint32_t index_count,
                                                   uint32_t flags) {
    return ps4::guest_call<&gd::sceGnmDrawIndexOffset>("sceGnmDrawIndexOffset", cmd, num_dwords, index_offset, index_count, flags);
}
PS4_REGISTER_NID("oYM+YzfCm2Y", "sceGnmDrawIndexOffset", sceGnmDrawIndexOffset);

}  // extern "C"
