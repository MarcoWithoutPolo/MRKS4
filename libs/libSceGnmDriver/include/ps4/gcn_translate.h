#pragma once
// GCN -> SPIR-V shader translation (stage G3, docs/gpu.md "Shader translation").
//
// Model: one GCN lane is one SPIR-V invocation. Every scalar and vector register the program
// touches is a Private 32-bit variable. A uniform block at binding 0 ("constants") holds the 16
// user-data SGPRs (SPI_SHADER_USER_DATA_*), copied into s0..s15 on entry, followed by the
// words of every table load (S_LOAD_DWORD* through a pointer that is itself user data or
// loaded): the draw evaluates those loads from guest memory (Translation::loads) and fills the
// block. Resource descriptors (V#, T#, S#) become further bindings of set 0, each described by
// where its words come from; the draw binds what the descriptor names. Address arithmetic
// stays in the shader, reading stride and offsets from the descriptor words at run time.
//
// A vertex shader that calls a fetch shader (S_SWAPPC_B64 at its start) has the fetch program
// inlined: the draw supplies it. Static descriptor fields the translation needs (formats,
// swizzles, image types) are read at translation time from the draw's values (DrawValues) and
// recorded as specializations: a cached translation is valid for a draw whose values match
// (matches()). evaluate_loads() reads a translation's tables for each draw.
//
// What is translated so far: straight-line programs (no branches; EXEC only copied, saved and
// restored), the scalar and vector ALU instructions listed in docs/gpu.md, constant-buffer
// loads (S_BUFFER_LOAD_*), typed and untyped buffer loads, image sampling, gathers, loads and
// size queries on 1D / 2D / 3D / cube images and arrays (with depth compare, bias, LOD,
// gradients and offsets), attribute interpolation and exports to position, parameters, colour
// targets and depth. Anything
// else throws std::runtime_error naming the instruction, so a draw that needs it is skipped
// loudly rather than drawn wrong.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "ps4/common.hpp"
#include "ps4/gcn.h"

namespace ps4::gcn {

enum class ShaderKind : uint8_t { Vertex, Pixel, Compute };

/// Where a scalar dword comes from at draw time: a user-data SGPR, or a word of a table load.
struct DwordSource {
    // Constant: a word the translator fixed itself (`index` is the value) - the parts of a
    // V# it makes up for a window of memory read at run time (see TableLoad).
    enum class Kind : uint8_t { UserData, Loaded, Constant };
    Kind kind;
    uint32_t index;  // user-data SGPR, slot in the table-load words, or the value
    bool operator==(const DwordSource& o) const { return kind == o.kind && index == o.index; }
};

/// S_LOAD_DWORD* of `count` dwords at (address_hi:address_lo) + byte_offset; its words are
/// slots first_slot .. first_slot + count - 1. Loads are listed in program order, so a pointer
/// loaded by an earlier load is resolved first.
/// A table read at an offset the shader computes (a loop index, the workgroup id) cannot be
/// read at draw time: the memory from its pointer on (kTableWindowBytes) is bound as a buffer,
/// read at run time.
inline constexpr uint32_t kTableWindowBytes = 1u << 20;
/// With `has_offset_source`, the bytes at `offset_source` (an SGPR offset whose draw-time value is
/// known) are added to byte_offset.
struct TableLoad {
    DwordSource address_lo, address_hi;
    uint32_t byte_offset;
    uint32_t count;
    uint32_t first_slot;
    bool has_offset_source = false;
    DwordSource offset_source{DwordSource::Kind::UserData, 0};
};

/// The translation assumed (value(source) & mask) == value.
struct Specialization {
    DwordSource source;
    uint32_t mask;
    uint32_t value;
};

/// GPU addresses are 40 bits. Descriptor base fields are wider (V# [47:0] bytes, T# [39:0] in
/// 256-byte units) and titles leave other values in the bits past 40: the test title writes its
/// tile light lists through V# base 0x7002_edc12000 and reads them at 0x2_edc12000, and samples
/// its HDR target through a T# whose unit bit 39 is set.
inline constexpr uint64_t kGpuAddressMask = (uint64_t{1} << 40) - 1;
/// A V#'s base address (words 0 and 1).
inline constexpr uint64_t buffer_base(uint32_t w0, uint32_t w1) {
    return (w0 | (static_cast<uint64_t>(w1 & 0xFFFFu) << 32)) & kGpuAddressMask;
}
/// Word `k` of a V# with the base address taken out: what two buffers that differ only in
/// where they are have in common (the renderer remembers a stage's set by these).
inline constexpr uint32_t buffer_word_without_base(uint32_t k, uint32_t value) {
    return k == 0 ? 0u : k == 1 ? value & ~0xFFFFu : value;
}
/// A T#'s base address (words 0 and 1).
inline constexpr uint64_t image_base(uint32_t w0, uint32_t w1) {
    return ((w0 | (static_cast<uint64_t>(w1 & 0xFFu) << 32)) << 8) & kGpuAddressMask;
}

inline constexpr uint32_t kConstantWords = 512;  // user data (16) + table-load slots (496; God of War needs more than 240)
/// After those, one word per buffer binding: the byte offset of the V# base above the bound
/// descriptor offset (descriptor offsets must be aligned; V# bases need not be).
inline constexpr uint32_t kBufferOffsetWords = 64;
inline constexpr uint32_t kConstantBlockWords = kConstantWords + kBufferOffsetWords;

/// A draw's values: its user data and a reader of guest memory (false when the range is not
/// readable). Table loads read 48-bit addresses: (hi & 0xFFFF) << 32 | lo, plus the offset.
struct DrawValues {
    uint32_t user_data[16] = {};
    std::function<bool(uint64_t address, uint32_t count, uint32_t* out)> read_memory;
};

struct TranslateOptions {
    ShaderKind kind = ShaderKind::Vertex;
    uint32_t user_sgprs = 16;  // SGPRs filled from user data (SPI_SHADER_PGM_RSRC2 USER_SGPR)
    uint32_t descriptor_set = 0;  // the set every binding goes in (a pipeline gives each stage its own)
    /// Pixel shaders: input location of each interpolated attribute (from SPI_PS_INPUT_CNTL_n);
    /// -1 keeps the attribute's own number.
    int8_t ps_input_location[32] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
                                    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    /// Pixel shaders: >= 0 for an attribute no vertex output feeds (SPI_PS_INPUT_CNTL_n OFFSET
    /// bit 5): it reads the constant DEFAULT_VAL names - 0 (0, 0, 0, 0), 1 (0, 0, 0, 1),
    /// 2 (1, 1, 1, 0), 3 (1, 1, 1, 1).
    int8_t ps_input_default[32] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
                                   -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    /// Pixel shaders: SPI_PS_INPUT_ADDR [15:0], the values the rasterizer loads into v0 and up
    /// before the program runs, in bit order: perspective sample, center and centroid
    /// barycentrics (bits 0-2, two registers each), the pull model (3, three registers), linear
    /// sample, center and centroid barycentrics (4-6, two each), line stipple (7), the pixel's
    /// position x, y, z and w as floats (8-11: the pixel centre, depth and view w), front face
    /// (12: all ones or 0), ancillary (13), sample coverage (14) and the position in fixed point
    /// (15: x [15:0], y [31:16]). Position, facing and coverage are provided; barycentrics are
    /// not (V_INTERP_* reads interpolated inputs instead).
    uint32_t ps_input_addr = 0;
    /// Pixel shaders: CB_COLORn_INFO.COMP_SWAP of each colour target. Render targets are kept in
    /// memory component order, so an export to a SWAP_ALT target writes (z, y, x, w).
    uint8_t mrt_swap[8] = {};
    /// Pixel shaders: what a compressed export (two registers of packed 16-bit pairs) to each
    /// colour target holds, from SPI_SHADER_COL_FORMAT (four bits a target): half floats unless
    /// the format is UNORM16_ABGR (5: PackedUnorm) or SNORM16_ABGR (6: PackedSnorm), the pairs
    /// V_CVT_PKNORM_U16 / _I16 make; UINT16_ABGR (7) and SINT16_ABGR (8) are PackedUint / PackedSint.
    enum class Packed : uint8_t { Half, Unorm, Snorm, Uint, Sint };
    Packed mrt_packed[8] = {};
    /// Pixel shaders: target 0 blends with a second source (CB_BLEND0_CONTROL factors 15-18,
    /// SRC1_*): the export to MRT 1 is that source, output location 0 index 1.
    bool dual_source = false;
    /// Vertex shaders: the fetch program the shader calls (decoded up to its S_SETPC_B64), or
    /// null when there is none.
    const std::vector<Instruction>* fetch_program = nullptr;
    /// The draw being translated for. Without it, programs that need static descriptor fields
    /// are not translated (and images are taken as 2D with RGBA channels).
    const DrawValues* draw = nullptr;
    /// Compute shaders: COMPUTE_PGM_RSRC2 (TGID_X/Y/Z_EN [9:7], TG_SIZE_EN [10],
    /// TIDIG_COMP_CNT [12:11], LDS_SIZE [23:15] in 128-dword units) and COMPUTE_NUM_THREAD_X/Y/Z.
    uint32_t compute_rsrc2 = 0;
    uint32_t threads[3] = {64, 1, 1};
    /// The host GPU's subgroup size. A compute group of at most 64 threads is one GCN wave,
    /// whose code relies on its 64 lanes running in step (LDS shared without barriers, masks
    /// over 64 lanes); on a GPU with smaller subgroups such groups are translated with the
    /// wave emulated: lanes are the group's invocations, masks and lane reads go through
    /// workgroup memory, and every LDS access is followed by a barrier.
    uint32_t subgroup_size = 64;
    /// The program's hash (PS4RL_SHADER_EXPORT names the program it instruments by it).
    uint64_t program = 0;
    /// Tessellation (docs/gpu.md, "Tessellation"): a tessellated draw's LS and HS programs run
    /// as compute shaders (kind Compute: a workgroup per HS threadgroup, an invocation per input
    /// control point for Local, per output control point for Hull), its domain shader as a
    /// tessellation evaluation shader (kind Vertex). Their LDS is the storage buffer
    /// ShaderBinding::Kind::Lds, `lds_bytes` for each HS threadgroup. Local reads its vertex
    /// index from Kind::Indices (one per control point of the draw); Hull's stores whose offset
    /// register is the tess factor SGPR go to Kind::TessFactors (patch p's factors at
    /// p * 4 * factors_per_patch(tf_param) bytes).
    enum class Tess : uint8_t { None, Local, Hull, Domain };
    Tess tess = Tess::None;
    uint32_t lds_bytes = 0;  // LDS of one HS threadgroup (RSRC2_LS.LDS_SIZE * 512)
    uint32_t patches = 1;    // VGT_LS_HS_CONFIG.NUM_PATCHES: patches a threadgroup
    uint32_t input_cp = 1;   // HS_NUM_INPUT_CP
    uint32_t output_cp = 1;  // HS_NUM_OUTPUT_CP
    uint32_t tf_param = 0;   // VGT_TF_PARAM: TYPE [1:0], PARTITIONING [4:2], TOPOLOGY [7:5]
};

/// Tess factors a patch has in the tess factor ring: 2 (isoline), 4 (triangle), 6 (quad), from
/// VGT_TF_PARAM.TYPE.
inline uint32_t factors_per_patch(uint32_t tf_param) {
    const uint32_t type = tf_param & 3u;
    return type == 0 ? 2u : type == 1 ? 4u : 6u;
}

/// PS4RL_SHADER_EXPORT=<program hash>:<pc>[/<pc>...]:<reg>[,<reg>...][:<step>] (pixel shaders):
/// at each instruction dword `pc`, the registers (v<n> or s<n>) as they are before it run, with
/// the lane's EXEC bit first, for every `step`-th pixel in x and y (default 8), into the export
/// buffer (ShaderBinding::Kind::Export). A pixel's slot is (y / step) * (kExportGridWidth /
/// step) + x / step and holds, per pc, the EXEC bit (0 or 1) then the registers, as 32-bit words.
/// Pixels off the grid write to the region's last slot. The renderer gives each run of the
/// program in the chosen frame its own region of kExportRegionBytes.
inline constexpr uint32_t kExportGridWidth = 4096;
inline constexpr uint64_t kExportRegionBytes = 16ull << 20;

/// A binding of a translated shader (in TranslateOptions::descriptor_set).
/// How a shader views an image (from the T# type: 8 1D, 9 2D, 10 3D, 11 cube, 12 1D array,
/// 13 2D array).
enum class ImageView : uint8_t { D1, D2, D3, Cube, D1Array, D2Array, CubeArray };
/// The component type an image is read as (float for sampling and float formats; T# number
/// formats 4 uint and 5 sint for loads).
enum class ImageComponent : uint8_t { Float, Uint, Sint };

struct ShaderBinding {
    // Gds: the global data share; StorageImage: an image the shader writes (IMAGE_STORE).
    // Export: the renderer's PS4RL_SHADER_EXPORT buffer (register values for debugging).
    // Lds, Indices, TessFactors: a tessellated draw's buffers (TranslateOptions::tess).
    enum class Kind : uint8_t { Constants, Buffer, Image, Sampler, Gds, StorageImage, Export, Lds, Indices, TessFactors };
    Kind kind;
    uint32_t binding;
    uint32_t sgpr;                         // first SGPR of the descriptor where it was used
    std::vector<DwordSource> descriptor;   // its words (4 for V# and S#, 8 for T#)
    ImageView view = ImageView::D2;        // images
    ImageComponent component = ImageComponent::Float;  // images
    bool compare = false;                  // samplers: depth compare (S# DEPTH_COMPARE_FUNC); images: depth
    uint32_t offset_slot = 0;              // buffers: constant word holding the base's extra offset
    bool written = false;                  // buffers: the shader stores to or atomically updates it
    bool read = false;                     // buffers: the shader loads from it (an atomic update is not a load)
    bool atomic = false;                   // storage images: used by image atomics, declared R32ui / R32i
};

struct Translation {
    std::vector<uint32_t> spirv;
    std::vector<ShaderBinding> bindings;  // binding 0 is always the constants block
    std::vector<TableLoad> loads;          // evaluated in order by the draw
    uint32_t loaded_words = 0;             // table-load slots used
    std::vector<Specialization> specializations;
    uint32_t param_exports = 0;  // vertex shaders: parameters written (bit n = param n)
    uint32_t inputs_read = 0;    // pixel shaders: attributes read (bit n = attr n)
    uint32_t colour_targets = 0; // pixel shaders: MRTs written (bit n = mrt n; not MRT 1's second source)
    bool dual_source = false;    // pixel shaders: MRT 1 was exported as target 0's second blend source
    bool writes_memory = false;  // buffer stores or atomics (storage buffers are writable)
    /// Compute shaders that do nothing but copy dwords from one buffer to another:
    /// dst[i] = src[i] for i = group id x * threads + thread id x (below dst's records when
    /// `guarded`), one dword each, by index (V# stride). The renderer may copy the memory - and
    /// a render target that lives there - instead of running the shader.
    struct BufferCopy {
        bool is = false;
        uint32_t src_binding = 0, dst_binding = 0;  // indices into `bindings`
        uint32_t threads = 0;                       // per group (x)
        bool formatted = false;  // BUFFER_*_FORMAT_X: the V# data format converts (32-bit only is a copy)
        bool guarded = false;    // the store is skipped from dst's record count on
    };
    BufferCopy buffer_copy;
    /// Compute shaders that do nothing but store one value, loaded from a buffer, to every
    /// element of another: each group fills `per_group` consecutive elements (indices
    /// group id x * per_group + 0..per_group-1, by V# stride). Titles clear render targets so,
    /// through a buffer view of their memory; the renderer fills the memory and clears the
    /// target instead of running the shader.
    struct BufferFill {
        bool is = false;
        uint32_t value_binding = 0;   // index into `bindings`: the buffer the value is read from
        uint32_t value_offset = 0;    // bytes into it (four dwords: x, y, z, w)
        uint32_t dst_binding = 0;     // index into `bindings`
        uint32_t per_group = 0;       // elements a group stores
        uint32_t components = 0;      // stored per element: 1 (x) or 4 (x, y, z, w)
        bool formatted = false;       // BUFFER_STORE_FORMAT_*: converted to the V# format
    };
    BufferFill buffer_fill;
    // What the program does that is translated but makes little sense, or is translated only
    // roughly: signs of a decoding or translation mistake to look at before it shows on screen,
    // and the approximations a picture may owe a difference to. One line each.
    std::vector<std::string> audits;
};

/// Translates a decoded program (decode_program). Throws std::runtime_error for what is not
/// translated yet, naming the instruction.
PS4_API Translation translate(const std::vector<Instruction>& program, const TranslateOptions& options);

/// Reads the table loads of a translation for a draw: words[i] is slot i. Returns false, with
/// the reason in *error, when a table is not readable.
PS4_API bool evaluate_loads(const Translation& t, const DrawValues& draw, std::vector<uint32_t>& words,
                            std::string* error);
/// Whether a translation's specializations hold for a draw (`words` from evaluate_loads).
PS4_API bool matches(const Translation& t, const DrawValues& draw, const std::vector<uint32_t>& words);

/// A geometry shader drawing rectangle lists (primitive type 17) as triangles: each triangle's
/// three corners in, the rectangle's two triangles out (the fourth corner a + b - c from the
/// right-angle corner c), for the position and the vertex shader's parameters in
/// `param_exports` (bit n = parameter n, at location n).
PS4_API std::vector<uint32_t> rect_list_geometry_shader(uint32_t param_exports);

/// Tessellated draws (TranslateOptions::tess): the vertex stage, which does nothing (the
/// control points' data is in the LDS buffer the Local and Hull programs filled), and the
/// tessellation control shader, which hands each patch's factors to the tessellator: read
/// from the tess factor buffer (descriptor set 2, binding 0) at PrimitiveId * 4 *
/// factors_per_patch(tf_param) bytes, in the ring's order (edges, then inside; an isoline's
/// two swapped), clamped to [min_level, max_level]; `output_cp` output vertices.
PS4_API std::vector<uint32_t> tess_pass_vertex_shader();
PS4_API std::vector<uint32_t> tess_control_shader(uint32_t tf_param, uint32_t output_cp, float min_level, float max_level);

}  // namespace ps4::gcn
