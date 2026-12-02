#pragma once
// libSceGnmDriver — clean-room native replacement (GPU command submission).
// Command buffers will be decoded (PM4) and GCN shaders translated to SPIR-V for Vulkan.

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceGnmDriver {

/// Queues `count` draw command buffers (with optional constant buffers run before each) on the
/// graphics queue and returns 0; they run in order on its thread. Missing buffers or byte
/// sizes that are not whole dwords throw.
PS4_API int32_t sceGnmSubmitCommandBuffers(uint32_t count, void* dcb_gpu_addrs[],
                                           uint32_t* dcb_sizes_in_bytes, void* ccb_gpu_addrs[],
                                           uint32_t* ccb_sizes_in_bytes);
/// As above, then flips display buffer `display_buffer_index` of the VideoOut port once the
/// buffers ran: the flip is queued now (libSceVideoOut::queue_flip, whose error is returned)
/// and completed by the graphics queue at the next vertical blank.
PS4_API int32_t sceGnmSubmitAndFlipCommandBuffers(uint32_t count, void* dcb_gpu_addrs[],
                                                  uint32_t* dcb_sizes_in_bytes, void* ccb_gpu_addrs[],
                                                  uint32_t* ccb_sizes_in_bytes, uint32_t video_out_handle,
                                                  uint32_t display_buffer_index, uint32_t flip_mode,
                                                  int64_t flip_arg);
/// End of this frame's submissions. The system could suspend the GPU after it; nothing is
/// suspended here, the call is counted (submit_done_calls).
PS4_API int32_t sceGnmSubmitDone();
PS4_API uint64_t submit_done_calls();
/// The system's command-buffer validation: nothing to find here (the command processor runs
/// every packet itself and fails loudly on any it cannot), so it answers success; counted.
PS4_API int32_t sceGnmValidateCommandBuffers();
PS4_API uint64_t validate_calls();
/// Whether the system's user performance-analysis mode is on: 0, never (as on a retail console).
PS4_API int32_t sceGnmIsUserPaEnabled();
/// Distinct shader programs the GPU has seen bound to draws and dispatches, and how often a
/// bound address held another program than the last time (a title loads programs where others
/// were; each is recognized by its words, never by its address alone).
PS4_API uint64_t shaders_seen();
PS4_API uint64_t shaders_replaced();
PS4_API uint64_t fetch_programs_replaced();
/// Draws whose vertex and pixel shaders translated to SPIR-V, and draws blocked by one that did not.
PS4_API uint64_t draws_with_shaders_ready();
PS4_API uint64_t draws_with_shaders_blocked();

/// Where the tessellation-factor ring buffer lives. Titles map the ring there themselves (God
/// of War maps 0x20000 bytes at it, 64 KiB aligned, as direct memory). The PS4's value is not
/// documented in our references; this one is our choice: 64 KiB aligned, near the top of the
/// guest arena (below 1 TiB, so it is a valid 40-bit GPU address) where libkernel's
/// lowest-first placement of other mappings does not reach.
inline constexpr uint64_t kTessellationFactorRingBase = 0xFF00000000ull;
PS4_API uint64_t sceGnmGetTheTessellationFactorRingBufferBaseAddress();
/// The GPU core clock in Hz: 800 MHz (base PS4).
PS4_API uint64_t sceGnmGetGpuCoreClockFrequency();

// ---- Command builders (src/command_builder.cpp): write packets, return dwords written ----
/// Resets the compute (dispatch) register state. Writes a 3-dword driver packet; throws for a
/// NULL buffer or less than 3 dwords of space.
PS4_API uint32_t sceGnmDispatchInitDefaultHardwareState(uint32_t* cmd, uint32_t num_dwords);
/// Resets the graphics register state (shader + context registers). As above.
PS4_API uint32_t sceGnmDrawInitDefaultHardwareState350(uint32_t* cmd, uint32_t num_dwords);
/// The SDK 2.00 name of DrawInitDefaultHardwareState350: the same packet.
PS4_API uint32_t sceGnmDrawInitDefaultHardwareState200(uint32_t* cmd, uint32_t num_dwords);
/// Resets the context registers. As above.
PS4_API uint32_t sceGnmDrawInitToDefaultContextState400(uint32_t* cmd, uint32_t num_dwords);

/// The vertex-shader stage registers a title passes (as its shader binary's header stores
/// them): program address (>> 8, split low/high), resource words, output configuration,
/// position export format and clip-distance output control.
struct VsStageRegisters {
    uint32_t spi_shader_pgm_lo, spi_shader_pgm_hi, spi_shader_pgm_rsrc1, spi_shader_pgm_rsrc2;
    uint32_t spi_vs_out_config, spi_shader_pos_format, pa_cl_vs_out_cntl;
};
static_assert(sizeof(VsStageRegisters) == 28);
/// Writes the VS registers as SET_SH_REG / SET_CONTEXT_REG packets into exactly `num_dwords`
/// dwords (15 used, the rest a NOP; titles reserve 29) and returns 0. A shader modifier (the
/// value fetch-shader generation hands back, Bloodborne) is taken as SPI_SHADER_PGM_RSRC1 fields
/// the fetch shader needs: VGPRS [5:0], SGPRS [9:6], VGPR_COMP_CNT [25:24], each raised to at
/// least the modifier's. That reading is not documented; any other bit throws with the value.
/// (The translator works out a program's registers itself, so drawing does not depend on it.)
/// Too little space throws.
PS4_API int32_t sceGnmSetVsShader(uint32_t* cmd, uint32_t num_dwords, const VsStageRegisters* regs, uint32_t modifier);
/// The LS stage (the vertex shader that feeds the hull shader when tessellation is on).
struct LsStageRegisters {
    uint32_t spi_shader_pgm_lo, spi_shader_pgm_hi, spi_shader_pgm_rsrc1, spi_shader_pgm_rsrc2;
};
static_assert(sizeof(LsStageRegisters) == 16);
/// Writes SPI_SHADER_PGM_LO/HI/RSRC1/RSRC2_LS as one SET_SH_REG packet into exactly
/// `num_dwords` dwords (6 used, the rest a NOP) and returns 0; the modifier is taken as for
/// sceGnmSetVsShader. (Tessellated draws are not rendered yet: the command processor counts
/// them as blocked.)
PS4_API int32_t sceGnmSetLsShader(uint32_t* cmd, uint32_t num_dwords, const LsStageRegisters* regs, uint32_t modifier);
/// The ES stage (the vertex shader that feeds the geometry shader): as the LS stage.
using EsStageRegisters = LsStageRegisters;
/// Writes SPI_SHADER_PGM_LO/HI/RSRC1/RSRC2_ES as sceGnmSetLsShader does for LS (geometry-shader
/// draws are not rendered yet: the command processor counts them as blocked).
PS4_API int32_t sceGnmSetEsShader(uint32_t* cmd, uint32_t num_dwords, const EsStageRegisters* regs, uint32_t modifier);
/// The GS stage (geometry shader) and its output registers.
struct GsStageRegisters {
    uint32_t spi_shader_pgm_lo, spi_shader_pgm_hi, spi_shader_pgm_rsrc1, spi_shader_pgm_rsrc2;
    uint32_t vgt_strmout_config, vgt_gs_out_prim_type, vgt_gs_instance_cnt;
};
static_assert(sizeof(GsStageRegisters) == 28);
/// Writes SPI_SHADER_PGM_LO/HI/RSRC1/RSRC2_GS (SET_SH_REG), VGT_STRMOUT_CONFIG,
/// VGT_GS_OUT_PRIM_TYPE and VGT_GS_INSTANCE_CNT (SET_CONTEXT_REG) into exactly `num_dwords`
/// dwords (15 used, the rest a NOP) and returns 0. The first call's arguments are logged.
PS4_API int32_t sceGnmSetGsShader(uint32_t* cmd, uint32_t num_dwords, const GsStageRegisters* regs);
/// The HS stage (hull shader) and its tessellation registers.
struct HsStageRegisters {
    uint32_t spi_shader_pgm_lo, spi_shader_pgm_hi, spi_shader_pgm_rsrc1, spi_shader_pgm_rsrc2;
    uint32_t vgt_tf_param, vgt_hos_max_tess_level, vgt_hos_min_tess_level;
};
static_assert(sizeof(HsStageRegisters) == 28);
/// Writes SPI_SHADER_PGM_LO/HI/RSRC1/RSRC2_HS (SET_SH_REG), VGT_TF_PARAM, VGT_HOS_MAX/MIN_TESS_LEVEL
/// and VGT_LS_HS_CONFIG = `ls_hs_config` (SET_CONTEXT_REG) into exactly `num_dwords` dwords
/// (18 used, the rest a NOP) and returns 0. The first call's arguments are logged.
PS4_API int32_t sceGnmSetHsShader(uint32_t* cmd, uint32_t num_dwords, const HsStageRegisters* regs, uint32_t ls_hs_config);

/// The pixel-shader stage registers, in the order of the SDK's PS stage structure (to be
/// checked against real shader headers in the rendering stage): program address low/high,
/// resource words, depth / colour export formats, input enable / address, input control,
/// barycentric control, depth-shader control, colour-output mask.
struct PsStageRegisters {
    uint32_t spi_shader_pgm_lo, spi_shader_pgm_hi, spi_shader_pgm_rsrc1, spi_shader_pgm_rsrc2;
    uint32_t spi_shader_z_format, spi_shader_col_format;
    uint32_t spi_ps_input_ena, spi_ps_input_addr, spi_ps_in_control, spi_baryc_cntl;
    uint32_t db_shader_control, cb_shader_mask;
};
static_assert(sizeof(PsStageRegisters) == 48);
/// Writes the PS registers (26 dwords of packets, then a NOP; titles reserve 40) and returns
/// 0. A NULL stage turns the pixel stage off: the same registers, all zero (depth-only draws).
PS4_API int32_t sceGnmSetPsShader350(uint32_t* cmd, uint32_t num_dwords, const PsStageRegisters* regs);
/// The pre-3.50 entry (Bloodborne): the same prototype; taken to use the same register block
/// (no other layout is documented; a different one would show at once as a bad program address).
PS4_API int32_t sceGnmSetPsShader(uint32_t* cmd, uint32_t num_dwords, const PsStageRegisters* regs);

/// Draw flags: bit 0 predicates the draw (PM4 PREDICATE). Titles also set bits 29..31; their
/// meaning is not known yet, so they throw.
inline constexpr uint32_t kDrawFlagPredicate = 1;
/// Writes a DRAW_INDEX_AUTO packet (3 dwords, then a NOP; titles reserve 7) and returns 0.
PS4_API int32_t sceGnmDrawIndexAuto(uint32_t* cmd, uint32_t num_dwords, uint32_t index_count, uint32_t flags);

/// The compute-shader stage registers: program address (>> 8, low/high), resource words and
/// the thread-group size.
struct CsStageRegisters {
    uint32_t compute_pgm_lo, compute_pgm_hi, compute_pgm_rsrc1, compute_pgm_rsrc2;
    uint32_t compute_num_thread_x, compute_num_thread_y, compute_num_thread_z;
};
static_assert(sizeof(CsStageRegisters) == 28);
/// Writes the CS registers as three SET_SH_REG packets (13 dwords, then a NOP; titles reserve
/// 25) and returns 0. Shader modifiers (non-zero) throw: not modelled yet.
PS4_API int32_t sceGnmSetCsShaderWithModifier(uint32_t* cmd, uint32_t num_dwords, const CsStageRegisters* regs,
                                              uint32_t modifier);
/// The same without a modifier (SetCsShaderWithModifier with 0).
PS4_API int32_t sceGnmSetCsShader(uint32_t* cmd, uint32_t num_dwords, const CsStageRegisters* regs);
/// A compute queue's wait until (*address & mask) compare reference holds (compare 0-6:
/// always, <, <=, ==, !=, >=, >): one WAIT_REG_MEM, padded to `num_dwords`. Throws for an
/// address that is null, unaligned or beyond 48 bits, and for compare functions above 6.
PS4_API int32_t sceGnmComputeWaitOnAddress(uint32_t* cmd, uint32_t num_dwords, uint64_t address, uint32_t mask, uint32_t compare,
                                           uint32_t reference);
/// Debug markers: one NOP over the `num_dwords` reserved, body a zero dword then the label's
/// bytes (cut short if they do not fit); no effect on rendering. Throw below 2 dwords.
PS4_API int32_t sceGnmInsertPushMarker(uint32_t* cmd, uint32_t num_dwords, const char* label);
PS4_API int32_t sceGnmInsertSetMarker(uint32_t* cmd, uint32_t num_dwords, const char* label);
PS4_API int32_t sceGnmInsertPopMarker(uint32_t* cmd, uint32_t num_dwords);

/// sceGnmDrawIndex's last argument, as the test title's two call patterns show it: 1 = the
/// indices are in a separate index buffer, 2 = they are stored in the command buffer right
/// after the draw. Either way the draw reads them from `index_address`.
inline constexpr uint32_t kDrawIndexFromBuffer = 1, kDrawIndexInline = 2;
/// Writes a DRAW_INDEX_2 packet drawing `index_count` indices at `index_address` (6 dwords,
/// then a NOP; titles reserve 10). Flags as for DrawIndexAuto; other modes throw.
PS4_API int32_t sceGnmDrawIndex(uint32_t* cmd, uint32_t num_dwords, uint32_t index_count, const void* index_address,
                                uint32_t flags, uint32_t mode);
/// An indexed draw from the index buffer set before (INDEX_BASE / INDEX_TYPE), starting
/// `index_offset` indices into it: DRAW_INDEX_OFFSET_2 in exactly `num_dwords` dwords.
PS4_API int32_t sceGnmDrawIndexOffset(uint32_t* cmd, uint32_t num_dwords, uint32_t index_offset, uint32_t index_count,
                                      uint32_t flags);
/// Writes a DRAW_INDIRECT packet: the draw's arguments are read from the indirect-argument
/// buffer at `data_offset`; the base vertex / start instance go to user SGPRs of `shader_stage`
/// (5 dwords, then a NOP; titles reserve 9). Flags as for DrawIndexAuto. Returns 0.
PS4_API int32_t sceGnmDrawIndirect(uint32_t* cmd, uint32_t num_dwords, uint32_t data_offset, uint32_t shader_stage,
                                   uint8_t vertex_offset_sgpr, uint8_t instance_offset_sgpr, uint32_t flags);
/// Like sceGnmDrawIndirect, as a DRAW_INDEX_INDIRECT packet: indices come from the index
/// buffer set before (INDEX_BASE / INDEX_BUFFER_SIZE / INDEX_TYPE).
PS4_API int32_t sceGnmDrawIndexIndirect(uint32_t* cmd, uint32_t num_dwords, uint32_t data_offset,
                                        uint32_t shader_stage, uint8_t vertex_offset_sgpr,
                                        uint8_t instance_offset_sgpr, uint32_t flags);
/// Writes a DISPATCH_DIRECT packet of groups_x x groups_y x groups_z thread groups (5 dwords,
/// then a NOP; titles reserve 9) and returns 0. Flag bit 0 predicates it; titles also pass
/// values from bit 3 up whose meaning is not known yet, which throw.
PS4_API int32_t sceGnmDispatchDirect(uint32_t* cmd, uint32_t num_dwords, uint32_t groups_x, uint32_t groups_y,
                                     uint32_t groups_z, uint32_t flags);
/// Writes a DISPATCH_INDIRECT packet whose group counts the GPU reads at the indirect-argument
/// base (SET_BASE) + data_offset; flags as sceGnmDispatchDirect. Returns 0.
PS4_API int32_t sceGnmDispatchIndirect(uint32_t* cmd, uint32_t num_dwords, uint32_t data_offset, uint32_t flags);
/// The compute-engine form (God of War reserves 8 dwords): DISPATCH_INDIRECT naming the group
/// counts' GPU address itself (48 bits in the packet; the PS4's are 40) (low, high, initiator), then a NOP; flags as above.
PS4_API int32_t sceGnmDispatchIndirectOnMec(uint32_t* cmd, uint32_t num_dwords, uint64_t args_address, uint32_t flags);
/// Writes IA_MULTI_VGT_PARAM (primitive group size - 1, partial VS waves, WD switch only on end
/// of packet): how the hardware splits work, which no result depends on. Returns 0.
PS4_API int32_t sceGnmSetVgtControl(uint32_t* cmd, uint32_t num_dwords, uint32_t prim_group_size_minus_one,
                                    uint32_t partial_vs_wave_mode, uint32_t wd_switch_only_on_eop_mode);

/// Shader changes between draws (titles reserve the same 29 / 40 dwords). The console may
/// skip unchanged state on this path; writing every stage register, as the Set* functions do,
/// leaves the command processor in the same register state.
PS4_API int32_t sceGnmUpdateVsShader(uint32_t* cmd, uint32_t num_dwords, const VsStageRegisters* regs,
                                     uint32_t modifier);
PS4_API int32_t sceGnmUpdatePsShader350(uint32_t* cmd, uint32_t num_dwords, const PsStageRegisters* regs);
/// The pre-3.50 name (Bloodborne), as sceGnmSetPsShader is to sceGnmSetPsShader350.
PS4_API int32_t sceGnmUpdatePsShader(uint32_t* cmd, uint32_t num_dwords, const PsStageRegisters* regs);

/// Makes the GPU wait until no flip to display buffer `display_buffer_index` of the VideoOut
/// port is pending, so it is safe to render into: one WAIT_REG_MEM on the buffer's
/// flip-pending label (libSceVideoOut::flip_pending_label), 7 dwords. Returns 0. A port or
/// buffer that does not exist throws.
PS4_API int32_t sceGnmInsertWaitFlipDone(uint32_t* cmd, uint32_t num_dwords, int32_t video_out_handle,
                                         uint32_t display_buffer_index);

// ---- Asynchronous compute queues (src/compute_queue.cpp) ----
inline constexpr uint32_t kComputePipes = 7;   // compute pipes a title may map
inline constexpr uint32_t kQueuesPerPipe = 8;

/// Maps a compute ring: `ring_size_dw` (a power of two, >= 64) dwords at `ring_base` (256-byte
/// aligned) and a word the GPU writes its read offset (dwords) to. Returns the queue id (1, 2,
/// ...). Bad arguments and a pipe/queue pair mapped twice throw (error codes not referenced).
PS4_API int32_t sceGnmMapComputeQueue(uint32_t pipe_id, uint32_t queue_id, void* ring_base, uint32_t ring_size_dw,
                                      void* read_ptr);
/// The ring holds packets up to `next_offset_dw`: the queue's thread runs them (wrapping at the
/// ring end), then writes `next_offset_dw` to the read pointer.
PS4_API void sceGnmDingDong(uint32_t queue_id, uint32_t next_offset_dw);
/// Waits for the queue's work, then unmaps it.
PS4_API int32_t sceGnmUnmapComputeQueue(uint32_t queue_id);

/// Waits until the graphics queue is idle (part of wait_gpu_idle).
PS4_API void wait_graphics_idle();
/// Waits until every GPU queue is idle; rethrows a GPU failure when errors are not fatal.
PS4_API void wait_gpu_idle();
/// GPU failures abort the process by default (like guest failures); tests turn that off to
/// see them from wait_gpu_idle().
PS4_API void set_gpu_errors_fatal(bool fatal);
/// End-of-pipe interrupts raised so far by a source (compute pipe p: p; graphics: 0x40).
PS4_API uint64_t gpu_interrupts(uint32_t source);

}  // namespace ps4::libSceGnmDriver

// ---- Guest entry points (System V ABI). Never throw: failures abort via guest_call. ----
extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceGnmSubmitDone(void);
PS4_API uint64_t PS4_SYSV_ABI sceGnmGetTheTessellationFactorRingBufferBaseAddress(void);

}  // extern "C"

PS4_DECLARE_NID_TABLE(libSceGnmDriver);
