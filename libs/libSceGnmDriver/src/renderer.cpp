// The renderer (see renderer.hpp).
//
// Register fields (Linux amdgpu gfx_7_2_*): CB_BLEND0_CONTROL colour src [4:0], comb [7:5],
// dst [12:8], alpha src [20:16], comb [23:21], dst [28:24], separate alpha bit 29, enable bit 30;
// BlendOp / CombFunc enums; PA_CL_VTE_CNTL scale/offset enables [5:0]. V#: base [47:0], stride
// [61:48], num_records [95:64] (ISA §8.1).

#include "renderer.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <tuple>

#include "ps4/gcn_tiling.h"
#include "render_state.hpp"
#include "vk_device.hpp"

namespace ps4::gnm {
namespace {

constexpr VkDeviceSize kRingBytes = 128ull << 20;  // per frame slot
constexpr uint32_t kSlots = 3;                       // submissions in flight
constexpr VkDeviceSize kRingAlign = 256;
constexpr VkDeviceSize kMaxBufferBytes = 64ull << 20;
constexpr uint32_t kMaxSets = 16384;

struct Target {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize bytes = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t width = 0, height = 0;
    bool depth = false;
};

// Attachments of a draw: up to 8 colour targets (VK_FORMAT_UNDEFINED where unused) and a depth
// target. Render passes, framebuffers and pipelines are keyed by these.
struct Attachments {
    VkFormat colour[8] = {};
    uint32_t count = 0;  // colour slots up to the last used one
    VkFormat depth = VK_FORMAT_UNDEFINED;
    std::vector<uint32_t> key() const {
        std::vector<uint32_t> k(colour, colour + 8);
        k.push_back(count);
        k.push_back(static_cast<uint32_t>(depth));
        return k;
    }
};

struct PipelineKey {
    const gcn::Translation* vs;
    const gcn::Translation* ps;  // null: depth only
    std::vector<uint32_t> state;  // topology, attachments, blends, write masks, depth control
    bool operator<(const PipelineKey& o) const { return std::tie(vs, ps, state) < std::tie(o.vs, o.ps, o.state); }
};

VkBlendFactor blend_factor(uint32_t v) {
    switch (v) {
        case 0: return VK_BLEND_FACTOR_ZERO;
        case 1: return VK_BLEND_FACTOR_ONE;
        case 2: return VK_BLEND_FACTOR_SRC_COLOR;
        case 3: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case 4: return VK_BLEND_FACTOR_SRC_ALPHA;
        case 5: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case 6: return VK_BLEND_FACTOR_DST_ALPHA;
        case 7: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case 8: return VK_BLEND_FACTOR_DST_COLOR;
        case 9: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case 10: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
        case 13: return VK_BLEND_FACTOR_CONSTANT_COLOR;
        case 14: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
        case 19: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
        case 20: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
        default: throw std::runtime_error("blend factor " + std::to_string(v) + " is not rendered yet");
    }
}

VkBlendOp blend_op(uint32_t v) {
    switch (v) {
        case 0: return VK_BLEND_OP_ADD;
        case 1: return VK_BLEND_OP_SUBTRACT;          // src - dst
        case 2: return VK_BLEND_OP_MIN;
        case 3: return VK_BLEND_OP_MAX;
        case 4: return VK_BLEND_OP_REVERSE_SUBTRACT;  // dst - src
        default: throw std::runtime_error("blend function " + std::to_string(v) + " is not rendered yet");
    }
}

VkPrimitiveTopology topology(uint32_t prim) {
    switch (prim) {
        case kPrimPointList: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        case kPrimLineList: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case kPrimLineStrip: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        case kPrimTriList: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        case kPrimTriFan: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
        case kPrimTriStrip: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        default: throw std::runtime_error("primitive type " + std::to_string(prim) + " is not rendered yet");
    }
}

// CB_COLORn_INFO FORMAT / NUMBER_TYPE as a Vulkan format in memory component order
// (ColorFormat and SurfaceNumber enums).
VkFormat target_format(const ColorTarget& c) {
    const uint32_t n = c.number;  // 0 unorm, 1 snorm, 4 uint, 5 sint, 6 srgb, 7 float
    auto pick = [&](VkFormat un, VkFormat sn, VkFormat ui, VkFormat si, VkFormat sr, VkFormat fl) {
        const VkFormat f = n == 0 ? un : n == 1 ? sn : n == 4 ? ui : n == 5 ? si : n == 6 ? sr : n == 7 ? fl : VK_FORMAT_UNDEFINED;
        if (f == VK_FORMAT_UNDEFINED) {
            throw std::runtime_error("colour format " + std::to_string(c.format) + "/" + std::to_string(n) + " is not rendered yet");
        }
        return f;
    };
    const VkFormat x = VK_FORMAT_UNDEFINED;
    // Images hold memory component order; the pixel shader writes SWAP_ALT targets swapped
    // (TranslateOptions::mrt_swap), so only four-component formats may use it.
    const bool four = c.format == 9 || c.format == 10 || c.format == 12 || c.format == 14;
    if (c.swap > 1 || (c.swap == 1 && !four)) {
        throw std::runtime_error("colour swap " + std::to_string(c.swap) + " of format " + std::to_string(c.format) + " is not rendered yet");
    }
    switch (c.format) {
        case 1: return pick(VK_FORMAT_R8_UNORM, VK_FORMAT_R8_SNORM, VK_FORMAT_R8_UINT, VK_FORMAT_R8_SINT, VK_FORMAT_R8_SRGB, x);
        case 2: return pick(VK_FORMAT_R16_UNORM, VK_FORMAT_R16_SNORM, VK_FORMAT_R16_UINT, VK_FORMAT_R16_SINT, x, VK_FORMAT_R16_SFLOAT);
        case 3: return pick(VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8_SRGB, x);
        case 4: return pick(x, x, VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT, x, VK_FORMAT_R32_SFLOAT);
        case 5: return pick(VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16_SINT, x, VK_FORMAT_R16G16_SFLOAT);
        case 9: return pick(VK_FORMAT_A2B10G10R10_UNORM_PACK32, x, VK_FORMAT_A2B10G10R10_UINT_PACK32, x, x, x);  // R in bits 9:0
        case 10: return pick(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SNORM, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_SINT,
                             VK_FORMAT_R8G8B8A8_SRGB, x);
        case 11: return pick(x, x, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32_SINT, x, VK_FORMAT_R32G32_SFLOAT);
        case 12: return pick(VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R16G16B16A16_UINT,
                             VK_FORMAT_R16G16B16A16_SINT, x, VK_FORMAT_R16G16B16A16_SFLOAT);
        case 14: return pick(x, x, VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT, x, VK_FORMAT_R32G32B32A32_SFLOAT);
        default: throw std::runtime_error("colour format " + std::to_string(c.format) + " is not rendered yet");
    }
}

// DB_Z_INFO FORMAT: Z_16 1, Z_24 2, Z_32_FLOAT 3 (ZFormat enum). 24-bit depth is kept as 32-bit
// float, which every Vulkan device can render.
VkFormat depth_format(uint32_t z_format) {
    switch (z_format) {
        case 1: return VK_FORMAT_D16_UNORM;
        case 2:
        case 3: return VK_FORMAT_D32_SFLOAT;
        default: throw std::runtime_error("depth format " + std::to_string(z_format) + " is not rendered yet");
    }
}


// PS4RL_TRACE_TEXTURES=<n>: the first n image bindings and render targets, for diagnosis.
bool trace_textures() {
    static long budget = [] {
        const char* v = std::getenv("PS4RL_TRACE_TEXTURES");
        return v != nullptr ? std::strtol(v, nullptr, 10) : 0L;
    }();
    return budget > 0 && budget-- > 0;
}

// PS4RL_DUMP_TEXTURES=<dir>: the raw memory of the first 64 distinct non-linear textures, as
// tex_<base>_<w>x<h>_f<data format>_t<tiling index>_p<pitch>.bin (twice the linear size, for
// padding), to study the PS4's tiling configuration offline.
void dump_texture(uint64_t base, uint32_t w1, uint32_t w2, uint32_t w3, uint32_t w4) {
    static const char* dir = std::getenv("PS4RL_DUMP_TEXTURES");
    if (dir == nullptr || *dir == '\0') return;
    static auto& done = *new std::set<uint64_t>();
    if (done.size() >= 64 || !done.insert(base).second) return;
    const uint32_t width = (w2 & 0x3FFFu) + 1, height = ((w2 >> 14) & 0x3FFFu) + 1, pitch = ((w4 >> 13) & 0x3FFFu) + 1;
    const uint32_t dfmt = (w1 >> 20) & 0x3Fu, tile = (w3 >> 20) & 0x1Fu;
    uint64_t bytes = uint64_t{std::max(pitch, width)} * height * 16 * 2;  // up to 16-byte elements
    bytes = std::min<uint64_t>(bytes, 64ull << 20);
    while (bytes > 4096 && !guest_readable(base, bytes)) bytes /= 2;
    if (!guest_readable(base, bytes)) return;
    char name[160];
    std::snprintf(name, sizeof name, "%s/tex_%llx_%ux%u_f%u_t%u_p%u.bin", dir, static_cast<unsigned long long>(base), width,
                  height, dfmt, tile, pitch);
    if (FILE* f = std::fopen(name, "wb")) {
        std::fwrite(reinterpret_cast<const void*>(static_cast<uintptr_t>(base)), 1, bytes, f);
        std::fclose(f);
    }
}

uint32_t source_value(const PreparedStage& st, const gcn::DwordSource& s) {
    return s.kind == gcn::DwordSource::Kind::UserData ? st.draw.user_data[s.index & 15] : st.words.at(s.index);
}

}  // namespace

struct Renderer::Impl {
    vk::Device& d;
    VkCommandPool pool = VK_NULL_HANDLE;
    // Submissions in flight: each slot has its own command buffer, fence, upload ring and
    // descriptor pool; a slot is waited for only when it comes round again (or for read-back).
    struct Slot {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkBuffer ring = VK_NULL_HANDLE;
        uint8_t* ring_ptr = nullptr;
        VkDescriptorPool descriptors = VK_NULL_HANDLE;
        bool pending = false;
        uint64_t epoch = 0;  // the submission it carries
    };
    Slot slots[kSlots];
    uint32_t current = 0;
    // The current slot's objects.
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    bool recording = false;
    // Read-back: host-cached memory, which the CPU reads quickly.
    VkBuffer readback = VK_NULL_HANDLE;
    VkDeviceMemory readback_memory = VK_NULL_HANDLE;
    uint8_t* readback_ptr = nullptr;
    VkDeviceSize readback_size = 0;
    bool readback_coherent = true;
    // Upload ring: host-visible, coherent; reset at every flush.
    VkBuffer ring = VK_NULL_HANDLE;
    uint8_t* ring_ptr = nullptr;
    VkDeviceSize ring_used = 0;
    std::map<std::pair<uint64_t, uint64_t>, VkDeviceSize> copies;  // (address, bytes) -> offset this submission
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    uint32_t sets_used = 0;
    std::map<uint64_t, Target> targets;
    std::map<VkFormat, VkRenderPass> passes;
    std::map<const gcn::Translation*, VkShaderModule> modules;
    std::map<std::pair<const gcn::Translation*, uint32_t>, VkDescriptorSetLayout> set_layouts;
    VkDescriptorSetLayout empty_layout = VK_NULL_HANDLE;
    std::map<std::pair<const gcn::Translation*, const gcn::Translation*>, VkPipelineLayout> layouts;
    std::map<PipelineKey, VkPipeline> pipelines;
    VkImage placeholder = VK_NULL_HANDLE;
    VkImageView placeholder_view = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkFramebuffer open_fb = VK_NULL_HANDLE;  // render pass open on this framebuffer
    std::map<std::vector<uint32_t>, VkRenderPass> passes_by_key;
    std::map<std::vector<uint64_t>, VkFramebuffer> framebuffers;  // views + size -> framebuffer
    std::map<uint64_t, Target> depth_targets;
    bool in_draw = false;      // a draw is allocating: the ring must not flush under it
    RendererStats stats;
    std::set<std::string> reasons;
    // Textures from guest memory. Linear ones (video frames) are re-read once per submission;
    // tiled ones are untiled once and kept (titles load them and leave them alone).
    struct Texture {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize bytes = 0;
        uint64_t epoch = ~0ull;    // submission it was last read from guest memory in
        uint64_t used = 0;         // submission it was last bound in
        uint64_t fingerprint = 0;  // of its guest memory when read (tiled textures)
        uint64_t source_bytes = 0;
    };
    // Objects the GPU may still use: destroyed once the submission they were last recorded in
    // has finished (submissions finish in order).
    struct Retired {
        uint64_t epoch;
        VkImage image;
        VkImageView view;
        VkDeviceMemory memory;
        VkFramebuffer framebuffer;
    };
    std::vector<Retired> retired;
    uint64_t finished = 0;          // submissions below this one have finished
    VkDeviceSize texture_budget = 0;  // device memory textures may hold
    uint32_t allocation_budget = 0;   // memory allocations images may hold
    std::map<std::tuple<uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>, Texture> textures;  // base, w, h, format, pitch, tile
    uint64_t epoch = 0;  // submissions flushed

    struct TexFormat {
        VkFormat format;
        uint32_t element_bytes;  // per element: a texel, or a 4x4 block
        uint32_t block;          // 1, or 4 for block-compressed formats
    };

    // T# data format [57:52] and number format [61:58] (ISA table 8.13) as a Vulkan format.
    TexFormat texture_format(uint32_t dfmt, uint32_t nfmt) const {
        const bool srgb = nfmt == 9, snorm = nfmt == 1, flt = nfmt == 7, uint_ = nfmt == 4, sint = nfmt == 5;
        auto pick = [&](VkFormat un, VkFormat sn, VkFormat fl, VkFormat ui, VkFormat si, VkFormat sr) {
            const VkFormat f = srgb ? sr : snorm ? sn : flt ? fl : uint_ ? ui : sint ? si : nfmt == 0 ? un : VK_FORMAT_UNDEFINED;
            if (f == VK_FORMAT_UNDEFINED) {
                throw std::runtime_error("texture format " + std::to_string(dfmt) + "/" + std::to_string(nfmt) + " is not rendered yet");
            }
            return f;
        };
        const VkFormat none = VK_FORMAT_UNDEFINED;
        switch (dfmt) {
            case 1: return {pick(VK_FORMAT_R8_UNORM, VK_FORMAT_R8_SNORM, none, VK_FORMAT_R8_UINT, VK_FORMAT_R8_SINT, VK_FORMAT_R8_SRGB), 1, 1};
            case 2: return {pick(VK_FORMAT_R16_UNORM, VK_FORMAT_R16_SNORM, VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16_UINT, VK_FORMAT_R16_SINT, none), 2, 1};
            case 3: return {pick(VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8_SNORM, none, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8_SRGB), 2, 1};
            case 4: return {pick(none, none, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT, none), 4, 1};
            case 5: return {pick(VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16_SINT, none), 4, 1};
            case 10: return {pick(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SNORM, none, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_SINT, VK_FORMAT_R8G8B8A8_SRGB), 4, 1};
            case 11: return {pick(none, none, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32_SINT, none), 8, 1};
            case 12: return {pick(VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_SINT, none), 8, 1};
            case 14: return {pick(none, none, VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT, none), 16, 1};
            default: break;
        }
        if (dfmt == 40 || dfmt == 41) {  // BC6H (float), BC7
            if (!d.bc_textures) throw std::runtime_error("the GPU has no BC texture support");
            if (dfmt == 40) return {pick(VK_FORMAT_BC6H_UFLOAT_BLOCK, VK_FORMAT_BC6H_SFLOAT_BLOCK, VK_FORMAT_BC6H_UFLOAT_BLOCK, none, none, none), 16, 4};
            return {pick(VK_FORMAT_BC7_UNORM_BLOCK, none, none, none, none, VK_FORMAT_BC7_SRGB_BLOCK), 16, 4};
        }
        if (dfmt >= 35 && dfmt <= 39) {
            if (!d.bc_textures) throw std::runtime_error("the GPU has no BC texture support");
            switch (dfmt) {
                case 35: return {pick(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, none, none, none, none, VK_FORMAT_BC1_RGBA_SRGB_BLOCK), 8, 4};
                case 36: return {pick(VK_FORMAT_BC2_UNORM_BLOCK, none, none, none, none, VK_FORMAT_BC2_SRGB_BLOCK), 16, 4};
                case 37: return {pick(VK_FORMAT_BC3_UNORM_BLOCK, none, none, none, none, VK_FORMAT_BC3_SRGB_BLOCK), 16, 4};
                case 38: return {pick(VK_FORMAT_BC4_UNORM_BLOCK, VK_FORMAT_BC4_SNORM_BLOCK, none, none, none, none), 8, 4};
                default: return {pick(VK_FORMAT_BC5_UNORM_BLOCK, VK_FORMAT_BC5_SNORM_BLOCK, none, none, none, none), 16, 4};
            }
        }
        throw std::runtime_error("texture data format " + std::to_string(dfmt) + " is not rendered yet");
    }

    // A 2D texture (level 0) from guest memory. Tiling index 8 is linear (rows of `pitch`
    // texels); 13 is 1D thin (docs/gpu/tiling.md section 9.1, untiled on the CPU). These are
    // the usual GFX7 table meanings (the spec's section 12), to be confirmed on screen.
    VkImageView texture(uint64_t base, uint32_t width, uint32_t height, uint32_t pitch, uint32_t dfmt, uint32_t nfmt,
                        uint32_t tile) {
        if (tile != 8 && tile != 13) throw std::runtime_error("texture tiling index " + std::to_string(tile) + " is not rendered yet");
        const TexFormat tf = texture_format(dfmt, nfmt);
        if (pitch < width) throw std::runtime_error("texture pitch below its width");
        auto& t = textures[{base, width, height, static_cast<uint32_t>(tf.format), pitch, tile}];
        t.used = epoch;  // (before evicting: the new entry stays)
        if (t.image == VK_NULL_HANDLE) {
            evict_textures();
            t.image = make_image(tf.format, width, height, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &t.view,
                                 &t.memory, &t.bytes);
            end_pass();
            to_general(t.image, nullptr);  // the upload below fills it (compressed images cannot be cleared)
        }
        const bool linear = tile == 8;
        if (t.epoch == epoch) return t.view;
        if (!linear && t.epoch != ~0ull) {
            // Tiled textures are kept, but a title may stream another texture of the same
            // shape into the same memory: a sample of the memory, checked once per
            // submission, tells (writes that miss every sampled byte are not seen).
            if (fingerprint(base, t.source_bytes) == t.fingerprint) {
                t.epoch = epoch;
                return t.view;
            }
            ++stats.reloaded_textures;
        }
        // Elements: texels, or 4x4 blocks.
        const uint32_t ew = (width + tf.block - 1) / tf.block, eh = (height + tf.block - 1) / tf.block;
        const uint32_t ep = (pitch + tf.block - 1) / tf.block;
        VkDeviceSize at;
        uint32_t row_elements;
        if (linear) {
            at = upload_guest(base, uint64_t{ep} * eh * tf.element_bytes);
            row_elements = ep;
        } else {
            gcn::tiling::Params p;
            p.array_mode = 2;  // 1D_TILED_THIN1
            p.micro = gcn::tiling::Micro::Thin;
            p.element_bytes = tf.element_bytes;
            p.pitch = (ep + 7) & ~7u;
            p.height = (eh + 7) & ~7u;
            const uint64_t bytes = gcn::tiling::surface_bytes(p);
            if (!guest_readable(base, bytes)) throw std::runtime_error("texture memory is not readable");
            t.source_bytes = bytes;
            t.fingerprint = fingerprint(base, bytes);
            std::vector<uint8_t> rows;
            gcn::tiling::detile(p, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(base)), bytes, ew, eh, rows);
            at = alloc(rows.size());
            std::memcpy(ring_ptr + at, rows.data(), rows.size());
            row_elements = ew;
        }
        end_pass();  // copies run outside render passes
        barrier();
        VkBufferImageCopy copy{};
        copy.bufferOffset = at;
        copy.bufferRowLength = row_elements * tf.block;  // in texels
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {width, height, 1};
        d.vkCmdCopyBufferToImage(cmd, ring, t.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        t.epoch = epoch;
        return t.view;
    }

    // FNV-1a over 64 words spread evenly across [base, base + bytes) (readable memory).
    static uint64_t fingerprint(uint64_t base, uint64_t bytes) {
        uint64_t h = 1469598103934665603ull;
        const uint64_t words = bytes / 8;
        if (words == 0) return h;
        const auto* p = reinterpret_cast<const uint64_t*>(static_cast<uintptr_t>(base));
        for (uint64_t k = 0; k < 64; ++k) {
            uint64_t v;
            std::memcpy(&v, p + (words - 1) * k / 63, 8);
            h = (h ^ v) * 1099511628211ull;
        }
        return h;
    }

    // Frees the least recently bound textures while textures hold more than the budget (or
    // images more allocations than the driver allows), keeping those of this submission.
    void evict_textures() {
        VkDeviceSize held = 0;
        for (const auto& [key, t] : textures) held += t.bytes;
        if (held < texture_budget && stats.images < allocation_budget) return;
        std::vector<std::pair<uint64_t, decltype(textures)::iterator>> order;
        for (auto it = textures.begin(); it != textures.end(); ++it) {
            if (it->second.used != epoch) order.emplace_back(it->second.used, it);
        }
        std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        // Free down to three quarters, so eviction does not run for every new texture.
        for (const auto& [used, it] : order) {
            if (held <= texture_budget / 4 * 3 && stats.images < allocation_budget / 4 * 3) break;
            held -= it->second.bytes;
            retire(it->second.image, it->second.view, it->second.memory, it->second.bytes);
            textures.erase(it);
            ++stats.evicted_textures;
        }
    }

    // Destroys an image once the GPU is done with it, with the framebuffers that use its view.
    void retire(VkImage image, VkImageView view, VkDeviceMemory memory, VkDeviceSize bytes) {
        retired.push_back({epoch, image, view, memory, VK_NULL_HANDLE});
        for (auto it = framebuffers.begin(); it != framebuffers.end();) {
            if (std::find(it->first.begin() + 2, it->first.end(), reinterpret_cast<uint64_t>(view)) != it->first.end()) {
                if (open_fb == it->second) end_pass();
                retired.push_back({epoch, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, it->second});
                it = framebuffers.erase(it);
            } else {
                ++it;
            }
        }
        stats.image_bytes -= bytes;
        --stats.images;
    }

    // Destroys what submissions before `finished` were the last to use.
    void destroy_retired() {
        auto keep = retired.begin();
        for (auto& r : retired) {
            if (r.epoch >= finished) {
                *keep++ = r;
                continue;
            }
            if (r.framebuffer != VK_NULL_HANDLE) d.vkDestroyFramebuffer(d.device, r.framebuffer, nullptr);
            if (r.view != VK_NULL_HANDLE) d.vkDestroyImageView(d.device, r.view, nullptr);
            if (r.image != VK_NULL_HANDLE) d.vkDestroyImage(d.device, r.image, nullptr);
            if (r.memory != VK_NULL_HANDLE) d.vkFreeMemory(d.device, r.memory, nullptr);
        }
        retired.erase(keep, retired.end());
    }

    explicit Impl(vk::Device& device) : d(device) {}

    void begin() {
        if (recording) return;
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vk::check(d.vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
        recording = true;
    }

    void end_pass() {
        if (open_fb != VK_NULL_HANDLE) {
            d.vkCmdEndRenderPass(cmd);
            open_fb = VK_NULL_HANDLE;
        }
    }

    void flush() {
        if (!recording) return;
        end_pass();
        vk::check(d.vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        vk::check(d.vkQueueSubmit(d.queue, 1, &si, fence), "vkQueueSubmit");
        slots[current].pending = true;
        slots[current].epoch = epoch;
        use_slot((current + 1) % kSlots);
        recording = false;
        ring_used = 0;
        ++epoch;
        sets_used = 0;
        copies.clear();
    }

    void wait_slot(Slot& sl) {
        if (!sl.pending) return;
        const auto t0 = std::chrono::steady_clock::now();
        vk::check(d.vkWaitForFences(d.device, 1, &sl.fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
        stats.wait_ns += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        vk::check(d.vkResetFences(d.device, 1, &sl.fence), "vkResetFences");
        sl.pending = false;
        finished = std::max(finished, sl.epoch + 1);
        destroy_retired();
    }

    // Makes slot `i` current, once its previous submission finished.
    void use_slot(uint32_t i) {
        Slot& sl = slots[i];
        wait_slot(sl);
        vk::check(d.vkResetCommandBuffer(sl.cmd, 0), "vkResetCommandBuffer");
        vk::check(d.vkResetDescriptorPool(d.device, sl.descriptors, 0), "vkResetDescriptorPool");
        current = i;
        cmd = sl.cmd;
        fence = sl.fence;
        ring = sl.ring;
        ring_ptr = sl.ring_ptr;
        descriptors = sl.descriptors;
    }

    // Submits what was recorded and waits for every submission.
    void finish() {
        flush();
        for (Slot& sl : slots) wait_slot(sl);
    }

    // Space in the upload ring; flushes first when the ring is full.
    VkDeviceSize alloc(VkDeviceSize bytes) {
        bytes = (bytes + kRingAlign - 1) & ~(kRingAlign - 1);
        if (bytes > kRingBytes) throw std::runtime_error("upload of " + std::to_string(bytes) + " bytes is too large");
        if (ring_used + bytes > kRingBytes) {
            if (in_draw) throw std::runtime_error("the upload ring is full for this draw");
            flush();
            begin();
        }
        const VkDeviceSize at = ring_used;
        ring_used += bytes;
        return at;
    }

    VkDeviceSize upload_guest(uint64_t address, uint64_t bytes) {
        const auto key = std::make_pair(address, bytes);
        const auto it = copies.find(key);
        if (it != copies.end()) return it->second;
        if (!guest_readable(address, bytes)) throw std::runtime_error("buffer memory is not readable");
        const VkDeviceSize at = alloc(bytes);
        std::memcpy(ring_ptr + at, reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), bytes);
        copies.emplace(key, at);
        return at;
    }

    void make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags flags, VkBuffer* buf, void** mapped) {
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = size;
        bci.usage = usage;
        vk::check(d.vkCreateBuffer(d.device, &bci, nullptr, buf), "vkCreateBuffer");
        VkMemoryRequirements req;
        d.vkGetBufferMemoryRequirements(d.device, *buf, &req);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = d.memory_type(req.memoryTypeBits, flags);
        VkDeviceMemory mem;
        vk::check(d.vkAllocateMemory(d.device, &mai, nullptr, &mem), "vkAllocateMemory");
        vk::check(d.vkBindBufferMemory(d.device, *buf, mem, 0), "vkBindBufferMemory");
        if (mapped != nullptr) vk::check(d.vkMapMemory(d.device, mem, 0, size, 0, mapped), "vkMapMemory");
    }

    VkImage make_image(VkFormat format, uint32_t w, uint32_t h, VkImageUsageFlags usage, VkImageView* view,
                       VkDeviceMemory* memory_out = nullptr, VkDeviceSize* bytes_out = nullptr) {
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = format;
        ici.extent = {w, h, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = usage;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImage image;
        vk::check(d.vkCreateImage(d.device, &ici, nullptr, &image), "vkCreateImage");
        VkMemoryRequirements req;
        d.vkGetImageMemoryRequirements(d.device, image, &req);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = d.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkDeviceMemory mem;
        if (const VkResult r = d.vkAllocateMemory(d.device, &mai, nullptr, &mem); r != VK_SUCCESS) {
            d.vkDestroyImage(d.device, image, nullptr);
            vk::check(r, "vkAllocateMemory");
        }
        vk::check(d.vkBindImageMemory(d.device, image, mem, 0), "vkBindImageMemory");
        stats.image_bytes += req.size;
        ++stats.images;
        if (memory_out != nullptr) *memory_out = mem;
        if (bytes_out != nullptr) *bytes_out = req.size;
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = image;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = format;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vk::check(d.vkCreateImageView(d.device, &vci, nullptr, view), "vkCreateImageView");
        return image;
    }

    // Every image stays in GENERAL layout; a full barrier orders transfers and render passes.
    void barrier() {
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        d.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0,
                               nullptr, 0, nullptr);
    }

    void to_general(VkImage image, const VkClearColorValue& clear) { to_general(image, &clear); }

    // Moves a new colour image to GENERAL layout and clears it, unless `clear` is null.
    void to_general(VkImage image, const VkClearColorValue* clear) {
        VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        ib.srcAccessMask = 0;
        ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ib.image = image;
        ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        d.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                               nullptr, 1, &ib);
        if (clear == nullptr) return;
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        d.vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_GENERAL, clear, 1, &range);
    }

    VkRenderPass pass(const Attachments& at) {
        const auto key = at.key();
        const auto it = passes_by_key.find(key);
        if (it != passes_by_key.end()) return it->second;
        std::vector<VkAttachmentDescription> atts;
        std::vector<VkAttachmentReference> refs(at.count, VkAttachmentReference{VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL});
        for (uint32_t i = 0; i < at.count; ++i) {
            if (at.colour[i] == VK_FORMAT_UNDEFINED) continue;
            VkAttachmentDescription a{};
            a.format = at.colour[i];
            a.samples = VK_SAMPLE_COUNT_1_BIT;
            a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            a.initialLayout = a.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
            refs[i].attachment = static_cast<uint32_t>(atts.size());
            atts.push_back(a);
        }
        VkAttachmentReference depth_ref{VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL};
        if (at.depth != VK_FORMAT_UNDEFINED) {
            VkAttachmentDescription a{};
            a.format = at.depth;
            a.samples = VK_SAMPLE_COUNT_1_BIT;
            a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            a.initialLayout = a.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
            depth_ref.attachment = static_cast<uint32_t>(atts.size());
            atts.push_back(a);
        }
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = at.count;
        sub.pColorAttachments = refs.data();
        sub.pDepthStencilAttachment = at.depth != VK_FORMAT_UNDEFINED ? &depth_ref : nullptr;
        VkRenderPassCreateInfo rci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rci.attachmentCount = static_cast<uint32_t>(atts.size());
        rci.pAttachments = atts.data();
        rci.subpassCount = 1;
        rci.pSubpasses = &sub;
        VkRenderPass rp;
        vk::check(d.vkCreateRenderPass(d.device, &rci, nullptr, &rp), "vkCreateRenderPass");
        passes_by_key.emplace(key, rp);
        return rp;
    }

    VkFramebuffer framebuffer(const Attachments& at, const std::vector<const Target*>& images, uint32_t w, uint32_t h) {
        std::vector<uint64_t> key{w, h};
        std::vector<VkImageView> views;
        for (const Target* t : images) {
            views.push_back(t->view);
            key.push_back(reinterpret_cast<uint64_t>(t->view));
        }
        const auto it = framebuffers.find(key);
        if (it != framebuffers.end()) return it->second;
        VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fci.renderPass = pass(at);
        fci.attachmentCount = static_cast<uint32_t>(views.size());
        fci.pAttachments = views.data();
        fci.width = w;
        fci.height = h;
        fci.layers = 1;
        VkFramebuffer fb;
        vk::check(d.vkCreateFramebuffer(d.device, &fci, nullptr, &fb), "vkCreateFramebuffer");
        framebuffers.emplace(key, fb);
        return fb;
    }

    Target& target(const ColorTarget& c) {
        const VkFormat format = target_format(c);
        auto it = targets.find(c.address);
        if (it != targets.end() && it->second.format == format && it->second.width == c.pitch && it->second.height == c.height) {
            return it->second;
        }
        // A target changing shape at the same address replaces the old image.
        if (it != targets.end()) {
            retire(it->second.image, it->second.view, it->second.memory, it->second.bytes);
            targets.erase(it);
        }
        Target t;
        t.format = format;
        t.width = c.pitch;
        t.height = c.height;
        t.image = make_image(format, t.width, t.height,
                             VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                 VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                             &t.view, &t.memory, &t.bytes);
        end_pass();
        to_general(t.image, VkClearColorValue{{0, 0, 0, 0}});
        if (trace_textures()) {
            std::fprintf(stderr, "[ps4] render target 0x%llx %ux%u format %d\n", static_cast<unsigned long long>(c.address),
                         t.width, t.height, static_cast<int>(format));
        }
        targets[c.address] = t;
        return targets[c.address];
    }

    Target& depth_target(uint64_t address, uint32_t w, uint32_t h, VkFormat format) {
        auto it = depth_targets.find(address);
        if (it != depth_targets.end() && it->second.format == format && it->second.width == w && it->second.height == h) {
            return it->second;
        }
        if (it != depth_targets.end()) {
            retire(it->second.image, it->second.view, it->second.memory, it->second.bytes);
            depth_targets.erase(it);
        }
        Target t;
        t.format = format;
        t.width = w;
        t.height = h;
        t.depth = true;
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = format;
        ici.extent = {w, h, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        vk::check(d.vkCreateImage(d.device, &ici, nullptr, &t.image), "vkCreateImage");
        VkMemoryRequirements req;
        d.vkGetImageMemoryRequirements(d.device, t.image, &req);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = d.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (const VkResult r = d.vkAllocateMemory(d.device, &mai, nullptr, &t.memory); r != VK_SUCCESS) {
            d.vkDestroyImage(d.device, t.image, nullptr);
            vk::check(r, "vkAllocateMemory");
        }
        vk::check(d.vkBindImageMemory(d.device, t.image, t.memory, 0), "vkBindImageMemory");
        t.bytes = req.size;
        stats.image_bytes += req.size;
        ++stats.images;
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = t.image;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = format;
        vci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        vk::check(d.vkCreateImageView(d.device, &vci, nullptr, &t.view), "vkCreateImageView");
        end_pass();
        VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ib.image = t.image;
        ib.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        d.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
        depth_targets[address] = t;
        return depth_targets[address];
    }

    VkDescriptorSetLayout set_layout(const gcn::Translation* t, uint32_t set, VkShaderStageFlags stage) {
        if (t == nullptr) return empty_layout;  // no pixel shader
        const auto key = std::make_pair(t, set);
        const auto it = set_layouts.find(key);
        if (it != set_layouts.end()) return it->second;
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        for (const auto& b : t->bindings) {
            VkDescriptorSetLayoutBinding lb{};
            lb.binding = b.binding;
            lb.descriptorCount = 1;
            lb.stageFlags = stage;
            switch (b.kind) {
                case gcn::ShaderBinding::Kind::Constants: lb.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; break;
                case gcn::ShaderBinding::Kind::Buffer: lb.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; break;
                case gcn::ShaderBinding::Kind::Image: lb.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; break;
                case gcn::ShaderBinding::Kind::Sampler: lb.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; break;
            }
            bindings.push_back(lb);
        }
        VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        ci.bindingCount = static_cast<uint32_t>(bindings.size());
        ci.pBindings = bindings.data();
        VkDescriptorSetLayout layout;
        vk::check(d.vkCreateDescriptorSetLayout(d.device, &ci, nullptr, &layout), "vkCreateDescriptorSetLayout");
        set_layouts.emplace(key, layout);
        return layout;
    }

    VkPipelineLayout pipeline_layout(const gcn::Translation* vs, const gcn::Translation* ps) {
        const auto key = std::make_pair(vs, ps);
        const auto it = layouts.find(key);
        if (it != layouts.end()) return it->second;
        const VkDescriptorSetLayout sets[2] = {set_layout(vs, 0, VK_SHADER_STAGE_VERTEX_BIT),
                                               set_layout(ps, 1, VK_SHADER_STAGE_FRAGMENT_BIT)};
        VkPipelineLayoutCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        ci.setLayoutCount = 2;
        ci.pSetLayouts = sets;
        VkPipelineLayout layout;
        vk::check(d.vkCreatePipelineLayout(d.device, &ci, nullptr, &layout), "vkCreatePipelineLayout");
        layouts.emplace(key, layout);
        return layout;
    }

    VkShaderModule module(const gcn::Translation* t) {
        const auto it = modules.find(t);
        if (it != modules.end()) return it->second;
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = t->spirv.size() * 4;
        ci.pCode = t->spirv.data();
        VkShaderModule m;
        vk::check(d.vkCreateShaderModule(d.device, &ci, nullptr, &m), "vkCreateShaderModule");
        modules.emplace(t, m);
        return m;
    }

    // k.state: [0] topology, [1..10] attachments key, then per colour slot blend and write mask,
    // then DB_DEPTH_CONTROL.
    VkPipeline pipeline(const PipelineKey& k, const Attachments& at, const RenderState& s, VkPrimitiveTopology topo) {
        const auto it = pipelines.find(k);
        if (it != pipelines.end()) return it->second;
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = module(k.vs);
        stages[0].pName = "main";
        if (k.ps != nullptr) {
            stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = module(k.ps);
            stages[1].pName = "main";
        }
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = topo;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = 1;
        vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;  // culling follows once front faces are checked on screen
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        std::vector<VkPipelineColorBlendAttachmentState> blends(at.count);
        for (uint32_t i = 0; i < at.count; ++i) {
            VkPipelineColorBlendAttachmentState& att = blends[i];
            att = {};
            if (at.colour[i] == VK_FORMAT_UNDEFINED) continue;
            const uint32_t blend = s.targets[i].blend;
            att.colorWriteMask = (s.target_mask >> (4 * i)) & 0xFu;
            const bool integer = s.targets[i].number == 4 || s.targets[i].number == 5;
            if ((blend & (1u << 30)) && !integer) {
                att.blendEnable = VK_TRUE;
                att.srcColorBlendFactor = blend_factor(blend & 0x1Fu);
                att.colorBlendOp = blend_op((blend >> 5) & 7u);
                att.dstColorBlendFactor = blend_factor((blend >> 8) & 0x1Fu);
                const bool separate = (blend & (1u << 29)) != 0;
                att.srcAlphaBlendFactor = separate ? blend_factor((blend >> 16) & 0x1Fu) : att.srcColorBlendFactor;
                att.alphaBlendOp = separate ? blend_op((blend >> 21) & 7u) : att.colorBlendOp;
                att.dstAlphaBlendFactor = separate ? blend_factor((blend >> 24) & 0x1Fu) : att.dstColorBlendFactor;
            }
        }
        if (!d.independent_blend) {
            for (uint32_t i = 1; i < at.count; ++i) {
                if (std::memcmp(&blends[i], &blends[0], sizeof blends[0]) != 0) {
                    throw std::runtime_error("the GPU has no independent blending (targets blend differently)");
                }
            }
        }
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = at.count;
        cb.pAttachments = blends.data();
        // DB_DEPTH_CONTROL: Z_ENABLE bit 1, Z_WRITE_ENABLE bit 2, ZFUNC [6:4] (CompareFrag, the
        // same numbering as VkCompareOp).
        VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        if (at.depth != VK_FORMAT_UNDEFINED) {
            dss.depthTestEnable = (s.depth_control & 2u) != 0;
            dss.depthWriteEnable = (s.depth_control & 6u) == 6u;
            dss.depthCompareOp = static_cast<VkCompareOp>((s.depth_control >> 4) & 7u);
        }
        const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds.dynamicStateCount = 3;
        ds.pDynamicStates = dyn;
        VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        pci.stageCount = k.ps != nullptr ? 2 : 1;
        pci.pStages = stages;
        pci.pVertexInputState = &vi;
        pci.pInputAssemblyState = &ia;
        pci.pViewportState = &vp;
        pci.pRasterizationState = &rs;
        pci.pMultisampleState = &ms;
        pci.pColorBlendState = &cb;
        pci.pDepthStencilState = at.depth != VK_FORMAT_UNDEFINED ? &dss : nullptr;
        pci.pDynamicState = &ds;
        pci.layout = pipeline_layout(k.vs, k.ps);
        pci.renderPass = pass(at);
        VkPipeline pipe;
        vk::check(d.vkCreateGraphicsPipelines(d.device, VK_NULL_HANDLE, 1, &pci, nullptr, &pipe), "vkCreateGraphicsPipelines");
        pipelines.emplace(k, pipe);
        return pipe;
    }

    // The descriptor set of one stage: constants, buffers (copied guest memory), images
    // (placeholder) and samplers.
    VkDescriptorSet stage_set(const PreparedStage& st, uint32_t set, VkShaderStageFlags stage,
                              const std::vector<uint64_t>& drawing_to) {
        if (sets_used >= kMaxSets) throw std::runtime_error("descriptor sets exhausted for this submission");
        VkDescriptorSetLayout layout = set_layout(st.translation, set, stage);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = descriptors;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &layout;
        VkDescriptorSet ds;
        vk::check(d.vkAllocateDescriptorSets(d.device, &ai, &ds), "vkAllocateDescriptorSets");
        ++sets_used;
        const auto& bindings = st.translation->bindings;
        std::vector<VkDescriptorBufferInfo> buffers(bindings.size());
        std::vector<VkDescriptorImageInfo> images(bindings.size());
        std::vector<VkWriteDescriptorSet> writes;
        for (std::size_t i = 0; i < bindings.size(); ++i) {
            const auto& b = bindings[i];
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet = ds;
            w.dstBinding = b.binding;
            w.descriptorCount = 1;
            switch (b.kind) {
                case gcn::ShaderBinding::Kind::Constants: {
                    const VkDeviceSize at = alloc(gcn::kConstantWords * 4);
                    auto* words = reinterpret_cast<uint32_t*>(ring_ptr + at);
                    std::memset(words, 0, gcn::kConstantWords * 4);
                    std::memcpy(words, st.draw.user_data, sizeof st.draw.user_data);
                    std::memcpy(words + 16, st.words.data(), std::min<std::size_t>(st.words.size(), gcn::kConstantWords - 16) * 4);
                    buffers[i] = {ring, at, gcn::kConstantWords * 4};
                    w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
                    w.pBufferInfo = &buffers[i];
                    break;
                }
                case gcn::ShaderBinding::Kind::Buffer: {
                    uint32_t v[4];
                    for (int k = 0; k < 4; ++k) v[k] = source_value(st, b.descriptor[k]);
                    const uint64_t base = v[0] | (static_cast<uint64_t>(v[1] & 0xFFFFu) << 32);
                    const uint32_t stride = (v[1] >> 16) & 0x3FFFu;
                    uint64_t bytes = stride != 0 ? uint64_t{stride} * v[2] : v[2];
                    bytes = (bytes + 3) & ~uint64_t{3};
                    if (bytes > kMaxBufferBytes) throw std::runtime_error("buffer larger than 64 MiB");
                    VkDeviceSize at;
                    if (base == 0 || bytes == 0) {  // an unbound buffer reads zeros
                        at = alloc(16);
                        std::memset(ring_ptr + at, 0, 16);
                        bytes = 16;
                    } else {
                        at = upload_guest(base, bytes);
                    }
                    buffers[i] = {ring, at, bytes};
                    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                    w.pBufferInfo = &buffers[i];
                    break;
                }
                case gcn::ShaderBinding::Kind::Image: {
                    // T# base address: bits [39:0] of the descriptor, in 256-byte units. An image
                    // that is a render target drawn here samples it (render to texture); other
                    // images bind the placeholder until untiling is in place.
                    const uint32_t w0 = source_value(st, b.descriptor[0]), w1 = source_value(st, b.descriptor[1]);
                    const uint64_t base = (w0 | (static_cast<uint64_t>(w1 & 0xFFu) << 32)) << 8;
                    const auto rt = targets.find(base);
                    VkImageView view = placeholder_view;
                    const uint32_t w2 = source_value(st, b.descriptor[2]), w3 = source_value(st, b.descriptor[3]);
                    const uint32_t tile = (w3 >> 20) & 0x1Fu, type = w3 >> 28;
                    const bool written = std::find(drawing_to.begin(), drawing_to.end(), base) != drawing_to.end();
                    const auto dt = depth_targets.find(base);
                    if (rt != targets.end() && !written) {
                        view = rt->second.view;
                    } else if (dt != depth_targets.end() && !written) {
                        view = dt->second.view;  // a depth target sampled (shadow maps)
                    } else if ((tile == 8 || tile == 13) && type == 9 && b.descriptor.size() >= 8) {
                        // T#: width [77:64] + 1, height [91:78] + 1, pitch [154:141] + 1, data
                        // format [57:52], number format [61:58].
                        const uint32_t w4 = source_value(st, b.descriptor[4]);
                        view = texture(base, (w2 & 0x3FFFu) + 1, ((w2 >> 14) & 0x3FFFu) + 1, ((w4 >> 13) & 0x3FFFu) + 1,
                                       (w1 >> 20) & 0x3Fu, (w1 >> 26) & 0xFu, tile);
                    } else {
                        ++stats.placeholder_textures;
                        dump_texture(base, w1, w2, w3, b.descriptor.size() >= 8 ? source_value(st, b.descriptor[4]) : 0);
                    }
                    if (trace_textures()) {
                        // T#: width [77:64] + 1, height [91:78] + 1, data format [57:52], tiling
                        // index [120:116], type [127:124].
                        std::fprintf(stderr, "[ps4] texture 0x%llx %ux%u fmt %u tile %u type %u -> %s (target 0x%llx)\n",
                                     static_cast<unsigned long long>(base), (w2 & 0x3FFFu) + 1, ((w2 >> 14) & 0x3FFFu) + 1,
                                     (w1 >> 20) & 0x3Fu, (w3 >> 20) & 0x1Fu, w3 >> 28,
                                     view == placeholder_view ? "placeholder" : rt != targets.end() ? "render target" : "uploaded",
                                     static_cast<unsigned long long>(drawing_to.empty() ? 0 : drawing_to.front()));
                    }
                    images[i] = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
                    w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                    w.pImageInfo = &images[i];
                    break;
                }
                case gcn::ShaderBinding::Kind::Sampler:
                    images[i] = {sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
                    w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
                    w.pImageInfo = &images[i];
                    break;
            }
            writes.push_back(w);
        }
        d.vkUpdateDescriptorSets(d.device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
        return ds;
    }

    void draw(const std::vector<uint32_t>& regs, const PreparedDraw& p, const DrawCall& call) {
        const RenderState s = decode_render_state(regs);
        // Colour targets the draw writes: a CB_TARGET_MASK nibble, a format and an address.
        Attachments at;
        std::vector<uint64_t> drawing_to;
        if (p.ps.translation != nullptr) {
            for (uint32_t i = 0; i < 8; ++i) {
                if (((s.target_mask >> (4 * i)) & 0xFu) == 0 || s.targets[i].format == 0 || s.targets[i].address == 0) continue;
                at.colour[i] = target_format(s.targets[i]);
                at.count = i + 1;
                drawing_to.push_back(s.targets[i].address);
            }
        }
        // Depth: used when tested, written or cleared, and the depth buffer has a format.
        const bool depth_clear = (s.render_control & 1u) != 0;
        const bool depth_used = s.z_format != 0 && ((s.depth_control & 6u) != 0 || depth_clear);
        if (depth_used) {
            at.depth = depth_format(s.z_format);
            drawing_to.push_back(s.z_write);
        }
        if ((s.depth_control & 1u) != 0 || (s.render_control & 2u) != 0) {
            static bool said = false;  // stencil is ignored for now: say so once
            if (!said) std::fprintf(stderr, "[ps4] GPU: stencil is not rendered yet (draws ignore it)\n");
            said = true;
        }
        if (at.count == 0 && at.depth == VK_FORMAT_UNDEFINED) throw std::runtime_error("draws that write no target are not rendered yet");
        // Quad lists have no Vulkan topology: each quad (0 1 2 3) becomes triangles 0 1 2, 0 2 3.
        const bool quads = s.primitive == kPrimQuadList;
        const VkPrimitiveTopology topo = quads ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST : topology(s.primitive);
        PipelineKey key{p.vs.translation, p.ps.translation, {static_cast<uint32_t>(topo)}};
        const auto ak = at.key();
        key.state.insert(key.state.end(), ak.begin(), ak.end());
        for (uint32_t i = 0; i < at.count; ++i) {
            key.state.push_back(s.targets[i].blend);
            key.state.push_back((s.target_mask >> (4 * i)) & 0xFu);
            key.state.push_back(s.targets[i].number);
        }
        key.state.push_back(at.depth != VK_FORMAT_UNDEFINED ? (s.depth_control & 0x76u) : 0);
        // Room for this draw's uploads and sets: flush now, never in the middle of the draw.
        if (ring_used > kRingBytes / 2 || sets_used + 2 > kMaxSets) flush();
        begin();
        struct Guard {
            bool& flag;
            explicit Guard(bool& f) : flag(f) { flag = true; }
            ~Guard() { flag = false; }
        } guard(in_draw);
        // Resources first: uploads end the render pass.
        VkDescriptorSet sets[2] = {stage_set(p.vs, 0, VK_SHADER_STAGE_VERTEX_BIT, drawing_to), VK_NULL_HANDLE};
        if (p.ps.translation != nullptr) sets[1] = stage_set(p.ps, 1, VK_SHADER_STAGE_FRAGMENT_BIT, drawing_to);
        VkDeviceSize index_at = 0;
        uint32_t index_count = call.count;
        bool indexed = call.indexed;
        bool index32 = call.index_type != 0;
        if (quads) {
            const uint32_t n = call.count / 4;
            std::vector<uint32_t> source(n * 4);
            if (call.indexed) {
                const uint64_t bytes = uint64_t{n} * 4 * (index32 ? 4 : 2);
                if (!guest_readable(call.index_address, bytes)) throw std::runtime_error("index memory is not readable");
                const auto* base = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(call.index_address));
                for (uint32_t i = 0; i < n * 4; ++i) {
                    if (index32) {
                        std::memcpy(&source[i], base + i * 4, 4);
                    } else {
                        uint16_t v;
                        std::memcpy(&v, base + i * 2, 2);
                        source[i] = v;
                    }
                }
            } else {
                for (uint32_t i = 0; i < n * 4; ++i) source[i] = i;
            }
            index_at = alloc(uint64_t{n} * 6 * 4);
            auto* out = reinterpret_cast<uint32_t*>(ring_ptr + index_at);
            static const uint32_t order[6] = {0, 1, 2, 0, 2, 3};
            for (uint32_t q = 0; q < n; ++q) {
                for (uint32_t k = 0; k < 6; ++k) out[q * 6 + k] = source[q * 4 + order[k]];
            }
            index_count = n * 6;
            indexed = true;
            index32 = true;
        } else if (call.indexed) {
            index_at = upload_guest(call.index_address, uint64_t{call.count} * (call.index_type ? 4 : 2));
        }
        const VkPipeline pipe = pipeline(key, at, s, topo);
        // The images, and a framebuffer as large as all of them.
        std::vector<const Target*> images;
        uint32_t w = UINT32_MAX, h = UINT32_MAX;
        for (uint32_t i = 0; i < at.count; ++i) {
            if (at.colour[i] == VK_FORMAT_UNDEFINED) continue;
            const Target& t = target(s.targets[i]);
            images.push_back(&t);
            w = std::min(w, t.width);
            h = std::min(h, t.height);
        }
        if (at.depth != VK_FORMAT_UNDEFINED) {
            const uint32_t dw = images.empty() ? s.depth_pitch : std::min(w, s.depth_pitch);
            const uint32_t dh = images.empty() ? s.depth_height : std::min(h, s.depth_height);
            const Target& t = depth_target(s.z_write, s.depth_pitch, s.depth_height, at.depth);
            images.push_back(&t);
            w = dw;
            h = dh;
        }
        const VkFramebuffer fb = framebuffer(at, images, w, h);
        if (open_fb != fb) {
            end_pass();
            barrier();
            VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            rb.renderPass = pass(at);
            rb.framebuffer = fb;
            rb.renderArea = {{0, 0}, {w, h}};
            d.vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
            open_fb = fb;
        }
        // Viewport: screen = ndc * scale + offset, so the Vulkan viewport spans offset +- scale
        // (a negative height flips Y, allowed since Vulkan 1.1).
        VkViewport v{};
        if ((s.vte & 0x3Fu) == 0x3Fu) {
            v.x = s.viewport[1] - s.viewport[0];
            v.width = 2.0f * s.viewport[0];
            v.y = s.viewport[3] - s.viewport[2];
            v.height = 2.0f * s.viewport[2];
            v.minDepth = std::clamp(s.viewport[5], 0.0f, 1.0f);
            v.maxDepth = std::clamp(s.viewport[5] + s.viewport[4], 0.0f, 1.0f);
        } else {
            v.width = static_cast<float>(w);
            v.height = static_cast<float>(h);
            v.maxDepth = 1.0f;
        }
        if (v.width <= 0.0f) throw std::runtime_error("viewport with no width");
        const VkRect2D scissor{{0, 0}, {w, h}};
        if (depth_clear && at.depth != VK_FORMAT_UNDEFINED) {
            // DB_RENDER_CONTROL.DEPTH_CLEAR_ENABLE: the draw writes DB_DEPTH_CLEAR to depth.
            VkClearAttachment ca{};
            ca.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            ca.clearValue.depthStencil = {std::clamp(s.depth_clear, 0.0f, 1.0f), 0};
            VkClearRect cr{scissor, 0, 1};
            d.vkCmdClearAttachments(cmd, 1, &ca, 1, &cr);
            if (at.count == 0) {
                ++stats.drawn;
                return;
            }
        }
        d.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        d.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout(key.vs, key.ps), 0,
                                  p.ps.translation != nullptr ? 2 : 1, sets, 0, nullptr);
        d.vkCmdSetViewport(cmd, 0, 1, &v);
        d.vkCmdSetScissor(cmd, 0, 1, &scissor);
        if (indexed) {
            d.vkCmdBindIndexBuffer(cmd, ring, index_at, index32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
            d.vkCmdDrawIndexed(cmd, index_count, std::max(call.instances, 1u), 0, 0, 0);
        } else {
            d.vkCmdDraw(cmd, call.count, std::max(call.instances, 1u), 0, 0);
        }
        ++stats.drawn;
    }

    void make_readback(VkDeviceSize size) {
        if (readback != VK_NULL_HANDLE) {  // grown: the old buffer is left (rare)
            readback = VK_NULL_HANDLE;
        }
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = size;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        vk::check(d.vkCreateBuffer(d.device, &bci, nullptr, &readback), "vkCreateBuffer");
        VkMemoryRequirements req;
        d.vkGetBufferMemoryRequirements(d.device, readback, &req);
        uint32_t type = 0;
        const VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, cached = VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                                    coherent = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        try {
            type = d.memory_type(req.memoryTypeBits, visible | cached | coherent);
            readback_coherent = true;
        } catch (const std::exception&) {
            try {
                type = d.memory_type(req.memoryTypeBits, visible | cached);
                readback_coherent = false;
            } catch (const std::exception&) {
                type = d.memory_type(req.memoryTypeBits, visible | coherent);
                readback_coherent = true;
            }
        }
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = type;
        vk::check(d.vkAllocateMemory(d.device, &mai, nullptr, &readback_memory), "vkAllocateMemory");
        vk::check(d.vkBindBufferMemory(d.device, readback, readback_memory, 0), "vkBindBufferMemory");
        void* mapped = nullptr;
        vk::check(d.vkMapMemory(d.device, readback_memory, 0, VK_WHOLE_SIZE, 0, &mapped), "vkMapMemory");
        readback_ptr = static_cast<uint8_t*>(mapped);
        readback_size = size;
    }

    bool read_target(uint64_t address, uint32_t width, uint32_t height, bool bgra, std::vector<uint32_t>& rgba) {
        const auto it = targets.find(address);
        if (it == targets.end()) return false;
        const Target& t = it->second;
        const uint32_t w = std::min(width, t.width), h = std::min(height, t.height);
        const VkDeviceSize bytes = VkDeviceSize{t.width} * h * 4;
        if (bytes > readback_size) make_readback(bytes);
        begin();
        end_pass();
        barrier();
        const VkDeviceSize at = 0;
        VkBufferImageCopy copy{};
        copy.bufferOffset = at;
        copy.bufferRowLength = t.width;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {w, h, 1};
        d.vkCmdCopyImageToBuffer(cmd, t.image, VK_IMAGE_LAYOUT_GENERAL, readback, 1, &copy);
        finish();
        if (!readback_coherent) {
            VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
            range.memory = readback_memory;
            range.size = VK_WHOLE_SIZE;
            vk::check(d.vkInvalidateMappedMemoryRanges(d.device, 1, &range), "vkInvalidateMappedMemoryRanges");
        }
        rgba.assign(std::size_t{width} * height, 0xFF000000u);
        for (uint32_t y = 0; y < h; ++y) {
            const auto* src = reinterpret_cast<const uint32_t*>(readback_ptr + at) + std::size_t{y} * t.width;
            uint32_t* dst = rgba.data() + std::size_t{y} * width;
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t p = src[x];
                // Displayed pixels are opaque; swap B and R for BGRA targets.
                dst[x] = (bgra ? ((p & 0x0000FF00u) | ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16)) : (p & 0x00FFFFFFu)) | 0xFF000000u;
            }
        }
        return true;
    }

    void init() {
        // Textures may hold 40% of the largest device-local heap (render targets and the
        // driver need the rest), and images 3/4 of the driver's allocation limit.
        VkDeviceSize heap = 0;
        for (uint32_t i = 0; i < d.memory.memoryHeapCount; ++i) {
            if (d.memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) heap = std::max(heap, d.memory.memoryHeaps[i].size);
        }
        texture_budget = std::max<VkDeviceSize>(heap / 5 * 2, 256ull << 20);
        allocation_budget = std::max<uint32_t>(d.properties.limits.maxMemoryAllocationCount / 4 * 3, 64);
        if (const char* v = std::getenv("PS4RL_TEXTURE_BUDGET_MB")) texture_budget = std::strtoull(v, nullptr, 10) << 20;
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pci.queueFamilyIndex = d.queue_family;
        vk::check(d.vkCreateCommandPool(d.device, &pci, nullptr, &pool), "vkCreateCommandPool");
        for (Slot& sl : slots) {
            VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            cai.commandPool = pool;
            cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            cai.commandBufferCount = 1;
            vk::check(d.vkAllocateCommandBuffers(d.device, &cai, &sl.cmd), "vkAllocateCommandBuffers");
            VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            vk::check(d.vkCreateFence(d.device, &fci, nullptr, &sl.fence), "vkCreateFence");
            void* mapped = nullptr;
            make_buffer(kRingBytes,
                        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                            VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &sl.ring, &mapped);
            sl.ring_ptr = static_cast<uint8_t*>(mapped);
            const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kMaxSets},
                                                  {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kMaxSets * 8},
                                                  {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxSets * 8},
                                                  {VK_DESCRIPTOR_TYPE_SAMPLER, kMaxSets * 8}};
            VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            dpi.maxSets = kMaxSets;
            dpi.poolSizeCount = 4;
            dpi.pPoolSizes = sizes;
            vk::check(d.vkCreateDescriptorPool(d.device, &dpi, nullptr, &sl.descriptors), "vkCreateDescriptorPool");
        }
        use_slot(0);
        VkDescriptorSetLayoutCreateInfo eci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        vk::check(d.vkCreateDescriptorSetLayout(d.device, &eci, nullptr, &empty_layout), "vkCreateDescriptorSetLayout");
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.maxLod = 0.0f;
        vk::check(d.vkCreateSampler(d.device, &sci, nullptr, &sampler), "vkCreateSampler");
        // Placeholder texture: magenta, so untextured surfaces are obvious on screen.
        placeholder = make_image(VK_FORMAT_R8G8B8A8_UNORM, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                 &placeholder_view);
        begin();
        to_general(placeholder, VkClearColorValue{{1.0f, 0.0f, 1.0f, 1.0f}});
        flush();
    }
};

Renderer::Renderer(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Renderer::~Renderer() = default;

Renderer* Renderer::get() {
    static Renderer* renderer = []() -> Renderer* {
        const char* headless = std::getenv("PS4RL_HEADLESS");
        const char* off = std::getenv("PS4RL_NO_RENDER");
        if ((headless != nullptr && *headless != '\0' && *headless != '0') || (off != nullptr && *off != '\0' && *off != '0')) {
            return nullptr;
        }
        try {
            auto impl = std::make_unique<Impl>(vk::device());
            impl->init();
            return new Renderer(std::move(impl));  // process-lifetime
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[ps4] GPU: rendering is off: %s\n", e.what());
            return nullptr;
        }
    }();
    return renderer;
}

void Renderer::draw(const std::vector<uint32_t>& regs, const PreparedDraw& prepared, const DrawCall& call) {
    const auto t0 = std::chrono::steady_clock::now();
    struct Timer {
        std::chrono::steady_clock::time_point t0;
        uint64_t& sum;
        ~Timer() { sum += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()); }
    } timer{t0, impl_->stats.record_ns};
    try {
        impl_->draw(regs, prepared, call);
    } catch (const std::exception& e) {
        ++impl_->stats.skipped;
        if (impl_->reasons.size() < 64 && impl_->reasons.insert(e.what()).second) {
            std::fprintf(stderr, "[ps4] GPU: draw not rendered: %s\n", e.what());
        }
    }
}

void Renderer::flush() { impl_->flush(); }

bool Renderer::read_target(uint64_t address, uint32_t width, uint32_t height, bool bgra, std::vector<uint32_t>& rgba) {
    const auto t0 = std::chrono::steady_clock::now();
    struct Timer {
        std::chrono::steady_clock::time_point t0;
        uint64_t& sum;
        ~Timer() { sum += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()); }
    } timer{t0, impl_->stats.readback_ns};
    try {
        return impl_->read_target(address, width, height, bgra, rgba);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[ps4] GPU: display read-back failed: %s\n", e.what());
        return false;
    }
}

RendererStats Renderer::stats() const { return impl_->stats; }

}  // namespace ps4::gnm
