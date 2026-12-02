#pragma once
// Draw-time shader translation (stage G3): for each draw, the vertex shader (with the fetch
// shader it calls) and the pixel shader it binds are translated to SPIR-V, or found in the
// cache, using the draw's user data and guest memory. Until draws are rendered this measures
// how much of a title's GPU work translates; failures are logged once per reason.

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "ps4/gcn_translate.h"

namespace ps4::gnm {

/// One stage of a draw whose shader translated: the (cached, never freed) translation and the
/// draw's values for it (user data and the table words of its loads).
struct PreparedStage {
    const gcn::Translation* translation = nullptr;
    gcn::DrawValues draw;
    std::vector<uint32_t> words;
    uint64_t program = 0;  // the program's content hash (shader dumps name it)
};

/// A tessellated draw's shape (VGT_LS_HS_CONFIG, VGT_TF_PARAM, VGT_HOS_MIN / MAX_TESS_LEVEL,
/// RSRC2_LS.LDS_SIZE; docs/gpu.md, "Tessellation").
struct TessDraw {
    bool on = false;
    uint32_t patches = 1, input_cp = 1, output_cp = 1;  // a HS threadgroup's patches; control points
    uint32_t lds_bytes = 0;                             // a threadgroup's LDS
    uint32_t tf_param = 0;
    float min_level = 1.0f, max_level = 64.0f;
};

struct PreparedDraw {
    PreparedStage vs;  // with tessellation: the domain shader (a tessellation evaluation shader)
    PreparedStage ps;  // translation null: no pixel shader
    PreparedStage ls, hs;  // tessellation: the LS and HS programs as compute shaders
    TessDraw tess;
};

/// The dispatch's compute shader (COMPUTE_PGM_*), translated for its user data and thread
/// counts. False when it cannot be translated (said once per reason).
bool prepare_dispatch_shader(const std::vector<uint32_t>& regs, PreparedStage* prepared);

struct DrawShaderStats {
    uint64_t draws_ready = 0;       // draws whose shaders all translated
    uint64_t draws_blocked = 0;     // draws with a shader that does not translate (yet)
    uint64_t translations = 0;      // distinct translations made
    uint64_t failures = 0;          // distinct (program, reason) failures
    uint64_t nanoseconds = 0;       // time spent preparing draws
    uint64_t fetch_replaced = 0;    // times a fetch program's address held another program than before
    std::vector<std::pair<std::string, uint64_t>> top_blockers;  // reason -> draws it blocked, most first
    // What translations do that makes little sense or is only roughly right (gcn::Translation::
    // audits): what -> (programs doing it, one of them).
    std::vector<std::pair<std::string, std::pair<uint64_t, uint64_t>>> audits;
};

/// Prepares the shaders of a draw given the queue's register file. Never throws: a shader that
/// cannot be translated blocks the draw and is reported.
bool prepare_draw_shaders(const std::vector<uint32_t>& regs, PreparedDraw* prepared = nullptr);
DrawShaderStats draw_shader_stats();

/// Whether [address, address + bytes) is committed, readable guest memory.
bool guest_readable(uint64_t address, uint64_t bytes);
/// Milliseconds on a clock that is cheap to read (coarse: for "now and then").
uint64_t coarse_ms();

}  // namespace ps4::gnm
