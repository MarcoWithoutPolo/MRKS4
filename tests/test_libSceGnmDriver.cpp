// Tests for libSceGnmDriver (AGENTS.md §4): native API ps4::libSceGnmDriver::*.
//
// Command streams are built here from the PM4 packet format (AMD GCN documentation) and run
// through a mapped compute queue; GPU errors are made non-fatal so the tests can see them.

#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <limits>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <vector>

#include "ps4/gnm_quads.h"
#include "ps4/gnm_display.h"
#include "ps4/fast_lock.h"
#include "ps4/gnm_bc1.h"
#include "ps4/gnm_raster.h"
#include "ps4/libSceGnmDriver.h"
#include "ps4/libSceVideoOut.h"
#include "test_framework.hpp"

namespace gd = ps4::libSceGnmDriver;

namespace {

uint32_t type3(uint32_t op, uint32_t body) { return (3u << 30) | ((body - 1) << 16) | (op << 8); }
uint32_t lo(const void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); }
uint32_t hi(const void* p) { return static_cast<uint32_t>(reinterpret_cast<uint64_t>(p) >> 32); }

constexpr uint32_t kNop = 0x10, kWriteData = 0x37, kWaitRegMem = 0x3C, kIndirectBuffer = 0x3F,
                   kReleaseMem = 0x49, kSetShReg = 0x76;

// A 256-byte aligned ring the GPU reads and the word it reports its read offset in.
struct Ring {
    alignas(256) uint32_t dw[256] = {};
    alignas(4) volatile uint32_t read_ptr = 0xFFFF;
    uint32_t wp = 0;
    void put(std::initializer_list<uint32_t> v) {
        for (uint32_t x : v) dw[wp++ % 256] = x;
    }
};

// A GCN program: v_mov_b32 v0, 0 then s_endpgm. Draws and dispatches look up the programs
// bound to their stages, so the streams below bind this one first.
alignas(256) const uint32_t kTestShader[] = {0x7E000280u, 0xBF810000u};

// SET_SH_REG packets binding kTestShader as the vertex and compute program (no pixel shader).
std::vector<uint32_t> bind_test_shaders() {
    const uint64_t a = reinterpret_cast<uintptr_t>(kTestShader) >> 8;
    const auto lo8 = static_cast<uint32_t>(a), hi8 = static_cast<uint32_t>(a >> 32);
    return {type3(kSetShReg, 3), 0x48, lo8, hi8,    // SPI_SHADER_PGM_LO_VS / HI_VS
            type3(kSetShReg, 3), 0x20C, lo8, hi8};  // COMPUTE_PGM_LO / HI
}

}  // namespace

TEST_CASE(sceGnmMapComputeQueue_and_sceGnmDingDong_run_ring_packets) {
    gd::set_gpu_errors_fatal(false);
    static Ring ring;
    const int32_t q = gd::sceGnmMapComputeQueue(0, 0, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));  // sceGnmMapComputeQueue
    CHECK(q > 0);
    CHECK_EQ(ring.read_ptr, 0u);
    CHECK_THROWS_WITH(gd::sceGnmMapComputeQueue(0, 0, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr)),
                      "already mapped");

    // WRITE_DATA to memory, a NOP, and an indirect buffer that writes a 64-bit RELEASE_MEM value.
    static uint32_t out[4] = {};
    static uint64_t label = 0;
    static uint32_t ib[16];
    uint32_t n = 0;
    ib[n++] = type3(kReleaseMem, 6);
    ib[n++] = 0;                    // event control
    ib[n++] = 2u << 29;             // DATA_SEL: 64-bit data, no interrupt
    ib[n++] = lo(&label);
    ib[n++] = hi(&label);
    ib[n++] = 0x89ABCDEFu;
    ib[n++] = 0x01234567u;
    for (uint32_t d : bind_test_shaders()) ring.put({d});
    ring.put({type3(kWriteData, 5), 5u << 8, lo(out), hi(out), 11, 22});
    ring.put({type3(kNop, 2), 0xDEAD, 0xBEEF});
    ring.put({type3(kIndirectBuffer, 3), lo(ib), hi(ib) & 0xFFFF, n});
    ring.put({type3(kSetShReg, 3), 0x10, 7, 8});
    ring.put({type3(0x2A, 1), 1});  // INDEX_TYPE: 32-bit indices
    ring.put({type3(0x11, 3), 1, 0x6E279800u, 2});  // SET_BASE of the indirect arguments (the title's form)
    // Draw state and synchronisation packets the title's frames use.
    ring.put({type3(0x2F, 1), 1});                 // NUM_INSTANCES
    ring.put({type3(0x26, 2), 0x1000, 0});         // INDEX_BASE
    ring.put({type3(0x13, 1), 36});                // INDEX_BUFFER_SIZE
    ring.put({type3(0x27, 5), 36, 0x1000, 0, 36, 0});  // DRAW_INDEX_2
    ring.put({type3(0x35, 4), 36, 0, 36, 0});      // DRAW_INDEX_OFFSET_2
    ring.put({type3(0x28, 2), 0x80000000u, 0x80000000u});  // CONTEXT_CONTROL
    ring.put({type3(0x12, 1), 0});                 // CLEAR_STATE
    ring.put({type3(0x42, 1), 0});                 // PFP_SYNC_ME
    ring.put({type3(0x43, 4), 0, 0, 0, 10});       // SURFACE_SYNC
    ring.put({type3(0x16, 2), 0, 1});              // DISPATCH_INDIRECT
    // RELEASE_MEM with an interrupt (INT_SEL 2): raises compute pipe 0's source after writing.
    ring.put({type3(kReleaseMem, 6), 0, (1u << 29) | (2u << 24), lo(out + 3), hi(out + 3), 77, 0});
    // EVENT_WRITE_EOS storing a dword (the test title's form: command 2, data 1).
    static uint32_t eos = 0;
    ring.put({type3(0x48, 4), 0x630, lo(&eos), (2u << 29) | (hi(&eos) & 0xFFFF), 1});
    // EVENT_WRITE_EOP timestamps: DATA_SEL 3 (GPU counter) and 4 (system counter).
    static uint64_t stamps[2] = {};
    ring.put({type3(0x47, 5), 0, lo(&stamps[0]), (3u << 29) | (hi(&stamps[0]) & 0xFFFF), 0, 0});
    ring.put({type3(0x47, 5), 0, lo(&stamps[1]), (4u << 29) | (hi(&stamps[1]) & 0xFFFF), 0, 0});
    // Occlusion queries (EVENT_WRITE index 1): PIXEL_PIPE_STAT_CONTROL (56) is accepted, and
    // two dumps (ZPASS_DONE 21, PIXEL_PIPE_STAT_DUMP 57) write 8 marked counts each: the samples
    // that passed so far (GPU occlusion queries; nothing is drawn between these two).
    static uint64_t zpass[16] = {};
    ring.put({type3(0x46, 3), (1u << 8) | 56, 0, 0});
    ring.put({type3(0x46, 3), (1u << 8) | 21, lo(&zpass[0]), hi(&zpass[0]) & 0xFFFF});
    ring.put({type3(0x46, 3), (1u << 8) | 57, lo(&zpass[1]), hi(&zpass[1]) & 0xFFFF});
    // Pipeline statistics (God of War): SAMPLE_PIPELINESTAT (index 2, type 30) writes eleven
    // 64-bit counters; a later sample's are larger. (PIPELINESTAT_START, index 0, is accepted.)
    static uint64_t stats[2][12] = {};
    ring.put({type3(0x46, 1), 25});
    ring.put({type3(0x46, 3), (2u << 8) | 30, lo(&stats[0][0]), hi(&stats[0][0]) & 0xFFFF});
    ring.put({type3(0x46, 3), (2u << 8) | 30, lo(&stats[1][0]), hi(&stats[1][0]) & 0xFFFF});
    const uint64_t interrupts_before = gd::gpu_interrupts(0);
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);  // sceGnmDingDong
    gd::wait_gpu_idle();
    CHECK_EQ(out[0], 11u);
    CHECK_EQ(out[1], 22u);
    CHECK_EQ(label, uint64_t{0x0123456789ABCDEFull});
    CHECK_EQ(out[3], 77u);
    CHECK(stamps[1] > 0);  // both counters run
    CHECK_EQ(eos, 1u);
    for (int db = 0; db < 8; ++db) {
        CHECK((zpass[db * 2] >> 63) == 1);
        CHECK((zpass[db * 2 + 1] >> 63) == 1);
        CHECK_EQ(zpass[db * 2 + 1], zpass[db * 2]);  // no draw between them: no samples
        if (db > 0) CHECK_EQ(zpass[db * 2], 1ull << 63);  // the count is kept in depth block 0
    }
    for (int k = 0; k < 11; ++k) {
        CHECK(stats[0][k] > 0);
        CHECK(stats[1][k] > stats[0][k]);
    }
    CHECK_EQ(stats[0][11], 0u);  // eleven counters only
    CHECK(stamps[0] > 0);
    CHECK_EQ(gd::gpu_interrupts(0), interrupts_before + 1);
    CHECK_EQ(ring.read_ptr, ring.wp);

    // WAIT_REG_MEM blocks the queue until the CPU writes the awaited value.
    static volatile uint32_t flag = 0;
    ring.put({type3(kWaitRegMem, 6), 0x10u | 3u /* memory, equal */, lo(const_cast<uint32_t*>(&flag)),
              hi(const_cast<uint32_t*>(&flag)), 5, 0xFFFFFFFFu, 10});
    ring.put({type3(kWriteData, 4), 5u << 8, lo(out + 2), hi(out + 2), 33});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK_EQ(out[2], 0u);  // still waiting: the write after the wait has not happened
    flag = 5;
    gd::wait_gpu_idle();
    CHECK_EQ(out[2], 33u);

    // Packets the driver does not model yet fail loudly instead of being skipped.
    ring.put({type3(0x1F, 3), 0, 0, 0});  // OCCLUSION_QUERY: not modelled yet
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    CHECK_THROWS_WITH(gd::wait_gpu_idle(), "opcode 0x1f");
    ring.put({type3(kWriteData, 4), 3u << 8, 0, 0, 1});  // WRITE_DATA to GDS
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    CHECK_THROWS_WITH(gd::wait_gpu_idle(), "destination 3");

    CHECK_THROWS_WITH(gd::sceGnmDingDong(static_cast<uint32_t>(q), 256), "outside the ring");
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);  // sceGnmUnmapComputeQueue
    CHECK_THROWS_WITH(gd::sceGnmDingDong(static_cast<uint32_t>(q), 0), "not mapped");
    CHECK_THROWS_WITH(gd::sceGnmMapComputeQueue(7, 0, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr)),
                      "out of range");
    CHECK_THROWS_WITH(gd::sceGnmMapComputeQueue(0, 1, ring.dw, 100, const_cast<uint32_t*>(&ring.read_ptr)),
                      "power of two");
    CHECK_THROWS_WITH(gd::sceGnmMapComputeQueue(0, 1, ring.dw + 1, 64, const_cast<uint32_t*>(&ring.read_ptr)),
                      "aligned");
}

TEST_CASE(compute_ring_wraps_around) {
    gd::set_gpu_errors_fatal(false);
    static Ring ring;
    const int32_t q = gd::sceGnmMapComputeQueue(1, 0, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));
    static uint32_t out = 0;
    for (int i = 0; i < 250; ++i) ring.dw[i] = 0x80000000u;  // type-2 fillers
    ring.wp = 250;  // a packet that starts near the end of the ring and continues at its start
    gd::sceGnmDingDong(static_cast<uint32_t>(q), 250);
    ring.put({type3(kWriteData, 4), 5u << 8, lo(&out), hi(&out), 99});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp % 256);
    gd::wait_gpu_idle();
    CHECK_EQ(out, 99u);
    CHECK_EQ(ring.read_ptr, ring.wp % 256);
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);
}

TEST_CASE(init_default_state_builders_write_packets_the_queue_runs) {
    gd::set_gpu_errors_fatal(false);
    static Ring ring;
    const int32_t q = gd::sceGnmMapComputeQueue(2, 0, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));
    uint32_t cmd[256];
    uint32_t n = 0;
    n += gd::sceGnmDispatchInitDefaultHardwareState(cmd + n, 256 - n);  // sceGnmDispatchInitDefaultHardwareState
    CHECK_EQ(n, 3u);
    CHECK_EQ(cmd[0], type3(kNop, 2));  // a NOP: hardware would skip it, our processor acts on it
    n += gd::sceGnmDrawInitDefaultHardwareState350(cmd + n, 256 - n);  // sceGnmDrawInitDefaultHardwareState350
    n += gd::sceGnmDrawInitToDefaultContextState400(cmd + n, 256 - n);  // sceGnmDrawInitToDefaultContextState400
    CHECK_EQ(n, 9u);
    // The SDK 2.00 name writes the same packet as the 3.50 one.
    uint32_t old_sdk[3] = {}, new_sdk[3] = {};
    CHECK_EQ(gd::sceGnmDrawInitDefaultHardwareState200(old_sdk, 3), 3u);  // sceGnmDrawInitDefaultHardwareState200
    CHECK_EQ(gd::sceGnmDrawInitDefaultHardwareState350(new_sdk, 3), 3u);
    for (int i = 0; i < 3; ++i) CHECK_EQ(old_sdk[i], new_sdk[i]);
    n += gd::sceGnmDrawInitDefaultHardwareState200(cmd + n, 256 - n);
    CHECK_EQ(n, 12u);
    for (uint32_t i = 0; i < n; ++i) ring.put({cmd[i]});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    gd::wait_gpu_idle();
    CHECK_EQ(ring.read_ptr, ring.wp);

    CHECK_THROWS_WITH(gd::sceGnmDispatchInitDefaultHardwareState(cmd, 2), "3 needed");
    CHECK_THROWS_WITH(gd::sceGnmDrawInitDefaultHardwareState350(nullptr, 256), "null command buffer");
    ring.put({type3(kNop, 2), 0x6C723470u, 99});  // unknown driver command
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    CHECK_THROWS_WITH(gd::wait_gpu_idle(), "unknown driver command 99");
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);
}

TEST_CASE(dma_data_fills_and_copies_memory_and_gds) {
    gd::set_gpu_errors_fatal(false);
    static Ring ring;
    const int32_t q = gd::sceGnmMapComputeQueue(3, 0, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));
    static uint32_t src[4] = {1, 2, 3, 4}, dst[4] = {}, back[4] = {};
    constexpr uint32_t kDma = 0x50, kSync = 1u << 31;
    // The test title's packet: zero 512 bytes of GDS at 0x404 (SRC_SEL data, DST_SEL GDS).
    ring.put({type3(kDma, 6), 0xc4104000u, 0, 0, 0x404, 0, 0x200});
    // Fill GDS 0x10..0x20 with a pattern, copy memory -> GDS -> memory, and memory -> memory.
    ring.put({type3(kDma, 6), kSync | (2u << 29) | (1u << 20), 0xA5A5A5A5u, 0, 0x10, 0, 16});
    ring.put({type3(kDma, 6), kSync | (0u << 29) | (1u << 20), lo(src), hi(src), 0x20, 0, 16});
    ring.put({type3(kDma, 6), kSync | (1u << 29) | (0u << 20), 0x20, 0, lo(back), hi(back), 16});
    ring.put({type3(kDma, 6), kSync, lo(src), hi(src), lo(dst), hi(dst), 8});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    gd::wait_gpu_idle();
    CHECK_EQ(back[3], 4u);
    CHECK_EQ(dst[0], 1u);
    CHECK_EQ(dst[1], 2u);
    CHECK_EQ(dst[2], 0u);  // 8 bytes only
    ring.put({type3(kDma, 6), kSync | (2u << 29) | (1u << 20), 0, 0, 0xFFF0, 0, 64});  // past the end of GDS
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    CHECK_THROWS_WITH(gd::wait_gpu_idle(), "outside GDS");
    // The test title's L2 prefetch: 29 dwords from memory into CP_DMA_READ_TAGS (DAS, DAIC).
    ring.put({type3(kDma, 6), 0x60000000u, lo(src), hi(src), 0x3022C, 0, 0x28200074u});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    gd::wait_gpu_idle();
    ring.put({type3(kDma, 6), kSync, lo(src), hi(src), 0x100, 0, 4 | (1u << 27)});  // to another register
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    CHECK_THROWS_WITH(gd::wait_gpu_idle(), "registers");
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);
}

TEST_CASE(sceGnmSetVsShader_writes_register_packets) {
    gd::set_gpu_errors_fatal(false);
    uint32_t cmd[29];
    const gd::VsStageRegisters vs{0x1234, 0x5, 0xAA, 0xBB, 0x10, 0x4, 0x0};
    CHECK_EQ(gd::sceGnmSetVsShader(cmd, 29, &vs, 0), PS4_OK);  // sceGnmSetVsShader
    CHECK_EQ(cmd[0], type3(kSetShReg, 5));
    CHECK_EQ(cmd[1], 0x48u);  // SPI_SHADER_PGM_LO_VS
    CHECK_EQ(cmd[2], 0x1234u);
    CHECK_EQ(cmd[5], 0xBBu);
    CHECK_EQ(cmd[6], type3(0x69, 2));  // SET_CONTEXT_REG
    CHECK_EQ(cmd[7], 0x1B1u);          // SPI_VS_OUT_CONFIG
    CHECK_EQ(cmd[15], type3(kNop, 13));  // padding to the 29 dwords the title reserves
    // The queue accepts the whole block.
    static Ring ring;
    const int32_t q = gd::sceGnmMapComputeQueue(4, 0, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));
    for (uint32_t d : cmd) ring.put({d});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    gd::wait_gpu_idle();
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);
    // A modifier raises RSRC1's VGPRS / SGPRS / VGPR_COMP_CNT to at least its own; others throw.
    CHECK_EQ(gd::sceGnmSetVsShader(cmd, 29, &vs, 1), PS4_OK);
    CHECK_EQ(cmd[4], 0xAAu);  // VGPRS 0x2A already above 1
    CHECK_EQ(gd::sceGnmSetVsShader(cmd, 29, &vs, (3u << 24) | (0xFu << 6) | 0x3Fu), PS4_OK);
    CHECK_EQ(cmd[4], (3u << 24) | (0xFu << 6) | 0x3Fu);
    CHECK_EQ(gd::sceGnmUpdateVsShader(cmd, 29, &vs, 1u << 24), PS4_OK);
    CHECK_EQ(cmd[4], 0xAAu | (1u << 24));
    CHECK_THROWS_WITH(gd::sceGnmSetVsShader(cmd, 29, &vs, 1u << 21), "0x00200000");
    CHECK_THROWS_WITH(gd::sceGnmSetVsShader(cmd, 14, &vs, 0), "too few");
    CHECK_THROWS_WITH(gd::sceGnmSetVsShader(cmd, 16, &vs, 0), "cannot pad");
}

TEST_CASE(sceGnmSetLsShader_writes_register_packets) {
    uint32_t cmd[16];
    const gd::LsStageRegisters ls{0x4321, 0x6, 0xAA, 0xBB};
    CHECK_EQ(gd::sceGnmSetLsShader(cmd, 16, &ls, 1u << 24), PS4_OK);  // sceGnmSetLsShader
    CHECK_EQ(cmd[0], type3(kSetShReg, 5));
    CHECK_EQ(cmd[1], 0x148u);  // SPI_SHADER_PGM_LO_LS
    CHECK_EQ(cmd[2], 0x4321u);
    CHECK_EQ(cmd[4], 0xAAu | (1u << 24));
    CHECK_EQ(cmd[6], type3(kNop, 9));  // padding: 10 dwords
    CHECK_THROWS_WITH(gd::sceGnmSetLsShader(cmd, 16, &ls, 1u << 21), "0x00200000");
    CHECK_THROWS_WITH(gd::sceGnmSetLsShader(cmd, 5, &ls, 0), "too few");
    CHECK_EQ(gd::sceGnmSetEsShader(cmd, 16, &ls, 0), PS4_OK);  // sceGnmSetEsShader
    CHECK_EQ(cmd[1], 0xC8u);  // SPI_SHADER_PGM_LO_ES
    CHECK_EQ(cmd[4], 0xAAu);
    uint32_t gcmd[29];
    const gd::GsStageRegisters gs{0x6000, 0x8, 0x1, 0x2, 0x3, 0x4, 0x5};
    CHECK_EQ(gd::sceGnmSetGsShader(gcmd, 29, &gs), PS4_OK);  // sceGnmSetGsShader
    CHECK_EQ(gcmd[1], 0x88u);   // SPI_SHADER_PGM_LO_GS
    CHECK_EQ(gcmd[7], 0x2E5u);  // VGT_STRMOUT_CONFIG
    CHECK_EQ(gcmd[10], 0x29Bu);  // VGT_GS_OUT_PRIM_TYPE
    CHECK_EQ(gcmd[13], 0x2E4u);  // VGT_GS_INSTANCE_CNT
    CHECK_EQ(gcmd[14], 0x5u);
    uint32_t hcmd[30];
    const gd::HsStageRegisters hs{0x5000, 0x7, 0x11, 0x22, 0x33, 0x44, 0x55};
    CHECK_EQ(gd::sceGnmSetHsShader(hcmd, 30, &hs, 0x66), PS4_OK);  // sceGnmSetHsShader
    CHECK_EQ(hcmd[1], 0x108u);  // SPI_SHADER_PGM_LO_HS
    CHECK_EQ(hcmd[2], 0x5000u);
    CHECK_EQ(hcmd[7], 0x2DBu);  // VGT_TF_PARAM
    CHECK_EQ(hcmd[8], 0x33u);
    CHECK_EQ(hcmd[10], 0x286u);  // VGT_HOS_MAX_TESS_LEVEL, then MIN
    CHECK_EQ(hcmd[12], 0x55u);
    CHECK_EQ(hcmd[14], 0x2D6u);  // VGT_LS_HS_CONFIG
    CHECK_EQ(hcmd[15], 0x66u);
    CHECK_EQ(hcmd[16], type3(kNop, 13));
}

TEST_CASE(sceGnmSetPsShader350_writes_register_packets) {
    uint32_t cmd[40];
    gd::PsStageRegisters ps{};
    ps.spi_shader_pgm_lo = 0x777;
    ps.spi_shader_col_format = 0x4;
    ps.cb_shader_mask = 0xF;
    CHECK_EQ(gd::sceGnmSetPsShader350(cmd, 40, &ps), PS4_OK);  // sceGnmSetPsShader350
    CHECK_EQ(cmd[0], type3(kSetShReg, 5));
    CHECK_EQ(cmd[1], 0x08u);  // SPI_SHADER_PGM_LO_PS
    CHECK_EQ(cmd[2], 0x777u);
    CHECK_EQ(cmd[7], 0x1C4u);  // SPI_SHADER_Z_FORMAT, then COL_FORMAT
    CHECK_EQ(cmd[9], 0x4u);
    CHECK_EQ(cmd[24], 0x08Fu);  // CB_SHADER_MASK
    CHECK_EQ(cmd[25], 0xFu);
    CHECK_EQ(cmd[26], type3(kNop, 13));  // padding to the 40 dwords the title reserves
    // No registers: the pixel stage is off - the same packets, every register zero.
    CHECK_EQ(gd::sceGnmSetPsShader350(cmd, 40, nullptr), PS4_OK);
    CHECK_EQ(cmd[0], type3(kSetShReg, 5));
    CHECK_EQ(cmd[1], 0x08u);  // SPI_SHADER_PGM_LO_PS
    for (int k = 2; k < 6; ++k) CHECK_EQ(cmd[k], 0u);  // program address 0, RSRC1/2 0
    CHECK_EQ(cmd[7], 0x1C4u);
    CHECK_EQ(cmd[8], 0u);
    CHECK_EQ(cmd[9], 0u);   // no colour exports
    CHECK_EQ(cmd[24], 0x08Fu);
    CHECK_EQ(cmd[25], 0u);  // no colour channel written
    CHECK_EQ(cmd[26], type3(kNop, 13));
    CHECK_EQ(gd::sceGnmUpdatePsShader350(cmd, 40, nullptr), PS4_OK);
    // The pre-3.50 entry (Bloodborne) writes the same packets from the same register block.
    uint32_t old[40];
    CHECK_EQ(gd::sceGnmSetPsShader(old, 40, &ps), PS4_OK);  // sceGnmSetPsShader
    CHECK_EQ(gd::sceGnmSetPsShader350(cmd, 40, &ps), PS4_OK);
    for (int k = 0; k < 40; ++k) CHECK_EQ(old[k], cmd[k]);
    CHECK_THROWS_WITH(gd::sceGnmSetPsShader(old, 20, &ps), "too few");
    CHECK_EQ(gd::sceGnmUpdatePsShader(old, 40, &ps), PS4_OK);  // sceGnmUpdatePsShader
    for (int k = 0; k < 40; ++k) CHECK_EQ(old[k], cmd[k]);
}

TEST_CASE(sceGnmDrawIndexAuto_writes_a_draw_the_queue_counts) {
    gd::set_gpu_errors_fatal(false);
    uint32_t cmd[7];
    CHECK_EQ(gd::sceGnmDrawIndexAuto(cmd, 7, 3, 0), PS4_OK);  // sceGnmDrawIndexAuto
    CHECK_EQ(cmd[0], type3(0x2D, 2));
    CHECK_EQ(cmd[1], 3u);  // index count
    CHECK_EQ(cmd[2], 2u);  // auto index
    CHECK_EQ(cmd[3], type3(kNop, 3));
    CHECK_EQ(gd::sceGnmDrawIndexAuto(cmd, 7, 6, 1), PS4_OK);
    CHECK_EQ(cmd[0], type3(0x2D, 2) | 1u);  // predicated
    CHECK_THROWS_WITH(gd::sceGnmDrawIndexAuto(cmd, 7, 3, 1u << 29), "draw flags");
    // The command processor accepts it (G1: counted, not rendered).
    static Ring ring;
    const int32_t q = gd::sceGnmMapComputeQueue(5, 0, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));
    for (uint32_t d : bind_test_shaders()) ring.put({d});
    for (uint32_t d : cmd) ring.put({d});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    gd::wait_gpu_idle();
    CHECK_EQ(ring.read_ptr, ring.wp);
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);
}

TEST_CASE(sceGnmInsertWaitFlipDone_waits_on_the_flip_label) {
    gd::set_gpu_errors_fatal(false);
#if defined(_WIN32)
    _putenv_s("PS4RL_HEADLESS", "1");
#else
    setenv("PS4RL_HEADLESS", "1", 1);
#endif
    namespace vo = ps4::libSceVideoOut;
    uint32_t cmd[7];
    CHECK_THROWS_WITH(gd::sceGnmInsertWaitFlipDone(cmd, 7, vo::kMainHandle, 0), "does not exist");  // port closed
    const int32_t h = vo::sceVideoOutOpen(vo::kUserMain, vo::kBusMain, 0, nullptr);
    CHECK_EQ(gd::sceGnmInsertWaitFlipDone(cmd, 7, h, 1), PS4_OK);  // sceGnmInsertWaitFlipDone
    volatile uint32_t* label = vo::flip_pending_label(h, 1);
    CHECK_EQ(cmd[0], type3(kWaitRegMem, 6));
    CHECK_EQ(cmd[2], lo(const_cast<uint32_t*>(label)));
    CHECK_EQ(cmd[4], 0u);  // wait for 0: no flip pending
    // No flip is pending: the wait passes.
    static Ring ring;
    const int32_t q = gd::sceGnmMapComputeQueue(6, 0, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));
    for (uint32_t d : cmd) ring.put({d});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    gd::wait_gpu_idle();
    CHECK_EQ(ring.read_ptr, ring.wp);
    // A pending flip holds the GPU until the display clears it.
    *label = 1;
    for (uint32_t d : cmd) ring.put({d});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(ring.read_ptr != ring.wp);
    *label = 0;
    gd::wait_gpu_idle();
    CHECK_EQ(ring.read_ptr, ring.wp);
    CHECK_THROWS_WITH(gd::sceGnmInsertWaitFlipDone(cmd, 7, h, 16), "does not exist");
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);
    CHECK_EQ(vo::sceVideoOutClose(h), PS4_OK);
}

TEST_CASE(update_shader_functions_write_the_same_registers_as_set) {
    uint32_t set[40], update[40];
    const gd::VsStageRegisters vs{0x1, 0x2, 0x3, 0x4, 0x5, 0x6, 0x7};
    CHECK_EQ(gd::sceGnmSetVsShader(set, 29, &vs, 0), PS4_OK);
    CHECK_EQ(gd::sceGnmUpdateVsShader(update, 29, &vs, 0), PS4_OK);  // sceGnmUpdateVsShader
    for (int i = 0; i < 29; ++i) CHECK_EQ(update[i], set[i]);
    gd::PsStageRegisters ps{};
    ps.spi_shader_pgm_lo = 9;
    CHECK_EQ(gd::sceGnmSetPsShader350(set, 40, &ps), PS4_OK);
    CHECK_EQ(gd::sceGnmUpdatePsShader350(update, 40, &ps), PS4_OK);  // sceGnmUpdatePsShader350
    for (int i = 0; i < 40; ++i) CHECK_EQ(update[i], set[i]);
}

TEST_CASE(sceGnmSubmitAndFlipCommandBuffers_runs_the_frame_then_flips) {
    gd::set_gpu_errors_fatal(false);
#if defined(_WIN32)
    _putenv_s("PS4RL_HEADLESS", "1");
#else
    setenv("PS4RL_HEADLESS", "1", 1);
#endif
    namespace vo = ps4::libSceVideoOut;
    const int32_t h = vo::sceVideoOutOpen(vo::kUserMain, vo::kBusMain, 0, nullptr);
    alignas(256) static unsigned char display[2][64];
    void* const buffers[2] = {display[0], display[1]};
    vo::BufferAttribute attr{};
    vo::sceVideoOutSetBufferAttribute(&attr, vo::kPixelFormatA8R8G8B8Srgb, vo::kTilingModeTile, vo::kAspectRatio16x9, 1920,
                                      1080, 1920);
    CHECK_EQ(vo::sceVideoOutRegisterBuffers(h, 0, buffers, 2, &attr), 0);

    // A frame: wait until buffer 1 is free, write a value, draw.
    static uint32_t out = 0;
    static uint32_t dcb[64];
    uint32_t n = 0;
    CHECK_EQ(gd::sceGnmInsertWaitFlipDone(dcb + n, 7, h, 1), PS4_OK);
    n += 7;
    const uint32_t write[] = {type3(kWriteData, 4), 5u << 8, lo(&out), hi(&out), 1234};
    for (uint32_t d : write) dcb[n++] = d;
    for (uint32_t d : bind_test_shaders()) dcb[n++] = d;
    CHECK_EQ(gd::sceGnmDrawIndexAuto(dcb + n, 7, 3, 0), PS4_OK);
    n += 7;
    void* dcbs[1] = {dcb};
    uint32_t sizes[1] = {n * 4};
    CHECK_EQ(gd::sceGnmSubmitAndFlipCommandBuffers(1, dcbs, sizes, nullptr, nullptr, static_cast<uint32_t>(h), 1, 1, 42),
             PS4_OK);  // sceGnmSubmitAndFlipCommandBuffers
    CHECK(vo::sceVideoOutIsFlipPending(h) <= 1);  // 1 until the vertical blank shows it
    gd::wait_gpu_idle();
    CHECK_EQ(out, 1234u);
    CHECK_EQ(vo::sceVideoOutIsFlipPending(h), 0);  // shown: none pending (sceVideoOutIsFlipPending)
    CHECK_EQ(*vo::flip_pending_label(h, 1), 1u);  // on screen: busy
    CHECK_EQ(vo::flip_count(h), uint64_t{1});
    CHECK_EQ(vo::last_flip_arg(h), int64_t{42});
    // The next frame renders into buffer 0 and flips it: buffer 1 is replaced, so free again.
    static uint32_t dcb0[16];
    CHECK_EQ(gd::sceGnmInsertWaitFlipDone(dcb0, 7, h, 0), PS4_OK);
    void* dcbs0[1] = {dcb0};
    uint32_t sizes0[1] = {7 * 4};
    CHECK_EQ(gd::sceGnmSubmitAndFlipCommandBuffers(1, dcbs0, sizes0, nullptr, nullptr, static_cast<uint32_t>(h), 0, 1, 43),
             PS4_OK);
    gd::wait_gpu_idle();
    CHECK_EQ(*vo::flip_pending_label(h, 0), 1u);
    CHECK_EQ(*vo::flip_pending_label(h, 1), 0u);
    CHECK_EQ(vo::flip_count(h), uint64_t{2});

    // At 20 Hz (flip rate 2) three flips take at least 2 x 3 vertical blanks after the first.
    CHECK_EQ(vo::sceVideoOutSetFlipRate(h, vo::kFlipRate20Hz), PS4_OK);  // sceVideoOutSetFlipRate
    CHECK_EQ(vo::sceVideoOutSetFlipRate(h, 3), vo::kErrorInvalidValue);
    static uint32_t nop[2] = {type3(kNop, 1), 0};  // frames that only flip
    void* nops[1] = {nop};
    uint32_t nop_sizes[1] = {8};
    const auto t0 = std::chrono::steady_clock::now();
    for (int f = 0; f < 3; ++f) {
        CHECK_EQ(gd::sceGnmSubmitAndFlipCommandBuffers(1, nops, nop_sizes, nullptr, nullptr, static_cast<uint32_t>(h),
                                                        static_cast<uint32_t>(f % 2), 1, f),
                 PS4_OK);
    }
    gd::wait_gpu_idle();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(ms >= 95);  // 6 blanks of 16.7 ms after the previous flip, minus scheduling slack
    CHECK_EQ(vo::sceVideoOutSetFlipRate(h, vo::kFlipRate60Hz), PS4_OK);

    // Plain submission, and the errors.
    CHECK_EQ(gd::sceGnmSubmitCommandBuffers(1, dcbs, sizes, nullptr, nullptr), PS4_OK);  // sceGnmSubmitCommandBuffers
    gd::wait_gpu_idle();
    CHECK_EQ(gd::sceGnmSubmitAndFlipCommandBuffers(1, dcbs, sizes, nullptr, nullptr, static_cast<uint32_t>(h), 5, 1, 0),
             vo::kErrorInvalidIndex);  // nothing registered in slot 5
    CHECK_THROWS_WITH(gd::sceGnmSubmitAndFlipCommandBuffers(1, dcbs, sizes, nullptr, nullptr, static_cast<uint32_t>(h), 1, 2, 0),
                      "flip mode 2");
    // The queue runs the words as submitted: the title may reuse the memory at once (Bloodborne
    // rewrites its command buffer after a bounded wait). WRITE_DATA of 11, then the buffer is
    // rewritten to write 99 before the queue may have read it: 11 is what lands.
    {
        static uint32_t target = 0;
        static uint32_t reused[5];
        const auto at = reinterpret_cast<uint64_t>(&target);
        const uint32_t words[5] = {type3(kWriteData, 4), 5u << 8, static_cast<uint32_t>(at), static_cast<uint32_t>(at >> 32), 11u};
        std::memcpy(reused, words, sizeof words);
        void* one[1] = {reused};
        uint32_t one_size[1] = {sizeof reused};
        CHECK_EQ(gd::sceGnmSubmitCommandBuffers(1, one, one_size, nullptr, nullptr), PS4_OK);
        reused[4] = 99u;
        gd::wait_gpu_idle();
        CHECK_EQ(target, 11u);
    }
    uint32_t odd[1] = {6};
    CHECK_THROWS_WITH(gd::sceGnmSubmitCommandBuffers(1, dcbs, odd, nullptr, nullptr), "invalid");
    CHECK_EQ(vo::sceVideoOutClose(h), PS4_OK);
    CHECK_EQ(vo::sceVideoOutIsFlipPending(h), vo::kErrorInvalidHandle);
}

TEST_CASE(sceGnmSetCsShaderWithModifier_writes_register_packets) {
    uint32_t cmd[25];
    const gd::CsStageRegisters cs{0x100, 0x2, 0x33, 0x44, 64, 1, 1};
    CHECK_EQ(gd::sceGnmSetCsShaderWithModifier(cmd, 25, &cs, 0), PS4_OK);  // sceGnmSetCsShaderWithModifier
    CHECK_EQ(cmd[0], type3(kSetShReg, 3));
    CHECK_EQ(cmd[1], 0x20Cu);  // COMPUTE_PGM_LO - 0x2C00
    CHECK_EQ(cmd[2], 0x100u);
    CHECK_EQ(cmd[5], 0x212u);  // COMPUTE_PGM_RSRC1
    CHECK_EQ(cmd[9], 0x207u);  // COMPUTE_NUM_THREAD_X
    CHECK_EQ(cmd[10], 64u);
    CHECK_EQ(cmd[13], type3(kNop, 11));  // padding to the 25 dwords the title reserves
    CHECK_THROWS_WITH(gd::sceGnmSetCsShaderWithModifier(cmd, 25, &cs, 5), "modifiers");
}

TEST_CASE(sceGnmComputeWaitOnAddress_waits_for_the_label) {
    CHECK_EQ(gd::sceGnmIsUserPaEnabled(), 0);  // sceGnmIsUserPaEnabled
    static volatile uint32_t label = 0;
    uint32_t cmd[9];
    const auto at = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&label));
    CHECK_EQ(gd::sceGnmComputeWaitOnAddress(cmd, 9, at, 0xFFu, 3, 7), PS4_OK);  // sceGnmComputeWaitOnAddress
    CHECK_EQ(cmd[0], type3(kWaitRegMem, 6));
    CHECK_EQ(cmd[1], 0x13u);  // memory, equal
    CHECK_EQ(cmd[4], 7u);     // reference
    CHECK_EQ(cmd[5], 0xFFu);  // mask
    CHECK_EQ(cmd[7], type3(kNop, 1));  // the rest of the 9 dwords reserved: padding
    CHECK_THROWS_WITH(gd::sceGnmComputeWaitOnAddress(cmd, 9, at + 2, 0xFFu, 3, 7), "aligned");
    CHECK_THROWS_WITH(gd::sceGnmComputeWaitOnAddress(cmd, 9, at, 0xFFu, 9, 7), "compare function 9");
    // The queue waits until the label holds the value, then goes on.
    gd::set_gpu_errors_fatal(false);
    static Ring ring;
    const int32_t q = gd::sceGnmMapComputeQueue(3, 2, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));
    uint32_t wait[7];
    CHECK_EQ(gd::sceGnmComputeWaitOnAddress(wait, 7, at, 0xFFu, 3, 7), PS4_OK);
    for (uint32_t w : wait) ring.put({w});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(ring.read_ptr != ring.wp);  // still waiting
    label = 0x307;                    // (masked to 7)
    gd::wait_gpu_idle();
    CHECK_EQ(ring.read_ptr, ring.wp);
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);
}

TEST_CASE(sceGnmSetCsShader_is_the_unmodified_setter) {
    uint32_t a[25], b[25];
    const gd::CsStageRegisters cs{0x100, 0x2, 0x33, 0x44, 64, 1, 1};
    CHECK_EQ(gd::sceGnmSetCsShader(a, 25, &cs), PS4_OK);  // sceGnmSetCsShader
    CHECK_EQ(gd::sceGnmSetCsShaderWithModifier(b, 25, &cs, 0), PS4_OK);
    for (int i = 0; i < 25; ++i) CHECK_EQ(a[i], b[i]);
}

TEST_CASE(debug_markers_are_nops_the_queue_skips) {
    uint32_t cmd[16];
    CHECK_EQ(gd::sceGnmInsertPushMarker(cmd, 6, "Shadows pass"), PS4_OK);  // sceGnmInsertPushMarker
    CHECK_EQ(cmd[0], type3(kNop, 5));
    CHECK_EQ(cmd[1], 0u);
    CHECK_EQ(std::string(reinterpret_cast<const char*>(cmd + 2)), std::string("Shadows pass"));
    CHECK_EQ(gd::sceGnmInsertSetMarker(cmd + 6, 4, "a label longer than its room"), PS4_OK);  // sceGnmInsertSetMarker
    CHECK_EQ(cmd[6], type3(kNop, 3));
    CHECK_EQ(std::string(reinterpret_cast<const char*>(cmd + 8)), std::string("a label"));  // cut short, still ended
    CHECK_EQ(gd::sceGnmInsertPopMarker(cmd + 10, 2), PS4_OK);  // sceGnmInsertPopMarker
    CHECK_EQ(cmd[10], type3(kNop, 1));
    CHECK_THROWS_WITH(gd::sceGnmInsertPopMarker(cmd, 1), "2 needed");
    // A queue runs past them.
    gd::set_gpu_errors_fatal(false);
    static Ring ring;
    const int32_t q = gd::sceGnmMapComputeQueue(3, 1, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));
    for (uint32_t i = 0; i < 12; ++i) ring.put({cmd[i]});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    gd::wait_gpu_idle();
    CHECK_EQ(ring.read_ptr, ring.wp);
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);
}

TEST_CASE(sceGnmDispatchDirect_writes_a_dispatch_the_queue_counts) {
    gd::set_gpu_errors_fatal(false);
    uint32_t cmd[9];
    CHECK_EQ(gd::sceGnmDispatchDirect(cmd, 9, 8, 4, 1, 0), PS4_OK);  // sceGnmDispatchDirect
    CHECK_EQ(cmd[0], type3(0x15, 4));
    CHECK_EQ(cmd[1], 8u);
    CHECK_EQ(cmd[4], 1u);  // compute shader enable
    CHECK_EQ(cmd[5], type3(kNop, 3));
    CHECK_THROWS_WITH(gd::sceGnmDispatchDirect(cmd, 9, 1, 1, 1, 8), "dispatch flags 8");
    static Ring ring;
    const int32_t q = gd::sceGnmMapComputeQueue(5, 1, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));
    for (uint32_t d : bind_test_shaders()) ring.put({d});
    for (uint32_t d : cmd) ring.put({d});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    gd::wait_gpu_idle();
    CHECK_EQ(ring.read_ptr, ring.wp);
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);
}

TEST_CASE(sceGnmDispatchIndirect_reads_group_counts_at_the_argument_base) {
    gd::set_gpu_errors_fatal(false);
    uint32_t cmd[7];
    CHECK_EQ(gd::sceGnmDispatchIndirect(cmd, 7, 0x10, 0), PS4_OK);  // sceGnmDispatchIndirect
    CHECK_EQ(cmd[0], type3(0x16, 2));
    CHECK_EQ(cmd[1], 0x10u);
    CHECK_EQ(cmd[2], 1u);  // compute shader enable
    CHECK_EQ(cmd[3], type3(kNop, 3));
    CHECK_THROWS_WITH(gd::sceGnmDispatchIndirect(cmd, 7, 0x10, 8), "dispatch flags 8");
    CHECK_THROWS_WITH(gd::sceGnmDispatchIndirect(cmd, 7, 0x12, 0), "dword-aligned");
    // On a queue: SET_BASE (indirect arguments) then the dispatch, whose counts it reads there.
    alignas(16) static uint32_t args[8] = {0, 0, 0, 0, 2, 1, 1, 0};
    const auto a = reinterpret_cast<uint64_t>(args);
    static Ring ring;
    const int32_t q = gd::sceGnmMapComputeQueue(2, 1, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));
    for (uint32_t d : bind_test_shaders()) ring.put({d});
    ring.put({type3(0x11, 3), 1u, static_cast<uint32_t>(a), static_cast<uint32_t>(a >> 32)});
    for (uint32_t d : cmd) ring.put({d});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    gd::wait_gpu_idle();
    CHECK_EQ(ring.read_ptr, ring.wp);
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);
}

TEST_CASE(sceGnmDispatchIndirectOnMec_names_the_argument_address) {
    gd::set_gpu_errors_fatal(false);
    // God of War's form: 8 dwords, the group counts' 40-bit GPU address, flag bit 0 (predicate).
    alignas(16) static uint32_t args[4] = {2, 1, 1, 0};
    const auto a = reinterpret_cast<uint64_t>(args);
    uint32_t cmd[8];
    CHECK_EQ(gd::sceGnmDispatchIndirectOnMec(cmd, 8, a, 0), PS4_OK);  // sceGnmDispatchIndirectOnMec
    CHECK_EQ(cmd[0], type3(0x16, 3));
    CHECK_EQ(cmd[1], static_cast<uint32_t>(a));
    CHECK_EQ(cmd[2], static_cast<uint32_t>(a >> 32));
    CHECK_EQ(cmd[3], 1u);  // compute shader enable
    CHECK_EQ(cmd[4], type3(kNop, 3));
    uint32_t predicated[8];
    CHECK_EQ(gd::sceGnmDispatchIndirectOnMec(predicated, 8, a, 1), PS4_OK);
    CHECK_EQ(predicated[0], type3(0x16, 3) | 1u);
    CHECK_THROWS_WITH(gd::sceGnmDispatchIndirectOnMec(cmd, 8, a, 2), "dispatch flags 2");
    CHECK_THROWS_WITH(gd::sceGnmDispatchIndirectOnMec(cmd, 8, a + 2, 0), "dword-aligned address");
    CHECK_THROWS_WITH(gd::sceGnmDispatchIndirectOnMec(cmd, 8, uint64_t{1} << 48, 0), "(48 bits)");
    // A compute queue runs it, reading the counts at that address (no SET_BASE).
    static Ring ring;
    const int32_t q = gd::sceGnmMapComputeQueue(3, 3, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));
    for (uint32_t d : bind_test_shaders()) ring.put({d});
    for (uint32_t d : cmd) ring.put({d});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    gd::wait_gpu_idle();
    CHECK_EQ(ring.read_ptr, ring.wp);
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);
}

TEST_CASE(a_packet_past_its_buffer_names_the_buffer_and_what_came_before) {
    gd::set_gpu_errors_fatal(false);
    // An indirect buffer whose last packet (SET_CONTEXT_REG, 2 body dwords) has 1 left.
    alignas(16) static uint32_t ib[4] = {type3(kNop, 1), 0x1234u, type3(0x69, 2), 0x2AAu};
    const auto a = reinterpret_cast<uint64_t>(ib);
    static Ring ring;
    const int32_t q = gd::sceGnmMapComputeQueue(4, 1, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));
    ring.put({type3(kIndirectBuffer, 3), static_cast<uint32_t>(a), static_cast<uint32_t>(a >> 32), 4u});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    CHECK_THROWS_WITH(gd::wait_gpu_idle(), "runs past the end of its buffer (2 body dwords, 1 left); buffer 0x");
    ring.put({type3(kIndirectBuffer, 3), static_cast<uint32_t>(a), static_cast<uint32_t>(a >> 32), 4u});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    try {
        gd::wait_gpu_idle();
        CHECK(false);
    } catch (const std::exception& e) {
        const std::string what = e.what();
        CHECK(what.find("of 4 dwords (indirect)") != std::string::npos);
        CHECK(what.find("packets before: @0 0xc0001000") != std::string::npos);  // the NOP
        CHECK(what.find("dwords from there: 0xc0001000 0x1234 0xc0016900 0x2aa") != std::string::npos);
        CHECK(what.find("; past the end: ") != std::string::npos);  // (the memory after the buffer is readable here)
    }
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);
}

TEST_CASE(set_queue_reg_of_the_scheduling_register_is_accepted) {
    gd::set_gpu_errors_fatal(false);
    // God of War's form: SET_QUEUE_REG (0x78, compute) of its own queue (4), register 0xb, 0.
    static Ring ring;
    const int32_t q = gd::sceGnmMapComputeQueue(1, 1, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));
    ring.put({type3(0x78, 2) | 2u, (4u << 16) | 0xBu, 0u});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    gd::wait_gpu_idle();
    CHECK_EQ(ring.read_ptr, ring.wp);
    // Another register is not understood: it says which.
    ring.put({type3(0x78, 2) | 2u, (4u << 16) | 0xCu, 7u});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    CHECK_THROWS_WITH(gd::wait_gpu_idle(), "SET_QUEUE_REG of queue 4 register 0xc (value 0x7) is not modelled yet");
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);
}

TEST_CASE(sceGnmSetVgtControl_writes_ia_multi_vgt_param) {
    uint32_t cmd[3];
    CHECK_EQ(gd::sceGnmSetVgtControl(cmd, 3, 0x3F, 1, 1), PS4_OK);  // sceGnmSetVgtControl
    CHECK_EQ(cmd[0], type3(0x69, 2));  // SET_CONTEXT_REG
    CHECK_EQ(cmd[1], 0x2AAu);          // IA_MULTI_VGT_PARAM
    CHECK_EQ(cmd[2], 0x3Fu | (1u << 16) | (1u << 20));
    CHECK_THROWS_WITH(gd::sceGnmSetVgtControl(cmd, 3, 0x10000, 0, 0), "out of range");
    CHECK_THROWS_WITH(gd::sceGnmSetVgtControl(cmd, 3, 0, 2, 0), "out of range");
    CHECK_THROWS_WITH(gd::sceGnmSetVgtControl(cmd, 2, 0, 0, 0), "too few");
}

TEST_CASE(sceGnmDrawIndirect_writes_an_indirect_draw) {
    gd::set_gpu_errors_fatal(false);
    uint32_t cmd[9];
    CHECK_EQ(gd::sceGnmDrawIndirect(cmd, 9, 0x40, 2, 12, 13, 0), PS4_OK);  // sceGnmDrawIndirect
    CHECK_EQ(cmd[0], type3(0x24, 4));
    CHECK_EQ(cmd[1], 0x40u);
    CHECK_EQ(cmd[2], (2u << 8) | 12u);
    CHECK_EQ(cmd[3], (2u << 8) | 13u);
    CHECK_EQ(cmd[5], type3(kNop, 3));
    CHECK_THROWS_WITH(gd::sceGnmDrawIndirect(cmd, 9, 0, 2, 0, 0, 1u << 29), "draw flags");
    uint32_t indexed[9];
    CHECK_EQ(gd::sceGnmDrawIndexIndirect(indexed, 9, 0x20, 2, 12, 13, 1), PS4_OK);  // sceGnmDrawIndexIndirect
    CHECK_EQ(indexed[0], type3(0x25, 4) | 1u);  // predicated
    CHECK_EQ(indexed[1], 0x20u);
    CHECK_EQ(indexed[4], 0u);  // indices from the index buffer
    CHECK_EQ(indexed[5], type3(kNop, 3));
    CHECK_THROWS_WITH(gd::sceGnmDrawIndexIndirect(indexed, 4, 0, 2, 0, 0, 0), "");
    static Ring ring;
    const int32_t q = gd::sceGnmMapComputeQueue(6, 1, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));
    for (uint32_t d : bind_test_shaders()) ring.put({d});
    for (uint32_t d : cmd) ring.put({d});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    gd::wait_gpu_idle();
    CHECK_EQ(ring.read_ptr, ring.wp);
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);
}

TEST_CASE(sceGnmDrawIndex_writes_an_indexed_draw) {
    gd::set_gpu_errors_fatal(false);
    static uint32_t cmd[16];
    const uint16_t* indices = reinterpret_cast<const uint16_t*>(cmd + 12);  // the title's layout: after the packet
    CHECK_EQ(gd::sceGnmDrawIndex(cmd, 10, 6, indices, 0, gd::kDrawIndexInline), PS4_OK);  // sceGnmDrawIndex
    CHECK_EQ(cmd[0], type3(0x27, 5));
    CHECK_EQ(cmd[1], 6u);
    CHECK_EQ(cmd[2], lo(indices));
    CHECK_EQ(cmd[4], 6u);
    CHECK_EQ(cmd[6], type3(kNop, 3));
    static const uint16_t buffer[6] = {0, 1, 2, 2, 1, 3};
    CHECK_EQ(gd::sceGnmDrawIndex(cmd, 10, 6, buffer, 0, gd::kDrawIndexFromBuffer), PS4_OK);
    CHECK_EQ(cmd[2], lo(buffer));
    CHECK_THROWS_WITH(gd::sceGnmDrawIndex(cmd, 10, 6, indices, 0, 3), "mode 3");
    CHECK_THROWS_WITH(gd::sceGnmDrawIndex(cmd, 10, 6, nullptr, 0, 2), "null index");
    CHECK_EQ(gd::sceGnmDrawIndexOffset(cmd, 9, 12, 6, 0), PS4_OK);  // sceGnmDrawIndexOffset
    CHECK_EQ(cmd[0], type3(0x35, 4));
    CHECK_EQ(cmd[1], 18u);
    CHECK_EQ(cmd[2], 12u);
    CHECK_EQ(cmd[3], 6u);
    CHECK_EQ(cmd[5], type3(kNop, 3));
    CHECK_THROWS_WITH(gd::sceGnmDrawIndexOffset(cmd, 9, 12, 6, 4), "flags 4");
}

TEST_CASE(bc1_rows_decode_to_rgba) {
    using ps4::gnm::bc1_decode_row;
    // Colour 0 pure red (0xF800), colour 1 pure blue (0x001F): 0 above 1, so four opaque
    // colours - the two and their thirds. Row 0 selects 0, 1, 2, 3; row 1 all colour 1.
    const uint8_t four[8] = {0x00, 0xF8, 0x1F, 0x00, 0xE4, 0x55, 0x00, 0x00};
    uint8_t out[16];
    bc1_decode_row(four, 0, out);  // bc1_decode_row
    const uint8_t row0[16] = {255, 0, 0, 255, 0, 0, 255, 255, 170, 0, 85, 255, 85, 0, 170, 255};
    CHECK(std::memcmp(out, row0, 16) == 0);
    bc1_decode_row(four, 1, out);
    for (int x = 0; x < 4; ++x) CHECK(out[4 * x] == 0 && out[4 * x + 2] == 255 && out[4 * x + 3] == 255);
    // Colour 0 not above colour 1: selector 2 is their middle, 3 transparent black.
    const uint8_t three[8] = {0x1F, 0x00, 0x00, 0xF8, 0xE4, 0x00, 0x00, 0x00};
    bc1_decode_row(three, 0, out);
    const uint8_t row[16] = {0, 0, 255, 255, 255, 0, 0, 255, 127, 0, 127, 255, 0, 0, 0, 0};
    CHECK(std::memcmp(out, row, 16) == 0);
    // 5 and 6 bits widen by repeating their top bits: white stays white.
    const uint8_t white[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0};
    bc1_decode_row(white, 3, out);
    CHECK(out[0] == 255 && out[1] == 255 && out[2] == 255 && out[3] == 255);
}

TEST_CASE(bc4_rows_decode_to_one_channel) {
    using ps4::gnm::bc4_decode_row;
    // End points 210 and 0 (first above second: six values between). Row 0 selects 0, 1, 2, 7:
    // 3-bit selectors from the least significant bits - 0 | 1 << 3 | 2 << 6 | 7 << 9 = 0xE88.
    const uint8_t eight[8] = {210, 0, 0x88, 0x0E, 0, 0, 0, 0};
    uint8_t out[4];
    bc4_decode_row(eight, 0, false, out);  // bc4_decode_row
    CHECK_EQ(out[0], std::uint8_t{210});
    CHECK_EQ(out[1], std::uint8_t{0});
    CHECK_EQ(out[2], std::uint8_t{180});  // (6 * 210 + 0) / 7
    CHECK_EQ(out[3], std::uint8_t{30});   // (1 * 210 + 6 * 0) / 7
    // End points 0 and 200 (first not above second): four between, then 0 and 255.
    const uint8_t six[8] = {0, 200, 0x88 | 0x00, 0x0E | 0xC0, 0, 0, 0, 0};  // row 0: 0, 1, 2, 7
    bc4_decode_row(six, 0, false, out);
    CHECK_EQ(out[0], std::uint8_t{0});
    CHECK_EQ(out[1], std::uint8_t{200});
    CHECK_EQ(out[2], std::uint8_t{40});   // (4 * 0 + 200) / 5
    CHECK_EQ(out[3], std::uint8_t{255});
    // Signed: end points -100 and 100; selectors 6 and 7 are -127 and 127.
    const uint8_t snorm[8] = {static_cast<uint8_t>(-100), 100, static_cast<uint8_t>(6 | (7 << 3)), 0, 0, 0, 0, 0};
    bc4_decode_row(snorm, 0, true, out);
    CHECK_EQ(static_cast<int8_t>(out[0]), int8_t{-127});
    CHECK_EQ(static_cast<int8_t>(out[1]), int8_t{127});
    CHECK_EQ(static_cast<int8_t>(out[2]), int8_t{-100});  // selector 0
    // Row 2 reads bits 24 and up.
    const uint8_t rows[8] = {255, 0, 0, 0, 0, 0x01, 0, 0};  // row 2, texel 0: selector 1
    bc4_decode_row(rows, 2, false, out);
    CHECK_EQ(out[0], std::uint8_t{0});
    CHECK_EQ(out[1], std::uint8_t{255});
}

TEST_CASE(fast_locks_exclude_other_threads_and_the_recursive_one_nests) {
    ps4::gnm::FastRecursiveMutex recursive;  // FastRecursiveMutex
    ps4::gnm::FastMutex plain;               // FastMutex
    long counter = 0;
    auto work = [&] {
        for (int i = 0; i < 20000; ++i) {
            const std::lock_guard<ps4::gnm::FastRecursiveMutex> outer(recursive);
            const std::lock_guard<ps4::gnm::FastRecursiveMutex> inner(recursive);  // (its holder may lock again)
            const std::lock_guard<ps4::gnm::FastMutex> guard(plain);
            const long seen = counter;
            counter = seen + 1;  // (lost updates would show without exclusion)
        }
    };
    std::thread a(work), b(work), c(work);
    a.join();
    b.join();
    c.join();
    CHECK_EQ(counter, 60000L);
    // Released as many times as locked, another thread gets it.
    recursive.lock();
    recursive.lock();
    recursive.unlock();
    recursive.unlock();
    bool got = false;
    std::thread other([&] {
        const std::lock_guard<ps4::gnm::FastRecursiveMutex> guard(recursive);
        got = true;
    });
    other.join();
    CHECK(got);
    // try_lock: its holder gets it again, another thread does not until it is free.
    CHECK(recursive.try_lock());
    CHECK(recursive.try_lock());
    bool taken = true;
    std::thread trying([&] { taken = recursive.try_lock(); });
    trying.join();
    CHECK(!taken);
    recursive.unlock();
    recursive.unlock();
    std::thread again([&] {
        taken = recursive.try_lock();
        if (taken) recursive.unlock();
    });
    again.join();
    CHECK(taken);
}

TEST_CASE(sampler_anisotropy_follows_the_filters_and_the_forced_minimum) {
    using ps4::gnm::sampler_anisotropy;
    auto word0 = [](uint32_t ratio) { return ratio << 9; };
    auto word2 = [](uint32_t mag, uint32_t min, uint32_t mip) { return (mag << 20) | (min << 22) | (mip << 26); };
    // The title's own: the ratio counts with an anisotropic filter only.
    CHECK_EQ(sampler_anisotropy(word0(2), word2(3, 3, 2), false, 0), 4.0f);   // sampler_anisotropy
    CHECK_EQ(sampler_anisotropy(word0(4), word2(3, 3, 2), false, 0), 16.0f);
    CHECK_EQ(sampler_anisotropy(word0(4), word2(1, 1, 1), false, 0), 1.0f);   // (bilinear: the ratio is idle)
    CHECK_EQ(sampler_anisotropy(word0(7), word2(2, 2, 1), false, 0), 16.0f);  // (ratios past 16 are 16)
    // Forced: mip-mapped, linearly minified, not comparing.
    CHECK_EQ(sampler_anisotropy(word0(2), word2(3, 3, 2), false, 16), 16.0f);
    CHECK_EQ(sampler_anisotropy(word0(0), word2(1, 1, 2), false, 16), 16.0f);
    CHECK_EQ(sampler_anisotropy(word0(4), word2(3, 3, 2), false, 8), 16.0f);  // (never less than the title's)
    CHECK_EQ(sampler_anisotropy(word0(0), word2(1, 1, 0), false, 16), 1.0f);  // no mip levels used
    CHECK_EQ(sampler_anisotropy(word0(0), word2(0, 0, 1), false, 16), 1.0f);  // point sampled
    CHECK_EQ(sampler_anisotropy(word0(0), word2(1, 1, 2), true, 16), 1.0f);   // depth compare (shadow maps)
}

TEST_CASE(depth_clamp_follows_the_z_clip_disables) {
    using ps4::gnm::depth_clamp;
    // PA_CL_CLIP_CNTL as a title's scene passes set it (DX clip space, bit 19; bit 24): clipped.
    CHECK(!depth_clamp(0x1080000u));
    // Its shadow passes add ZCLIP_FAR_DISABLE (bit 27): casters before the map's volume are kept.
    CHECK(depth_clamp(0x9080000u));
    CHECK(depth_clamp(1u << 26));  // ZCLIP_NEAR_DISABLE
    CHECK(depth_clamp((1u << 26) | (1u << 27)));
    CHECK(!depth_clamp(0));
    CHECK(!depth_clamp(1u << 16));  // (CLIP_DISABLE is another matter)
}

TEST_CASE(raster_state_decodes_culling_and_polygon_offset) {
    using ps4::gnm::raster_state;
    const float none[5] = {};
    // PA_SU_SC_MODE_CNTL: CULL_BACK (bit 1), clockwise front faces (FACE, bit 2).
    auto r = raster_state(0x6, 0, none, true);
    CHECK(!r.cull_front);
    CHECK(r.cull_back);
    CHECK(r.front_clockwise);
    CHECK(!r.bias);
    // Front offset on (bit 11): scale in 1/16 units; the offset counts steps of the depth
    // buffer's resolution. A float buffer (-23 bits, float flag) on a float host: unchanged.
    const float values[5] = {0.5f, 32.0f, 4.0f, 16.0f, -2.0f};  // clamp, front scale, offset, back scale, offset
    r = raster_state(1u << 11, 0x100u | 0xE9u, values, true);
    CHECK(r.bias);
    CHECK_EQ(r.bias_slope, 2.0f);
    CHECK_EQ(r.bias_constant, 4.0f);
    CHECK_EQ(r.bias_clamp, 0.5f);
    // 16-bit depth on a 16-bit host: unchanged too; on a float host its 2^-16 steps are 2^8 of
    // the float steps near 1 (2^-24).
    CHECK_EQ(raster_state(1u << 11, 0xF0u, values, false).bias_constant, 4.0f);
    CHECK_EQ(raster_state(1u << 11, 0xF0u, values, true).bias_constant, 1024.0f);
    // Front faces culled: the back face's values (bit 12) serve; neither on: no bias.
    r = raster_state((1u << 11) | (1u << 12) | 1u, 0x100u | 0xE9u, values, true);
    CHECK(r.cull_front);
    CHECK_EQ(r.bias_slope, 1.0f);
    CHECK_EQ(r.bias_constant, -2.0f);
    CHECK(!raster_state(1u << 11 | 1u, 0x100u | 0xE9u, values, true).bias);
    CHECK(!raster_state(0, 0x100u | 0xE9u, values, true).bias);
}

TEST_CASE(sceGnmValidateCommandBuffers_answers_success) {
    const uint64_t before = gd::validate_calls();
    CHECK_EQ(gd::sceGnmValidateCommandBuffers(), PS4_OK);  // sceGnmValidateCommandBuffers
    CHECK_EQ(gd::validate_calls(), before + 1);
}

TEST_CASE(sceGnmSubmitDone_is_counted) {
    const uint64_t before = gd::submit_done_calls();
    CHECK_EQ(gd::sceGnmSubmitDone(), PS4_OK);  // sceGnmSubmitDone
    CHECK_EQ(gd::sceGnmSubmitDone(), PS4_OK);
    CHECK_EQ(gd::submit_done_calls(), before + 2);
}

TEST_CASE(draws_and_dispatches_find_their_shader_programs) {
    gd::set_gpu_errors_fatal(false);
    static Ring ring;
    const int32_t q = gd::sceGnmMapComputeQueue(4, 2, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));
    for (uint32_t d : bind_test_shaders()) ring.put({d});
    ring.put({type3(0x2D, 2), 3, 2});           // DRAW_INDEX_AUTO
    ring.put({type3(0x15, 4), 1, 1, 1, 1});     // DISPATCH_DIRECT
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    gd::wait_gpu_idle();
    CHECK(gd::shaders_seen() >= 2);  // shaders_seen: the program as vertex and as compute shader
    // The draw's vertex shader (v_mov_b32 v0, 0) translates: draws_with_shaders_ready.
    CHECK(gd::draws_with_shaders_ready() >= 1);
    const uint64_t blocked = gd::draws_with_shaders_blocked();  // draws_with_shaders_blocked
    const uint64_t seen = gd::shaders_seen();
    ring.put({type3(0x2D, 2), 3, 2});  // the same programs again: nothing new
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    gd::wait_gpu_idle();
    CHECK_EQ(gd::shaders_seen(), seen);
    CHECK_EQ(gd::draws_with_shaders_blocked(), blocked);
    // A stage bound to an unaligned or missing program fails loudly.
    ring.put({type3(kSetShReg, 3), 0x48, 0, 0});
    ring.put({type3(0x2D, 2), 3, 2});
    gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
    CHECK_THROWS_WITH(gd::wait_gpu_idle(), "draw: vs shader address 0");
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);
}

// A title loads programs where others were (levels streamed, pools reused): what is bound is
// recognized by its words, not by its address.
TEST_CASE(a_program_written_where_another_was_is_another_program) {
    gd::set_gpu_errors_fatal(false);
    static Ring ring;
    alignas(256) static uint32_t code[64];
    const uint32_t mov_v0 = 0x7E000280u, mov_v1 = 0x7E020280u, endpgm = 0xBF810000u;  // v_mov_b32 v0 / v1, 0
    code[0] = mov_v0;
    code[1] = endpgm;
    const int32_t q = gd::sceGnmMapComputeQueue(5, 1, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));
    const uint64_t a = reinterpret_cast<uintptr_t>(code) >> 8;
    ring.put({type3(kSetShReg, 3), 0x48, static_cast<uint32_t>(a), static_cast<uint32_t>(a >> 32)});  // SPI_SHADER_PGM_LO_VS / HI_VS
    auto draw = [&] {
        ring.put({type3(0x2D, 2), 3, 2});  // DRAW_INDEX_AUTO
        gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
        gd::wait_gpu_idle();
    };
    draw();
    const uint64_t seen = gd::shaders_seen(), replaced = gd::shaders_replaced(), ready = gd::draws_with_shaders_ready();
    draw();  // the same words: the same program
    CHECK_EQ(gd::shaders_seen(), seen);
    CHECK_EQ(gd::shaders_replaced(), replaced);  // shaders_replaced
    code[0] = mov_v1;  // other words at the same address
    draw();
    CHECK_EQ(gd::shaders_seen(), seen + 1);
    CHECK_EQ(gd::shaders_replaced(), replaced + 1);
    code[0] = mov_v0;  // the first program again: known, not a new one
    draw();
    CHECK_EQ(gd::shaders_seen(), seen + 1);
    CHECK_EQ(gd::shaders_replaced(), replaced + 2);
    // A longer program is compared by a sample of its words each time and whole now and then: a
    // word between the samples is noticed within a quarter of a second.
    for (uint32_t i = 0; i < 11; ++i) code[i] = mov_v0 | (i << 17);
    code[11] = endpgm;
    draw();
    CHECK_EQ(gd::shaders_seen(), seen + 2);
    code[3] = mov_v0 | (20u << 17);  // (12 words: 0, 1, 2, 4, 7, 9, 10 and 11 are sampled)
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    draw();
    CHECK_EQ(gd::shaders_seen(), seen + 3);
    CHECK_EQ(gd::shaders_replaced(), replaced + 4);
    CHECK_EQ(gd::draws_with_shaders_ready(), ready + 5);  // every one translated
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);
}

// The same for fetch programs (the vertex shader's S_SWAPPC_B64 target, its address in user
// data): one written where another was feeds the attributes its own way.
TEST_CASE(a_fetch_program_written_where_another_was_is_another_program) {
    gd::set_gpu_errors_fatal(false);
    static Ring ring;
    auto sop1 = [](uint32_t op, uint32_t sdst, uint32_t ssrc0) { return (0x17Du << 23) | (sdst << 16) | (op << 8) | ssrc0; };
    auto smrd = [](uint32_t op, uint32_t sdst, uint32_t sbase_pair, uint32_t offset) {
        return (0x18u << 27) | (op << 22) | (sdst << 15) | (sbase_pair << 9) | (1u << 8) | offset;
    };
    // s_mov_b32 vcc_hi, 8; s_swappc_b64 s[0:1], s[0:1]; exp pos0 v4, v5, v6, v7 done; s_endpgm
    alignas(256) static uint32_t vs[8];
    const uint32_t vs_words[] = {sop1(3, 107, 255), 0x8, sop1(33, 0, 0), (0x3Eu << 26) | (1u << 12) | (1u << 11) | (12u << 4) | 0xFu,
                                 (7u << 24) | (6u << 16) | (5u << 8) | 4u, 0xBF810000u};
    std::memcpy(vs, vs_words, sizeof vs_words);
    // s_load_dwordx4 s[8:11], s[2:3], <entry>; buffer_load_format_xyzw v[4:7], v0, s[8:11], 0 idxen; s_waitcnt; s_setpc_b64 s[0:1]
    alignas(256) static uint32_t fetch[8];
    const uint32_t fetch_words[] = {smrd(2, 8, 1, 0), (0x38u << 26) | (3u << 18) | (1u << 13), (128u << 24) | (2u << 16) | (4u << 8) | 0u,
                                    (0x17Fu << 23) | (12u << 16) | 0x0F70u, sop1(32, 0, 0)};
    std::memcpy(fetch, fetch_words, sizeof fetch_words);
    // Two V#s (word 3: dst_sel x y z w, float, 32_32_32_32) in the table at s[2:3].
    const uint32_t word3 = 4u | (5u << 3) | (6u << 6) | (7u << 9) | (7u << 12) | (14u << 15);
    static const uint32_t table[8] = {0x1000, 16u << 16, 3, word3, 0x2000, 16u << 16, 3, word3};
    const int32_t q = gd::sceGnmMapComputeQueue(6, 1, ring.dw, 256, const_cast<uint32_t*>(&ring.read_ptr));
    const uint64_t a = reinterpret_cast<uintptr_t>(vs) >> 8;
    ring.put({type3(kSetShReg, 3), 0x48, static_cast<uint32_t>(a), static_cast<uint32_t>(a >> 32)});  // SPI_SHADER_PGM_LO_VS / HI_VS
    ring.put({type3(kSetShReg, 2), 0x4B, 4u << 1});                                                    // SPI_SHADER_PGM_RSRC2_VS: 4 user SGPRs
    ring.put({type3(kSetShReg, 5), 0x4C, lo(fetch), hi(fetch), lo(table), hi(table)});                 // user data s0 - s3
    auto draw = [&] {
        ring.put({type3(0x2D, 2), 3, 2});  // DRAW_INDEX_AUTO
        gd::sceGnmDingDong(static_cast<uint32_t>(q), ring.wp);
        gd::wait_gpu_idle();
    };
    draw();
    const uint64_t ready = gd::draws_with_shaders_ready(), replaced = gd::fetch_programs_replaced();
    draw();
    CHECK_EQ(gd::draws_with_shaders_ready(), ready + 1);
    CHECK_EQ(gd::fetch_programs_replaced(), replaced);  // fetch_programs_replaced
    fetch[0] = smrd(2, 8, 1, 4);  // another fetch program at the same address: the second V#
    draw();
    CHECK_EQ(gd::fetch_programs_replaced(), replaced + 1);
    CHECK_EQ(gd::draws_with_shaders_ready(), ready + 2);
    fetch[0] = smrd(2, 8, 1, 0);  // the first again
    draw();
    CHECK_EQ(gd::fetch_programs_replaced(), replaced + 2);
    CHECK_EQ(gd::draws_with_shaders_ready(), ready + 3);
    CHECK_EQ(gd::sceGnmUnmapComputeQueue(static_cast<uint32_t>(q)), PS4_OK);
}

TEST_CASE(indirect_quad_lists_become_indexed_triangle_draws) {
    // DRAW_INDIRECT's vertex count, instance count, first vertex and first instance, as the
    // arguments of an indexed draw over the pattern 0 1 2 0 2 3 a quad.
    uint32_t out[5] = {};
    const uint32_t particles[4] = {400, 1, 12, 0};  // 100 quads from vertex 12
    ps4::gnm::quad_list_arguments(particles, false, ps4::gnm::kMaxIndirectQuads, out);  // quad_list_arguments
    CHECK_EQ(out[0], 600u);
    CHECK_EQ(out[1], 1u);
    CHECK_EQ(out[2], 0u);
    CHECK_EQ(out[3], 12u);
    CHECK_EQ(out[4], 0u);
    const uint32_t none[4] = {0, 1, 0, 0};  // an empty system draws nothing
    ps4::gnm::quad_list_arguments(none, false, ps4::gnm::kMaxIndirectQuads, out);
    CHECK_EQ(out[0], 0u);
    const uint32_t ragged[4] = {11, 3, 0, 7};  // whole quads only; instances and their base pass through
    ps4::gnm::quad_list_arguments(ragged, false, ps4::gnm::kMaxIndirectQuads, out);
    CHECK_EQ(out[0], 12u);
    CHECK_EQ(out[1], 3u);
    CHECK_EQ(out[4], 7u);
    const uint32_t huge[4] = {0xFFFFFFFFu, 1, 0, 0};  // cut at what the index buffer covers
    ps4::gnm::quad_list_arguments(huge, false, 16, out);
    CHECK_EQ(out[0], 96u);
    // DRAW_INDEX_INDIRECT: index count, instances, first index, base vertex, first instance.
    // The title's indices are rearranged six for each four, so the first index moves with them.
    const uint32_t sprites[5] = {8, 2, 4, 100, 9};
    ps4::gnm::quad_list_arguments(sprites, true, 64, out);
    CHECK_EQ(out[0], 12u);
    CHECK_EQ(out[1], 2u);
    CHECK_EQ(out[2], 6u);
    CHECK_EQ(out[3], 100u);
    CHECK_EQ(out[4], 9u);
    const uint32_t one[5] = {4, 1, 0, 0, 0};  // the test title's: one quad
    ps4::gnm::quad_list_arguments(one, true, 1, out);
    CHECK_EQ(out[0], 6u);
    CHECK_EQ(out[2], 0u);
}

TEST_CASE(colour_target_slices_follow_each_other) {
    // Bloodborne's point-light shadow cube: 256x256 16_16 float, SLICE.TILE_MAX 1023 (1024 tiles
    // of 8x8), each face drawn with VIEW.SLICE_START = face: faces 256 KiB apart.
    CHECK_EQ(ps4::gnm::color_format_bytes(5), 4u);
    CHECK_EQ(ps4::gnm::color_format_bytes(12), 8u);
    CHECK_EQ(ps4::gnm::color_format_bytes(14), 16u);
    CHECK_EQ(ps4::gnm::color_format_bytes(0), 0u);
    CHECK_EQ(ps4::gnm::color_slice_address(0x255080000ull, 0, 1023, 5), 0x255080000ull);
    CHECK_EQ(ps4::gnm::color_slice_address(0x255080000ull, 1, 1023, 5), 0x2550c0000ull);  // as the title's trace shows
    CHECK_EQ(ps4::gnm::color_slice_address(0x255080000ull, 5, 1023, 5), 0x255080000ull + 5 * 0x40000ull);
}

TEST_CASE(scissors_are_intersected_within_the_target) {
    // Screen 0..1920 x 0..1080, a generic scissor around a menu panel, the others not programmed.
    const uint32_t screen[2] = {0, (1080u << 16) | 1920u}, none[2] = {0, 0};
    const uint32_t panel[2] = {(100u << 16) | 330u | 0x80000000u, (1000u << 16) | 1090u};
    auto r = ps4::gnm::scissor_rect(screen, 0, none, panel, none, 0, 1920, 1080);  // scissor_rect
    CHECK_EQ(r.x0, 330);
    CHECK_EQ(r.y0, 100);
    CHECK_EQ(r.x1, 1090);
    CHECK_EQ(r.y1, 1000);
    CHECK(!r.empty());
    // Nothing programmed: the whole target.
    r = ps4::gnm::scissor_rect(none, 0, none, none, none, 0, 1920, 1080);
    CHECK_EQ(r.x0, 0);
    CHECK_EQ(r.x1, 1920);
    CHECK_EQ(r.y1, 1080);
    // The window offset moves a rectangle unless its TL says not to (bit 31).
    const uint32_t offset = (20u << 16) | 10u;
    const uint32_t moved[2] = {(100u << 16) | 330u, (1000u << 16) | 1090u};
    r = ps4::gnm::scissor_rect(screen, offset, moved, none, none, 0, 1920, 1080);
    CHECK_EQ(r.x0, 340);
    CHECK_EQ(r.y0, 120);
    CHECK_EQ(r.x1, 1100);
    r = ps4::gnm::scissor_rect(screen, offset, panel, none, none, 0, 1920, 1080);
    CHECK_EQ(r.x0, 330);
    // The viewport scissor counts only with VPORT_SCISSOR_ENABLE; rectangles that miss each
    // other leave nothing; the target bounds always hold.
    const uint32_t corner[2] = {0x80000000u, (50u << 16) | 50u};
    r = ps4::gnm::scissor_rect(screen, 0, none, panel, corner, 0, 1920, 1080);
    CHECK(!r.empty());
    r = ps4::gnm::scissor_rect(screen, 0, none, panel, corner, 2, 1920, 1080);
    CHECK(r.empty());
    const uint32_t wide[2] = {0, (16384u << 16) | 16384u};
    r = ps4::gnm::scissor_rect(wide, 0, none, none, none, 0, 960, 540);
    CHECK_EQ(r.x1, 960);
    CHECK_EQ(r.y1, 540);
}

TEST_CASE(depth_bounds_are_clamped_for_vulkan) {
    // A shadow cascade's slice of reverse-Z depth passes through unchanged.
    auto b = ps4::gnm::depth_bounds(0.0125f, 0.25f);  // depth_bounds
    CHECK_EQ(b.min, 0.0125f);
    CHECK_EQ(b.max, 0.25f);
    // Out of [0, 1]: clamped; not a number: that side stays open.
    b = ps4::gnm::depth_bounds(-3.0f, 7.0f);
    CHECK_EQ(b.min, 0.0f);
    CHECK_EQ(b.max, 1.0f);
    b = ps4::gnm::depth_bounds(std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity());
    CHECK_EQ(b.min, 0.0f);
    CHECK_EQ(b.max, 1.0f);
}

TEST_CASE(ten_bit_display_buffers_convert_by_swap) {
    // Channels 0x3FF (bits 9:0), 0x200 (19:10), 0x004 (29:20), alpha 3.
    const uint32_t texel = 0x3FFu | (0x200u << 10) | (0x004u << 20) | (3u << 30);
    // SWAP_STD: red first.
    CHECK_EQ(ps4::gnm::display_pixel_10(texel, false), 0xFF0180FFu);  // display_pixel_10
    // SWAP_ALT: blue first, red in the high bits.
    CHECK_EQ(ps4::gnm::display_pixel_10(texel, true), 0xFFFF8001u);
    CHECK_EQ(ps4::gnm::display_pixel_10(0, true), 0xFF000000u);
}

TEST_CASE(tessellation_factor_ring_address_is_mappable) {
    // A fixed, 64 KiB-aligned guest address with room for the title's 0x20000-byte ring, below
    // the 40-bit GPU address limit.
    CHECK_EQ(ps4::libSceGnmDriver::sceGnmGetGpuCoreClockFrequency(), 800000000ull);  // sceGnmGetGpuCoreClockFrequency
    const uint64_t a = ps4::libSceGnmDriver::sceGnmGetTheTessellationFactorRingBufferBaseAddress();  // sceGnmGetTheTessellationFactorRingBufferBaseAddress
    CHECK_EQ(a % 0x10000, 0u);
    CHECK(a + 0x20000 <= (uint64_t{1} << 40));
    CHECK(a >= 0x200000000ull);
    CHECK_EQ(a, ps4::libSceGnmDriver::sceGnmGetTheTessellationFactorRingBufferBaseAddress());
}

TEST_CASE(constant_engine_runs_alongside_the_draw_engine) {
    // The CE writes a value into its RAM and dumps it to `slot`, twice (A, then B), counting
    // each; it may run one dump ahead of the DE. The DE waits for each and copies `slot` out
    // (DMA_DATA). Run whole before the DE, both copies would read B.
    gd::set_gpu_errors_fatal(false);
    constexpr uint32_t kWriteRam = 0x81, kDump = 0x83, kIncCe = 0x84, kIncDe = 0x85, kWaitCe = 0x86, kWaitDiff = 0x88;
    constexpr uint32_t kDma = 0x50, kSync = 1u << 31;
    static uint32_t slot[1] = {}, out[2] = {};
    static uint32_t ccb[] = {
        type3(kWriteRam, 2), 0x100, 0xAu,
        type3(kDump, 4), 0x100, 1, lo(slot), hi(slot),
        type3(kIncCe, 1), 0,
        type3(kWaitDiff, 1), 1,  // (the DE must have taken the first)
        type3(kWriteRam, 2), 0x100, 0xBu,
        type3(kDump, 4), 0x100, 1, lo(slot), hi(slot),
        type3(kIncCe, 1), 0,
    };
    static uint32_t dcb[] = {
        type3(kWaitCe, 1), 0,
        type3(kDma, 6), kSync, lo(slot), hi(slot), lo(&out[0]), hi(&out[0]), 4,
        type3(kIncDe, 1), 0,
        type3(kWaitCe, 1), 0,
        type3(kDma, 6), kSync, lo(slot), hi(slot), lo(&out[1]), hi(&out[1]), 4,
        type3(kIncDe, 1), 0,
    };
    void* dcbs[1] = {dcb};
    uint32_t dcb_sizes[1] = {sizeof dcb};
    void* ccbs[1] = {ccb};
    uint32_t ccb_sizes[1] = {sizeof ccb};
    CHECK_EQ(gd::sceGnmSubmitCommandBuffers(1, dcbs, dcb_sizes, ccbs, ccb_sizes), PS4_OK);
    gd::wait_gpu_idle();
    CHECK_EQ(out[0], 0xAu);
    CHECK_EQ(out[1], 0xBu);
    // A dump into the draw command buffer itself, ahead of the draw engine: the DE runs the
    // patched words (the queue runs a copy of what was submitted).
    static uint32_t out2[1] = {};
    static uint32_t pdcb[] = {
        type3(kWaitCe, 1), 0,
        type3(0x37, 4), 0x500u, lo(&out2[0]), hi(&out2[0]), 0x1u,  // WRITE_DATA to memory: 1, until patched
    };
    static uint32_t pccb[] = {
        type3(kWriteRam, 2), 0x200, 0x77u,
        type3(kDump, 4), 0x200, 1, lo(&pdcb[6]), hi(&pdcb[6]),
        type3(kIncCe, 1), 0,
    };
    void* pdcbs[1] = {pdcb};
    uint32_t pdcb_sizes[1] = {sizeof pdcb};
    void* pccbs[1] = {pccb};
    uint32_t pccb_sizes[1] = {sizeof pccb};
    CHECK_EQ(gd::sceGnmSubmitCommandBuffers(1, pdcbs, pdcb_sizes, pccbs, pccb_sizes), PS4_OK);
    gd::wait_gpu_idle();
    CHECK_EQ(out2[0], 0x77u);
    // A dump past the end of CE RAM fails loudly.
    static uint32_t bad[] = {type3(kDump, 4), 0xBFFC, 2, lo(slot), hi(slot)};
    void* bads[1] = {bad};
    uint32_t bad_sizes[1] = {sizeof bad};
    CHECK_EQ(gd::sceGnmSubmitCommandBuffers(1, dcbs, dcb_sizes, bads, bad_sizes), PS4_OK);
    CHECK_THROWS_WITH(gd::wait_gpu_idle(), "CE RAM");
}

int main() { return tf::run_all(); }
