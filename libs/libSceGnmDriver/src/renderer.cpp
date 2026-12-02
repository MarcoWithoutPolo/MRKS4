// The renderer (see renderer.hpp).
//
// Register fields (Linux amdgpu gfx_7_2_*): CB_BLEND0_CONTROL colour src [4:0], comb [7:5],
// dst [12:8], alpha src [20:16], comb [23:21], dst [28:24], separate alpha bit 29, enable bit 30;
// BlendOp / CombFunc enums; PA_CL_VTE_CNTL scale/offset enables [5:0]. V#: base [47:0], stride
// [61:48], num_records [95:64] (ISA Â§8.1).

#include "renderer.hpp"

#include <algorithm>
#include <filesystem>
#include <mutex>
#include <atomic>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <functional>
#include <thread>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <cstddef>

#include "ps4/gcn_tiling.h"
#include "ps4/gnm_quads.h"
#include "ps4/gnm_display.h"
#include "ps4/guest_watch.h"
#include "ps4/gnm_raster.h"
#include "ps4/gnm_bc1.h"
#include "ps4/fast_lock.h"
#include "frame_dump.hpp"
#include "gpu.hpp"
#include "pm4.hpp"
#include "profiler.hpp"
#include "render_state.hpp"
#include "vk_device.hpp"

namespace ps4::gnm {
namespace {

// Submissions in flight. A frame submits many times (every end-of-pipe interrupt and compute
// doorbell: tens of times in the test title), so there are enough slots for recording to stay
// a frame or more ahead of the GPU. They share one upload ring, each
// submission taking the next part (at most kRingBytes): recording waits for an
// old submission only when the part it needs is still in use - or its slot comes round again.
constexpr VkDeviceSize kRingBytes = 64ull << 20;   // per submission (the largest single upload)
constexpr VkDeviceSize kRingTotal = 512ull << 20;  // shared by the submissions in flight
constexpr uint32_t kSlots = 64;
std::atomic<uint64_t> g_last_completion_ns{0};  // when the completion thread last saw work finish (PS4RL_STATS)

// ---- the draw thread ----
// A queue's command processor decodes packets and prepares each draw's shaders; recording the
// draw (descriptor sets, buffers, textures, the Vulkan calls) is three quarters of the work and
// needs nothing of the processor's state but the decoded render state. So draws are handed
// over through this queue and recorded on a thread of their own, in order. One producer at a
// time (the graphics queue's thread).
struct QueuedDraw {
    RenderState state;
    PreparedDraw prepared;
    DrawCall call;
};
class DrawQueue {
public:
    explicit DrawQueue(std::function<void(const QueuedDraw&)> record) : record_(std::move(record)), ring_(kSize) {
        std::thread([this] { run(); }).detach();  // the renderer lives as long as the process
    }
    void push(QueuedDraw&& draw) {
        const uint64_t at = pushed_.load(std::memory_order_relaxed);
        while (at - done_.load() >= kSize) std::this_thread::yield();  // (full: the draw thread is behind)
        ring_[at % kSize] = std::move(draw);
        pushed_.store(at + 1);
        if (sleeping_.load()) {
            const std::lock_guard<std::mutex> guard(lock_);
            wake_.notify_one();
        }
    }
    // Until every draw pushed so far is recorded.
    void wait_empty() {
        const uint64_t target = pushed_.load();
        for (uint32_t spins = 0; done_.load() < target; ++spins) {
            if (spins > 200) std::this_thread::yield();
        }
    }

private:
    static constexpr uint64_t kSize = 4096;
    void run() {
        profiler::sample_this_thread("draws");  // PS4RL_PROFILE=1
        for (;;) {
            const uint64_t at = done_.load(std::memory_order_relaxed);
            if (pushed_.load() == at) {
                // Nothing to record: look again for a while (the next draw is usually
                // microseconds away), then sleep until one is pushed.
                bool found = false;
                for (uint32_t spins = 0; spins < 2000 && !found; ++spins) found = pushed_.load() != at;
                if (!found) {
                    std::unique_lock<std::mutex> guard(lock_);
                    sleeping_.store(true);
                    wake_.wait(guard, [&] { return pushed_.load() != at; });
                    sleeping_.store(false);
                }
            }
            QueuedDraw& draw = ring_[at % kSize];
            record_(draw);
            draw.prepared = PreparedDraw{};  // (its table words go back to the heap now)
            done_.store(at + 1);
        }
    }
    std::function<void(const QueuedDraw&)> record_;
    std::vector<QueuedDraw> ring_;
    std::atomic<uint64_t> pushed_{0}, done_{0};
    std::atomic<bool> sleeping_{false};
    std::mutex lock_;
    std::condition_variable wake_;
};
thread_local DrawQueue* t_draws = nullptr;  // the queue this thread hands its draws to
constexpr VkDeviceSize kRingAlign = 256;
constexpr VkDeviceSize kMaxBufferBytes = 64ull << 20;
constexpr uint32_t kMaxSets = 4096;  // sets a descriptor pool; a submission takes at most half (Impl::take_set)
constexpr uint64_t kTextureCheckEvery = 64;  // submissions between samples of a kept texture's memory (a frame or two)
constexpr uint32_t kDrawsPerSubmission = 512;  // a longer run of draws is submitted in pieces (Renderer::draw)

struct Target {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkImageView array_view = VK_NULL_HANDLE;  // a one-slice 2D-array view, made when a shader asks
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize bytes = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t width = 0, height = 0;
    // The surface in memory as draws address it: CB / DB pitch and (tile-aligned) rows, at least
    // the image's extent. 0 while only a texture descriptor has described the target. The image
    // is what descriptors say is in it once one has (`fitted`), the whole surface until then.
    uint32_t pitch = 0, rows = 0;
    bool fitted = false;
    bool depth = false;
    bool stencil = false;  // a depth target with stencil (D32_SFLOAT_S8_UINT)
    VkImageView stencil_view = VK_NULL_HANDLE;  // its stencil, sampled (as uint)
    bool storage = false;  // made for IMAGE_STORE (usable as a storage image)
    uint32_t swap = 0;     // CB_COLOR_INFO.COMP_SWAP it was last drawn with (memory channel order)
    // A copy for draws that sample the target while writing it, taken when the target changed.
    VkImage snap = VK_NULL_HANDLE;
    VkImageView snap_view = VK_NULL_HANDLE;
    VkDeviceMemory snap_memory = VK_NULL_HANDLE;
    VkDeviceSize snap_bytes = 0;
    uint64_t version = 0, snap_version = ~0ull;  // draws written / when the copy was taken
    std::map<VkFormat, VkImageView> alias_views;  // the same bits read as another component type
};

// A float as IEEE half (round to nearest even; overflow to infinity, NaN kept).
uint16_t half_bits(float x) {
    uint32_t f;
    std::memcpy(&f, &x, 4);
    const uint32_t sign = (f >> 16) & 0x8000u, exp = (f >> 23) & 0xFFu, man = f & 0x7FFFFFu;
    if (exp == 0xFF) return static_cast<uint16_t>(sign | 0x7C00u | (man != 0 ? 0x200u : 0u));
    const int e = static_cast<int>(exp) - 127 + 15;
    if (e >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
    if (e <= 0) {  // a half denormal, or zero
        if (e < -10) return static_cast<uint16_t>(sign);
        const uint32_t m = man | 0x800000u;
        const uint32_t shift = static_cast<uint32_t>(14 - e);
        uint32_t h = m >> shift;
        const uint32_t rest = m & ((1u << shift) - 1), halfway = 1u << (shift - 1);
        if (rest > halfway || (rest == halfway && (h & 1u))) ++h;
        return static_cast<uint16_t>(sign | h);
    }
    uint32_t h = (static_cast<uint32_t>(e) << 10) | (man >> 13);
    const uint32_t rest = man & 0x1FFFu;
    if (rest > 0x1000u || (rest == 0x1000u && (h & 1u))) ++h;  // (a carry into the exponent is right)
    return static_cast<uint16_t>(sign | h);
}

// One buffer element of V# data format `dfmt` / number format `nfmt` holding the four dwords
// `xyzw` as BUFFER_STORE_FORMAT_XYZW stores them (floats converted for the normalized and float
// formats; integers truncated), into `out` (up to four dwords); its size in bytes, or 0 for a
// format not handled here.
uint32_t encode_element(uint32_t dfmt, uint32_t nfmt, const uint32_t xyzw[4], uint32_t out[4]) {
    auto as_float = [&](unsigned i) {
        float f;
        std::memcpy(&f, &xyzw[i], 4);
        return f;
    };
    auto norm = [&](unsigned i, uint32_t bits) -> uint32_t {  // unorm: round(clamp(x) * max)
        const float x = std::clamp(as_float(i), 0.0f, 1.0f);
        return static_cast<uint32_t>(x * static_cast<float>((1u << bits) - 1) + 0.5f);
    };
    unsigned n = 0, bits = 0;
    switch (dfmt) {
        case 4: n = 1, bits = 32; break;   // 32
        case 5: n = 2, bits = 16; break;   // 16_16
        case 10: n = 4, bits = 8; break;   // 8_8_8_8
        case 11: n = 2, bits = 32; break;  // 32_32
        case 12: n = 4, bits = 16; break;  // 16_16_16_16
        case 14: n = 4, bits = 32; break;  // 32_32_32_32
        default: return 0;
    }
    // Number formats handled: unorm (0) below 32 bits, uint / sint (4, 5), float (7) of 16 or
    // 32 bits.
    if (!(nfmt == 4 || nfmt == 5 || (nfmt == 0 && bits < 32) || (nfmt == 7 && bits >= 16))) return 0;
    uint32_t parts[4];
    for (unsigned i = 0; i < n; ++i) {
        if (nfmt == 0) parts[i] = norm(i, bits);
        else if (nfmt == 7) parts[i] = bits == 16 ? half_bits(as_float(i)) : xyzw[i];
        else parts[i] = bits == 32 ? xyzw[i] : xyzw[i] & ((1u << bits) - 1u);
    }
    const uint32_t bytes = n * bits / 8;
    std::memset(out, 0, 16);
    for (unsigned i = 0; i < n; ++i) {
        const uint32_t bit = i * bits;
        out[bit / 32] |= bits == 32 ? parts[i] : parts[i] << (bit % 32);
    }
    return bytes;
}

// Bytes per texel of the formats targets are made with (0 for others). Depth: the depth
// surface's own (the stencil is a surface of its own on the GPU).
uint32_t texel_bytes(VkFormat f) {
    switch (f) {
        case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SINT: case VK_FORMAT_R8_SNORM: return 1;
        case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT: case VK_FORMAT_R16_SNORM:
        case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R8G8_SNORM:
        case VK_FORMAT_R5G6B5_UNORM_PACK16: case VK_FORMAT_B5G6R5_UNORM_PACK16: case VK_FORMAT_D16_UNORM: return 2;
        case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT: case VK_FORMAT_R16G16_SFLOAT:
        case VK_FORMAT_R16G16_UNORM: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16_SNORM:
        case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_R8G8B8A8_SINT:
        case VK_FORMAT_R8G8B8A8_SNORM: case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_B8G8R8A8_SRGB:
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_A2B10G10R10_UINT_PACK32: case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
        case VK_FORMAT_B10G11R11_UFLOAT_PACK32: case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
        case VK_FORMAT_D32_SFLOAT: case VK_FORMAT_D32_SFLOAT_S8_UINT: case VK_FORMAT_D24_UNORM_S8_UINT: return 4;
        case VK_FORMAT_R32G32_SFLOAT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R16G16B16A16_SFLOAT:
        case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R16G16B16A16_SINT:
        case VK_FORMAT_R16G16B16A16_SNORM: return 8;
        case VK_FORMAT_R32G32B32A32_SFLOAT: case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R32G32B32A32_SINT: return 16;
        default: return 0;
    }
}

// The format of the same texel size and channels read as `comp` (float covers unorm, snorm and
// float data), or VK_FORMAT_UNDEFINED. Render targets are mutable-format, so a shader may read
// a target's bits as integers or the reverse, as on the GPU.
VkFormat alias_format(VkFormat f, gcn::ImageComponent comp) {
    struct Family {
        VkFormat fl, ui, si;
    };
    static const Family families[] = {
        {VK_FORMAT_R8_UNORM, VK_FORMAT_R8_UINT, VK_FORMAT_R8_SINT},
        {VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16_UINT, VK_FORMAT_R16_SINT},
        {VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8_SINT},
        {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT},
        {VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16_SINT},
        {VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_A2B10G10R10_UINT_PACK32, VK_FORMAT_UNDEFINED},
        {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_SINT},
        {VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32_SINT},
        {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_SINT},
        {VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT},
    };
    static const VkFormat floatish[][3] = {
        {VK_FORMAT_R8_SNORM, VK_FORMAT_R8_SRGB, VK_FORMAT_R8_UNORM},
        {VK_FORMAT_R16_UNORM, VK_FORMAT_R16_SNORM, VK_FORMAT_R16_SFLOAT},
        {VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8_SRGB, VK_FORMAT_R8G8_UNORM},
        {VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16_SFLOAT},
        {VK_FORMAT_R8G8B8A8_SNORM, VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R8G8B8A8_UNORM},
        {VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R16G16B16A16_SFLOAT},
    };
    VkFormat key = f;
    for (const auto& row : floatish) {  // other float-like members map to their family's float
        if (f == row[0] || f == row[1]) key = row[2];
    }
    for (const Family& fam : families) {
        if (key == fam.fl || key == fam.ui || key == fam.si) {
            return comp == gcn::ImageComponent::Uint ? fam.ui : comp == gcn::ImageComponent::Sint ? fam.si : (key == f ? fam.fl : f);
        }
    }
    return VK_FORMAT_UNDEFINED;
}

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
    bool operator==(const PipelineKey&) const = default;
};

// Hashes for the renderer's lookup tables (hash maps: draws look several up each, and ordered
// maps' comparisons of tuple and vector keys were a tenth of recording).
inline uint64_t hash_mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    return h ^ (h >> 31);
}
template <class T>
    requires(std::is_integral_v<T> || std::is_enum_v<T> || std::is_pointer_v<T>)
uint64_t hash_value(T v) {
    if constexpr (std::is_pointer_v<T>) {
        return hash_mix(0, reinterpret_cast<uintptr_t>(v));
    } else {
        return hash_mix(0, static_cast<uint64_t>(v));
    }
}
template <class A, class B>
uint64_t hash_value(const std::pair<A, B>& v);
template <class T>
uint64_t hash_value(const std::vector<T>& v);
template <class T, std::size_t N>
uint64_t hash_value(const std::array<T, N>& v);
template <class... T>
uint64_t hash_value(const std::tuple<T...>& v);
template <class A, class B>
uint64_t hash_value(const std::pair<A, B>& v) {
    return hash_mix(hash_value(v.first), hash_value(v.second));
}
template <class T>
uint64_t hash_value(const std::vector<T>& v) {
    uint64_t h = v.size();
    for (const T& x : v) h = hash_mix(h, hash_value(x));
    return h;
}
template <class T, std::size_t N>
uint64_t hash_value(const std::array<T, N>& v) {
    uint64_t h = N;
    for (const T& x : v) h = hash_mix(h, hash_value(x));
    return h;
}
template <class... T>
uint64_t hash_value(const std::tuple<T...>& v) {
    return std::apply([](const auto&... x) {
        uint64_t h = sizeof...(T);
        ((h = hash_mix(h, hash_value(x))), ...);
        return h;
    }, v);
}
inline uint64_t hash_value(const PipelineKey& k) { return hash_mix(hash_mix(hash_value(k.vs), hash_value(k.ps)), hash_value(k.state)); }
struct Hasher {
    template <class T>
    std::size_t operator()(const T& v) const {
        return static_cast<std::size_t>(hash_value(v));
    }
};
template <class K, class V>
using HashMap = std::unordered_map<K, V, Hasher>;

// An open-addressing hash table (linear probing, power-of-two size) keeping keys and values
// inline: for tables looked up for most buffers of most draws, where a node-based map's cache
// misses and modulo showed in profiles. Values are reached by pointer; erasing leaves a
// tombstone, and inserting may move everything (pointers do not outlive the next insert).
template <class K, class V, class H>
class FlatMap {
public:
    V* find(const K& k) {
        Slot* s = slot_of(k);
        return s != nullptr ? &s->value : nullptr;
    }
    void assign(const K& k, const V& v) {
        if (V* at = find(k)) {
            *at = v;
            return;
        }
        if ((used_ + 1) * 4 > slots_.size() * 3) rebuild(count_ * 2 + 1 > slots_.size() / 2 ? slots_.size() * 2 : slots_.size());
        const std::size_t mask = slots_.size() - 1;
        std::size_t i = H{}(k) & mask;
        while (slots_[i].state == kFull) i = (i + 1) & mask;
        if (slots_[i].state == kEmpty) ++used_;
        slots_[i] = Slot{k, v, kFull};
        ++count_;
    }
    bool erase(const K& k) {
        Slot* s = slot_of(k);
        if (s == nullptr) return false;
        s->state = kTomb;
        --count_;
        return true;
    }
    template <class F>
    void for_each(F f) const {
        for (const Slot& s : slots_) {
            if (s.state == kFull) f(s.key, s.value);
        }
    }
    std::size_t size() const { return count_; }

private:
    static constexpr uint8_t kEmpty = 0, kFull = 1, kTomb = 2;
    struct Slot {
        K key{};
        V value{};
        uint8_t state = kEmpty;
    };
    Slot* slot_of(const K& k) {
        if (slots_.empty()) return nullptr;
        const std::size_t mask = slots_.size() - 1;
        for (std::size_t i = H{}(k) & mask;; i = (i + 1) & mask) {  // (a quarter at least is empty)
            Slot& s = slots_[i];
            if (s.state == kEmpty) return nullptr;
            if (s.state == kFull && s.key == k) return &s;
        }
    }
    void rebuild(std::size_t size) {
        std::vector<Slot> old = std::move(slots_);
        slots_.assign(std::max<std::size_t>(size, 64), Slot{});
        used_ = count_ = 0;
        for (const Slot& s : old) {
            if (s.state == kFull) assign(s.key, s.value);
        }
    }
    std::vector<Slot> slots_;
    std::size_t used_ = 0, count_ = 0;  // full and tombstones; full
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
        // The pixel shader's second source (its MRT 1 export; TranslateOptions::dual_source).
        case 15: return VK_BLEND_FACTOR_SRC1_COLOR;
        case 16: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
        case 17: return VK_BLEND_FACTOR_SRC1_ALPHA;
        case 18: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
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
        case kPrimRectList: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;  // through the rectangle geometry shader
        case kPrimPatch: return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;        // tessellated draws only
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
        case 6: return pick(x, x, x, x, x, VK_FORMAT_B10G11R11_UFLOAT_PACK32);  // 10_11_11 float (see texture_format)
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


// PS4RL_TRACE_WRITERS=<hex address>: each distinct program writing the image at that address
// (as a draw's target or a compute shader's IMAGE_STORE), said once. <first>..<end> watches an
// address range instead, buffer stores and command-processor writes into it included.
void trace_writer(uint64_t address, const char* how, uint64_t a, uint64_t b, uint64_t bytes = 1) {
    static const std::pair<uint64_t, uint64_t> watched = [] {  // [first, second)
        const char* v = std::getenv("PS4RL_TRACE_WRITERS");
        if (v == nullptr) return std::pair<uint64_t, uint64_t>{0, 0};
        char* end = nullptr;
        const uint64_t lo = std::strtoull(v, &end, 16);
        const uint64_t hi = end != nullptr && end[0] == '.' && end[1] == '.' ? std::strtoull(end + 2, nullptr, 16) : lo + 1;
        return std::pair<uint64_t, uint64_t>{lo, hi};
    }();
    if (watched.second == 0 || address >= watched.second || address + bytes <= watched.first) return;
    static auto& seen = *new std::set<std::tuple<uint64_t, uint64_t, uint64_t>>();
    if (seen.size() >= 256 || !seen.insert({address, a, b}).second) return;
    std::fprintf(stderr, "[ps4] GPU: 0x%llx written by %s %016llx %016llx\n", static_cast<unsigned long long>(address), how,
                 static_cast<unsigned long long>(a), static_cast<unsigned long long>(b));
}

// PS4RL_TRACE_READERS=<hex address>: each program that samples or loads the image there, with
// the T#'s data and number formats (the readers' side of PS4RL_TRACE_WRITERS).
void trace_reader(uint64_t address, uint64_t program, uint32_t word1) {
    static const uint64_t watched = [] {
        const char* v = std::getenv("PS4RL_TRACE_READERS");
        return v != nullptr ? std::strtoull(v, nullptr, 16) : 0ull;
    }();
    if (watched == 0 || address != watched) return;
    static auto& seen = *new std::set<std::pair<uint64_t, uint32_t>>();
    if (!seen.insert({program, word1 >> 20}).second) return;
    std::fprintf(stderr, "[ps4] GPU: 0x%llx read by %016llx as data format %u, number format %u\n", static_cast<unsigned long long>(address),
                 static_cast<unsigned long long>(program), (word1 >> 20) & 0x3Fu, (word1 >> 26) & 0xFu);
}

// PS4RL_TRACE_TEXTURES=<n>: the first n image bindings and render targets, for diagnosis.
long& trace_textures_budget() {
    static long budget = [] {
        const char* v = std::getenv("PS4RL_TRACE_TEXTURES");
        return v != nullptr ? std::strtol(v, nullptr, 10) : 0L;
    }();
    return budget;
}
bool trace_textures_on() { return trace_textures_budget() > 0; }

// PS4RL_TRACE_HTILE=<n>: the first n fills and depth draws that HTILE fast clears look at.
bool trace_htile() {
    static std::atomic<long> budget = [] {
        const char* v = std::getenv("PS4RL_TRACE_HTILE");
        return v != nullptr ? std::strtol(v, nullptr, 10) : 0L;
    }();
    return budget.load(std::memory_order_relaxed) > 0 && budget.fetch_sub(1, std::memory_order_relaxed) > 0;
}
bool trace_textures() { return trace_textures_budget() > 0 && trace_textures_budget()-- > 0; }

// PS4RL_TRACE_PROGRAM=<hash>[,<hash>...]: those programs' image bindings (each binding, address
// and outcome once) and buffers.
bool traced_program(uint64_t program) {
    static const std::set<uint64_t> watched = [] {
        std::set<uint64_t> out;
        if (const char* v = std::getenv("PS4RL_TRACE_PROGRAM")) {
            for (const char* at = v; *at != '\0';) {
                char* end = nullptr;
                const uint64_t h = std::strtoull(at, &end, 16);
                if (end == at) break;
                out.insert(h);
                at = *end == ',' ? end + 1 : end;
            }
        }
        return out;
    }();
    return !watched.empty() && watched.count(program) != 0;
}
// (While a frame is traced, PS4RL_TRACE_FRAME, every draw of those programs is listed - what one
// draw among many of a frame was given - and not only the first with each address.)
bool g_trace_program_every = false;
bool trace_program(uint64_t program, std::size_t binding, uint64_t base, const std::string& outcome) {
    if (g_trace_program_every) return true;
    static auto& seen = *new std::set<std::tuple<uint64_t, std::size_t, uint64_t, std::string>>();
    return seen.size() < 1024 && seen.insert({program, binding, base, outcome}).second;
}

// PS4RL_DUMP_TEXTURES=<dir>: the raw memory of the first 64 distinct non-linear textures (and
// of every texture of a traced program, PS4RL_TRACE_PROGRAM), as
// tex_<base>_<w>x<h>_f<data format>_t<tiling index>_p<pitch>.bin (twice the linear size, for
// padding), to study the PS4's tiling configuration offline.
void dump_texture(uint64_t base, uint32_t w1, uint32_t w2, uint32_t w3, uint32_t w4, bool always = false) {
    static const char* dir = std::getenv("PS4RL_DUMP_TEXTURES");
    if (dir == nullptr || *dir == '\0') return;
    static auto& done = *new std::set<uint64_t>();
    if ((!always && done.size() >= 64) || !done.insert(base).second) return;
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
    return s.kind == gcn::DwordSource::Kind::UserData ? st.draw.user_data[s.index & 15]
           : s.kind == gcn::DwordSource::Kind::Constant ? s.index
                                                        : st.words.at(s.index);
}

}  // namespace

struct Renderer::Impl {
    vk::Device& d;
    VkCommandPool pool = VK_NULL_HANDLE;
    // Submissions in flight: each slot has its own command buffer, fence and descriptor pool,
    // and notes the part of the shared ring its submission uses; a slot is waited for
    // when it comes round again, when a new submission needs those parts, or for read-back.
    struct Slot {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        // The descriptor sets its submission took: back to the renderer's stock (free_sets)
        // when the slot comes round, the submission being finished then.
        std::vector<std::pair<VkDescriptorSetLayout, VkDescriptorSet>> sets;
        bool pending = false;
        uint64_t epoch = 0;  // the submission it carries
        VkDeviceSize ring_begin = 0, ring_end = 0;    // its part of the upload ring
        VkQueryPool queries = VK_NULL_HANDLE;                   // PS4RL_GPU_PROFILE
        // Read-only buffer copies (see buffer_copy) are made by `prologue`, which runs before
        // `cmd` in the same submission.
        VkCommandBuffer prologue = VK_NULL_HANDLE;
        std::vector<std::pair<uint64_t, uint64_t>> profiled;    // (vs, ps) per timestamp pair
    };
    bool profiling = false;
    std::map<std::pair<uint64_t, uint64_t>, ProgramTime> profile;
    static constexpr uint32_t kProfiledDraws = 8192;  // per submission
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
    // Upload ring: host-visible, coherent, shared by the submissions in flight; this submission
    // uses [ring_base, ring_base + ring_used) of it.
    VkBuffer ring = VK_NULL_HANDLE;
    uint8_t* ring_ptr = nullptr;
    VkDeviceSize ring_base = 0;
    VkDeviceSize ring_used = 0;
    HashMap<std::pair<uint64_t, uint64_t>, VkDeviceSize> copies;  // (address, bytes) -> offset this submission
    // Descriptor sets are made once and used again: by layout, those no unfinished submission
    // uses. (Allocating one for every stage of every draw was a twentieth of recording; a
    // stock per slot kept filling its pool, each slot meeting other shaders each time round.)
    // They come from pools of kMaxSets, added as needed and never reset.
    HashMap<VkDescriptorSetLayout, std::vector<VkDescriptorSet>> free_sets;
    std::vector<VkDescriptorPool> set_pools;
    uint32_t sets_used = 0;
    uint32_t draws_unsubmitted = 0;  // draws recorded since the last submission
    std::map<uint64_t, Target> targets;
    HashMap<VkFormat, VkRenderPass> passes;
    HashMap<const gcn::Translation*, VkShaderModule> modules;
    // A stage's set layout, and what is known of its bindings.
    struct StageInfo {
        VkDescriptorSetLayout layout = VK_NULL_HANDLE;
        // Whether its constants and buffers are bound with dynamic offsets (a draw's stages,
        // while the device allows a pipeline that many): a remembered set (see Resolved) is
        // then bound again as it is, with the places in the upload ring of what is written
        // anew for every draw.
        bool dynamic = false;
        uint32_t offsets = 0;        // the dynamic offsets binding the set takes
        std::vector<uint16_t> slot;  // by binding index: which of them is its (they go in binding-number order)
        uint64_t copied_mask = 0;    // its buffers (bit = binding index) that are copied into the ring for every draw
    };
    HashMap<std::pair<const gcn::Translation*, uint32_t>, StageInfo> stage_infos;
    StageInfo* info_memo[2] = {nullptr, nullptr};  // the last two looked up: a draw's two stages
    const gcn::Translation* info_of[2] = {nullptr, nullptr};
    uint32_t info_set[2] = {0, 0};
    VkDescriptorSetLayout empty_layout = VK_NULL_HANDLE;
    HashMap<std::pair<const gcn::Translation*, const gcn::Translation*>, VkPipelineLayout> layouts;
    HashMap<PipelineKey, VkPipeline> pipelines;
    VkImage placeholder = VK_NULL_HANDLE;
    VkImageView placeholder_view = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkFramebuffer open_fb = VK_NULL_HANDLE;  // render pass open on this framebuffer
    uint32_t pass_width = 0, pass_height = 0;  // its render area
    HashMap<std::vector<uint32_t>, VkRenderPass> passes_by_key;
    HashMap<std::vector<uint64_t>, VkFramebuffer> framebuffers;  // views + size -> framebuffer
    std::map<uint64_t, Target> depth_targets;
    std::map<uint64_t, uint64_t> stencil_of;  // stencil base -> its depth target's address
    bool in_draw = false;      // a draw is allocating: the ring must not flush under it
    FastRecursiveMutex lock;   // queues on several threads share the renderer (ps4/fast_lock.h)
    bool dirty = false;        // work recorded or submitted since the last finish()
    // Guest memory imported into Vulkan (VK_EXT_external_memory_host), by start address: whole
    // host allocations up to 1 GiB, larger ones in 256 MiB windows.
    struct Import {
        uint64_t end;
        VkBuffer buffer;
        VkDeviceMemory memory;
    };
    std::map<uint64_t, Import> imports;
    std::vector<std::pair<uint64_t, uint64_t>> failed_imports;  // ranges that could not be imported
    std::vector<std::pair<uint64_t, uint64_t>> allocations;     // host allocations found (VirtualQuery is slow)
    std::map<std::string, uint64_t> copy_reasons;               // why buffers were copied
    std::map<std::string, uint64_t> standin_reasons;            // why images bound a stand-in
    // Bindings a draw is made with although they make no sense the way its shader uses them:
    // signs of a shader translated wrongly rather than of a title's mistake. (The test title's
    // motion blur gathered its velocities "with a depth compare" - an opcode misread - and
    // nothing said so: a compare against a colour target is drawn with, its result undefined.)
    // Counted by kind and program for the statistics.
    HashMap<uint64_t, std::pair<std::string, uint64_t>> audits;
    void audit(const char* what, uint64_t program) {
        const uint64_t key = hash_mix(program, reinterpret_cast<uintptr_t>(what));
        auto it = audits.find(key);
        if (it == audits.end()) {
            if (audits.size() >= 256) return;
            char name[160];
            std::snprintf(name, sizeof name, "%s (program %016llx)", what, static_cast<unsigned long long>(program));
            it = audits.emplace(key, std::make_pair(std::string(name), uint64_t{0})).first;
        }
        ++it->second.second;
    }
    HashMap<const gcn::Translation*, VkPipelineLayout> compute_layouts;
    HashMap<const gcn::Translation*, VkPipeline> compute_pipelines;
    struct Span {
        VkBuffer buffer;
        VkDeviceSize offset;
    };
    RendererStats stats;
    std::set<std::string> reasons, dispatch_reasons;  // said once each (64 at most)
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
        uint64_t sampled = 0;      // submission the fingerprint was last compared in
        uint8_t named_levels = 1, first_level = 0;  // its descriptor's LAST_LEVEL + 1 - BASE_LEVEL, BASE_LEVEL (statistics)
        uint64_t source_bytes = 0;
        // A layout not read yet: whether its memory is one element repeated (then it is that
        // element in any layout), as of submission `checked`.
        bool uniform = false;
        uint64_t checked = ~0ull;
    };
    // Objects the GPU may still use: destroyed once the submission they were last recorded in
    // has finished (submissions finish in order).
    struct Retired {
        uint64_t epoch;
        VkImage image;
        VkImageView view;
        VkDeviceMemory memory;
        VkFramebuffer framebuffer;
        VkImageView view2;
    };
    std::vector<Retired> retired;
    std::map<uint32_t, VkImageView> placeholders;            // view kind, component, depth
    HashMap<std::array<uint32_t, 5>, VkSampler> samplers;   // S# fields, compare
    uint64_t finished = 0;          // submissions below this one have finished
    VkDeviceSize texture_budget = 0;  // device memory textures may hold
    uint32_t allocation_budget = 0;   // memory allocations images may hold
    HashMap<std::tuple<uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>, Texture> textures;  // base, w, h, format, pitch, tile
    uint64_t epoch = 0;  // submissions flushed

    struct TexFormat {
        VkFormat format;
        uint32_t element_bytes;  // per element: a texel, or a 4x4 block
        uint32_t block;          // 1, or 4 for block-compressed formats
    };

    // T# data format [57:52] and number format [61:58] (ISA table 8.13) as a Vulkan format.
    TexFormat texture_format(uint32_t dfmt, uint32_t nfmt) const {
        // Number formats 10 / 11 (UBNORM, UBNORM_NZ) read as unorm, 12 (UBINT) as uint.
        const bool srgb = nfmt == 9, snorm = nfmt == 1, flt = nfmt == 7, uint_ = nfmt == 4 || nfmt == 12, sint = nfmt == 5;
        const bool unorm = nfmt == 0 || nfmt == 10 || nfmt == 11;
        auto pick = [&](VkFormat un, VkFormat sn, VkFormat fl, VkFormat ui, VkFormat si, VkFormat sr) {
            const VkFormat f = srgb ? sr : snorm ? sn : flt ? fl : uint_ ? ui : sint ? si : unorm ? un : VK_FORMAT_UNDEFINED;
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
            // 10_11_11 float: X in the low 11 bits, Y the next 11, Z the top 10 (unsigned small
            // floats) - Vulkan's B10G11R11_UFLOAT (named high to low). Bloodborne's HDR scene.
            case 6: return {pick(none, none, VK_FORMAT_B10G11R11_UFLOAT_PACK32, none, none, none), 4, 1};
            // 2_10_10_10: X in the low 10 bits (as the colour target of this format).
            case 9: return {pick(VK_FORMAT_A2B10G10R10_UNORM_PACK32, none, none, VK_FORMAT_A2B10G10R10_UINT_PACK32, none, none), 4, 1};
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

    // A texture from guest memory: each slice or face, slices one after another - level 0 of
    // them, and for 2D 1D-tiled textures every level (see `mips` below).
    // Tiling index 8 is linear (rows of `pitch` elements); 13 is 1D thin (docs/gpu/tiling.md
    // section 9.1, untiled on the CPU). The other indices are layouts not read yet (macro-tiled:
    // the PS4's tile tables are unknown, the specification's 15.9); such a texture is rendered
    // when its memory is one element repeated - the same image in any layout (surfaces a title
    // samples without filling them: zeros) - and refused otherwise. `w` is the T#: width [77:64] + 1, height [91:78] + 1,
    // depth [140:128] + 1 (3D depth, or array slices), pitch [154:141] + 1, data format
    // [57:52], number format [61:58], tiling index [116:120].
    bool texture_volatile = false;  // texture() copied the texel on the GPU: not to be remembered
    VkImageView texture(uint64_t base, const uint32_t w[8], gcn::ImageView vt) {
        texture_volatile = false;
        const uint32_t width = (w[2] & 0x3FFFu) + 1, pitch = ((w[4] >> 13) & 0x3FFFu) + 1;
        const uint32_t dfmt = (w[1] >> 20) & 0x3Fu, nfmt = (w[1] >> 26) & 0xFu, tile = (w[3] >> 20) & 0x1Fu;
        const uint32_t depth_field = (w[4] & 0x1FFFu) + 1;
        const bool known = tile == 8 || tile == 13;
        const TexFormat tf = texture_format(dfmt, nfmt);
        if (pitch < width) throw std::runtime_error("texture pitch below its width");
        const bool one_d = vt == gcn::ImageView::D1 || vt == gcn::ImageView::D1Array;
        const uint32_t height = one_d ? 1 : ((w[2] >> 14) & 0x3FFFu) + 1;
        uint32_t layers = 1, depth = 1;
        switch (vt) {
            case gcn::ImageView::D3: depth = depth_field; break;
            case gcn::ImageView::Cube: layers = 6; break;
            case gcn::ImageView::D1Array:
            case gcn::ImageView::D2Array: layers = depth_field; break;
            default: break;
        }
        if (layers > 2048 || depth > 2048) throw std::runtime_error("texture with more than 2048 slices");
        const uint32_t slices = std::max(layers, depth);
        // Mip levels: a 2D 1D-tiled texture whose sides are powers of two gets the levels its
        // T# names (BASE_LEVEL [111:108] 0 to LAST_LEVEL [115:112]), placed as
        // gcn::tiling::mip_chain_1d says. Other kinds (arrays, cubes, other sides) keep level 0
        // only: where their levels lie is not known yet.
        const uint32_t base_level = (w[3] >> 12) & 0xFu, last_level = (w[3] >> 16) & 0xFu;
        uint32_t mips = 1;
        if (tile == 13 && vt == gcn::ImageView::D2 && base_level == 0 && last_level > 0 && (width & (width - 1)) == 0 &&
            (height & (height - 1)) == 0) {
            uint32_t full = 1;
            while ((std::max(width, height) >> full) != 0) ++full;
            mips = std::min(last_level + 1, full);
        }
        auto& t = textures[{base, width, height, static_cast<uint32_t>(tf.format), pitch,
                            tile | (static_cast<uint32_t>(vt) << 8) | (slices << 12) | (mips << 24)}];
        t.used = epoch;  // (before evicting: the new entry stays)
        t.named_levels = static_cast<uint8_t>(last_level >= base_level ? last_level - base_level + 1 : 1);
        t.first_level = static_cast<uint8_t>(base_level);
        // Elements: texels, or 4x4 blocks.
        const uint32_t ew = (width + tf.block - 1) / tf.block, eh = (height + tf.block - 1) / tf.block;
        const uint32_t ep = (pitch + tf.block - 1) / tf.block;
        if (!known) {
            // Looked at once per submission: the whole surface when the sample of its memory
            // changed. The surface is taken as rows of the pitch, padded to 256 rows a slice
            // (no macro tile is taller); memory past it that differs only refuses the texture.
            if (t.checked != epoch) {
                t.checked = epoch;
                const uint64_t bytes = uint64_t{ep} * ((eh + 255) & ~255u) * tf.element_bytes * slices;
                const bool readable = guest_readable(base, bytes);
                const uint64_t print = readable ? fingerprint(base, bytes) : 0;
                if (!readable || bytes != t.source_bytes || print != t.fingerprint) {
                    t.uniform = readable && gcn::tiling::uniform(reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(base)), bytes, tf.element_bytes);
                    t.source_bytes = bytes;
                    t.fingerprint = print;
                    t.epoch = ~0ull;  // read again
                }
            }
            if (!t.uniform) throw std::runtime_error("tiling index " + std::to_string(tile) + " (not a target drawn here)");
        }
        // A 1D BC1, BC4 or BC5 texture (the test title's 256 x 1 ramps): no GPU has
        // block-compressed 1D images, so its one row of texels is decoded here (ps4/gnm_bc1.h)
        // into an image of the uncompressed format with the same channels.
        VkFormat decoded_format = VK_FORMAT_UNDEFINED;
        uint32_t decoded_texel = 0;  // bytes
        if (one_d) {
            switch (tf.format) {
                case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: decoded_format = VK_FORMAT_R8G8B8A8_UNORM; decoded_texel = 4; break;
                case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: decoded_format = VK_FORMAT_R8G8B8A8_SRGB; decoded_texel = 4; break;
                case VK_FORMAT_BC4_UNORM_BLOCK: decoded_format = VK_FORMAT_R8_UNORM; decoded_texel = 1; break;
                case VK_FORMAT_BC4_SNORM_BLOCK: decoded_format = VK_FORMAT_R8_SNORM; decoded_texel = 1; break;
                case VK_FORMAT_BC5_UNORM_BLOCK: decoded_format = VK_FORMAT_R8G8_UNORM; decoded_texel = 2; break;
                case VK_FORMAT_BC5_SNORM_BLOCK: decoded_format = VK_FORMAT_R8G8_SNORM; decoded_texel = 2; break;
                default: break;
            }
        }
        const bool decoded_1d = decoded_format != VK_FORMAT_UNDEFINED;
        if (t.image == VK_NULL_HANDLE) {
            evict_textures();
            const VkFormat image_format = decoded_1d ? decoded_format : tf.format;
            t.image = make_image_ex(image_format, width, height, depth, layers, vt, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                    VK_IMAGE_ASPECT_COLOR_BIT, &t.view, &t.memory, &t.bytes, mips);
            end_pass();
            to_general(t.image, nullptr);  // the upload below fills it (compressed images cannot be cleared)
        }
        const bool linear = tile == 8;
        // A one-texel texture in memory the GPU writes (Bloodborne's exposure, which a compute
        // pass stores every frame): copied from that memory on the GPU timeline at each draw, so
        // it holds what the GPU wrote before the draw - not the CPU's view at recording. (One
        // texel sits at the surface's start whatever the tiling; larger ones would need it
        // undone.)
        if (width == 1 && height == 1 && slices == 1 && mips == 1 && tf.block == 1 && !decoded_1d && tf.element_bytes >= 4 &&
            base % tf.element_bytes == 0 && (gpu_written.get(base >> kPageShift) != 0 || shadow_of(base, tf.element_bytes, false) != nullptr)) {
            uint64_t bytes = tf.element_bytes;
            Span span = guest_span(base, &bytes);
            if (Span sh; span.buffer != ring && shadow_span(base, tf.element_bytes, false, &sh)) span = sh;
            if (span.buffer != ring && bytes >= tf.element_bytes && span.offset % tf.element_bytes == 0) {
                end_pass();
                barrier();
                VkBufferImageCopy copy{};
                copy.bufferOffset = span.offset;
                copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                copy.imageExtent = {1, 1, 1};
                d.vkCmdCopyBufferToImage(cmd, span.buffer, t.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
                barrier();
                t.epoch = ~0ull;  // (again at the next draw)
                texture_volatile = true;
                ++stats.gpu_texels;
                return t.view;
            }
        }
        if (t.epoch == epoch) return t.view;
        // PS4RL_DUMP_TEXTURES_ALL=1 (with PS4RL_DUMP_TEXTURES): the textures that are rendered
        // as well, those of 256 texels and more with a mip chain (to study where levels lie).
        static const bool dump_all = std::getenv("PS4RL_DUMP_TEXTURES_ALL") != nullptr;
        if (dump_all && t.epoch == ~0ull && width >= 256 && ((w[3] >> 16) & 0xFu) != 0) dump_texture(base, w[1], w[2], w[3], w[4]);
        if (!known && t.epoch != ~0ull) {  // (checked above)
            t.epoch = epoch;
            return t.view;
        }
        if (known && !linear && t.epoch != ~0ull) {
            // Tiled textures are kept, but a title may stream another texture of the same
            // shape into the same memory: a sample of the memory tells (writes that miss every
            // sampled byte are not seen).
            // (The sample is 64 reads spread over the texture - cache misses - and a frame is
            // many submissions: a texture is sampled again after kTextureCheckEvery of them,
            // a frame or two.)
            if (epoch - t.sampled < kTextureCheckEvery) {
                t.epoch = epoch;
                return t.view;
            }
            t.sampled = epoch;
            if (fingerprint(base, t.source_bytes) == t.fingerprint) {
                t.epoch = epoch;
                return t.view;
            }
            ++stats.reloaded_textures;
        }
        if (mips > 1) {  // every level, each a 1D-tiled surface of its own
            const auto chain = gcn::tiling::mip_chain_1d(width, height, pitch, tf.block, tf.element_bytes, mips);
            const uint64_t bytes = chain.back().offset + uint64_t{chain.back().pitch} * chain.back().rows * tf.element_bytes;
            if (!guest_readable(base, bytes)) throw std::runtime_error("texture memory is not readable");
            t.source_bytes = bytes;
            t.fingerprint = fingerprint(base, bytes);
            t.sampled = epoch;
            uint64_t ring_bytes = 0;
            for (const auto& level : chain) ring_bytes += uint64_t{level.width} * level.height * tf.element_bytes;
            const VkDeviceSize start = alloc(ring_bytes);
            std::vector<VkBufferImageCopy> copies(mips);
            std::vector<uint8_t> rows;
            VkDeviceSize to = start;
            for (uint32_t l = 0; l < mips; ++l) {
                const auto& level = chain[l];
                gcn::tiling::Params p;
                p.array_mode = 2;  // 1D_TILED_THIN1
                p.micro = gcn::tiling::Micro::Thin;
                p.element_bytes = tf.element_bytes;
                p.pitch = level.pitch;
                p.height = level.rows;
                const uint64_t source = uint64_t{level.pitch} * level.rows * tf.element_bytes;
                const uint64_t out = uint64_t{level.width} * level.height * tf.element_bytes;
                gcn::tiling::detile(p, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(base + level.offset)), source, level.width,
                                    level.height, rows);
                std::memcpy(ring_ptr + to, rows.data(), std::min<std::size_t>(rows.size(), out));
                VkBufferImageCopy& copy = copies[l];
                copy = {};
                copy.bufferOffset = to;
                copy.bufferRowLength = level.width * tf.block;  // in texels: whole blocks
                copy.bufferImageHeight = level.height * tf.block;
                copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1};
                copy.imageExtent = {std::max(1u, width >> l), std::max(1u, height >> l), 1};
                to += out;
            }
            end_pass();  // copies run outside render passes
            barrier();
            d.vkCmdCopyBufferToImage(cmd, ring, t.image, VK_IMAGE_LAYOUT_GENERAL, mips, copies.data());
            t.epoch = epoch;
            return t.view;
        }
        VkDeviceSize at;
        uint64_t slice_bytes;  // in the ring
        uint32_t row_elements;
        if (!known) {  // one slice of the repeated element, copied to every slice
            slice_bytes = uint64_t{ew} * eh * tf.element_bytes;
            at = alloc(slice_bytes);
            const auto* element = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(base));
            for (uint64_t k = 0; k < slice_bytes; k += tf.element_bytes) std::memcpy(ring_ptr + at + k, element, tf.element_bytes);
            row_elements = ew;
        } else if (linear) {
            slice_bytes = uint64_t{ep} * eh * tf.element_bytes;
            at = upload_guest(base, slice_bytes * slices);
            row_elements = ep;
        } else {
            gcn::tiling::Params p;
            p.array_mode = 2;  // 1D_TILED_THIN1
            p.micro = gcn::tiling::Micro::Thin;
            p.element_bytes = tf.element_bytes;
            p.pitch = (ep + 7) & ~7u;
            p.height = (eh + 7) & ~7u;
            const uint64_t source_slice = gcn::tiling::surface_bytes(p);
            const uint64_t bytes = source_slice * slices;
            if (!guest_readable(base, bytes)) throw std::runtime_error("texture memory is not readable");
            t.source_bytes = bytes;
            t.fingerprint = fingerprint(base, bytes);
            t.sampled = epoch;
            slice_bytes = uint64_t{ew} * eh * tf.element_bytes;
            at = alloc(slice_bytes * slices);
            std::vector<uint8_t> rows;
            for (uint32_t i = 0; i < slices; ++i) {
                gcn::tiling::detile(p, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(base + i * source_slice)), source_slice,
                                    ew, eh, rows);
                std::memcpy(ring_ptr + at + i * slice_bytes, rows.data(), std::min<std::size_t>(rows.size(), slice_bytes));
            }
            row_elements = ew;
        }
        uint32_t row_texels = row_elements * tf.block;
        if (decoded_1d) {
            // Each slice's blocks (one row of them) to `width` RGBA8 texels: their first rows.
            const uint64_t texel_bytes = uint64_t{width} * decoded_texel;
            const VkDeviceSize out = alloc(texel_bytes * slices);
            const bool is_signed = decoded_format == VK_FORMAT_R8_SNORM || decoded_format == VK_FORMAT_R8G8_SNORM;
            for (uint32_t i = 0; i < slices; ++i) {
                const uint8_t* blocks = ring_ptr + at + (known ? i * slice_bytes : 0);
                uint8_t* texels = ring_ptr + out + i * texel_bytes;
                for (uint32_t x = 0; x < width; x += 4) {
                    const uint8_t* block = blocks + uint64_t{x / 4} * tf.element_bytes;
                    uint8_t four[16];
                    if (decoded_texel == 4) {
                        bc1_decode_row(block, 0, four);
                    } else if (decoded_texel == 1) {
                        bc4_decode_row(block, 0, is_signed, four);
                    } else {  // BC5: red's block, then green's
                        uint8_t red[4], green[4];
                        bc4_decode_row(block, 0, is_signed, red);
                        bc4_decode_row(block + 8, 0, is_signed, green);
                        for (int k = 0; k < 4; ++k) {
                            four[2 * k] = red[k];
                            four[2 * k + 1] = green[k];
                        }
                    }
                    const uint64_t at_texel = uint64_t{x} * decoded_texel;
                    std::memcpy(texels + at_texel, four, std::min<uint64_t>(uint64_t{4} * decoded_texel, texel_bytes - at_texel));
                }
            }
            at = out;
            slice_bytes = texel_bytes;
            row_texels = width;
        }
        end_pass();  // copies run outside render passes
        barrier();
        std::vector<VkBufferImageCopy> copies(slices);
        for (uint32_t i = 0; i < slices; ++i) {
            VkBufferImageCopy& copy = copies[i];
            copy = {};
            copy.bufferOffset = at + (known || decoded_1d ? i * slice_bytes : 0);
            copy.bufferRowLength = row_texels;  // in texels
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, layers > 1 ? i : 0, 1};
            copy.imageOffset = {0, 0, depth > 1 ? static_cast<int32_t>(i) : 0};
            copy.imageExtent = {width, height, 1};
        }
        d.vkCmdCopyBufferToImage(cmd, ring, t.image, VK_IMAGE_LAYOUT_GENERAL, slices, copies.data());
        t.epoch = epoch;
        return t.view;
    }

    // A colour target's image, cleared: sampled, copied, and drawn or stored to as the format
    // allows (compute shaders write targets with IMAGE_STORE; draws render what they stored).
    void make_colour_image(Target& t) {
        VkFormatProperties fp;
        d.vkGetPhysicalDeviceFormatProperties(d.gpu, t.format, &fp);
        t.storage = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
        VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (t.storage) usage |= VK_IMAGE_USAGE_STORAGE_BIT;
        t.image = make_image(t.format, t.width, t.height, usage, &t.view, &t.memory, &t.bytes);
        end_pass();
        to_general(t.image, VkClearColorValue{{0, 0, 0, 0}});
    }

    // The same target with another extent: a new image holding what the old one did where they
    // overlap.
    void reshape(Target& t, uint32_t width, uint32_t height) {
        Target n;
        n.format = t.format;
        n.width = width;
        n.height = height;
        n.pitch = t.pitch;
        n.rows = t.rows;
        n.depth = t.depth;
        n.stencil = t.stencil;
        n.version = t.version + 1;
        if (t.depth) make_depth_image(n);
        else make_colour_image(n);
        end_pass();
        barrier();
        const VkImageAspectFlags aspects = !t.depth ? VK_IMAGE_ASPECT_COLOR_BIT
                                                    : VK_IMAGE_ASPECT_DEPTH_BIT | (t.stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
        VkImageCopy region{};
        region.srcSubresource = region.dstSubresource = {aspects, 0, 0, 1};
        region.extent = {std::min(width, t.width), std::min(height, t.height), 1};
        d.vkCmdCopyImage(cmd, t.image, VK_IMAGE_LAYOUT_GENERAL, n.image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
        barrier();
        retire_target(t);
        t = n;
    }

    // A texture descriptor's view of a target: `width` x `height` texels in rows of `pitch` (0:
    // not said). Draws address the padded surface (a 1920 x 1080 image is 1920 x 1088, or 2048 x
    // 1152, in memory); shaders sample and store through the descriptor's extent, which is what
    // normalized coordinates span. So the image takes the descriptor's extent, its contents
    // kept - when the difference is padding: a much smaller descriptor is a corner of the surface
    // and leaves it alone. It only grows after that (descriptors that disagree share the larger).
    void fit(Target& t, uint32_t width, uint32_t height, uint32_t pitch) {
        if (t.pitch == 0 || t.rows == 0 || (pitch != 0 && pitch != t.pitch)) return;
        if (width > t.pitch || height > t.rows || t.pitch - width >= 256 || t.rows - height >= 128) return;
        const uint32_t w = t.fitted ? std::max(t.width, width) : width, h = t.fitted ? std::max(t.height, height) : height;
        if (w != t.width || h != t.height) reshape(t, w, h);
        t.fitted = true;
    }

    // An image a shader writes (IMAGE_STORE): GPU-resident like render targets, keyed by the T#
    // base address in the same map, so later draws sample what was written. 2D only so far;
    // otherwise (or when the format cannot be stored to) a 1x1 stand-in takes the writes.
    // 1D images a shader writes (IMAGE_STORE through a T# of type 8 or 12: Bloodborne's colour
    // curve, 1025 floats a compute pass fills and the final pass samples). GPU-resident, by T#
    // base address; draws sampling that address as a 1D texture get the same image.
    struct Image1D {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize bytes = 0;
        VkImageView view = VK_NULL_HANDLE, array_view = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        uint32_t width = 0, layers = 1;
        // Views of a slice range other than "all slices" / "slice 0": a T# whose BASE_ARRAY /
        // LAST_ARRAY (word 5) pick a few slices, as Bloodborne writes its curve one colour
        // slice per dispatch (slice coordinate 0, BASE_ARRAY 0/1/2). Key: base | last << 16.
        std::map<uint32_t, VkImageView> ranges;
    };
    std::map<uint64_t, Image1D> images_1d;
    void retire_1d(Image1D& i) {
        retire(i.image, i.view, i.memory, i.bytes, i.array_view);
        for (const auto& [key, view] : i.ranges) retired.push_back({epoch, VK_NULL_HANDLE, view, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE});
        i.ranges.clear();
    }
    // The view of `i` a T# (words w) of type vt reads or writes: its BASE_ARRAY..LAST_ARRAY
    // slices (a 1D view of BASE_ARRAY for type 8).
    VkImageView view_1d(Image1D& i, gcn::ImageView vt, const uint32_t w[8]) {
        if (vt != gcn::ImageView::D1 && vt != gcn::ImageView::D1Array) return VK_NULL_HANDLE;
        const uint32_t first = std::min(w[5] & 0x1FFFu, i.layers - 1);
        const uint32_t last = vt == gcn::ImageView::D1 ? first : std::clamp((w[5] >> 13) & 0x1FFFu, first, i.layers - 1);
        if (first == 0 && vt == gcn::ImageView::D1) return i.view;
        if (first == 0 && last == i.layers - 1) return i.array_view;
        auto& view = i.ranges[first | last << 16 | (vt == gcn::ImageView::D1 ? 0x80000000u : 0u)];
        if (view == VK_NULL_HANDLE) {
            VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vci.image = i.image;
            vci.viewType = vt == gcn::ImageView::D1 ? VK_IMAGE_VIEW_TYPE_1D : VK_IMAGE_VIEW_TYPE_1D_ARRAY;
            vci.format = i.format;
            vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, first, last - first + 1};
            vk::check(d.vkCreateImageView(d.device, &vci, nullptr, &view), "vkCreateImageView");
        }
        return view;
    }
    VkImageView storage_view_1d(uint64_t base, const uint32_t w[8], gcn::ImageView vt, gcn::ImageComponent comp) {
        const uint32_t width = (w[2] & 0x3FFFu) + 1;
        // T# word 4 DEPTH: the last slice of the array; word 5 LAST_ARRAY: the last slice this
        // T# sees (a view of some slices may say less in DEPTH).
        const uint32_t layers = vt == gcn::ImageView::D1Array ? std::max(w[4] & 0x1FFFu, (w[5] >> 13) & 0x1FFFu) + 1 : 1;
        const TexFormat tf = texture_format((w[1] >> 20) & 0x3Fu, (w[1] >> 26) & 0xFu);
        if (tf.block != 1) throw std::runtime_error("stores to compressed images");
        VkFormatProperties fp;
        d.vkGetPhysicalDeviceFormatProperties(d.gpu, tf.format, &fp);
        if ((fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) == 0) {
            throw std::runtime_error("format " + std::to_string(tf.format) + " cannot be a storage image");
        }
        if (component_of(tf.format) != comp) throw std::runtime_error("storage image component type differs from its format");
        auto it = images_1d.find(base);
        if (it != images_1d.end() && (it->second.format != tf.format || it->second.width != width || it->second.layers < layers)) {
            retire_1d(it->second);
            images_1d.erase(it);
            it = images_1d.end();
        }
        if (it == images_1d.end()) {
            Image1D i;
            i.format = tf.format;
            i.width = width;
            i.layers = layers;
            i.image = make_image_ex(tf.format, width, 1, 1, layers, gcn::ImageView::D1Array,
                                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                    VK_IMAGE_ASPECT_COLOR_BIT, &i.array_view, &i.memory, &i.bytes);
            VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vci.image = i.image;
            vci.viewType = VK_IMAGE_VIEW_TYPE_1D;  // (slice 0)
            vci.format = tf.format;
            vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vk::check(d.vkCreateImageView(d.device, &vci, nullptr, &i.view), "vkCreateImageView");
            end_pass();
            to_general(i.image, nullptr);
            barrier();
            it = images_1d.emplace(base, i).first;
        }
        return view_1d(it->second, vt, w);
    }

    // 3D and 2D-array images a shader writes (IMAGE_STORE and image atomics through a T# of type
    // 10 or 13: God of War's light grid, binned by compute passes and read by the lighting).
    // GPU-resident, by T# base address, like the 1D ones; new ones start as zeros. Only what
    // shaders write is in them: such an image filled by the CPU or by DMA is not seen yet.
    struct ImageVolume {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize bytes = 0;
        VkImageView view = VK_NULL_HANDLE;  // the whole image
        VkFormat format = VK_FORMAT_UNDEFINED;
        gcn::ImageView kind = gcn::ImageView::D3;  // D3 or D2Array
        uint32_t width = 0, height = 0, depth = 1, layers = 1;
        std::map<uint32_t, VkImageView> ranges;  // 2D arrays: views of slices first..last (first | last << 16)
    };
    std::map<uint64_t, ImageVolume> volumes;
    void retire_volume(ImageVolume& i) {
        retire(i.image, i.view, i.memory, i.bytes, VK_NULL_HANDLE);
        for (const auto& [key, view] : i.ranges) retired.push_back({epoch, VK_NULL_HANDLE, view, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE});
        i.ranges.clear();
    }
    // The view of `i` a T# (words w) reads or writes: the whole 3D image, or a 2D array's
    // BASE_ARRAY..LAST_ARRAY slices.
    VkImageView view_volume(ImageVolume& i, const uint32_t w[8]) {
        if (i.kind == gcn::ImageView::D3) return i.view;
        const uint32_t first = std::min(w[5] & 0x1FFFu, i.layers - 1);
        const uint32_t last = std::clamp((w[5] >> 13) & 0x1FFFu, first, i.layers - 1);
        if (first == 0 && last == i.layers - 1) return i.view;
        auto& view = i.ranges[first | last << 16];
        if (view == VK_NULL_HANDLE) {
            VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vci.image = i.image;
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            vci.format = i.format;
            vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, first, last - first + 1};
            vk::check(d.vkCreateImageView(d.device, &vci, nullptr, &view), "vkCreateImageView");
        }
        return view;
    }
    VkImageView storage_view_volume(uint64_t base, const uint32_t w[8], gcn::ImageView vt, gcn::ImageComponent comp, bool atomic) {
        const uint32_t width = (w[2] & 0x3FFFu) + 1, height = ((w[2] >> 14) & 0x3FFFu) + 1;
        // T# word 4 DEPTH: a 3D image's depth - 1, an array's last slice; word 5 LAST_ARRAY: the
        // last slice this T# sees.
        const uint32_t depth = vt == gcn::ImageView::D3 ? (w[4] & 0x1FFFu) + 1 : 1;
        const uint32_t layers = vt == gcn::ImageView::D2Array ? std::max(w[4] & 0x1FFFu, (w[5] >> 13) & 0x1FFFu) + 1 : 1;
        const TexFormat tf = texture_format((w[1] >> 20) & 0x3Fu, (w[1] >> 26) & 0xFu);
        if (tf.block != 1) throw std::runtime_error("stores to compressed images");
        VkFormatProperties fp;
        d.vkGetPhysicalDeviceFormatProperties(d.gpu, tf.format, &fp);
        if ((fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) == 0) {
            throw std::runtime_error("format " + std::to_string(tf.format) + " cannot be a storage image");
        }
        if (component_of(tf.format) != comp) throw std::runtime_error("storage image component type differs from its format");
        if (atomic && tf.format != VK_FORMAT_R32_UINT && tf.format != VK_FORMAT_R32_SINT) {
            throw std::runtime_error("an image atomic on format " + std::to_string(tf.format));
        }
        auto it = volumes.find(base);
        if (it != volumes.end() && (it->second.format != tf.format || it->second.kind != vt || it->second.width != width ||
                                    it->second.height != height || it->second.depth != depth || it->second.layers < layers)) {
            retire_volume(it->second);
            volumes.erase(it);
            it = volumes.end();
            ++targets_version;  // (bindings resolved to the old image are no longer good)
        }
        if (it == volumes.end()) {
            ImageVolume i;
            i.format = tf.format;
            i.kind = vt;
            i.width = width;
            i.height = height;
            i.depth = depth;
            i.layers = layers;
            i.image = make_image_ex(tf.format, width, height, depth, layers, vt,
                                    VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                    VK_IMAGE_ASPECT_COLOR_BIT, &i.view, &i.memory, &i.bytes);
            end_pass();
            to_general(i.image, VkClearColorValue{});
            barrier();
            note_target_base(base);
            ++targets_version;  // (a texture bound from memory at this address is now this image)
            it = volumes.emplace(base, i).first;
        }
        return view_volume(it->second, w);
    }

    // `atomic`: the shader declares the image R32ui / R32i (image atomics need a known format),
    // so the view must be that, the stand-in included.
    VkImageView storage_view(const uint32_t w[8], gcn::ImageView vt, gcn::ImageComponent comp, bool atomic) {
        const uint64_t base = gcn::image_base(w[0], w[1]);
        const uint32_t width = (w[2] & 0x3FFFu) + 1, height = ((w[2] >> 14) & 0x3FFFu) + 1;
        try {
            if (vt == gcn::ImageView::D1 || vt == gcn::ImageView::D1Array) return storage_view_1d(base, w, vt, comp);
            if (vt == gcn::ImageView::D3 || vt == gcn::ImageView::D2Array) return storage_view_volume(base, w, vt, comp, atomic);
            if (vt != gcn::ImageView::D2) throw std::runtime_error("stores to cube images are not rendered yet");
            const TexFormat tf = texture_format((w[1] >> 20) & 0x3Fu, (w[1] >> 26) & 0xFu);
            if (tf.block != 1) throw std::runtime_error("stores to compressed images");
            VkFormatProperties fp;
            d.vkGetPhysicalDeviceFormatProperties(d.gpu, tf.format, &fp);
            if ((fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) == 0) {
                throw std::runtime_error("format " + std::to_string(tf.format) + " cannot be a storage image");
            }
            if (component_of(tf.format) != comp) throw std::runtime_error("storage image component type differs from its format");
            if (atomic && (tf.format != VK_FORMAT_R32_UINT && tf.format != VK_FORMAT_R32_SINT)) {
                throw std::runtime_error("an image atomic on format " + std::to_string(tf.format));
            }
            const uint32_t pitch = w[4] != 0 ? ((w[4] >> 13) & 0x3FFFu) + 1 : 0;  // (a 4-word descriptor has none)
            auto it = targets.find(base);
            if (it != targets.end() && it->second.format == tf.format) fit(it->second, width, height, pitch);
            // The target the draws render (its surface is at least this large) is the image.
            if (it != targets.end() && it->second.format == tf.format && it->second.width >= width && it->second.height >= height &&
                it->second.storage) {
                return it->second.view;
            }
            // Another shape there: set aside, as the draws do (park), and the image stored to
            // before taken back. (The test title uses one address as an 8-bit target, then
            // stores a 16-bit float image there, every frame: retired and made anew each time,
            // that was three full-size images and a copy a frame.)
            if (it != targets.end()) {
                park(base, it->second);
                targets.erase(it);
            }
            for (auto parked_at = parked.lower_bound(ParkKey{base, static_cast<int>(tf.format), 0, 0, false});
                 parked_at != parked.end() && std::get<0>(parked_at->first) == base && std::get<1>(parked_at->first) == static_cast<int>(tf.format);
                 ++parked_at) {
                const Target& c = parked_at->second.target;
                if (c.depth || !c.storage || c.width < width || c.height < height || (pitch != 0 && c.pitch != pitch)) continue;
                const Target back = c;
                parked.erase(parked_at);
                note_target_base(base);
                targets[base] = back;
                return targets[base].view;
            }
            Target t;
            t.format = tf.format;
            t.width = width;
            t.height = height;
            t.pitch = pitch != 0 ? pitch : width;  // (rows: when a draw addresses it)
            t.fitted = true;
            make_colour_image(t);
            barrier();
            note_target_base(base);
            targets[base] = t;
            return targets[base].view;
        } catch (const std::exception& e) {
            char where[64];
            std::snprintf(where, sizeof where, " (0x%llx, %ux%u)", static_cast<unsigned long long>(base), width, height);
            if (reasons.size() < 64 && reasons.insert(std::string(e.what()) + where).second) {
                std::fprintf(stderr, "[ps4] GPU: image store goes to a stand-in: %s%s\n", e.what(), where);
            }
            return storage_placeholder(vt, comp, atomic);
        }
    }

    VkImageView storage_placeholder(gcn::ImageView vt, gcn::ImageComponent comp, bool atomic) {
        const uint32_t key = 0x10000u | static_cast<uint32_t>(vt) | (static_cast<uint32_t>(comp) << 4) | (atomic ? 0x20000u : 0u);
        const auto it = placeholders.find(key);
        if (it != placeholders.end()) return it->second;
        const VkFormat format = atomic ? (comp == gcn::ImageComponent::Sint ? VK_FORMAT_R32_SINT : VK_FORMAT_R32_UINT)
                                : comp == gcn::ImageComponent::Uint ? VK_FORMAT_R32G32B32A32_UINT
                                : comp == gcn::ImageComponent::Sint ? VK_FORMAT_R32G32B32A32_SINT
                                                                    : VK_FORMAT_R32G32B32A32_SFLOAT;
        const uint32_t layers = vt == gcn::ImageView::Cube || vt == gcn::ImageView::CubeArray ? 6 : 1;
        VkImageView view;
        const VkImage image = make_image_ex(format, 1, 1, 1, layers, vt, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                            VK_IMAGE_ASPECT_COLOR_BIT, &view);
        end_pass();
        to_general(image, nullptr);
        barrier();
        placeholders.emplace(key, view);
        return view;
    }

    // The component type a view of `f` reads as.
    static gcn::ImageComponent component_of(VkFormat f) {
        switch (f) {
            case VK_FORMAT_R8_UINT: case VK_FORMAT_R16_UINT: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R32_UINT:
            case VK_FORMAT_R16G16_UINT: case VK_FORMAT_A2B10G10R10_UINT_PACK32: case VK_FORMAT_R8G8B8A8_UINT:
            case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R32G32B32A32_UINT:
                return gcn::ImageComponent::Uint;
            case VK_FORMAT_R8_SINT: case VK_FORMAT_R16_SINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R32_SINT:
            case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R8G8B8A8_SINT: case VK_FORMAT_R32G32_SINT:
            case VK_FORMAT_R16G16B16A16_SINT: case VK_FORMAT_R32G32B32A32_SINT:
                return gcn::ImageComponent::Sint;
            default: return gcn::ImageComponent::Float;
        }
    }

    // A render or depth target seen through a shader's view, or null when it cannot be (another
    // view kind or component type, or a depth compare on a colour target).
    VkImageView target_view(Target& t, gcn::ImageView vt, gcn::ImageComponent comp, bool compare) {
        if (compare && !t.depth) return VK_NULL_HANDLE;
        if (component_of(t.format) != comp) {
            // Another component type: a view of the same bits (2D only).
            if (t.depth || vt != gcn::ImageView::D2) return VK_NULL_HANDLE;
            const VkFormat alias = alias_format(t.format, comp);
            if (alias == VK_FORMAT_UNDEFINED) return VK_NULL_HANDLE;
            auto it = t.alias_views.find(alias);
            if (it != t.alias_views.end()) return it->second;
            VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vci.image = t.image;
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vci.format = alias;
            vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkImageView view;
            vk::check(d.vkCreateImageView(d.device, &vci, nullptr, &view), "vkCreateImageView");
            t.alias_views.emplace(alias, view);
            return view;
        }
        if (vt == gcn::ImageView::D2) return t.view;
        if (vt != gcn::ImageView::D2Array) return VK_NULL_HANDLE;
        if (t.array_view == VK_NULL_HANDLE) {
            VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vci.image = t.image;
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            vci.format = t.format;
            vci.subresourceRange = {static_cast<VkImageAspectFlags>(t.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, 1, 0, 1};
            vk::check(d.vkCreateImageView(d.device, &vci, nullptr, &t.array_view), "vkCreateImageView");
        }
        return t.array_view;
    }

    // A cube sampled from a target drawn face by face: each face is the target of its slice
    // (CB_COLORn_VIEW.SLICE_START; render_state.cpp places slice n n surfaces on), and the six
    // are copied into one cube-compatible image whenever one of them changed. (Point-light
    // shadow cubes: Bloodborne draws each face of its 256x256 R16G16 cubes so.)
    struct CubeImage {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize bytes = 0;
        VkFormat format = VK_FORMAT_UNDEFINED;
        uint32_t size = 0;
        uint64_t versions[6] = {~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull};
    };
    std::map<uint64_t, CubeImage> cubes;  // by the first face's address
    VkImageView cube_view(uint64_t base, Target& first, gcn::ImageComponent comp) {
        if (first.depth || first.width != first.height || component_of(first.format) != comp) return VK_NULL_HANDLE;
        const uint64_t slice = uint64_t{first.pitch} * std::max(first.rows, first.height) * texel_bytes(first.format);
        if (slice == 0) return VK_NULL_HANDLE;
        Target* faces[6] = {&first};
        for (uint32_t k = 1; k < 6; ++k) {
            const auto it = targets.find(base + k * slice);
            if (it == targets.end() || it->second.format != first.format || it->second.width != first.width ||
                it->second.height != first.height) {
                return VK_NULL_HANDLE;
            }
            faces[k] = &it->second;
        }
        CubeImage& c = cubes[base];
        if (c.image != VK_NULL_HANDLE && (c.format != first.format || c.size != first.width)) {
            retire(c.image, c.view, c.memory, c.bytes);
            c = CubeImage{};
        }
        if (c.image == VK_NULL_HANDLE) {
            c.format = first.format;
            c.size = first.width;
            c.image = make_image_ex(c.format, c.size, c.size, 1, 6, gcn::ImageView::Cube,
                                    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, &c.view,
                                    &c.memory, &c.bytes);
            end_pass();
            to_general(c.image, nullptr);
        }
        bool changed = false;
        for (uint32_t k = 0; k < 6; ++k) changed |= c.versions[k] != faces[k]->version;
        if (changed) {
            end_pass();
            barrier();
            for (uint32_t k = 0; k < 6; ++k) {
                VkImageCopy region{};
                region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, k, 1};
                region.extent = {c.size, c.size, 1};
                d.vkCmdCopyImage(cmd, faces[k]->image, VK_IMAGE_LAYOUT_GENERAL, c.image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
                c.versions[k] = faces[k]->version;
            }
            barrier();
            ++stats.cube_copies;
        }
        return c.view;
    }

    // The target as it was before this draw, for a draw that samples what it writes (the GPU
    // reads memory; Vulkan forbids the feedback): copied when the target changed since.
    // Depth targets too: a draw that tests and writes depth may sample the depth drawn before
    // it (soft particles, fog volumes); it reads the copy, its depth (aspect) only.
    VkImageView snapshot(Target& t, gcn::ImageView vt, gcn::ImageComponent comp, bool compare) {
        if (vt != gcn::ImageView::D2) return VK_NULL_HANDLE;
        if (t.depth ? comp != gcn::ImageComponent::Float : compare || component_of(t.format) != comp) return VK_NULL_HANDLE;
        const VkImageAspectFlags aspect = t.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        if (t.snap == VK_NULL_HANDLE) {
            if (t.depth) {
                t.snap = make_image_ex(t.format, t.width, t.height, 1, 1, gcn::ImageView::D2,
                                       VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, aspect, &t.snap_view,
                                       &t.snap_memory, &t.snap_bytes);
                end_pass();
                depth_to_general(t.snap, t.format);
            } else {
                t.snap = make_image(t.format, t.width, t.height, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                    &t.snap_view, &t.snap_memory, &t.snap_bytes);
                end_pass();
                to_general(t.snap, nullptr);
            }
        }
        if (t.snap_version != t.version) {
            end_pass();
            barrier();
            VkImageCopy region{};
            region.srcSubresource = region.dstSubresource = {aspect, 0, 0, 1};
            region.extent = {t.width, t.height, 1};
            d.vkCmdCopyImage(cmd, t.image, VK_IMAGE_LAYOUT_GENERAL, t.snap, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
            barrier();
            t.snap_version = t.version;
            ++stats.snapshots;
            stats.snapshot_texels += uint64_t{t.width} * t.height;
        }
        return t.snap_view;
    }

    void retire_target(Target& t) {
        if (t.stencil_view != VK_NULL_HANDLE) retired.push_back({epoch, VK_NULL_HANDLE, t.stencil_view, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE});
        for (const auto& [format, view] : t.alias_views) retired.push_back({epoch, VK_NULL_HANDLE, view, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE});
        retire(t.image, t.view, t.memory, t.bytes, t.array_view);
        if (t.snap != VK_NULL_HANDLE) retire(t.snap, t.snap_view, t.snap_memory, t.snap_bytes);
    }

    // A 1x1 stand-in for images not rendered yet: magenta (float), a depth of 1 (compare), or
    // the integer equivalents, in every view kind.
    VkImageView placeholder_for(gcn::ImageView vt, gcn::ImageComponent comp, bool depth) {
        const uint32_t key = static_cast<uint32_t>(vt) | (static_cast<uint32_t>(comp) << 4) | (depth ? 1u << 8 : 0u);
        const auto it = placeholders.find(key);
        if (it != placeholders.end()) return it->second;
        const VkFormat format = depth ? VK_FORMAT_D32_SFLOAT
                                      : comp == gcn::ImageComponent::Uint ? VK_FORMAT_R8G8B8A8_UINT
                                      : comp == gcn::ImageComponent::Sint ? VK_FORMAT_R8G8B8A8_SINT : VK_FORMAT_R8G8B8A8_UNORM;
        const uint32_t layers = vt == gcn::ImageView::Cube || vt == gcn::ImageView::CubeArray ? 6 : 1;
        VkImageView view;
        const VkImage image = make_image_ex(format, 1, 1, 1, layers, vt, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                            depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, &view);
        end_pass();
        if (depth) {
            VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            ib.image = image;
            ib.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS};
            d.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
            const VkClearDepthStencilValue one{1.0f, 0};
            const VkImageSubresourceRange range{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS};
            d.vkCmdClearDepthStencilImage(cmd, image, VK_IMAGE_LAYOUT_GENERAL, &one, 1, &range);
        } else {
            VkClearColorValue magenta{};
            if (comp == gcn::ImageComponent::Float) magenta = VkClearColorValue{{1.0f, 0.0f, 1.0f, 1.0f}};
            to_general(image, magenta);
        }
        barrier();
        placeholders.emplace(key, view);
        return view;
    }

    // A sampler from an S#: word 0 CLAMP_X/Y/Z [2:0] [5:3] [8:6], MAX_ANISO_RATIO [11:9],
    // DEPTH_COMPARE_FUNC [14:12]; word 1 MIN_LOD [11:0], MAX_LOD [23:12] (4.8 fixed point);
    // word 2 LOD_BIAS [13:0] (signed 5.8), XY_MAG_FILTER [21:20], XY_MIN_FILTER [23:22],
    // MIP_FILTER [27:26]; word 3 BORDER_COLOR_TYPE [31:30] (SQ_IMG_SAMP_WORD0..3).
    VkSampler sampler_for(const uint32_t v[4], bool compare) {
        const std::array<uint32_t, 5> key{v[0] & 0x7FFFu, v[1] & 0xFFFFFFu, v[2] & 0x0FF03FFFu, v[3] & 0xC0000000u, compare ? 1u : 0u};
        const auto it = samplers.find(key);
        if (it != samplers.end()) return it->second;
        auto address = [](uint32_t clamp) {
            switch (clamp) {
                case 0: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
                case 1: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
                case 6:
                case 7: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
                default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;  // last texel / half border
            }
        };
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.addressModeU = address(v[0] & 7u);
        sci.addressModeV = address((v[0] >> 3) & 7u);
        sci.addressModeW = address((v[0] >> 6) & 7u);
        sci.magFilter = ((v[2] >> 20) & 3u) == 0 || ((v[2] >> 20) & 3u) == 2 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
        sci.minFilter = ((v[2] >> 22) & 3u) == 0 || ((v[2] >> 22) & 3u) == 2 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
        sci.mipmapMode = ((v[2] >> 26) & 3u) == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        // PS4RL_ANISOTROPY=<n>: at least n-fold anisotropic filtering for mip-mapped, linearly
        // minified textures, an enhancement over the console (unset or 0: what the title's
        // samplers ask for).
        static const uint32_t forced_anisotropy = [] {
            const char* e = std::getenv("PS4RL_ANISOTROPY");
            return e != nullptr ? static_cast<uint32_t>(std::strtoul(e, nullptr, 10)) : 0u;
        }();
        const uint32_t aniso = (v[0] >> 9) & 7u;
        if (const float ratio = sampler_anisotropy(v[0], v[2], compare, forced_anisotropy); ratio > 1.0f && d.anisotropy) {
            sci.anisotropyEnable = VK_TRUE;
            sci.maxAnisotropy = std::min(ratio, d.properties.limits.maxSamplerAnisotropy);
        }
        sci.compareEnable = compare ? VK_TRUE : VK_FALSE;
        sci.compareOp = static_cast<VkCompareOp>((v[0] >> 12) & 7u);  // SQ_TEX_DEPTH_COMPARE: VkCompareOp's order
        sci.minLod = static_cast<float>(v[1] & 0xFFFu) / 256.0f;
        sci.maxLod = std::max(sci.minLod, static_cast<float>((v[1] >> 12) & 0xFFFu) / 256.0f);
        if (((v[2] >> 26) & 3u) == 0) sci.maxLod = sci.minLod;  // MIP_FILTER none: the base level only
        const int32_t bias = static_cast<int32_t>((v[2] & 0x3FFFu) << 18) >> 18;
        const float limit = d.properties.limits.maxSamplerLodBias;
        sci.mipLodBias = std::clamp(static_cast<float>(bias) / 256.0f, -limit, limit);
        switch (v[3] >> 30) {
            case 1: sci.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK; break;
            case 2: sci.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE; break;
            default: sci.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK; break;  // 3: a border table, not read yet
        }
        VkSampler sampler_out;
        vk::check(d.vkCreateSampler(d.device, &sci, nullptr, &sampler_out), "vkCreateSampler");
        // PS4RL_TRACE_SAMPLERS=1: each distinct sampler state once, as it is first used.
        static const bool trace_samplers = std::getenv("PS4RL_TRACE_SAMPLERS") != nullptr;
        if (trace_samplers) {
            std::fprintf(stderr, "[ps4] sampler: mag %u min %u mip %u aniso %u (max %.0f) lod %.2f..%.2f bias %.2f clamp %u/%u/%u compare %d\n",
                         (v[2] >> 20) & 3u, (v[2] >> 22) & 3u, (v[2] >> 26) & 3u, aniso, sci.anisotropyEnable ? sci.maxAnisotropy : 1.0f,
                         sci.minLod, sci.maxLod, sci.mipLodBias, v[0] & 7u, (v[0] >> 3) & 7u, (v[0] >> 6) & 7u, compare ? 1 : 0);
        }
        samplers.emplace(key, sampler_out);
        return sampler_out;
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
    void retire(VkImage image, VkImageView view, VkDeviceMemory memory, VkDeviceSize bytes, VkImageView view2 = VK_NULL_HANDLE) {
        last_fb = VK_NULL_HANDLE;
        ++image_version;
        retired.push_back({epoch, image, view, memory, VK_NULL_HANDLE, view2});
        for (auto it = framebuffers.begin(); it != framebuffers.end();) {
            if (std::find(it->first.begin() + 2, it->first.end() - 1, reinterpret_cast<uint64_t>(view)) != it->first.end() - 1) {  // (the last word is the slots)
                if (open_fb == it->second) end_pass();
                retired.push_back({epoch, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, it->second, VK_NULL_HANDLE});
                it = framebuffers.erase(it);
            } else {
                ++it;
            }
        }
        stats.image_bytes -= bytes;
        --stats.images;
    }

    // Destroys what submissions before `finished` were the last to use.
    // (Appended in submission order: only a prefix can be due.)
    void destroy_retired() {
        auto due = retired.begin();
        while (due != retired.end() && due->epoch < finished) ++due;
        if (due == retired.begin()) return;
        for (auto it = retired.begin(); it != due; ++it) {
            const Retired& r = *it;
            if (r.framebuffer != VK_NULL_HANDLE) d.vkDestroyFramebuffer(d.device, r.framebuffer, nullptr);
            if (r.view != VK_NULL_HANDLE) d.vkDestroyImageView(d.device, r.view, nullptr);
            if (r.view2 != VK_NULL_HANDLE) d.vkDestroyImageView(d.device, r.view2, nullptr);
            if (r.image != VK_NULL_HANDLE) d.vkDestroyImage(d.device, r.image, nullptr);
            if (r.memory != VK_NULL_HANDLE) d.vkFreeMemory(d.device, r.memory, nullptr);
        }
        retired.erase(retired.begin(), due);
    }

    explicit Impl(vk::Device& device) : d(device) {}
    std::unique_ptr<DrawQueue> draw_queue;  // made by the first draw (Renderer::draw)

    // The driver compiles a pipeline when it is made - milliseconds from its cache, up to seconds
    // the first time a shader is met - and recording stands still meanwhile: how long, for the
    // statistics (a stall in a title's first minutes is mostly this).
    std::atomic<uint64_t> pipelines_made{0}, pipeline_ns{0}, pipeline_longest_ns{0}, pipelines_ahead{0}, compute_wait_ns{0}, compute_made{0}, compute_ns{0};
    struct PipelineTimer {
        Impl& impl;
        std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
        explicit PipelineTimer(Impl& i) : impl(i) {}
        ~PipelineTimer() {
            const uint64_t ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
            ++impl.pipelines_made;
            impl.pipeline_ns += ns;
            uint64_t longest = impl.pipeline_longest_ns.load();
            while (ns > longest && !impl.pipeline_longest_ns.compare_exchange_weak(longest, ns)) {
            }
        }
    };

    void begin() {
        if (recording) return;
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vk::check(d.vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
        set_state = SetState{};
        recording = true;
        dirty = true;  // until finish()
        if (occlusion_on) occlusion_begin();  // (counting goes on across submissions)
        if (profiling) {
            d.vkCmdResetQueryPool(cmd, slots[current].queries, 0, kProfiledDraws * 2);
            slots[current].profiled.clear();
        }
    }

    void end_pass() {
        if (open_fb != VK_NULL_HANDLE) {
            d.vkCmdEndRenderPass(cmd);
            if (d.vkCmdSetCheckpointNV != nullptr) checkpoint("pass ends");
            open_fb = VK_NULL_HANDLE;
            end_run();  // (draws are not tracked: see dispatch_needs_barrier)
        }
    }

    void flush() {
        if (!recording) return;
        if (verify_inplace) {
            for (const auto& r : inplace_reads) {
                ++inplace_checked;
                if (bytes_hash(r[0], r[1]) != r[2] && ++inplace_changed <= 64) {
                    std::fprintf(stderr, "[ps4] GPU: 0x%llx (%llu bytes), read in place, changed between the draw and the submission (%llu of %llu)\n",
                                 static_cast<unsigned long long>(r[0]), static_cast<unsigned long long>(r[1]),
                                 static_cast<unsigned long long>(inplace_changed), static_cast<unsigned long long>(inplace_checked));
                }
            }
            inplace_reads.clear();
        }
        end_pass();
        if (occlusion_active >= 0) occlusion_end(0);  // (a query cannot span command buffers)
        flush_writebacks();
        end_run();
        if (!shadows.empty()) {
            // Shader writes to shadows visible to the host once the submission's fence signals
            // (fetch_owned reads them through the mapping).
            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            d.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        }
        if (d.vkCmdSetCheckpointNV != nullptr) checkpoint("submission %llu ends", static_cast<unsigned long long>(epoch));
        vk::check(d.vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
        VkCommandBuffer cmds[2];
        uint32_t n = 0;
        if (!cache_regions.empty()) {  // the buffer copies, then a barrier to every later read
            Slot& sl = slots[current];
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vk::check(d.vkBeginCommandBuffer(sl.prologue, &bi), "vkBeginCommandBuffer");
            for (const auto& [pair, regions] : cache_regions) {
                if (d.vkCmdSetCheckpointNV != nullptr) {
                    VkDeviceSize total = 0;
                    for (const VkBufferCopy& r : regions) total += r.size;
                    checkpoint_on(sl.prologue, "submission %llu prologue: %zu copies, %llu bytes, first from +0x%llx",
                                  static_cast<unsigned long long>(epoch), regions.size(), static_cast<unsigned long long>(total),
                                  static_cast<unsigned long long>(regions.empty() ? 0 : regions[0].srcOffset));
                }
                d.vkCmdCopyBuffer(sl.prologue, pair.first, pair.second, static_cast<uint32_t>(regions.size()), regions.data());
            }
            if (d.vkCmdSetCheckpointNV != nullptr) checkpoint_on(sl.prologue, "prologue done");
            cache_regions.clear();
            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;  // (shaders write shadows)
            d.vkCmdPipelineBarrier(slots[current].prologue, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0,
                                   nullptr, 0, nullptr);
            vk::check(d.vkEndCommandBuffer(slots[current].prologue), "vkEndCommandBuffer");
            cmds[n++] = slots[current].prologue;
        }
        cmds[n++] = cmd;
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = n;
        si.pCommandBuffers = cmds;
        vk::check(lost_checkpoints(d.vkQueueSubmit(d.queue, 1, &si, fence)), "vkQueueSubmit");
        ++stats.submissions;
        if (!occlusion_pending.empty()) {  // the counts, written once this submission is done
            std::vector<OcclusionDump> dumps;
            dumps.swap(occlusion_pending);
            when_done([this, dumps] { occlusion_resolve(dumps); });
        }
        Slot& done = slots[current];
        done.ring_begin = ring_base;
        done.ring_end = ring_base + ring_used;
        ring_base = (done.ring_end + kRingAlign - 1) / kRingAlign * kRingAlign;
        done.pending = true;
        done.epoch = epoch;
        if (!parked.empty() && epoch % 64 == 0) retire_parked();
        use_slot((current + 1) % kSlots);
        recording = false;
        ring_used = 0;
        ++epoch;
        sets_used = 0;
        draws_unsubmitted = 0;
        copies.clear();
    }

    // PS4RL_GPU_CHECKPOINTS=1: after a device loss, the markers the GPU reached last and the work
    // recorded around them (draws and dispatches with their programs and sizes, barriers, render
    // passes, submission ends, prologue copies). Each marker is a number; its description waits
    // in a ring of the last kMarks recorded.
    static constexpr uint64_t kMarks = 4096;
    std::vector<std::string> marks = std::vector<std::string>(kMarks);
    uint64_t mark_count = 0;
    void checkpoint_in(VkCommandBuffer into, const char* format, va_list args) {
        char text[192];
        std::vsnprintf(text, sizeof text, format, args);
        const uint64_t n = ++mark_count;
        marks[n % kMarks] = text;
        d.vkCmdSetCheckpointNV(into, reinterpret_cast<const void*>(static_cast<uintptr_t>(n)));
    }
    void checkpoint(const char* format, ...) __attribute__((format(printf, 2, 3))) {
        va_list args;
        va_start(args, format);
        checkpoint_in(cmd, format, args);
        va_end(args);
    }
    void checkpoint_on(VkCommandBuffer into, const char* format, ...) __attribute__((format(printf, 3, 4))) {
        va_list args;
        va_start(args, format);
        checkpoint_in(into, format, args);
        va_end(args);
    }

    VkResult lost_checkpoints(VkResult r) {
        if (r != VK_ERROR_DEVICE_LOST || d.vkGetQueueCheckpointDataNV == nullptr) return r;
        uint32_t n = 0;
        d.vkGetQueueCheckpointDataNV(d.queue, &n, nullptr);
        std::vector<VkCheckpointDataNV> points(n, VkCheckpointDataNV{VK_STRUCTURE_TYPE_CHECKPOINT_DATA_NV});
        d.vkGetQueueCheckpointDataNV(d.queue, &n, points.data());
        std::fprintf(stderr, "[ps4] GPU: device lost; %u checkpoints (of %llu recorded):\n", n, static_cast<unsigned long long>(mark_count));
        uint64_t lowest = UINT64_MAX;
        for (const VkCheckpointDataNV& c : points) {
            const uint64_t m = reinterpret_cast<uintptr_t>(c.pCheckpointMarker);
            lowest = std::min(lowest, m);
            std::fprintf(stderr, "[ps4]   stage 0x%x reached marker %llu: %s\n", static_cast<unsigned>(c.stage), static_cast<unsigned long long>(m),
                         m != 0 && m + kMarks > mark_count ? marks[m % kMarks].c_str() : "?");
        }
        // What was recorded around them: the work that did not finish.
        if (lowest != UINT64_MAX) {
            const uint64_t from = lowest > 6 ? lowest - 6 : 1;
            for (uint64_t m = from; m <= mark_count && m < lowest + 24; ++m) {
                if (m + kMarks > mark_count) std::fprintf(stderr, "[ps4]     %llu: %s\n", static_cast<unsigned long long>(m), marks[m % kMarks].c_str());
            }
        }
        if (d.vkGetDeviceFaultInfoEXT != nullptr) {
            VkDeviceFaultCountsEXT counts{VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
            d.vkGetDeviceFaultInfoEXT(d.device, &counts, nullptr);
            std::vector<VkDeviceFaultAddressInfoEXT> addresses(counts.addressInfoCount);
            std::vector<VkDeviceFaultVendorInfoEXT> vendor(counts.vendorInfoCount);
            VkDeviceFaultInfoEXT info{VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT};
            info.pAddressInfos = addresses.data();
            info.pVendorInfos = vendor.data();
            counts.vendorBinarySize = 0;
            d.vkGetDeviceFaultInfoEXT(d.device, &counts, &info);
            std::fprintf(stderr, "[ps4] GPU: fault: %s\n", info.description);
            for (const VkDeviceFaultAddressInfoEXT& a : addresses) {
                std::fprintf(stderr, "[ps4]   address type %d at 0x%llx (precision 0x%llx)\n", static_cast<int>(a.addressType),
                             static_cast<unsigned long long>(a.reportedAddress), static_cast<unsigned long long>(a.addressPrecision));
            }
            for (const VkDeviceFaultVendorInfoEXT& v : vendor) {
                std::fprintf(stderr, "[ps4]   vendor: %s (code 0x%llx, data 0x%llx)\n", v.description,
                             static_cast<unsigned long long>(v.vendorFaultCode), static_cast<unsigned long long>(v.vendorFaultData));
            }
        }
        std::fflush(stderr);
        return r;
    }

    void wait_slot(Slot& sl) {
        if (!sl.pending) return;
        const auto t0 = std::chrono::steady_clock::now();
        vk::check(lost_checkpoints(d.vkWaitForFences(d.device, 1, &sl.fence, VK_TRUE, UINT64_MAX)), "vkWaitForFences");
        stats.wait_ns += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        vk::check(d.vkResetFences(d.device, 1, &sl.fence), "vkResetFences");
        sl.pending = false;
        finished = std::max(finished, sl.epoch + 1);
        if (profiling && !sl.profiled.empty()) {
            std::vector<uint64_t> stamps(sl.profiled.size() * 2);
            if (d.vkGetQueryPoolResults(d.device, sl.queries, 0, static_cast<uint32_t>(stamps.size()), stamps.size() * 8,
                                        stamps.data(), 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
                const double period = d.properties.limits.timestampPeriod;
                for (std::size_t k = 0; k < sl.profiled.size(); ++k) {
                    ProgramTime& p = profile[sl.profiled[k]];
                    p.vs = sl.profiled[k].first;
                    p.ps = sl.profiled[k].second;
                    p.ms += static_cast<double>(stamps[2 * k + 1] - stamps[2 * k]) * period / 1e6;
                    ++p.draws;
                }
            }
            sl.profiled.clear();
        }
        destroy_retired();
    }

    // Brings `finished` up to date without waiting (submissions finish in order; it is
    // otherwise only moved on when a slot is needed again, up to kSlots submissions late).
    void poll_finished() {
        for (uint32_t k = 1; k < kSlots; ++k) {
            Slot& sl = slots[(current + k) % kSlots];  // (oldest first)
            if (!sl.pending) continue;
            if (d.vkWaitForFences(d.device, 1, &sl.fence, VK_TRUE, 0) != VK_SUCCESS) break;
            wait_slot(sl);
        }
    }

    // Makes slot `i` current, once its previous submission finished, and the next parts of the
    // ring free for it (starting over at the beginning when the end is too near).
    void use_slot(uint32_t i) {
        Slot& sl = slots[i];
        wait_slot(sl);
        if (ring_base + kRingBytes > kRingTotal) ring_base = 0;
        for (Slot& other : slots) {
            if (!other.pending) continue;
            const bool ring_overlap = other.ring_end > other.ring_begin && other.ring_begin < ring_base + kRingBytes && ring_base < other.ring_end;
            if (ring_overlap) wait_slot(other);
        }
        vk::check(d.vkResetCommandBuffer(sl.cmd, 0), "vkResetCommandBuffer");
        if (sl.prologue != VK_NULL_HANDLE) vk::check(d.vkResetCommandBuffer(sl.prologue, 0), "vkResetCommandBuffer");
        for (const auto& [layout, set] : sl.sets) free_sets[layout].push_back(set);
        sl.sets.clear();
        current = i;
        cmd = sl.cmd;
        fence = sl.fence;
    }

    // Submits what was recorded and waits for every submission.
    void finish() {
        flush();
        for (Slot& sl : slots) wait_slot(sl);
        dirty = false;
        pending_words.clear();  // in memory now
    }

    // The committed host allocation holding `address`, as [begin, end).
    static bool allocation_of(uint64_t address, uint64_t* begin, uint64_t* end) {
#if defined(_WIN32)
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), &mbi, sizeof mbi) == 0) return false;
        const uint64_t base = reinterpret_cast<uintptr_t>(mbi.AllocationBase);
        if (mbi.State != MEM_COMMIT || base == 0) return false;
        uint64_t at = base, stop = base;
        for (;;) {
            if (VirtualQuery(reinterpret_cast<const void*>(static_cast<uintptr_t>(at)), &mbi, sizeof mbi) == 0) break;
            if (reinterpret_cast<uintptr_t>(mbi.AllocationBase) != base || mbi.State != MEM_COMMIT ||
                (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0 || (mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) == 0) {
                break;
            }
            at = stop = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        }
        if (address < base || address >= stop) return false;
        *begin = base;
        *end = stop;
        return true;
#else
        (void)address;
        (void)begin;
        (void)end;
        return false;
#endif
    }

    // [address, address + bytes) as a span of an imported buffer: the GPU then reads and writes
    // guest memory in place. Whole host allocations are imported. A range running past its
    // allocation's end (V# sizes are often generous) is cut there: *bytes shrinks. False when
    // the device cannot import or the memory is not importable (the caller copies instead).
    bool imported(uint64_t address, uint64_t* bytes, Span* out) {
        if (d.vkGetMemoryHostPointerPropertiesEXT == nullptr || *bytes == 0) return false;
        auto it = imports.upper_bound(address);
        if (it != imports.begin()) {
            --it;
            if (address >= it->first && address < it->second.end) {
                *bytes = std::min(*bytes, it->second.end - address);
                *out = {it->second.buffer, address - it->first};
                return true;
            }
        }
        for (const auto& [b, e] : failed_imports) {
            if (address >= b && address < e) return false;
        }
        uint64_t a0 = 0, a1 = 0;
        for (const auto& [b, e] : allocations) {
            if (address >= b && address < e) {
                a0 = b;
                a1 = e;
            }
        }
        if (a1 == 0) {
            if (!allocation_of(address, &a0, &a1)) {
                failed_imports.emplace_back(address & ~0xFFFull, (address & ~0xFFFull) + 0x1000);
                ++copy_reasons["not in a writable committed allocation"];
                return false;
            }
            allocations.emplace_back(a0, a1);
        }
        const uint64_t w0 = a0, w1 = a1;
        const VkDeviceSize align = std::max<VkDeviceSize>(d.import_alignment, 1);
        if (w0 % align != 0 || (w1 - w0) % align != 0) {
            ++copy_reasons["allocation not aligned for import"];
            return false;
        }
        for (const auto& [start, imp] : imports) {
            if (start < w1 && w0 < imp.end) {
                ++copy_reasons["window overlaps an import"];
                return false;
            }
        }
        try {
            void* ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(w0));
            VkMemoryHostPointerPropertiesEXT hp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
            vk::check(d.vkGetMemoryHostPointerPropertiesEXT(d.device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, ptr, &hp),
                      "vkGetMemoryHostPointerPropertiesEXT");
            VkExternalMemoryBufferCreateInfo ebi{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
            ebi.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
            VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bci.pNext = &ebi;
            bci.size = w1 - w0;
            bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            VkBuffer buffer;
            vk::check(d.vkCreateBuffer(d.device, &bci, nullptr, &buffer), "vkCreateBuffer");
            VkMemoryRequirements req;
            d.vkGetBufferMemoryRequirements(d.device, buffer, &req);
            uint32_t bits = req.memoryTypeBits & hp.memoryTypeBits;
            if (bits == 0) {
                d.vkDestroyBuffer(d.device, buffer, nullptr);
                throw std::runtime_error("no memory type for imported host memory");
            }
            uint32_t type = 0;
            while (((bits >> type) & 1u) == 0) ++type;
            VkImportMemoryHostPointerInfoEXT imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
            imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
            imp.pHostPointer = ptr;
            VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            mai.pNext = &imp;
            mai.allocationSize = w1 - w0;
            mai.memoryTypeIndex = type;
            VkDeviceMemory memory;
            if (const VkResult r = d.vkAllocateMemory(d.device, &mai, nullptr, &memory); r != VK_SUCCESS) {
                d.vkDestroyBuffer(d.device, buffer, nullptr);
                vk::check(r, "vkAllocateMemory (host import)");
            }
            vk::check(d.vkBindBufferMemory(d.device, buffer, memory, 0), "vkBindBufferMemory");
            // A pause before work can use the import. Submitting right after importing host
            // memory has lost the device (NVIDIA, Windows: Bloodborne's start-up, an import of
            // 5 MiB at about the 230th submission, every time; the queue idle, the next
            // submission never started). Any pause of 2 ms or more avoided it, while waiting for
            // the GPU before the import did not: the driver seems to finish an import behind
            // vkAllocateMemory's back. A run imports a handful of allocations.
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            imports.emplace(w0, Import{w1, buffer, memory});
            stats.imported_bytes += w1 - w0;
            *bytes = std::min(*bytes, w1 - address);
            *out = {buffer, address - w0};
            return true;
        } catch (const std::exception& e) {
            failed_imports.emplace_back(w0, w1);
            std::fprintf(stderr, "[ps4] GPU: guest memory 0x%llx-0x%llx not imported (%s): buffers there are copied\n",
                         static_cast<unsigned long long>(w0), static_cast<unsigned long long>(w1), e.what());
            return false;
        }
    }

    // Guest memory for a binding: in place when imported, else a copy in the upload ring.
    // Guest memory for a binding: in place when imported, else a copy in the upload ring. A
    // copy too is cut to the readable memory. *bytes is the length bound.
    Span guest_span(uint64_t address, uint64_t* bytes) {
        Span s;
        if (imported(address, bytes, &s)) return s;
        while (*bytes > 4096 && !guest_readable(address, *bytes)) *bytes = ((*bytes / 2) + 3) & ~uint64_t{3};
        if (!guest_readable(address, *bytes)) {
            // Nothing mapped there: GCN would fault only if the shader really reads it, which
            // titles avoid (descriptor slots left stale). Bind zeros.
            if (reasons.size() < 64 && reasons.insert("unmapped buffer").second) {
                std::fprintf(stderr, "[ps4] GPU: a buffer at unmapped 0x%llx binds zeros (said once)\n",
                             static_cast<unsigned long long>(address));
            }
            *bytes = 16;
            const VkDeviceSize at = alloc(16);
            std::memset(ring_ptr + at, 0, 16);
            return {ring, at};
        }
        if (*bytes > kMaxBufferBytes) throw std::runtime_error("buffer larger than 64 MiB (not importable)");
        ++stats.copied_buffers;
        return {ring, upload_guest(address, *bytes)};
    }

    // PS4RL_GPU_PROFILE: the driver's statistics of a new pipeline (VK_KHR_pipeline_executable_
    // properties: registers, binary size...), once per program.
    void print_statistics(VkPipeline pipe, const char* stage, uint64_t program) {
        static std::set<uint64_t> said;
        if (!said.insert(program).second) return;
        VkPipelineInfoKHR pi{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};
        pi.pipeline = pipe;
        uint32_t count = 0;
        if (d.vkGetPipelineExecutablePropertiesKHR(d.device, &pi, &count, nullptr) != VK_SUCCESS) return;
        for (uint32_t e = 0; e < count; ++e) {
            VkPipelineExecutableInfoKHR ei{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
            ei.pipeline = pipe;
            ei.executableIndex = e;
            uint32_t n = 0;
            if (d.vkGetPipelineExecutableStatisticsKHR(d.device, &ei, &n, nullptr) != VK_SUCCESS) continue;
            std::vector<VkPipelineExecutableStatisticKHR> stats(n, VkPipelineExecutableStatisticKHR{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
            if (d.vkGetPipelineExecutableStatisticsKHR(d.device, &ei, &n, stats.data()) != VK_SUCCESS) continue;
            std::string line;
            for (const auto& st : stats) {
                char v[48];
                switch (st.format) {
                    case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR: std::snprintf(v, sizeof v, "%u", st.value.b32); break;
                    case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR: std::snprintf(v, sizeof v, "%lld", static_cast<long long>(st.value.i64)); break;
                    case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR: std::snprintf(v, sizeof v, "%llu", static_cast<unsigned long long>(st.value.u64)); break;
                    default: std::snprintf(v, sizeof v, "%g", st.value.f64); break;
                }
                line += std::string(line.empty() ? "" : ", ") + st.name + " " + v;
            }
            std::fprintf(stderr, "[ps4] GPU: %s_%016llx: %s\n", stage, static_cast<unsigned long long>(program), line.c_str());
        }
    }

    VkPipeline compute_pipeline(const gcn::Translation* t, uint64_t program, VkPipelineLayout* layout_out) {
        *layout_out = compute_layout(t);
        const auto it = compute_pipelines.find(t);
        if (it != compute_pipelines.end()) return it->second;
        // (Mostly finished by now: Renderer::dispatch waits for it before it takes the renderer.)
        const std::shared_ptr<Compiled> made = request_compute(t, false);
        if (!compiled(made)) {
            const auto t0 = std::chrono::steady_clock::now();
            wait_compiled(made);
            stats.pipeline_wait_ns += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
            ++stats.pipelines_waited;
        }
        if (!made->error.empty()) throw std::runtime_error(made->error);
        compute_pipelines.emplace(t, made->pipeline);
        if (d.pipeline_statistics) print_statistics(made->pipeline, "cs", program);
        return made->pipeline;
    }

    // PS4RL_TRACE_FRAME=<n>[-<m>]: the passes of frame n (to m) (frames are counted by the display
    // buffer read-backs, as PS4RL_DUMP_FRAMES numbers them) in order: each run of draws with the
    // same shaders and first colour target, with its draw count and the render state of its
    // first draw, and each run of one compute program.
    long frames_read = 0;
    long pass_index = 0;  // passes traced in this frame so far
    uint64_t pass_a = 0, pass_b = 0, pass_target = 0, pass_draws = 0, pass_indirect = 0;
    std::string pass_state;
    // PS4RL_TRACE_FRAME=@<seconds>[+<frames>] instead: that many frames (1) from the first one
    // starting that long after the first frame was counted - a moment of a scripted run
    // (PS4RL_PAD_SCRIPT), whose frame numbers differ from run to run with the frame rate.
    struct TraceRange {
        long first = -1, last = -1;
        double after = -1.0;  // seconds; the range is set when they have passed (count_frame)
        long frames = 1;
    };
    static constexpr long kTraceNotYet = 0x7FFFFFFFL;
    static TraceRange& trace_range() {
        static TraceRange range = [] {
            TraceRange r;
            const char* v = std::getenv("PS4RL_TRACE_FRAME");
            if (v == nullptr) return r;
            // Thousands of lines a frame: stderr is buffered while tracing (unbuffered, the
            // writes alone slow the title to a few frames a second).
            std::setvbuf(stderr, nullptr, _IOFBF, 1u << 20);
            char* end = nullptr;
            if (*v == '@') {
                r.after = std::max(0.0, std::strtod(v + 1, &end));
                r.frames = end != nullptr && *end == '+' ? std::max(1L, std::strtol(end + 1, nullptr, 10)) : 1;
                r.first = r.last = kTraceNotYet;
                return r;
            }
            r.first = std::strtol(v, &end, 10);
            r.last = std::max(r.first, end != nullptr && *end == '-' ? std::strtol(end + 1, nullptr, 10) : r.first);
            return r;
        }();
        return range;
    }
    static std::pair<long, long> traced_frames() { return {trace_range().first, trace_range().last}; }
    static long traced_frame() { return traced_frames().first; }
    bool frame_traced() const {
        return traced_frame() >= 0 && frames_read >= traced_frames().first && frames_read <= traced_frames().second;
    }
    void end_pass_trace() {
        if (pass_draws == 0) return;
        if (pass_b == 0 && pass_target == 0) {
            std::fprintf(stderr, "[ps4] frame %ld: %llu dispatches of %016llx\n", frames_read,
                         static_cast<unsigned long long>(pass_draws), static_cast<unsigned long long>(pass_a));
        } else {
            std::fprintf(stderr, "[ps4] frame %ld: %llu draws (%llu indirect) vs %016llx ps %016llx: %s\n", frames_read,
                         static_cast<unsigned long long>(pass_draws), static_cast<unsigned long long>(pass_indirect),
                         static_cast<unsigned long long>(pass_a), static_cast<unsigned long long>(pass_b), pass_state.c_str());
        }
        pass_draws = 0;
    }
    void trace_pass(uint64_t a, uint64_t b, uint64_t target, const RenderState* s, bool indirect = false) {
        if (pass_draws != 0 && a == pass_a && b == pass_b && target == pass_target) {
            ++pass_draws;
            pass_indirect += indirect ? 1 : 0;
            return;
        }
        end_pass_trace();
        // PS4RL_DUMP_TARGETS_PASSES=<every> (with PS4RL_DUMP_TARGETS=<dir>): in traced frames, the
        // targets before every <every>-th pass, into <dir>/p<frame>_<pass> (passes counted from 0
        // in each frame, in the order PS4RL_TRACE_FRAME lists them) - where in a frame something
        // first appears. <every>:<first>-<last> limits it to those passes.
        static const std::array<long, 3> every_pass = [] {
            std::array<long, 3> r{0, 0, 0x7FFFFFFF};
            const char* v = std::getenv("PS4RL_DUMP_TARGETS_PASSES");
            if (v == nullptr) return r;
            char* end = nullptr;
            r[0] = std::max(1L, std::strtol(v, &end, 10));
            if (end != nullptr && *end == ':') {
                r[1] = std::strtol(end + 1, &end, 10);
                if (end != nullptr && *end == '-') r[2] = std::strtol(end + 1, nullptr, 10);
            }
            return r;
        }();
        if (every_pass[0] > 0 && pass_index % every_pass[0] == 0 && pass_index >= every_pass[1] && pass_index <= every_pass[2]) {
            if (const char* dir = std::getenv("PS4RL_DUMP_TARGETS"); dir != nullptr && *dir != '\0') {
                char name[48];
                std::snprintf(name, sizeof name, "/p%ld_%04ld", frames_read, pass_index);
                dump_targets(std::string(dir) + name);
            }
        }
        ++pass_index;
        pass_a = a;
        pass_b = b;
        pass_target = target;
        pass_draws = 1;
        pass_indirect = indirect ? 1 : 0;
        pass_state = s != nullptr ? describe(*s) : std::string();
    }
    // ---- PS4RL_SHADER_EXPORT (see gcn_translate.h): the export buffer ----
    // PS4RL_SHADER_EXPORT_FRAME=<n> (60): once the program has run in n frames, the next frame
    // that runs it is kept, its k-th run (k < 8) in region k. PS4RL_SHADER_EXPORT_DIR=<dir>
    // (the working directory): written there as export_run<k>.u32, one region each, once that
    // frame is through the GPU. Runs in other frames write region 8, read by nobody.
    static constexpr uint32_t kExportRegions = 9;
    VkBuffer export_buffer = VK_NULL_HANDLE;
    VkDeviceMemory export_memory = VK_NULL_HANDLE;
    const uint8_t* export_mapped = nullptr;
    long export_seen = 0;           // frames the program ran in
    uint32_t export_this_frame = 0;  // its runs in the frame being recorded
    uint32_t export_runs = 0;        // runs kept
    bool export_armed = false, export_done = false;
    static long export_frame() {
        static const long n = [] {
            const char* v = std::getenv("PS4RL_SHADER_EXPORT_FRAME");
            return v != nullptr ? std::strtol(v, nullptr, 10) : 60L;
        }();
        return n;
    }
    void export_create() {
        if (export_buffer != VK_NULL_HANDLE) return;
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = kExportRegions * gcn::kExportRegionBytes;
        bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        vk::check(d.vkCreateBuffer(d.device, &bci, nullptr, &export_buffer), "vkCreateBuffer (shader export)");
        VkMemoryRequirements req;
        d.vkGetBufferMemoryRequirements(d.device, export_buffer, &req);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = d.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        vk::check(d.vkAllocateMemory(d.device, &mai, nullptr, &export_memory), "vkAllocateMemory (shader export)");
        vk::check(d.vkBindBufferMemory(d.device, export_buffer, export_memory, 0), "vkBindBufferMemory (shader export)");
        void* p = nullptr;
        vk::check(d.vkMapMemory(d.device, export_memory, 0, VK_WHOLE_SIZE, 0, &p), "vkMapMemory (shader export)");
        export_mapped = static_cast<const uint8_t*>(p);
        std::fprintf(stderr, "[ps4] shader export: on (%s), after %ld frames that run it\n", std::getenv("PS4RL_SHADER_EXPORT"), export_frame());
    }
    // PS4RL_SHADER_EXPORT_SKIP=<n>: the kept frame's first n runs are not kept (a later pass's).
    static uint32_t export_skip() {
        static const uint32_t n = [] {
            const char* v = std::getenv("PS4RL_SHADER_EXPORT_SKIP");
            return v != nullptr ? static_cast<uint32_t>(std::strtoul(v, nullptr, 10)) : 0u;
        }();
        return n;
    }
    VkDescriptorBufferInfo export_binding() {
        export_create();
        ++export_this_frame;
        uint32_t region = kExportRegions - 1;
        if (export_armed && export_this_frame > export_skip()) region = std::min(export_runs++, kExportRegions - 2);
        return {export_buffer, region * gcn::kExportRegionBytes, gcn::kExportRegionBytes};
    }
    void export_flip() {
        if (export_buffer == VK_NULL_HANDLE || export_done) return;
        const uint32_t ran = export_this_frame;
        export_this_frame = 0;
        if (export_armed && ran > 0) {  // the kept frame is over
            finish();
            const char* dir = std::getenv("PS4RL_SHADER_EXPORT_DIR");
            const uint32_t runs = std::min(export_runs, kExportRegions - 1);
            for (uint32_t k = 0; k < runs; ++k) {
                char name[32];
                std::snprintf(name, sizeof name, "export_run%u.u32", k);
                const std::string path = (dir != nullptr && *dir != '\0' ? std::string(dir) + "/" : std::string()) + name;
                if (FILE* f = std::fopen(path.c_str(), "wb"); f != nullptr) {
                    std::fwrite(export_mapped + k * gcn::kExportRegionBytes, 1, gcn::kExportRegionBytes, f);
                    std::fclose(f);
                }
            }
            std::fprintf(stderr, "[ps4] shader export: %u runs written (%u in the frame)\n", runs, export_runs);
            export_armed = false;
            export_done = true;
            return;
        }
        if (ran > 0) ++export_seen;
        if (!export_armed && export_seen >= export_frame()) {  // the next frame that runs it is kept: cleared first
            end_pass();
            begin();
            before_transfer();
            d.vkCmdFillBuffer(cmd, export_buffer, 0, VK_WHOLE_SIZE, 0);
            after_transfer();
            export_runs = 0;
            export_armed = true;
        }
    }

    void count_frame() {
        export_flip();
        if (traced_frame() < 0) return;
        if (frame_traced()) end_pass_trace();
        ++frames_read;
        pass_index = 0;
        pass_draws = 0;  // (a pass is counted in the frame it starts in)
        if (TraceRange& r = trace_range(); r.after >= 0.0 && r.first == kTraceNotYet) {
            static const auto started = std::chrono::steady_clock::now();
            if (std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() >= r.after) {
                r.first = frames_read;
                r.last = frames_read + r.frames - 1;
            }
        }
        g_trace_program_every = frame_traced();
        if (frames_read - 1 == traced_frames().second) std::fflush(stderr);  // (buffered: a run stopped later keeps the trace)
    }

    // PS4RL_DUMP_TARGETS_BEFORE=<program hash> (with PS4RL_DUMP_TARGETS=<dir>): the targets as
    // they are when that program is about to run for the PS4RL_DUMP_TARGETS_AT-th time (900) -
    // mid-frame, before later passes reuse them (a G-buffer just before the lighting reads it).
    void dump_before(uint64_t a, uint64_t b) {
        static const uint64_t program = [] {
            const char* v = std::getenv("PS4RL_DUMP_TARGETS_BEFORE");
            return v != nullptr ? std::strtoull(v, nullptr, 16) : 0ull;
        }();
        static uint64_t previous = 0;  // the draw before's vertex program: a run of the program starts where it differs
        const bool run_starts = previous != a;
        previous = a;
        // PS4RL_DUMP_TARGETS_EACH=<runs> (with PS4RL_DUMP_TARGETS_FRAMES=traced): from the first
        // run of the program (as vertex program) that starts in a traced frame, that many runs,
        // each draw by draw - the targets before every draw of the run into <dir>/r<run>_<n>,
        // and as the run ended (before the next draw of another program) into <dir>/r<run>_end:
        // which of a pass's draws paints what.
        static const long each = [] {
            const char* v = std::getenv("PS4RL_DUMP_TARGETS_EACH");
            return v != nullptr ? std::max(1L, std::strtol(v, nullptr, 10)) : 0L;
        }();
        if (each > 0 && program != 0) {
            static long run = -1, n = 0;
            static bool in_run = false;
            const char* dir = std::getenv("PS4RL_DUMP_TARGETS");
            if (dir == nullptr || *dir == '\0') return;
            char name[48];
            if (in_run && a != program) {
                std::snprintf(name, sizeof name, "/r%ld_end", run);
                dump_targets(std::string(dir) + name);
                in_run = false;
            }
            if (a != program) return;
            if (run_starts && run + 1 < each && (run >= 0 || frame_traced())) {
                ++run;
                n = 0;
                in_run = true;
            }
            if (!in_run) return;
            std::snprintf(name, sizeof name, "/r%ld_%03ld", run, n++);
            dump_targets(std::string(dir) + name);
            return;
        }
        if (program == 0 || (a != program && b != program)) return;
        static const long at = [] {
            const char* v = std::getenv("PS4RL_DUMP_TARGETS_AT");
            return v != nullptr ? std::strtol(v, nullptr, 10) : 900L;
        }();
        static long runs = 0;
        const char* dir = std::getenv("PS4RL_DUMP_TARGETS");
        if (dir == nullptr || *dir == '\0') return;
        // PS4RL_DUMP_TARGETS_FRAMES=<n>-<m>: instead of the AT-th run, the first run in each of
        // frames n to m (numbered as PS4RL_DUMP_FRAMES numbers them), into <dir>/f<frame>.
        static const std::pair<long, long> frames = [] {
            const char* v = std::getenv("PS4RL_DUMP_TARGETS_FRAMES");
            if (v == nullptr) return std::pair<long, long>{-1L, -1L};
            char* end = nullptr;
            const long first = std::strtol(v, &end, 10);
            const long last = end != nullptr && *end == '-' ? std::strtol(end + 1, nullptr, 10) : first;
            return std::pair<long, long>{first, last};
        }();
        // PS4RL_DUMP_TARGETS_FRAMES=traced: in each traced frame (PS4RL_TRACE_FRAME, which can
        // name a moment of the run instead of a frame number).
        static const bool with_trace = [] {
            const char* v = std::getenv("PS4RL_DUMP_TARGETS_FRAMES");
            return v != nullptr && std::strcmp(v, "traced") == 0;
        }();
        if (with_trace) {
            static long dumped_traced = -1;
            if (!frame_traced() || frames_read == dumped_traced) return;
            dumped_traced = frames_read;
            dump_targets(std::string(dir) + "/f" + std::to_string(frames_read));
            return;
        }
        if (frames.first >= 0) {
            static long dumped = -1;
            if (frames_read < frames.first || frames_read > frames.second || frames_read == dumped) return;
            dumped = frames_read;
            dump_targets(std::string(dir) + "/f" + std::to_string(frames_read));
            return;
        }
        if (++runs == at) dump_targets(dir);
    }

    // A dispatch of a copy program (gcn::Translation::BufferCopy) as a buffer copy: no shader
    // run over megabytes of guest memory, and a render target the source memory holds is copied
    // to the destination as an image - the bytes of a target are in its image here, not in
    // memory, so the shader's copy would carry nothing a later sampler of the destination sees.
    // False (the shader runs) when the descriptors are not a plain dword copy.
    bool copy_dispatch(const PreparedStage& cs, uint32_t x, uint32_t y, uint32_t z) {
        const gcn::Translation::BufferCopy& bc = cs.translation->buffer_copy;
        if (y != 1 || z != 1) return false;
        uint32_t s[4], t[4];
        for (int k = 0; k < 4; ++k) {
            s[k] = source_value(cs, cs.translation->bindings[bc.src_binding].descriptor[k]);
            t[k] = source_value(cs, cs.translation->bindings[bc.dst_binding].descriptor[k]);
        }
        // V#: stride [61:48], SWIZZLE_ENABLE [63], DST_SEL_X [98:96], NUM_FORMAT [110:108],
        // DATA_FORMAT [114:111], ADD_TID_ENABLE [119].
        for (const uint32_t* v : {s, t}) {
            if (((v[1] >> 16) & 0x3FFFu) != 4 || (v[1] >> 31) != 0 || ((v[3] >> 23) & 1u) != 0) return false;
            if (bc.formatted) {
                const uint32_t dfmt = (v[3] >> 15) & 0xFu, nfmt = (v[3] >> 12) & 7u;
                if (dfmt != 4 || (nfmt != 4 && nfmt != 5 && nfmt != 7) || (v[3] & 7u) != 4) return false;  // 32-bit, x from x
            }
        }
        if (bc.formatted && ((s[3] >> 12) & 7u) != ((t[3] >> 12) & 7u)) return false;
        const uint64_t src = gcn::buffer_base(s[0], s[1]), dst = gcn::buffer_base(t[0], t[1]);
        const uint64_t n = std::min<uint64_t>(uint64_t{x} * bc.threads, t[2]);  // (a store past dst's records is dropped)
        if (src == 0 || dst == 0 || n > s[2]) return false;  // (past src's records it would store zeros)
        if (n == 0) return true;
        const uint64_t bytes = n * 4;
        if (!copy_after(dst, src, bytes)) return false;
        const uint64_t carried = stats.target_copies;
        copy_target_image(src, dst, bytes);
        if (frame_traced()) {
            std::fprintf(stderr, "[ps4] frame %ld: copy 0x%llx -> 0x%llx, %llu bytes%s\n", frames_read, static_cast<unsigned long long>(src),
                         static_cast<unsigned long long>(dst), static_cast<unsigned long long>(bytes),
                         stats.target_copies != carried ? " (a target)" : "");
        }
        ++stats.buffer_copies;
        static std::set<uint64_t> told;  // (with the renderer's lock)
        if (told.insert(cs.program).second) {
            std::fprintf(stderr, "[ps4] GPU: copy program %016llx runs as a buffer copy (0x%llx -> 0x%llx, %llu bytes%s; said once)\n",
                         static_cast<unsigned long long>(cs.program), static_cast<unsigned long long>(src),
                         static_cast<unsigned long long>(dst), static_cast<unsigned long long>(bytes),
                         stats.target_copies != carried ? ", a target with it" : "");
        }
        return true;
    }

    // A dispatch of a fill program (gcn::Translation::BufferFill) as a memory fill, and a colour
    // target the memory holds cleared to the same bytes: titles clear targets so, and the bytes
    // of a target are in its image here. False (the shader runs) when the value is not to be
    // had now (a GPU write to it is pending) or the element is not one repeated dword.
    bool fill_dispatch(const PreparedStage& cs, uint32_t x, uint32_t y, uint32_t z) {
        const gcn::Translation::BufferFill& bf = cs.translation->buffer_fill;
        if (y != 1 || z != 1) return false;
        uint32_t vv[4], t[4];
        for (int k = 0; k < 4; ++k) {
            vv[k] = source_value(cs, cs.translation->bindings[bf.value_binding].descriptor[k]);
            t[k] = source_value(cs, cs.translation->bindings[bf.dst_binding].descriptor[k]);
        }
        const uint64_t value_base = gcn::buffer_base(vv[0], vv[1]);
        const uint64_t value_at = value_base + bf.value_offset;
        if (value_base == 0 || !guest_readable(value_at, 16) || guest_write_pending(value_at, 16)) return false;
        uint32_t xyzw[4];
        std::memcpy(xyzw, reinterpret_cast<const void*>(static_cast<uintptr_t>(value_at)), 16);
        // V#: stride [61:48], SWIZZLE_ENABLE [63], NUM_FORMAT [110:108], DATA_FORMAT [114:111],
        // ADD_TID_ENABLE [119].
        const uint32_t stride = (t[1] >> 16) & 0x3FFFu;
        if ((t[1] >> 31) != 0 || ((t[3] >> 23) & 1u) != 0) return false;
        uint32_t element[4] = {};
        uint32_t element_bytes = 0;
        if (bf.formatted) {
            const uint32_t dfmt = (t[3] >> 15) & 0xFu, nfmt = (t[3] >> 12) & 7u;
            if (bf.components == 1 && dfmt != 4) return false;  // (x alone of a wider element)
            element_bytes = encode_element(dfmt, nfmt, xyzw, element);
        } else {
            element_bytes = bf.components * 4;
            std::memcpy(element, xyzw, element_bytes);
        }
        if (element_bytes == 0 || stride != element_bytes) return false;
        for (uint32_t i = 1; i < element_bytes / 4; ++i) {
            if (element[i] != element[0]) return false;
        }
        if (element_bytes < 4) return false;
        const uint64_t dst = gcn::buffer_base(t[0], t[1]);
        const uint64_t n = std::min<uint64_t>(uint64_t{x} * bf.per_group, t[2]);
        if (dst == 0) return false;
        if (n == 0) return true;
        const uint64_t bytes = n * stride;
        if (!fill_after(dst, element[0], bytes)) return false;
        const bool cleared = clear_target_from_memory(dst, bytes);
        ++stats.buffer_fills;
        static std::set<uint64_t> told;  // (with the renderer's lock)
        if (told.insert(cs.program).second) {
            std::fprintf(stderr, "[ps4] GPU: fill program %016llx runs as a memory fill (0x%llx, %llu bytes of %08x%s; said once)\n",
                         static_cast<unsigned long long>(cs.program), static_cast<unsigned long long>(dst),
                         static_cast<unsigned long long>(bytes), element[0], cleared ? ", a target cleared with it" : "");
        }
        if (frame_traced()) {
            std::fprintf(stderr, "[ps4] frame %ld: fill 0x%llx, %llu bytes of %08x%s\n", frames_read, static_cast<unsigned long long>(dst),
                         static_cast<unsigned long long>(bytes), element[0], cleared ? " (a target)" : "");
        }
        return true;
    }

    // After a uniform fill of [address, address + bytes): a colour target there that the fill
    // covers takes the filled bytes (copied from the memory: every texel is the same, so the
    // surface's tiling does not matter).
    bool clear_target_from_memory(uint64_t address, uint64_t bytes) {
        const auto it = targets.find(address);
        if (it == targets.end()) return false;
        Target& t = it->second;
        const uint32_t texel = texel_bytes(t.format);
        const uint64_t surface = uint64_t{t.pitch} * std::max(t.rows, t.height) * texel;
        if (texel == 0 || surface == 0 || bytes < surface || bytes < uint64_t{t.width} * t.height * texel) return false;
        uint64_t span_bytes = uint64_t{t.width} * t.height * texel;
        Span s;
        if (!whole_span(address, span_bytes, &s) || s.offset % std::max<uint32_t>(texel, 4) != 0) return false;
        end_pass();
        barrier();
        VkBufferImageCopy region{};
        region.bufferOffset = s.offset;
        region.bufferRowLength = t.width;
        region.bufferImageHeight = t.height;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {t.width, t.height, 1};
        d.vkCmdCopyBufferToImage(cmd, s.buffer, t.image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
        barrier();
        ++t.version;
        ++stats.target_clears;
        return true;
    }

    // After `bytes` of memory were copied from `src` to `dst`: a colour or depth target at `src`
    // that the copy covers gets a twin at `dst` holding the same picture.
    void copy_target_image(uint64_t src, uint64_t dst, uint64_t bytes) {
        for (std::map<uint64_t, Target>* kind : {&targets, &depth_targets}) {
            const auto from = kind->find(src);
            if (from == kind->end()) continue;
            const Target& f = from->second;
            const uint64_t surface = uint64_t{f.pitch} * std::max(f.rows, f.height) * texel_bytes(f.format);
            if (surface == 0 || bytes < surface) continue;
            auto to = kind->find(dst);
            if (to != kind->end() && (to->second.format != f.format || to->second.width != f.width || to->second.height != f.height)) {
                park(dst, to->second);
                kind->erase(to);
                to = kind->end();
            }
            if (to == kind->end()) {
                Target n;
                n.format = f.format;
                n.width = f.width;
                n.height = f.height;
                n.pitch = f.pitch;
                n.rows = f.rows;
                n.fitted = f.fitted;
                n.swap = f.swap;
                if (f.depth) make_depth_image(n);
                else make_colour_image(n);
                note_target_base(dst);
                to = kind->emplace(dst, n).first;
            }
            Target& d_t = to->second;
            end_pass();
            barrier();
            VkImageCopy region{};
            const VkImageAspectFlags aspects = !f.depth ? VK_IMAGE_ASPECT_COLOR_BIT
                                                        : VK_IMAGE_ASPECT_DEPTH_BIT | (f.stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
            region.srcSubresource = region.dstSubresource = {aspects, 0, 0, 1};
            region.extent = {f.width, f.height, 1};
            d.vkCmdCopyImage(cmd, f.image, VK_IMAGE_LAYOUT_GENERAL, d_t.image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
            barrier();
            ++d_t.version;
            ++stats.target_copies;
        }
    }

    void dispatch(const PreparedStage& cs, uint32_t x, uint32_t y, uint32_t z, uint64_t indirect) {
        if (indirect == 0 && (x == 0 || y == 0 || z == 0)) return;
        dump_before(cs.program, 0);
        if (frame_traced()) trace_pass(cs.program, 0, 0, nullptr);
        if (indirect == 0 && cs.translation->buffer_copy.is && copy_dispatch(cs, x, y, z)) return;
        if (indirect == 0 && cs.translation->buffer_fill.is && fill_dispatch(cs, x, y, z)) return;
        if (ring_used > kRingBytes / 2 || sets_used + 1 > kMaxSets / 2) flush();
        begin();
        struct Guard {
            bool& flag;
            explicit Guard(bool& f) : flag(f) { flag = true; }
            ~Guard() { flag = false; }
        } guard(in_draw);
        set_offsets.clear();  // (none: a dispatch's set has no dynamic offsets)
        const VkDescriptorSet set = stage_set(cs, 0, VK_SHADER_STAGE_COMPUTE_BIT, {});
        VkPipelineLayout layout;
        const VkPipeline pipe = compute_pipeline(cs.translation, cs.program, &layout);
        Span args{};
        if (indirect != 0) {
            uint64_t n = 12;
            args = guest_span(indirect, &n);
            if (Span sh; args.buffer != ring && shadow_span(indirect, 12, false, &sh)) args = sh;
            if (n < 12) throw std::runtime_error("indirect dispatch arguments past mapped memory");
            access_buffer(indirect, 12, true, false);
        }
        end_pass();
        // Earlier work's writes must be visible to this dispatch, and its own must not race
        // what earlier work reads: a barrier, unless the work since the last one is dispatches
        // only and none of them touches what this one does (dispatch_needs_barrier).
        if (dispatch_needs_barrier()) {
            barrier();
        } else {
            ++stats.barriers_spared;
        }
        note_dispatch_accesses();
        d.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        d.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
        Slot& sl = slots[current];
        const bool timed = profiling && sl.profiled.size() < kProfiledDraws;  // as a (cs, kComputeMark) pair
        if (timed) d.vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, sl.queries, static_cast<uint32_t>(sl.profiled.size() * 2));
        if (d.vkCmdSetCheckpointNV != nullptr) {
            checkpoint("dispatch cs %016llx %ux%ux%u%s", static_cast<unsigned long long>(cs.program), x, y, z, indirect != 0 ? " indirect" : "");
        }
        if (indirect != 0) {
            d.vkCmdDispatchIndirect(cmd, args.buffer, args.offset);
        } else {
            d.vkCmdDispatch(cmd, x, y, z);
        }
        if (d.vkCmdSetCheckpointNV != nullptr) checkpoint("dispatch done");
        if (timed) {
            d.vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, sl.queries, static_cast<uint32_t>(sl.profiled.size() * 2 + 1));
            sl.profiled.emplace_back(cs.program, kComputeMark);
        }
        // (Its writes are made visible by whoever reads next: every dispatch, render pass,
        // transfer and read-back begins with a barrier.)
        dirty = true;
        ++stats.dispatched;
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
        const VkDeviceSize at = ring_base + ring_used;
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

    void make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags flags, VkBuffer* buf, void** mapped,
                     VkDeviceMemory* memory_out = nullptr) {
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
        if (memory_out != nullptr) *memory_out = mem;
    }

    VkImage make_image(VkFormat format, uint32_t w, uint32_t h, VkImageUsageFlags usage, VkImageView* view,
                       VkDeviceMemory* memory_out = nullptr, VkDeviceSize* bytes_out = nullptr) {
        return make_image_ex(format, w, h, 1, 1, gcn::ImageView::D2, usage, VK_IMAGE_ASPECT_COLOR_BIT, view, memory_out, bytes_out);
    }

    // An image of `layers` slices (or `depth` for 3D) with one level, and a view of kind `vt`.
    std::unordered_map<uint64_t, bool> image_support;  // (format, type, flags, usage) -> the GPU has such images
    VkImage make_image_ex(VkFormat format, uint32_t w, uint32_t h, uint32_t depth, uint32_t layers, gcn::ImageView vt,
                          VkImageUsageFlags usage, VkImageAspectFlags aspect, VkImageView* view,
                          VkDeviceMemory* memory_out = nullptr, VkDeviceSize* bytes_out = nullptr, uint32_t mip_levels = 1) {
        const bool one_d = vt == gcn::ImageView::D1 || vt == gcn::ImageView::D1Array;
        const bool cube = vt == gcn::ImageView::Cube || vt == gcn::ImageView::CubeArray;
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
        // Render targets may be read with another component type (alias_format).
        if (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ici.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        ici.imageType = one_d ? VK_IMAGE_TYPE_1D : vt == gcn::ImageView::D3 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
        ici.format = format;
        ici.extent = {w, h, depth};
        ici.mipLevels = mip_levels;
        ici.arrayLayers = layers;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = usage;
        if (feedback_loops && (usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) != 0) {
            ici.usage |= VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
        }
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        // The GPU must support the combination (a block-compressed 1D image is not one any
        // desktop GPU has; made anyway, the image was whatever the driver made of it).
        const uint64_t combination = (uint64_t{static_cast<uint32_t>(format)} << 32) | (uint64_t{ici.imageType} << 28) | (ici.flags << 20) | ici.usage;
        auto supported = image_support.find(combination);
        if (supported == image_support.end()) {
            VkImageFormatProperties props;
            const VkResult r = d.vkGetPhysicalDeviceImageFormatProperties(d.gpu, format, ici.imageType, ici.tiling, ici.usage, ici.flags, &props);
            supported = image_support.emplace(combination, r == VK_SUCCESS).first;
        }
        if (!supported->second) {
            throw std::runtime_error("this GPU has no " + std::string(one_d ? "1D" : ici.imageType == VK_IMAGE_TYPE_3D ? "3D" : "2D") +
                                     " images of format " + std::to_string(static_cast<int>(format)));
        }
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
        static const VkImageViewType types[] = {VK_IMAGE_VIEW_TYPE_1D, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_3D,
                                                VK_IMAGE_VIEW_TYPE_CUBE, VK_IMAGE_VIEW_TYPE_1D_ARRAY, VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                                VK_IMAGE_VIEW_TYPE_CUBE_ARRAY};
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = image;
        vci.viewType = types[static_cast<uint32_t>(vt)];
        vci.format = format;
        vci.subresourceRange = {aspect, 0, mip_levels, 0, layers};
        vk::check(d.vkCreateImageView(d.device, &vci, nullptr, view), "vkCreateImageView");
        return image;
    }

    // Every image stays in GENERAL layout; a full barrier orders transfers and render passes.
    // ---- which dispatches need a barrier before them ----
    // A barrier orders everything before it against everything after. Between two dispatches
    // it is only needed when one reads what the other writes; a title's compute queue runs
    // hundreds of small independent ones a frame (one a skinned mesh), and a barrier each made
    // the GPU finish one before starting the next (20-30 us each: half the GPU's time).
    // Two dispatches that both only store to a range need none: the test title's skinning jobs
    // all bind the same output pools for writing and take their part of them with an atomic
    // counter on the GDS, so by ranges every one of them "wrote what the last one wrote".
    // (Stores of two such dispatches to the very same bytes are then not ordered.)
    //
    // run_reads / run_writes: what the dispatches recorded since the last barrier touch -
    // buffers as 64 KiB pages of guest memory, images by their guest address. They are valid
    // (run_known) only while nothing but dispatches was recorded since that barrier: draws,
    // transfers, uploads and new images are not tracked, so each of them ends the run.
    struct KeySet {
        std::vector<uint64_t> keys;
        std::vector<uint32_t> stamps;
        uint32_t stamp = 1;
        KeySet() : keys(4096), stamps(4096, 0) {}
        void clear() {
            if (++stamp == 0) {
                std::fill(stamps.begin(), stamps.end(), 0u);
                stamp = 1;
            }
            used = 0;
        }
        std::size_t used = 0;
        std::size_t slot(uint64_t key) const {
            std::size_t i = static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> 40) & (keys.size() - 1);
            while (stamps[i] == stamp && keys[i] != key) i = (i + 1) & (keys.size() - 1);
            return i;
        }
        bool has(uint64_t key) const { return stamps[slot(key)] == stamp; }
        // False when the set is full (the caller then gives the run up).
        bool add(uint64_t key) {
            const std::size_t i = slot(key);
            if (stamps[i] == stamp) return true;
            if (used * 2 >= keys.size()) return false;
            keys[i] = key;
            stamps[i] = stamp;
            ++used;
            return true;
        }
    };
    KeySet run_reads, run_writes;
    bool run_known = false;
    static constexpr uint64_t kImageKey = 1ull << 63, kGdsKey = (1ull << 62) | 1, kTessKey = (1ull << 62) | 2;
    // A tessellated draw's buffers (tess_prepass): the LDS of its HS threadgroups, its control
    // points' vertex indices, its patches' tess factors - upload-ring space for this draw.
    struct TessBuffers {
        struct Part {
            Span span{};
            VkDeviceSize bytes = 0;
        };
        Part lds, indices, factors;
    } tess_buffers;
    struct Access {
        uint64_t first, last;  // keys first..last
        bool read, write;      // loads (or samples); stores or atomic updates
    };
    std::vector<Access> set_accesses;  // what stage_set bound for the stage being recorded
    void access_buffer(uint64_t address, uint64_t bytes, bool read, bool write) {
        if (bytes != 0) set_accesses.push_back({address >> kPageShift, (address + bytes - 1) >> kPageShift, read, write});
    }
    // (A stored image may be loaded by the same shader: counted as read too.)
    void access_image(uint64_t address, bool write) { set_accesses.push_back({kImageKey | address, kImageKey | address, true, write}); }
    void end_run() {
        run_known = false;
        run_reads.clear();
        run_writes.clear();
    }
    bool dispatch_needs_barrier() const {
        if (!run_known) return true;
        for (const Access& a : set_accesses) {
            if (a.last - a.first > 4096) return true;  // (too large to look up page by page)
            for (uint64_t k = a.first; k <= a.last; ++k) {
                if ((a.read && run_writes.has(k)) || (a.write && run_reads.has(k))) return true;
            }
        }
        return false;
    }
    // After the decision (and the barrier, which ended the run before): this dispatch's own.
    void note_dispatch_accesses() {
        bool fits = true;
        for (const Access& a : set_accesses) {
            if (a.last - a.first > 4096) fits = false;
            for (uint64_t k = a.first; fits && k <= a.last; ++k) {
                fits = (!a.read || run_reads.add(k)) && (!a.write || run_writes.add(k));
            }
        }
        if (fits) {
            run_known = true;
        } else {
            end_run();
        }
    }

    void barrier() {
        end_run();
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        d.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0,
                               nullptr, 0, nullptr);
        if (d.vkCmdSetCheckpointNV != nullptr) checkpoint("barrier done");
    }

    // ---- video-memory copies of read-only buffers ----
    // Guest memory is host memory the GPU reads over the bus. A buffer a shader only reads (and
    // an index buffer) is copied into video memory once and bound from there while nothing has
    // written it since: CPU writes are caught by libkernel's guest_watch (the range is made
    // read-only until a write), GPU writes (shader stores, the command processor's GPU-side
    // writes) drop the copies of the pages they touch (mark_gpu_written). A range the GPU writes
    // in work not finished yet is bound in place (gpu_write_pending). Copies are made by the
    // GPU at the start of the submission that first binds them (the slot's prologue).
    // PS4RL_RESIDENT_BUFFERS=0 binds everything in place.
    static constexpr uint64_t kPageShift = 16;
    static constexpr uint64_t kCachedBufferBytes = 4ull << 20;  // larger buffers stay in place
    static constexpr uint64_t kRingCopyBytes = 4096;            // unwatchable ones up to this go into the upload ring
    static constexpr VkDeviceSize kResidentChunk = 64ull << 20;
    static constexpr uint32_t kResidentClasses = 15;            // 256 B .. 4 MiB blocks
    // 64 KiB page -> 1 + the last submission writing it (0: none), directly indexed for guest
    // addresses (40 bits: 1 GiB blocks made as written) - a hash map here cost a tenth of the
    // compute queue's recording, written ranges being many pages. Other host addresses (the GDS)
    // go to a map.
    struct PageEpochs {
        static constexpr uint64_t kBlockShift = 14, kBlocks = uint64_t{1} << (40 - 16 - kBlockShift);
        std::vector<std::unique_ptr<uint64_t[]>> blocks = std::vector<std::unique_ptr<uint64_t[]>>(kBlocks);
        std::unordered_map<uint64_t, uint64_t> others;
        uint64_t get(uint64_t page) const {
            const uint64_t b = page >> kBlockShift;
            if (b >= kBlocks) {
                const auto it = others.find(page);
                return it != others.end() ? it->second : 0;
            }
            return blocks[b] ? blocks[b][page & ((uint64_t{1} << kBlockShift) - 1)] : 0;
        }
        void set(uint64_t page, uint64_t value) {
            const uint64_t b = page >> kBlockShift;
            if (b >= kBlocks) {
                others[page] = value;
                return;
            }
            if (!blocks[b]) blocks[b] = std::make_unique<uint64_t[]>(uint64_t{1} << kBlockShift);  // (zeroed)
            blocks[b][page & ((uint64_t{1} << kBlockShift) - 1)] = value;
        }
    };
    PageEpochs gpu_written;
    bool ring_vram = false;
    const bool buffer_cache = [] {
        const char* v = std::getenv("PS4RL_RESIDENT_BUFFERS");
        return v == nullptr || *v != '0';
    }();
    VkDeviceSize resident_budget = 0;  // set in init()
    struct ResidentChunk {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize used = 0;
    };
    std::vector<ResidentChunk> resident_chunks;
    struct Block {
        uint32_t chunk = 0;
        VkDeviceSize offset = 0;
        uint32_t cls = 0;
    };
    std::vector<Block> resident_free[kResidentClasses];
    std::deque<std::pair<uint64_t, Block>> resident_retiring;  // free once their last user finished
    struct ResidentKey {
        uint64_t base, bytes;
        bool operator==(const ResidentKey& o) const { return base == o.base && bytes == o.bytes; }
    };
    struct ResidentHash {
        std::size_t operator()(const ResidentKey& k) const {
            uint64_t h = (k.base >> 2) * 0x9E3779B97F4A7C15ull ^ k.bytes * 0xC2B2AE3D27D4EB4Full;
            return static_cast<std::size_t>(h ^ (h >> 29));
        }
    };
    struct Resident {
        Block block;
        uint64_t generation = 0;  // guest_watch generation the copy is known clean at
        uint64_t used = 0;        // last submission binding it
        uint64_t print = 0;       // PS4RL_VERIFY_COPIES: its bytes' hash when it was made
    };
    // PS4RL_VERIFY_COPIES=1: every time a video-memory copy is bound again, the memory it was
    // made from is hashed and compared with what it was then - a difference is a write the guest
    // watch did not see (the copy is stale: said, counted, and made again). Slow; to find out
    // whether a misdrawn frame owes to one.
    const bool verify_copies = [] {
        const char* v = std::getenv("PS4RL_VERIFY_COPIES");
        return v != nullptr && *v != '\0' && *v != '0';
    }();
    uint64_t stale_copies = 0;
    // PS4RL_VERIFY_INPLACE=1: read-only buffers the GPU reads in place (guest memory, as it is
    // when the GPU gets there) are hashed when a draw binds them and again when the submission
    // goes to the queue; a difference is a CPU write before the GPU even started (said, counted).
    const bool verify_inplace = [] {
        const char* v = std::getenv("PS4RL_VERIFY_INPLACE");
        return v != nullptr && *v != '\0' && *v != '0';
    }();
    std::vector<std::array<uint64_t, 3>> inplace_reads;  // base, bytes, hash when bound
    uint64_t inplace_changed = 0, inplace_checked = 0;
    static uint64_t bytes_hash(uint64_t base, uint64_t bytes) {
        const auto* p = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(base));
        uint64_t h = 0xCBF29CE484222325ull;
        uint64_t i = 0;
        for (; i + 8 <= bytes; i += 8) {
            uint64_t w;
            std::memcpy(&w, p + i, 8);
            h = (h ^ w) * 0x100000001B3ull;
            h ^= h >> 32;
        }
        for (; i < bytes; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
        return h;
    }
    FlatMap<ResidentKey, Resident, ResidentHash> residents;
    std::unordered_map<uint64_t, std::vector<ResidentKey>> resident_pages;  // 64 KiB page -> copies there
    std::vector<uint64_t> resident_bits = std::vector<uint64_t>((uint64_t{1} << (40 - kPageShift)) / 64, 0);  // pages in it (40 bits)
    bool may_have_residents(uint64_t p) const {
        return p >= (uint64_t{1} << (40 - kPageShift)) || ((resident_bits[p >> 6] >> (p & 63)) & 1u) != 0;
    }
    // 64 KiB pages guest_watch refused (bound in place), one bit each: GPU addresses have 40 bits.
    std::vector<uint64_t> unwatchable = std::vector<uint64_t>((uint64_t{1} << (40 - kPageShift)) / 64, 0);
    bool watchable(uint64_t base, uint64_t bytes) const {
        const uint64_t last = std::min((base + bytes - 1) >> kPageShift, (uint64_t{1} << (40 - kPageShift)) - 1);
        for (uint64_t p = base >> kPageShift; p <= last; ++p) {
            if ((unwatchable[p >> 6] >> (p & 63)) & 1u) return false;
        }
        return true;
    }
    VkDeviceSize resident_used = 0;
    std::map<std::pair<VkBuffer, VkBuffer>, std::vector<VkBufferCopy>> cache_regions;  // (source, chunk) -> copies, at flush
    void mark_gpu_written(uint64_t address, uint64_t bytes) {
        if (bytes == 0) return;
        trace_writer(address, "a buffer store or command-processor write (bytes, 0)", bytes, 0, bytes);
        htile_written(address, bytes);
        const bool residents_there = !resident_pages.empty();
        for (uint64_t p = address >> kPageShift; p <= (address + bytes - 1) >> kPageShift; ++p) {
            gpu_written.set(p, epoch + 1);
            if (residents_there && may_have_residents(p)) drop_residents(p);
        }
    }
    static uint32_t resident_class(VkDeviceSize bytes) {
        uint32_t cls = 0;
        while ((VkDeviceSize{256} << cls) < bytes) ++cls;
        return cls;
    }
    void retire_block(const Block& b, uint64_t last_use) {
        resident_used -= VkDeviceSize{256} << b.cls;
        resident_retiring.emplace_back(last_use, b);
    }
    // The copies with bytes in 64 KiB page `p` are stale (the GPU writes there).
    void drop_residents(uint64_t p) {
        const auto it = resident_pages.find(p);
        if (it == resident_pages.end()) return;
        for (const ResidentKey& k : it->second) {
            const Resident* r = residents.find(k);
            if (r == nullptr) continue;
            retire_block(r->block, epoch);  // (bound through remembered bindings, `used` lags)
            residents.erase(k);
            ++residents_version;
        }
        resident_pages.erase(it);  // (other pages' lists keep stale keys: looked up and skipped)
        if (p < (uint64_t{1} << (40 - kPageShift))) resident_bits[p >> 6] &= ~(uint64_t{1} << (p & 63));
    }
    bool resident_alloc(VkDeviceSize bytes, Block* out) {
        while (!resident_retiring.empty() && resident_retiring.front().first < finished) {
            const Block& b = resident_retiring.front().second;
            resident_free[b.cls].push_back(b);
            resident_retiring.pop_front();
        }
        const uint32_t cls = resident_class(bytes);
        const VkDeviceSize size = VkDeviceSize{256} << cls;
        if (resident_used + size > resident_budget) {
            // Over budget: drop the copies bound longest ago (not by work still running).
            std::vector<std::pair<uint64_t, ResidentKey>> old;
            residents.for_each([&](const ResidentKey& k, const Resident& r) {
                if (r.used < finished) old.emplace_back(r.used, k);
            });
            std::sort(old.begin(), old.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
            VkDeviceSize freed = 0;
            for (const auto& [used, k] : old) {
                if (freed >= std::max(size, resident_budget / 8)) break;
                const Resident* r = residents.find(k);
                freed += VkDeviceSize{256} << r->block.cls;
                retire_block(r->block, epoch);
                residents.erase(k);
                ++residents_version;
            }
            if (resident_used + size > resident_budget) return false;
        }
        if (!resident_free[cls].empty()) {
            *out = resident_free[cls].back();
            resident_free[cls].pop_back();
            resident_used += size;
            return true;
        }
        for (uint32_t c = 0; c < resident_chunks.size(); ++c) {
            ResidentChunk& ch = resident_chunks[c];
            const VkDeviceSize at = (ch.used + size - 1) / size * size;  // blocks aligned to their size
            if (at + size > kResidentChunk) continue;
            ch.used = at + size;
            *out = Block{c, at, cls};
            resident_used += size;
            return true;
        }
        if (VkDeviceSize{resident_chunks.size() + 1} * kResidentChunk > resident_budget + kResidentChunk) return false;
        ResidentChunk ch;
        make_buffer(kResidentChunk, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &ch.buffer, nullptr, &ch.memory);
        ch.used = size;
        resident_chunks.push_back(ch);
        *out = Block{static_cast<uint32_t>(resident_chunks.size() - 1), 0, cls};
        resident_used += size;
        return true;
    }
    // A video-memory copy of the `bytes` of guest memory at `base` (imported as `src`): the one
    // made before if nothing wrote the range since, else a new one, copied by this submission's
    // prologue. False when the range cannot be watched or the budget is used up (bound in place).
    bool buffer_copy(uint64_t base, const Span& src, VkDeviceSize bytes, Span* out) {
        namespace gw = ps4::libkernel::guest_watch;
        if (resident_chunks.empty() && resident_budget == 0) return false;
        if (!watchable(base, bytes)) return false;
        const ResidentKey key{base, bytes};
        if (Resident* found = residents.find(key); found != nullptr) {
            Resident& r = *found;
            const uint64_t now = gw::generation();
            bool clean = r.generation == now || !gw::written_since(base, base + bytes, r.generation);
            if (clean && verify_copies && bytes_hash(base, bytes) != r.print) {
                clean = false;
                if (++stale_copies <= 64) {
                    std::fprintf(stderr, "[ps4] GPU: the video-memory copy of 0x%llx (%llu bytes) is stale: the memory changed unseen by the guest watch\n",
                                 static_cast<unsigned long long>(base), static_cast<unsigned long long>(bytes));
                }
            }
            if (clean) {
                r.generation = now;
                r.used = epoch;
                *out = {resident_chunks[r.block.chunk].buffer, r.block.offset};
                ++stats.resident_hits;
                return true;
            }
            retire_block(r.block, epoch);  // the CPU wrote it: copied again below
            residents.erase(key);
            ++residents_version;
        }
        uint64_t generation = 0;
        if (!gw::watch(base, base + bytes, &generation)) {
            // (Remembered by page, so bindings there ask once.)
            const uint64_t last = std::min((base + bytes - 1) >> kPageShift, (uint64_t{1} << (40 - kPageShift)) - 1);
            for (uint64_t p = base >> kPageShift; p <= last; ++p) unwatchable[p >> 6] |= uint64_t{1} << (p & 63);
            return false;
        }
        Block b;
        if (!resident_alloc(bytes, &b)) return false;
        const VkBuffer chunk = resident_chunks[b.chunk].buffer;
        cache_regions[{src.buffer, chunk}].push_back(VkBufferCopy{src.offset, b.offset, bytes});
        residents.assign(key, Resident{b, generation, epoch, verify_copies ? bytes_hash(base, bytes) : 0});
        for (uint64_t p = base >> kPageShift; p <= (base + bytes - 1) >> kPageShift; ++p) {
            resident_pages[p].push_back(key);
            if (p < (uint64_t{1} << (40 - kPageShift))) resident_bits[p >> 6] |= uint64_t{1} << (p & 63);
        }
        stats.cached_bytes += bytes;
        *out = {chunk, b.offset};
        return true;
    }

    // ---- video-memory shadows of guest memory the GPU writes ----
    // Shaders writing guest memory wrote it over the bus, and later passes read it back the
    // same way (the test title's skinning: half the GPU time). A window of an imported
    // allocation that a shader writes gets a shadow in video memory the host can map
    // (resizable BAR), and every GPU access in the window - shader buffers, index buffers,
    // indirect arguments - goes to the shadow. Per 64 KiB page (libkernel's guest watch units):
    //  * Host: guest memory holds the current bytes; the shadow's are unknown. Uploaded (guest
    //    memory -> shadow) before a GPU access: in the submission's prologue, or inline when GPU
    //    writes to guest memory in unfinished work precede it.
    //  * Both: uploaded and watched; a CPU write (guest watch) sends it back to Host.
    //  * Gpu: a shader wrote the shadow, which is current; guest memory is owned (inaccessible),
    //    and the first CPU access fetches the page from the shadow (fetch_owned: waits for the
    //    GPU work that wrote it) and sends it back to Host.
    // Command-processor writes (labels, DMA) go to guest memory as before and to the shadow too
    // where the page is not Host. PS4RL_GPU_SHADOWS=0 leaves writes in guest memory.
    static constexpr uint64_t kShadowWindow = 1ull << 30;
    static constexpr uint32_t kBounces = 32;         // a page brought back this often
    static constexpr uint64_t kBounceEpochs = 4096;  //   within this many submissions stays in guest memory
    static constexpr std::size_t kWideRead = 8;  // uploads a read through the shadow may cost for each page it would otherwise bring back
    static constexpr uint64_t kShadowPage = ps4::libkernel::guest_watch::kUnit;
    enum class PageState : uint8_t { Host, Both, Gpu, Hot };
    struct ShadowPage {
        PageState state = PageState::Host;
        uint64_t generation = 0;     // guest watch generation (Both: watched; Gpu: owned)
        uint64_t write_epoch = 0;    // Gpu: last submission writing it
        uint64_t uploaded_epoch = ~0ull;  // Host pages that cannot be watched: uploaded in this submission
        bool hot = false;  // the guest watch would not own it (hot units stay hot): writes stay in place
        bool records = false;  // records on it are waiting to be copied back (flush_writebacks)
        // Host, with its bytes copied back to guest memory by this submission (pages_to_guest):
        // until it is done guest memory does not have them yet (fetch_owned waits for it).
        bool back = false;
        uint64_t back_epoch = 0;
        uint32_t bounces = 0;       // times it was brought back to guest memory since bounce_epoch
        uint64_t bounce_epoch = 0;
        // The guest addresses small records were bound at on it, and the part of a larger
        // written range that lies on it (an "edge"), each with the last submission binding it.
        uint64_t rec_lo = 0, rec_hi = 0, rec_epoch = 0;
        uint64_t edge_lo = 0, edge_hi = 0, edge_epoch = 0;
        bool edge_set = false, rec_set = false;
        // The parts of it written bindings cover in submission `written_epoch` (offsets in the
        // page; `written_whole` once there are too many): what an early fetch copies back.
        uint64_t written_epoch = ~0ull;
        uint8_t written_count = 0;
        bool written_whole = false;
        std::array<std::pair<uint32_t, uint32_t>, 6> written{};
    };
    struct Shadow {
        uint64_t base = 0, end = 0;  // guest range, inside one import
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint8_t* mapped = nullptr;
        VkBuffer source = VK_NULL_HANDLE;  // the import
        VkDeviceSize source_offset = 0;    // of `base` in it
        std::vector<ShadowPage> pages;
        uint64_t checked = 0;  // guest watch generation all pages were last known valid at
        // Ranges of pages last found Gpu and owned (those that can be), with the guest watch's
        // generation then: until it moves no unit was given back, so they still are, and the
        // guest watch need not be asked page by page (a lock and a lookup each - for the
        // title's 12 MiB skinning pool, bound by every job and many draws, 200 pages a time).
        // `all`: no page of the range is one that cannot be owned.
        struct Verified {
            std::size_t p0 = 0, p1 = 0;
            uint64_t generation = 0;
            bool all = false;
        };
        std::array<Verified, 8> verified{};
        uint32_t verified_next = 0;
        bool use_verified = true;
        const Verified* verified_at(std::size_t p0, std::size_t p1, uint64_t now) const {
            if (!use_verified) return nullptr;
            for (const Verified& v : verified) {
                if (v.generation == now && now != 0 && v.p0 == p0 && v.p1 == p1) return &v;
            }
            return nullptr;
        }
        void verify(std::size_t p0, std::size_t p1, uint64_t now, bool all) { verified[verified_next++ % verified.size()] = {p0, p1, now, all}; }
        void unverify() {  // a page left Gpu without the guest watch's generation moving (yet)
            for (Verified& v : verified) v.generation = 0;
        }
    };
    std::map<uint64_t, Shadow> shadows;  // by base
    // A written binding's part on each page of [p0, p1], for this submission (see `written`).
    void note_written(Shadow& sh, uint64_t address, uint64_t bytes, std::size_t p0, std::size_t p1) {
        for (std::size_t p = p0; p <= p1; ++p) {
            ShadowPage& pg = sh.pages[p];
            if (pg.hot) continue;
            if (pg.written_epoch != epoch) {
                pg.written_epoch = epoch;
                pg.written_count = 0;
                pg.written_whole = false;
            }
            if (pg.written_whole) continue;
            const uint64_t at = sh.base + p * kShadowPage;
            const uint64_t lo = std::max(address, at) - at, hi = std::min(address + bytes, at + kShadowPage) - at;
            bool merged = false;
            for (uint8_t k = 0; k < pg.written_count && !merged; ++k) {
                auto& r = pg.written[k];
                if (lo <= r.second && hi >= r.first) {
                    r = {static_cast<uint32_t>(std::min<uint64_t>(lo, r.first)), static_cast<uint32_t>(std::max<uint64_t>(hi, r.second))};
                    merged = true;
                }
            }
            if (merged) continue;
            if (pg.written_count == pg.written.size()) {
                pg.written_whole = true;
            } else {
                pg.written[pg.written_count++] = {static_cast<uint32_t>(lo), static_cast<uint32_t>(hi)};
            }
        }
    }
    bool shadows_on = false;
    // PS4RL_SHADOW_OFF=<letters>: parts of the shadow rules left out, to find which one a
    // misdrawn frame owes to: r records and edges (such stores stay in place), v the verified
    // ranges, c the whole-window check, b keeping bounced pages in guest memory, w wide reads in
    // place, e the renderer's own early fetches (it waits instead).
    const std::string shadow_off = [] {
        const char* v = std::getenv("PS4RL_SHADOW_OFF");
        return std::string(v != nullptr ? v : "");
    }();
    bool shadow_part_off(char c) const { return shadow_off.find(c) != std::string::npos; }
    uint32_t shadow_type = 0;
    VkDeviceSize shadow_budget = 0, shadow_bytes = 0;
    std::set<uint64_t> shadow_refused;  // window bases that will not get one
    // Hot pages, copied back to guest memory before the next command-processor write and at
    // the end of the submission (flush_writebacks).
    struct Writeback {
        Shadow* shadow;
        uint64_t offset, bytes;
    };
    std::vector<Writeback> writebacks;
    // ---- records: small written ranges on pages that cannot be owned ----
    // A compute job's own record (a few dozen to a few hundred bytes it reads and stores, on a
    // page of such records that the CPU also writes every frame) was read and written in system
    // memory, hundreds of jobs a frame. Such a range is written in the shadow instead: the CPU
    // copies its bytes in when it is bound, and the range is copied back with the others in
    // one transfer before anything else can read it (flush_writebacks: the next
    // command-processor write, a read of that page, the end of the submission). Only the bound
    // range is copied back, so the CPU's writes to the records around it are left alone - the
    // title must not write a record a job is still to store to, as on the console.
    //  * `live`: by 256-byte block, the last record there whose submission may not have
    //    finished: the shadow, not guest memory, is current for its range (not copied in again).
    //  * `inplace_written`: by page, the last submission the GPU wrote guest memory itself in
    //    (command-processor writes, stores left in place, pages copied back): until it
    //    finished, guest memory there cannot be copied in, and stores stay in place.
    //
    // A larger written range may end on such a page too (the title's second skinning pool
    // shares its last 64 KiB page with the first job records): its pages that can be owned are,
    // and its part on a page that cannot is an "edge", handled like a record - one a page,
    // kept in the page's entry (a block-by-block lookup of 32 KiB a job would cost more than
    // it saves). Left in place, the whole pool was written in system memory, and the page it
    // shares with the pool before it went from the shadow to guest memory and back every job.
    static constexpr uint64_t kRecordBytes = 4096;
    struct LiveRecord {
        uint64_t begin = 0, end = 0;  // guest addresses
        uint64_t epoch = 0;
    };
    std::unordered_map<uint64_t, LiveRecord> live;  // by address >> 8
    PageEpochs inplace_written;
    void mark_inplace(uint64_t address, uint64_t bytes) {
        for (uint64_t p = address >> kPageShift; bytes != 0 && p <= (address + bytes - 1) >> kPageShift; ++p) inplace_written.set(p, epoch + 1);
    }
    // Records and edges overlapping [address, address + bytes) whose copy back to guest memory
    // may not have happened yet (their submission unfinished): guest memory there is older than
    // the shadow until it has. Those copies are small ranges on pages the CPU writes too, so
    // they are not marked GPU-written page-wide (mark_gpu_written): the CPU's bytes around them
    // stay usable as they are.
    bool backs_pending(uint64_t address, uint64_t bytes) const {
        if (bytes == 0 || shadows.empty()) return false;
        auto it = shadows.upper_bound(address);
        if (it == shadows.begin()) return false;
        --it;
        const Shadow& sh = it->second;
        if (address >= sh.end || address + bytes <= sh.base) return false;
        const uint64_t lo = std::max(address, sh.base), hi = std::min(address + bytes, sh.end);
        for (std::size_t p = (lo - sh.base) / kShadowPage; p <= (hi - 1 - sh.base) / kShadowPage; ++p) {
            const ShadowPage& pg = sh.pages[p];
            if (pg.records) return true;  // (copied back only at the next flush_writebacks)
            if (pg.rec_set && pg.rec_epoch >= finished && lo < pg.rec_hi && pg.rec_lo < hi) return true;
            if (pg.edge_set && pg.edge_epoch >= finished && lo < pg.edge_hi && pg.edge_lo < hi) return true;
        }
        return false;
    }
    // Whether something the GPU has still to do writes guest memory in [address, address + bytes).
    bool guest_write_pending(uint64_t address, uint64_t bytes) const {
        return gpu_write_pending(address, bytes) || backs_pending(address, bytes);
    }
    bool inplace_pending(uint64_t address, uint64_t bytes) const {
        for (uint64_t p = address >> kPageShift; p <= (address + bytes - 1) >> kPageShift; ++p) {
            if (inplace_written.get(p) > finished) return true;
        }
        return false;
    }
    // Binds [address, address + bytes) of `sh` as a record, or says no (the store stays in place).
    bool record_span(Shadow& sh, uint64_t address, uint64_t bytes, std::size_t p0, std::size_t p1) {
        if (bytes > kRecordBytes) return false;
        for (std::size_t p = p0; p <= p1; ++p) {
            const ShadowPage& pg = sh.pages[p];
            if (pg.state == PageState::Gpu || pg.state == PageState::Hot) return false;
            if (pg.edge_set && pg.edge_epoch >= finished && address < pg.edge_hi && pg.edge_lo < address + bytes) return false;  // (on an edge: in place)
        }
        // The records already there: one holding the whole range (the shadow is current), none
        // (guest memory is), or a part of it - not handled: in place, after their copy back.
        // (A title writes a record again once the job that stored to it is done - it waited
        // for the GPU's label - so which submissions are finished has to be exact here: a
        // record taken for unfinished would keep the last job's bytes over the CPU's new ones.)
        for (uint64_t b = address >> 8; b <= (address + bytes - 1) >> 8; ++b) {
            const auto it = live.find(b);
            if (it != live.end() && it->second.epoch >= finished && it->second.epoch != epoch) {
                poll_finished();
                break;
            }
        }
        if (inplace_pending(address, bytes)) {
            poll_finished();
            if (inplace_pending(address, bytes)) return false;
        }
        bool held = false, clear = true;
        for (uint64_t b = address >> 8; b <= (address + bytes - 1) >> 8; ++b) {
            const auto it = live.find(b);
            if (it == live.end() || it->second.epoch < finished) continue;
            clear = false;
            held = it->second.begin <= address && address + bytes <= it->second.end;
            if (!held) break;
        }
        if (!held && !clear) {
            flush_writebacks();
            for (uint64_t b = address >> 8; b <= (address + bytes - 1) >> 8; ++b) live.erase(b);
            return false;
        }
        if (!held) {
            if (!guest_readable(address, bytes)) return false;
            std::memcpy(sh.mapped + (address - sh.base), reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), bytes);
        }
        if (live.size() > (1u << 16)) {  // forget the finished ones
            for (auto it = live.begin(); it != live.end();) it = it->second.epoch < finished ? live.erase(it) : std::next(it);
        }
        for (uint64_t b = address >> 8; b <= (address + bytes - 1) >> 8; ++b) {
            LiveRecord& r = live[b];
            if (r.epoch >= finished && r.begin <= address && address + bytes <= r.end) {
                r.epoch = epoch;  // (the larger record stays)
            } else {
                r = {address, address + bytes, epoch};
            }
        }
        writebacks.push_back({&sh, address - sh.base, bytes});
        for (std::size_t p = p0; p <= p1; ++p) {
            ShadowPage& pg = sh.pages[p];
            if (pg.state == PageState::Both) pg.state = PageState::Host;  // (the copy back writes guest memory)
            pg.records = true;
            if (!pg.rec_set || pg.rec_epoch < finished) {
                pg.rec_lo = address;
                pg.rec_hi = address + bytes;
            } else {
                pg.rec_lo = std::min(pg.rec_lo, address);
                pg.rec_hi = std::max(pg.rec_hi, address + bytes);
            }
            pg.rec_epoch = epoch;
            pg.rec_set = true;
        }
        ++stats.shadow_records;
        return true;
    }
    // Whether [address, address + bytes), the part of a larger written range on page `p` (one
    // that cannot be owned), can be an edge; edge_take then makes it one.
    bool edge_possible(Shadow& sh, std::size_t p, uint64_t address, uint64_t bytes) {
        ShadowPage& pg = sh.pages[p];
        if (pg.state == PageState::Gpu || pg.state == PageState::Hot) return false;
        if (pg.rec_set && pg.rec_epoch >= finished && address < pg.rec_hi && pg.rec_lo < address + bytes) {
            poll_finished();
            if (pg.rec_epoch >= finished) return false;  // (records the edge would cover)
        }
        if (pg.edge_set && pg.edge_epoch >= finished && pg.edge_epoch != epoch) poll_finished();
        if (inplace_pending(address, bytes)) {
            poll_finished();
            if (inplace_pending(address, bytes)) return false;
        }
        const bool live_edge = pg.edge_set && pg.edge_epoch >= finished;
        const bool held = live_edge && pg.edge_lo <= address && address + bytes <= pg.edge_hi;
        if (live_edge && !held && address < pg.edge_hi && pg.edge_lo < address + bytes) return false;  // (part of another edge)
        return held || guest_readable(address, bytes);
    }
    void edge_take(Shadow& sh, std::size_t p, uint64_t address, uint64_t bytes) {
        ShadowPage& pg = sh.pages[p];
        const bool held = pg.edge_set && pg.edge_epoch >= finished && pg.edge_lo <= address && address + bytes <= pg.edge_hi;
        if (!held) {
            std::memcpy(sh.mapped + (address - sh.base), reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), bytes);
            pg.edge_lo = address;
            pg.edge_hi = address + bytes;
        }
        pg.edge_epoch = epoch;
        pg.edge_set = true;
        writebacks.push_back({&sh, address - sh.base, bytes});
        if (pg.state == PageState::Both) pg.state = PageState::Host;
        pg.records = true;
        ++stats.shadow_records;
    }

    // The shadow holding [address, address + bytes), made for a write if it has none yet.
    Shadow* shadow_of(uint64_t address, uint64_t bytes, bool create) {
        if (!shadows_on || bytes == 0) return nullptr;
        auto it = shadows.upper_bound(address);
        if (it != shadows.begin()) {
            --it;
            if (address >= it->second.base && address + bytes <= it->second.end) return &it->second;
            if (address < it->second.end) return nullptr;  // straddles its end
        }
        if (!create) return nullptr;
        auto imp = imports.upper_bound(address);
        if (imp == imports.begin()) return nullptr;
        --imp;
        if (address < imp->first || address + bytes > imp->second.end) return nullptr;
        const uint64_t aligned = address & ~(kShadowWindow - 1);
        const uint64_t base = std::max<uint64_t>(imp->first, aligned), end = std::min<uint64_t>(imp->second.end, aligned + kShadowWindow);
        if (address + bytes > end || base % kShadowPage != 0) return nullptr;
        if (shadow_refused.count(base) != 0) return nullptr;
        for (const auto& [b, sh] : shadows) {
            if (b < end && base < sh.end) return nullptr;  // (an older window overlaps)
        }
        if (shadow_bytes + (end - base) > shadow_budget) {
            shadow_refused.insert(base);
            return nullptr;
        }
        Shadow sh;
        sh.base = base;
        sh.end = end;
        sh.source = imp->second.buffer;
        sh.source_offset = base - imp->first;
        sh.pages.resize((end - base + kShadowPage - 1) / kShadowPage);
        sh.use_verified = !shadow_part_off('v');
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = end - base;
        bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                    VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        vk::check(d.vkCreateBuffer(d.device, &bci, nullptr, &sh.buffer), "vkCreateBuffer");
        VkMemoryRequirements req;
        d.vkGetBufferMemoryRequirements(d.device, sh.buffer, &req);
        if ((req.memoryTypeBits & (1u << shadow_type)) == 0) {
            d.vkDestroyBuffer(d.device, sh.buffer, nullptr);
            shadow_refused.insert(base);
            return nullptr;
        }
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = shadow_type;
        if (d.vkAllocateMemory(d.device, &mai, nullptr, &sh.memory) != VK_SUCCESS) {
            d.vkDestroyBuffer(d.device, sh.buffer, nullptr);
            shadow_refused.insert(base);
            return nullptr;
        }
        vk::check(d.vkBindBufferMemory(d.device, sh.buffer, sh.memory, 0), "vkBindBufferMemory");
        void* mapped = nullptr;
        vk::check(d.vkMapMemory(d.device, sh.memory, 0, VK_WHOLE_SIZE, 0, &mapped), "vkMapMemory");
        sh.mapped = static_cast<uint8_t*>(mapped);
        shadow_bytes += end - base;
        ++stats.shadows;
        ++shadow_version;  // (guest memory in this window may stop being what the GPU reads)
        return &(shadows[base] = sh);
    }

    // Uploads page `p` of `sh` (guest memory -> shadow) before the work recorded from here on.
    void upload_page(Shadow& sh, std::size_t p) {
        const uint64_t at = sh.base + p * kShadowPage;
        const uint64_t bytes = std::min<uint64_t>(kShadowPage, sh.end - at);
        const VkBufferCopy region{sh.source_offset + p * kShadowPage, p * kShadowPage, bytes};
        if (sh.pages[p].records) flush_writebacks();  // (the copy would put guest memory's older bytes over them)
        if (guest_write_pending(at, bytes)) {
            // GPU writes to guest memory recorded earlier: the copy follows them.
            before_transfer();
            d.vkCmdCopyBuffer(cmd, sh.source, sh.buffer, 1, &region);
            after_transfer();
        } else {
            cache_regions[{sh.source, sh.buffer}].push_back(region);  // the submission's prologue
        }
        stats.shadow_uploaded += bytes;
    }

    // Makes the shadow's pages [p0, p1] current for a GPU access.
    void shadow_current(Shadow& sh, std::size_t p0, std::size_t p1) {
        namespace gw = ps4::libkernel::guest_watch;
        const uint64_t now = gw::generation();
        const bool unchanged = sh.checked == now && !shadow_part_off('c');
        for (std::size_t p = p0; p <= p1; ++p) {
            ShadowPage& pg = sh.pages[p];
            const uint64_t at = sh.base + p * kShadowPage, end = std::min<uint64_t>(at + kShadowPage, sh.end);
            if (pg.state == PageState::Hot) continue;  // (until its write-back)
            if (pg.state == PageState::Gpu) {
                if (unchanged || gw::owned_since(at, end, pg.generation)) continue;
                pg.state = PageState::Host;  // fetched by the CPU (or unmapped) since
            } else if (pg.state == PageState::Both) {
                if (unchanged || !gw::written_since(at, end, pg.generation)) continue;
                pg.state = PageState::Host;  // the CPU wrote it
            }
            if (pg.uploaded_epoch == epoch) continue;  // (unwatchable, uploaded for this submission)
            upload_page(sh, p);
            uint64_t generation = 0;
            if (gw::watch(at, end, &generation)) {
                pg.state = PageState::Both;
                pg.generation = generation;
                pg.uploaded_epoch = ~0ull;
            } else {
                pg.uploaded_epoch = epoch;
            }
        }
        // (Every page checked against `now`: later checks may skip the guest watch until
        // something moves its generation.)
        if (p0 == 0 && p1 + 1 == sh.pages.size()) sh.checked = now;
    }

    // The Gpu pages of [p0, p1] back to guest memory, and Host from here on: the GPU copies
    // them, after the work recorded so far. The CPU cannot touch them meanwhile (they are
    // owned), and one it then touches is given back once the copy is done (fetch_owned).
    // True if any was Gpu.
    bool pages_to_guest(Shadow& sh, std::size_t p0, std::size_t p1) {
        bool any = false;
        for (std::size_t p = p0; p <= p1; ++p) {
            ShadowPage& pg = sh.pages[p];
            if (pg.state != PageState::Gpu) continue;
            if (!any) before_transfer();
            any = true;
            const uint64_t at = sh.base + p * kShadowPage;
            const VkBufferCopy region{p * kShadowPage, sh.source_offset + p * kShadowPage, std::min<uint64_t>(kShadowPage, sh.end - at)};
            d.vkCmdCopyBuffer(cmd, sh.buffer, sh.source, 1, &region);
            pg.state = PageState::Host;
            pg.back = true;
            pg.back_epoch = epoch;
            // A page brought back again and again stays in guest memory (hot, as one the
            // guest watch gave up on): narrower accesses took it into video memory, and each
            // wider one that had to stay in place (a range with a page the CPU writes too)
            // brought it back - for a title's 12 MiB pool, bound whole by its jobs and in
            // parts by others, thousands of pages each way every second, 3 GiB in five. Now
            // and then, bringing it back costs less than keeping it out.
            if (epoch - pg.bounce_epoch > kBounceEpochs) {
                pg.bounce_epoch = epoch;
                pg.bounces = 0;
            }
            if (++pg.bounces >= kBounces && !pg.hot && !shadow_part_off('b')) {
                pg.hot = true;
                ++stats.shadow_kept_out;
            }
            // (A GPU write to guest memory like any: what copies guest memory in - the
            // submission's prologue, the CPU into the ring, video-memory copies - must come
            // after it, or it takes the bytes from before and carries them back.)
            mark_gpu_written(at, region.size);
            mark_inplace(at, region.size);
            ++stats.shadow_pages_back;
        }
        if (any) after_transfer();
        return any;
    }

    // A GPU access to [address, address + bytes) through its shadow: true and `*out` (the
    // shadow, at the address's offset), or false - guest memory, in place, is current.
    //  * Reads use the shadow only where a page in the range is Gpu or Hot (the shadow is newer).
    //    Unless that would cost far more than it saves: a range with a few such pages among
    //    many the CPU writes too often to be watched (a title's whole per-frame heap, bound
    //    as one buffer, with one page a compute job wrote) had every one of those uploaded
    //    for every submission reading it - 17 MiB a time for one page of 64 KiB. There the few
    //    go back to guest memory and the range is read in place (kWideRead).
    //  * Writes hand the pages to the GPU: guest memory is owned (inaccessible to the CPU) until
    //    the CPU touches it, so the shadow can be copied back whole then. A page that cannot be
    //    owned (the CPU writes it again and again: a hot unit) keeps the write in guest memory,
    //    in place, as without shadows - copying a written range back later would undo CPU
    //    writes made meanwhile to bytes the shader did not write. Gpu pages in such a range go
    //    back to guest memory first.
    bool shadow_span(uint64_t address, uint64_t bytes, bool write, Span* out) {
        namespace gw = ps4::libkernel::guest_watch;
        Shadow* sh = shadow_of(address, bytes, write);
        if (sh == nullptr) return false;
        const std::size_t p0 = (address - sh->base) / kShadowPage, p1 = (address + bytes - 1 - sh->base) / kShadowPage;
        if (!write) {
            const uint64_t now = gw::generation();
            if (const Shadow::Verified* v = sh->verified_at(p0, p1, now); v != nullptr && v->all) {
                *out = {sh->buffer, address - sh->base};  // (all Gpu: the shadow is current as it is)
                last_shadow_all_gpu = true;
                return true;
            }
            bool newer = false;
            std::size_t gpu_pages = 0;
            for (std::size_t p = p0; p <= p1; ++p) {
                ShadowPage& pg = sh->pages[p];
                if (pg.state == PageState::Hot) {
                    newer = true;
                } else if (pg.state == PageState::Gpu) {
                    const uint64_t at = sh->base + p * kShadowPage, end = std::min<uint64_t>(at + kShadowPage, sh->end);
                    if ((sh->checked == now && !shadow_part_off('c')) || gw::owned_since(at, end, pg.generation)) {
                        newer = true;
                        ++gpu_pages;
                    } else {
                        pg.state = PageState::Host;  // fetched by the CPU (or unmapped) since
                    }
                }
            }
            if (gpu_pages == p1 - p0 + 1 && gw::generation() == now) {
                sh->verify(p0, p1, now, true);
                *out = {sh->buffer, address - sh->base};
                last_shadow_all_gpu = true;
                return true;
            }
            for (std::size_t p = p0; p <= p1; ++p) {
                if (sh->pages[p].records) {
                    flush_writebacks();  // (records there: guest memory is read after their copy back)
                    break;
                }
            }
            if (!newer) return false;
            // What reading through the shadow would upload now, against what reading in place
            // would bring back.
            std::size_t uploads = 0, backs = 0;
            for (std::size_t p = p0; p <= p1; ++p) {
                const ShadowPage& pg = sh->pages[p];
                if (pg.state == PageState::Host && pg.uploaded_epoch != epoch) ++uploads;
                else if (pg.state == PageState::Gpu || pg.state == PageState::Hot) ++backs;
            }
            if (uploads >= kWideRead * backs && !shadow_part_off('w')) {
                flush_writebacks();  // (Hot pages: whole, and Host after it)
                pages_to_guest(*sh, p0, p1);
                sh->unverify();
                ++shadow_version;
                ++stats.shadow_wide_reads;
                return false;
            }
            shadow_current(*sh, p0, p1);
            *out = {sh->buffer, address - sh->base};
            return true;
        }
        const uint64_t now = gw::generation();
        const Shadow::Verified* const verified = sh->verified_at(p0, p1, now);
        if (verified != nullptr && verified->all) {  // (every page Gpu and owned)
            for (std::size_t p = p0; p <= p1; ++p) sh->pages[p].write_epoch = epoch;
            note_written(*sh, address, bytes, p0, p1);
            *out = {sh->buffer, address - sh->base};
            return true;
        }
        for (std::size_t p = p0; p <= p1 && verified == nullptr; ++p) {
            if (sh->pages[p].state == PageState::Hot) {
                flush_writebacks();  // (a pending whole-page write-back goes before this write)
                break;
            }
        }
        // Own the pages not owned yet; only once the whole range is settled are those that
        // were Host uploaded (the shader may write only part). Pages that cannot be owned (hot
        // units stay hot): a small range is a record; a larger one's part on such a page is an
        // edge; failing that the store stays in guest memory, in place.
        bool any_hot = false;
        for (std::size_t p = p0; p <= p1; ++p) any_hot = any_hot || sh->pages[p].hot;
        thread_local std::vector<std::pair<std::size_t, uint64_t>> taken;  // (page, generation) newly owned
        taken.clear();
        auto own_pages = [&] {
            if (verified != nullptr) return;  // (those that can be owned are)
            for (std::size_t p = p0; p <= p1; ++p) {
                ShadowPage& pg = sh->pages[p];
                if (pg.hot) continue;
                const uint64_t at = sh->base + p * kShadowPage, end = std::min<uint64_t>(at + kShadowPage, sh->end);
                if (pg.state == PageState::Gpu && ((sh->checked == now && !shadow_part_off('c')) || gw::owned_since(at, end, pg.generation))) continue;
                if (pg.state == PageState::Gpu) pg.state = PageState::Host;  // fetched by the CPU since
                if (pg.state == PageState::Both && gw::written_since(at, end, pg.generation)) pg.state = PageState::Host;
                uint64_t generation = 0;
                if (!gw::own(at, end, &generation)) {
                    pg.hot = true;
                    any_hot = true;
                    continue;
                }
                // Checked again now that the CPU cannot write it any more: a write between the
                // check above and own() (another thread - the title's command buffer sharing the
                // page) would otherwise be missing from the shadow, and later copied over.
                if (pg.state == PageState::Both && gw::written_since(at, end, pg.generation)) pg.state = PageState::Host;
                taken.emplace_back(p, generation);
            }
        };
        auto part_on = [&](std::size_t p, uint64_t* begin, uint64_t* part) {  // the range's part on page p
            const uint64_t at = sh->base + p * kShadowPage;
            *begin = std::max(address, at);
            *part = std::min(address + bytes, at + kShadowPage) - *begin;
        };
        bool shadowed = true;
        if (!any_hot) own_pages();  // (which may find hot ones)
        if (any_hot) {
            sh->checked = 0;
            if (taken.empty() && !shadow_part_off('r') && record_span(*sh, address, bytes, p0, p1)) {
                *out = {sh->buffer, address - sh->base};
                return true;
            }
            // Edges: only the range's first and last page, with pages that can be owned
            // between or beside them - a range lying on such pages altogether is the CPU's as
            // much as the GPU's, and copying all of it back would undo the CPU's writes. Every
            // edge must be possible before any is taken.
            auto edges_possible = [&] {
                bool ownable = false;
                for (std::size_t p = p0; p <= p1; ++p) {
                    if (!sh->pages[p].hot) {
                        ownable = true;
                        continue;
                    }
                    if (p != p0 && p != p1) return false;
                    uint64_t begin, part;
                    part_on(p, &begin, &part);
                    if (!edge_possible(*sh, p, begin, part)) return false;
                }
                return ownable;
            };
            shadowed = bytes > kRecordBytes && !shadow_part_off('r') && edges_possible();
            if (shadowed && taken.empty()) {
                own_pages();  // (the rest; a page turning out hot now is checked as an edge too)
                shadowed = edges_possible();
            }
            if (shadowed) {
                for (std::size_t p = p0; p <= p1; ++p) {
                    if (!sh->pages[p].hot) continue;
                    uint64_t begin, part;
                    part_on(p, &begin, &part);
                    edge_take(*sh, p, begin, part);
                }
            }
        }
        sh->checked = 0;
        if (!shadowed) {
            // In place: Gpu pages of the range back to guest memory first (the GPU copies; the
            // CPU cannot touch them meanwhile - they are owned, and fetching a Host page leaves
            // guest memory as it is). (Pages just taken stay owned and Host: a CPU access gives
            // them back as they are.)
            for (std::size_t p = p0; p <= p1; ++p) {
                if (sh->pages[p].state == PageState::Both) sh->pages[p].state = PageState::Host;  // (the GPU writes guest memory)
            }
            const bool was_gpu = pages_to_guest(*sh, p0, p1);
            for (std::size_t p = p0; p <= p1; ++p) {
                if (sh->pages[p].records) {
                    flush_writebacks();  // (the store in place follows the records' copy back)
                    break;
                }
            }
            mark_inplace(address, bytes);
            sh->unverify();
            if (was_gpu) ++shadow_version;
            ++stats.shadow_unowned;
            return false;
        }
        for (const auto& [p, generation] : taken) {
            ShadowPage& pg = sh->pages[p];
            pg.back = false;  // (the upload below follows the copy back in the same stream)
            if (pg.state == PageState::Host) upload_page(*sh, p);
            pg.state = PageState::Gpu;
            pg.generation = generation;
        }
        if (!taken.empty()) ++shadow_version;  // (guest memory there is no longer what the GPU reads)
        for (std::size_t p = p0; p <= p1; ++p) {
            if (!sh->pages[p].hot) sh->pages[p].write_epoch = epoch;
        }
        note_written(*sh, address, bytes, p0, p1);
        if (verified == nullptr && gw::generation() == now) sh->verify(p0, p1, now, !any_hot);
        *out = {sh->buffer, address - sh->base};
        return true;
    }

    // Hot pages (read by the renderer mid-draw before the GPU wrote them, fetch_owned) back to
    // guest memory whole (shadow -> guest memory, after the work before), and Host again.
    void flush_writebacks() {
        if (writebacks.empty()) return;
        // One transfer a shadow (hundreds of records a frame); a range bound more than once
        // (passes of one job) is copied once.
        std::sort(writebacks.begin(), writebacks.end(), [](const Writeback& a, const Writeback& b) {
            return std::tie(a.shadow, a.offset, a.bytes) < std::tie(b.shadow, b.offset, b.bytes);
        });
        before_transfer();
        thread_local std::vector<VkBufferCopy> regions;
        for (std::size_t i = 0; i < writebacks.size();) {
            Shadow* const sh = writebacks[i].shadow;
            regions.clear();
            for (; i < writebacks.size() && writebacks[i].shadow == sh; ++i) {
                const Writeback& w = writebacks[i];
                if (!regions.empty() && regions.back().srcOffset == w.offset && regions.back().size == w.bytes) continue;
                regions.push_back({w.offset, sh->source_offset + w.offset, w.bytes});
            }
            d.vkCmdCopyBuffer(cmd, sh->buffer, sh->source, static_cast<uint32_t>(regions.size()), regions.data());
        }
        after_transfer();
        for (const Writeback& w : writebacks) {
            for (uint64_t p = w.offset / kShadowPage; p <= (w.offset + w.bytes - 1) / kShadowPage; ++p) {
                ShadowPage& pg = w.shadow->pages[p];
                if (pg.state == PageState::Hot) {  // (a whole page: guest memory's bytes there were replaced)
                    pg.state = PageState::Host;
                    pg.back = true;  // (the guest watch still owns it, readable: a CPU write waits for the copy)
                    pg.back_epoch = epoch;
                    mark_gpu_written(w.shadow->base + p * kShadowPage, kShadowPage);  // (see pages_to_guest)
                    mark_inplace(w.shadow->base + p * kShadowPage, kShadowPage);
                } else if (const uint64_t page = (w.shadow->base + p * kShadowPage) >> kPageShift;
                           !resident_pages.empty() && may_have_residents(page)) {
                    drop_residents(page);  // (copies of guest memory there are older than the record now)
                }
                pg.records = false;
            }
        }
        writebacks.clear();
    }

    // Command-processor writes to guest memory reach the shadow too where its pages are not
    // Host (Both and Gpu pages hold bytes later GPU accesses read).
    void shadow_mirror(uint64_t address, uint64_t bytes, const std::function<void(VkBuffer, VkDeviceSize)>& write) {
        if (shadows.empty()) return;
        Shadow* sh = shadow_of(address, bytes, false);
        if (sh == nullptr) return;
        const std::size_t p0 = (address - sh->base) / kShadowPage, p1 = (address + bytes - 1 - sh->base) / kShadowPage;
        for (std::size_t p = p0; p <= p1; ++p) {
            if (sh->pages[p].state != PageState::Host) {
                write(sh->buffer, address - sh->base);
                return;
            }
        }
    }

    // The CPU touched an owned page: its current bytes from the shadow, once the GPU work that
    // wrote it is done (guest watch's fetch, on the faulting thread).
    //
    // The renderer itself, reading guest memory in the middle of a draw, cannot submit: it gets
    // the bytes so far. A page the current submission writes goes back to the CPU at once, and
    // only the ranges its bindings write are copied back later (it used to be the whole page:
    // the title's command buffer, sharing a 64 KiB page with GPU-written data, lost what it
    // wrote meanwhile under the copy - Bloodborne's opening movie, now and then, with dwords of
    // an older frame in a submission). One whose whole-page copy is already recorded
    // (pages_to_guest) stays owned but readable (BytesSoFar): a CPU write waits for the copy.
    ps4::libkernel::guest_watch::Fetched fetch_owned(uint64_t begin, uint64_t end, void* out) {
        using ps4::libkernel::guest_watch::Fetched;
        Shadow* sh = shadow_of(begin, end - begin, false);
        if (sh == nullptr) return Fetched::Nothing;
        ShadowPage& pg = sh->pages[(begin - sh->base) / kShadowPage];
        const std::size_t p = (begin - sh->base) / kShadowPage;
        if (pg.state == PageState::Hot) {
            // Read mid-draw before; its copy back is recorded at the next flush_writebacks.
            if (in_draw) {
                std::memcpy(out, sh->mapped + (begin - sh->base), end - begin);
                ++stats.shadow_fetched_early;
                return Fetched::BytesSoFar;
            }
            flush();  // (flush_writebacks: the copy, the page Host and on its way back)
        }
        if (pg.state == PageState::Host && pg.back) {
            // Its bytes are on their way back to guest memory (pages_to_guest, flush_writebacks):
            // there once that submission is done.
            if (pg.back_epoch >= finished) {
                if (in_draw && pg.back_epoch >= epoch) {
                    std::memcpy(out, sh->mapped + (begin - sh->base), end - begin);
                    ++stats.shadow_fetched_early;
                    return Fetched::BytesSoFar;
                }
                if (pg.back_epoch >= epoch) flush();
                for (Slot& sl : slots) {
                    if (sl.pending && sl.epoch <= pg.back_epoch) wait_slot(sl);
                }
            }
            pg.back = false;
            ++stats.shadow_fetched;
            return Fetched::Nothing;
        }
        if (pg.state != PageState::Gpu) return Fetched::Nothing;
        sh->unverify();
        ++shadow_version;
        if (pg.write_epoch >= epoch) {
            if (in_draw) {
                // The GPU work writing it is not even submitted: the page Hot - later GPU
                // accesses keep using the shadow - and back to the CPU now. Only the parts this
                // submission's bindings write go back to guest memory (before the next
                // command-processor write): the CPU's writes elsewhere on the page meanwhile
                // stay (the title's command buffer shares pages with GPU-written data).
                std::memcpy(out, sh->mapped + (begin - sh->base), end - begin);
                pg.state = PageState::Hot;
                const uint64_t page_bytes = std::min<uint64_t>(kShadowPage, sh->end - begin);
                if (pg.written_epoch == epoch && !pg.written_whole && pg.written_count != 0) {
                    for (uint8_t k = 0; k < pg.written_count; ++k) {
                        const uint64_t lo = pg.written[k].first & ~uint64_t{3}, hi = std::min<uint64_t>((pg.written[k].second + 3) & ~uint64_t{3}, page_bytes);
                        if (hi > lo) writebacks.push_back({sh, p * kShadowPage + lo, hi - lo});
                    }
                    ++stats.shadow_fetched_ranged;
                } else {
                    writebacks.push_back({sh, p * kShadowPage, page_bytes});
                }
                ++stats.shadow_fetched_early;
                return Fetched::Bytes;
            }
            flush();
        }
        for (Slot& sl : slots) {
            if (sl.pending && sl.epoch <= pg.write_epoch) wait_slot(sl);
        }
        std::memcpy(out, sh->mapped + (begin - sh->base), end - begin);
        pg.state = PageState::Host;  // (guest memory gets these bytes)
        ++stats.shadow_fetched;
        return Fetched::Bytes;
    }

    bool gpu_write_pending(uint64_t address, uint64_t bytes) const {
        for (uint64_t p = address >> kPageShift; p <= (address + bytes - 1) >> kPageShift; ++p) {
            if (gpu_written.get(p) > finished) return true;  // (1 + its submission >= 1 + finished)
        }
        return false;
    }

    // ---- command-processor memory writes on the GPU timeline (Renderer::write_after) ----
    // The whole range must lie in one imported allocation.
    bool whole_span(uint64_t address, uint64_t bytes, Span* s) {
        uint64_t got = bytes;
        return bytes != 0 && address % 4 == 0 && bytes % 4 == 0 && imported(address, &got, s) && got >= bytes && s->offset % 4 == 0;
    }
    // Before: everything recorded so far is done. After: the CPU (polling the memory) and later
    // GPU work see the write.
    void before_transfer() {
        begin();
        end_pass();
        barrier();
    }
    void after_transfer() {
        end_run();
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
        d.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                               0, 1, &mb, 0, nullptr, 0, nullptr);
    }
    std::map<uint64_t, uint32_t> pending_words;  // write_after's dwords since the last finish()
    bool write_after(uint64_t address, const uint32_t* words, uint32_t count) {
        flush_writebacks();  // (what the CPU may read after this write)
        Span s;
        if (count == 0 || count > 65536 / 4 || !whole_span(address, uint64_t{count} * 4, &s)) return false;
        before_transfer();
        d.vkCmdUpdateBuffer(cmd, s.buffer, s.offset, uint64_t{count} * 4, words);
        shadow_mirror(address, uint64_t{count} * 4,
                      [&](VkBuffer buf, VkDeviceSize at) { d.vkCmdUpdateBuffer(cmd, buf, at, uint64_t{count} * 4, words); });
        after_transfer();
        mark_gpu_written(address, uint64_t{count} * 4);
        mark_inplace(address, uint64_t{count} * 4);
        if (count <= 4) {  // labels (larger writes are data, not waited on)
            if (pending_words.size() > 4096) pending_words.clear();  // only forgets: waits then sync
            for (uint32_t k = 0; k < count; ++k) pending_words[address + 4 * k] = words[k];
        }
        ++stats.gpu_writes;
        return true;
    }
    // ---- depth fast clears through HTILE ----
    // A depth buffer with TILE_SURFACE_ENABLE has a hierarchical-Z buffer (HTILE: one dword
    // per 8x8 tile, at DB_HTILE_DATA_BASE). Titles clear such a depth buffer by filling its
    // HTILE buffer, not by drawing (Bloodborne's scene depth): the tiles then read as
    // DB_DEPTH_CLEAR. The depth image here has no HTILE, so a fill that covers most of a known
    // HTILE buffer marks its depth target cleared, and the next draw using that target clears
    // the image to DB_DEPTH_CLEAR (and DB_STENCIL_CLEAR) first. Known: from the draws that used
    // the target with HTILE on.
    struct Htile {
        uint64_t depth = 0;   // the depth buffer's address
        uint64_t bytes = 0;   // 4 per 8x8 tile
        bool cleared = false;  // a fill covered it since the last draw using it
    };
    std::map<uint64_t, Htile> htiles;  // by HTILE base
    // Any GPU write covering most of a known HTILE, and not much more (a command-processor fill,
    // or a compute shader's buffer stores - Bloodborne clears with one), is taken as a fast clear.
    void htile_written(uint64_t address, uint64_t bytes) {
        if (htiles.empty() || bytes == 0) return;
        auto it = htiles.upper_bound(address + bytes - 1);
        while (it != htiles.begin()) {
            --it;
            const uint64_t lo = std::max(address, it->first), hi = std::min(address + bytes, it->first + it->second.bytes);
            if (it->first + it->second.bytes <= address) break;
            // (Not a write much larger than it: a shader's buffer binding may span gigabytes it
            // never stores to.)
            if (hi > lo && (hi - lo) * 4 >= it->second.bytes * 3 && bytes <= it->second.bytes * 2) {
                if (!it->second.cleared && trace_htile()) {
                    std::fprintf(stderr, "[ps4] HTILE trace: write 0x%llx + 0x%llx clears the HTILE at 0x%llx (depth 0x%llx)\n",
                                 static_cast<unsigned long long>(address), static_cast<unsigned long long>(bytes),
                                 static_cast<unsigned long long>(it->first), static_cast<unsigned long long>(it->second.depth));
                }
                it->second.cleared = true;
                ++stats.htile_clears;
            }
        }
    }
    bool fill_after(uint64_t address, uint32_t value, uint64_t bytes) {
        flush_writebacks();  // (what the CPU may read after this write)
        Span s;
        if (!whole_span(address, bytes, &s)) {
            htile_written(address, bytes);  // (filled by the caller instead)
            return false;
        }
        before_transfer();
        d.vkCmdFillBuffer(cmd, s.buffer, s.offset, bytes, value);
        shadow_mirror(address, bytes, [&](VkBuffer buf, VkDeviceSize at) { d.vkCmdFillBuffer(cmd, buf, at, bytes, value); });
        after_transfer();
        mark_gpu_written(address, bytes);
        mark_inplace(address, bytes);
        ++stats.gpu_writes;
        return true;
    }
    bool copy_after(uint64_t dst, uint64_t src, uint64_t bytes) {
        flush_writebacks();  // (what the CPU may read after this write)
        Span sd, ss;
        if (!whole_span(dst, bytes, &sd) || !whole_span(src, bytes, &ss)) return false;
        if (sd.buffer == ss.buffer && sd.offset < ss.offset + bytes && ss.offset < sd.offset + bytes) return false;  // overlap
        // A source the GPU wrote may be current only in its shadow.
        // (Only then: making the shadow current for a source it is not newer for copied the
        // source's whole 64 KiB pages into it - for the test title's 4-byte copies out of its
        // jobs' records, hundreds of megabytes a second.)
        Span from = ss;
        if (Span newer; shadow_span(src, bytes, false, &newer)) from = newer;
        before_transfer();
        VkBufferCopy region{from.offset, sd.offset, bytes};
        d.vkCmdCopyBuffer(cmd, from.buffer, sd.buffer, 1, &region);
        shadow_mirror(dst, bytes, [&](VkBuffer buf, VkDeviceSize at) {
            const VkBufferCopy again{from.offset, at, bytes};
            d.vkCmdCopyBuffer(cmd, from.buffer, buf, 1, &again);
        });
        after_transfer();
        mark_gpu_written(dst, bytes);
        mark_inplace(dst, bytes);
        ++stats.gpu_writes;
        return true;
    }

    // ---- occlusion counters (EVENT_WRITE ZPASS_DONE / PIXEL_PIPE_STAT_DUMP) ----
    // A title brackets draws with two counter dumps and subtracts them (each depth block's
    // count). Between dumps a Vulkan occlusion query counts the samples that pass; once the GPU
    // has finished, the running total goes to each dump's address in depth block 0 (blocks 1-7
    // count nothing), bit 63 marking the value written. A query stays open from dump to dump,
    // across render passes, closed and reopened at submission ends.
    static constexpr uint32_t kOcclusionQueries = 4096;
    VkQueryPool occlusion_pool = VK_NULL_HANDLE;
    uint32_t occlusion_next = 0;
    int64_t occlusion_active = -1;  // the query counting now
    bool occlusion_on = false;      // a dump was seen: keep a query open
    struct OcclusionDump {
        int64_t query;     // -1: nothing was counted
        uint64_t address;  // 0: a submission end (counted, not written)
    };
    std::vector<OcclusionDump> occlusion_pending;  // this submission's, in order
    uint64_t occlusion_total = 0;                  // (completion thread)

    void occlusion_begin() {
        if (occlusion_pool == VK_NULL_HANDLE) {
            VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            qi.queryType = VK_QUERY_TYPE_OCCLUSION;
            qi.queryCount = kOcclusionQueries;
            vk::check(d.vkCreateQueryPool(d.device, &qi, nullptr, &occlusion_pool), "vkCreateQueryPool (occlusion)");
        }
        const uint32_t q = occlusion_next++ % kOcclusionQueries;
        d.vkCmdResetQueryPool(cmd, occlusion_pool, q, 1);
        d.vkCmdBeginQuery(cmd, occlusion_pool, q, d.precise_occlusion ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
        occlusion_active = q;
    }
    void occlusion_end(uint64_t address) {
        end_pass();
        if (occlusion_active >= 0) d.vkCmdEndQuery(cmd, occlusion_pool, static_cast<uint32_t>(occlusion_active));
        occlusion_pending.push_back({occlusion_active, address});
        occlusion_active = -1;
    }
    void occlusion_dump(uint64_t address) {
        occlusion_on = true;
        begin();  // (opens a query when recording starts)
        occlusion_end(address);
        occlusion_begin();
        ++stats.occlusion_dumps;
    }
    // Completion thread: the counts of a finished submission, in order.
    void occlusion_resolve(const std::vector<OcclusionDump>& dumps) {
        for (const OcclusionDump& o : dumps) {
            if (o.query >= 0) {
                uint64_t samples = 0;
                vk::check(d.vkGetQueryPoolResults(d.device, occlusion_pool, static_cast<uint32_t>(o.query), 1, sizeof samples, &samples,
                                                  sizeof samples, VK_QUERY_RESULT_64_BIT),
                          "vkGetQueryPoolResults (occlusion)");
                occlusion_total += samples;
            }
            if (o.address == 0) continue;
            auto* out = reinterpret_cast<volatile uint64_t*>(static_cast<uintptr_t>(o.address));
            out[0] = occlusion_total | (1ull << 63);
            for (uint32_t db = 1; db < 8; ++db) out[db * 2] = 1ull << 63;
        }
    }

    // ---- completion thread (Renderer::after_gpu) ----
    // A fence-only submission signals once everything submitted before it is done; the thread
    // waits for them in order and runs their callbacks.
    std::mutex done_lock;
    std::condition_variable done_cv;
    std::deque<std::pair<VkFence, std::function<void()>>> done_queue;
    std::vector<VkFence> spare_fences;
    bool done_thread_started = false;
    bool done_running = false;  // a callback is running
    std::condition_variable done_idle_cv;

    void after_gpu(std::function<void()> done) {
        flush();
        when_done(std::move(done));
    }
    // `done` once what was submitted so far has finished (a fence-only submission).
    void when_done(std::function<void()> done) {
        VkFence f = VK_NULL_HANDLE;
        {
            const std::lock_guard<std::mutex> g(done_lock);
            if (!spare_fences.empty()) {
                f = spare_fences.back();
                spare_fences.pop_back();
            }
        }
        if (f == VK_NULL_HANDLE) {
            VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            vk::check(d.vkCreateFence(d.device, &fci, nullptr, &f), "vkCreateFence");
        }
        vk::check(d.vkQueueSubmit(d.queue, 0, nullptr, f), "vkQueueSubmit");
        {
            const std::lock_guard<std::mutex> g(done_lock);
            done_queue.emplace_back(f, std::move(done));
            if (!done_thread_started) {
                done_thread_started = true;
                std::thread([this] { completion_loop(); }).detach();  // the renderer lives as long as the process
            }
        }
        done_cv.notify_one();
    }

    void completion_loop() {
        profiler::sample_this_thread("completion");  // PS4RL_PROFILE=1
        for (;;) {
            std::pair<VkFence, std::function<void()>> next;
            {
                std::unique_lock<std::mutex> g(done_lock);
                done_cv.wait(g, [&] { return !done_queue.empty(); });
                next = std::move(done_queue.front());
                done_queue.pop_front();
                done_running = true;
            }
            // (Nothing above this thread catches: a failure is said before the process ends.)
            try {
                vk::check(d.vkWaitForFences(d.device, 1, &next.first, VK_TRUE, UINT64_MAX), "vkWaitForFences");
                g_last_completion_ns.store(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                               std::chrono::steady_clock::now().time_since_epoch()).count()),
                                           std::memory_order_relaxed);
                vk::check(d.vkResetFences(d.device, 1, &next.first), "vkResetFences");
                {
                    const std::lock_guard<std::mutex> g(done_lock);
                    spare_fences.push_back(next.first);
                }
                next.second();
            } catch (const std::exception& e) {
                std::fprintf(stderr, "[ps4] FATAL: GPU completion thread: %s\n", e.what());
                std::fflush(stderr);
                std::abort();
            }
            {
                const std::lock_guard<std::mutex> g(done_lock);
                done_running = false;
            }
            done_idle_cv.notify_all();
        }
    }

    // Callbacks run without the renderer's lock held by the caller (they may need it).
    void wait_callbacks() {
        std::unique_lock<std::mutex> g(done_lock);
        done_idle_cv.wait(g, [&] { return done_queue.empty() && !done_running; });
    }

    void to_general(VkImage image, const VkClearColorValue& clear) { to_general(image, &clear); }

    // Moves a new colour image to GENERAL layout and clears it, unless `clear` is null.
    void to_general(VkImage image, const VkClearColorValue* clear) {
        end_run();  // (a new image, cleared: not tracked)
        VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        ib.srcAccessMask = 0;
        ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ib.image = image;
        // (Every mip level: a texture's lower levels were left in no layout at all, and
        // sampled so - found by the validation layer.)
        ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
        d.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                               nullptr, 1, &ib);
        if (clear == nullptr) return;
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS};
        d.vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_GENERAL, clear, 1, &range);
    }

    VkRenderPass pass(const Attachments& at) {
        const std::lock_guard<FastRecursiveMutex> shared(objects);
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
            const bool st = at.depth == VK_FORMAT_D32_SFLOAT_S8_UINT;
            a.stencilLoadOp = st ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            a.stencilStoreOp = st ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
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

    std::vector<uint64_t> fb_key, last_fb_key;  // framebuffer()'s scratch, and the draw before's
    std::vector<VkImageView> fb_views;
    VkFramebuffer last_fb = VK_NULL_HANDLE;  // (forgotten when a framebuffer is retired)
    VkFramebuffer framebuffer(const Attachments& at, const std::vector<const Target*>& images, uint32_t w, uint32_t h) {
        std::vector<uint64_t>& key = fb_key;
        std::vector<VkImageView>& views = fb_views;
        key.clear();
        key.push_back(w);
        key.push_back(h);
        views.clear();
        for (const Target* t : images) {
            // Keyed by the target's own view (retiring it drops the framebuffer); a stencil
            // target attaches its depth-and-stencil view.
            const auto both = t->stencil ? t->alias_views.find(VK_FORMAT_D32_SFLOAT_S8_UINT) : t->alias_views.end();
            views.push_back(both != t->alias_views.end() ? both->second : t->view);
            key.push_back(reinterpret_cast<uint64_t>(t->view));
        }
        // Which colour slots the views fill (and whether one is the depth target): the same
        // views in other slots are another render pass, and a framebuffer made for one is not
        // compatible with the other (Vulkan's rule; found by the validation layer).
        uint64_t slots = (uint64_t{at.count} << 8) | (at.depth != VK_FORMAT_UNDEFINED ? uint64_t{1} << 16 : 0);
        for (uint32_t i = 0; i < 8; ++i) slots |= at.colour[i] != VK_FORMAT_UNDEFINED ? uint64_t{1} << i : 0;
        key.push_back(slots);
        if (last_fb != VK_NULL_HANDLE && key == last_fb_key) return last_fb;
        const auto it = framebuffers.find(key);
        if (it != framebuffers.end()) {
            last_fb_key = key;
            return last_fb = it->second;
        }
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
        last_fb_key = key;
        return last_fb = fb;
    }

    // Whether `t` is the image of the surface of `pitch` x `rows` texels a draw addresses: made
    // for it, or made by a shader's store through a descriptor of rows of that pitch, less the
    // padding (then the surface's rows are noted).
    static bool same_surface(Target& t, uint32_t pitch, uint32_t rows) {
        if (t.pitch != pitch) return false;
        if (t.rows == rows) return true;
        if (t.rows != 0 || t.width > pitch || t.height > rows || pitch - t.width >= 256 || rows - t.height >= 128) return false;
        t.rows = rows;
        return true;
    }

    // Targets a memory address held before it took another shape (the title reuses memory for
    // targets of different formats or sizes within a frame): kept, by address, format, pitch,
    // rows and kind, and taken back when that shape returns, instead of a new image, view and
    // framebuffer each time. Parked targets unused for kParkEpochs submissions are retired.
    using ParkKey = std::tuple<uint64_t, int, uint32_t, uint32_t, bool>;
    struct Parked {
        Target target;
        uint64_t since = 0;
    };
    std::map<ParkKey, Parked> parked;
    static constexpr uint64_t kParkEpochs = 512;
    void park(uint64_t address, Target& t) {
        const ParkKey key{address, static_cast<int>(t.format), t.pitch, t.rows, t.depth};
        if (const auto old = parked.find(key); old != parked.end()) {
            retire_target(old->second.target);
            parked.erase(old);
        }
        parked.emplace(key, Parked{t, epoch});
        ++stats.targets_parked;
    }
    bool unpark(uint64_t address, VkFormat format, uint32_t pitch, uint32_t rows, bool depth, Target* out) {
        const auto it = parked.find(ParkKey{address, static_cast<int>(format), pitch, rows, depth});
        if (it == parked.end()) return false;
        *out = it->second.target;
        parked.erase(it);
        return true;
    }
    void retire_parked() {
        for (auto it = parked.begin(); it != parked.end();) {
            if (it->second.since + kParkEpochs < epoch) {
                retire_target(it->second.target);
                it = parked.erase(it);
            } else {
                ++it;
            }
        }
    }

    Target& target(const ColorTarget& c) {
        const VkFormat format = target_format(c);
        auto it = targets.find(c.address);
        if (it != targets.end() && it->second.format == format && same_surface(it->second, c.pitch, c.height)) {
            it->second.swap = c.swap;
            return it->second;
        }
        // A target changing shape at the same address parks the old image.
        if (it != targets.end()) {
            park(c.address, it->second);
            targets.erase(it);
        }
        Target back;
        if (unpark(c.address, format, c.pitch, c.height, false, &back)) {
            back.swap = c.swap;
            note_target_base(c.address);
            return targets[c.address] = back;
        }
        Target t;
        t.format = format;
        t.width = t.pitch = c.pitch;
        t.height = t.rows = c.height;
        t.swap = c.swap;
        make_colour_image(t);
        if (trace_textures()) {
            std::fprintf(stderr, "[ps4] render target 0x%llx %ux%u format %d\n", static_cast<unsigned long long>(c.address),
                         t.width, t.height, static_cast<int>(format));
        }
        note_target_base(c.address);
        targets[c.address] = t;
        return targets[c.address];
    }

    Target& depth_target(uint64_t address, uint32_t w, uint32_t h, VkFormat format) {
        auto it = depth_targets.find(address);
        if (it != depth_targets.end() && it->second.format == format && same_surface(it->second, w, h)) return it->second;
        if (it != depth_targets.end()) {
            park(address, it->second);
            depth_targets.erase(it);
        }
        Target back;
        note_target_base(address);
        if (unpark(address, format, w, h, true, &back)) return depth_targets[address] = back;
        Target t;
        t.format = format;
        t.width = t.pitch = w;
        t.height = t.rows = h;
        make_depth_image(t);
        depth_targets[address] = t;
        return depth_targets[address];
    }

    // A new depth image (both aspects of a combined format) to GENERAL layout.
    void depth_to_general(VkImage image, VkFormat format) {
        end_run();
        VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ib.image = image;
        ib.subresourceRange = {static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT | (format == VK_FORMAT_D32_SFLOAT_S8_UINT ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u)),
                               0, 1, 0, 1};
        d.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
    }

    // A depth target's image (not cleared), with its stencil views when the format has stencil.
    void make_depth_image(Target& t) {
        const VkFormat format = t.format;
        const uint32_t w = t.width, h = t.height;
        t.depth = true;
        t.stencil = format == VK_FORMAT_D32_SFLOAT_S8_UINT;
        const VkImageAspectFlags aspects = VK_IMAGE_ASPECT_DEPTH_BIT | (t.stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = format;
        ici.extent = {w, h, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT;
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
        if (t.stencil) {
            vci.subresourceRange = {VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
            vk::check(d.vkCreateImageView(d.device, &vci, nullptr, &t.stencil_view), "vkCreateImageView");
            // Attached with both aspects (a combined format's attachment view needs them).
            vci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
            VkImageView both;
            vk::check(d.vkCreateImageView(d.device, &vci, nullptr, &both), "vkCreateImageView");
            t.alias_views.emplace(VK_FORMAT_D32_SFLOAT_S8_UINT, both);
        }
        end_pass();
        VkImageMemoryBarrier ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        ib.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ib.image = t.image;
        ib.subresourceRange = {aspects, 0, 1, 0, 1};
        d.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ib);
    }

    // Shader modules, set and pipeline layouts and render passes are made on demand, and asked
    // for by threads that do not have the renderer too (pipelines compiled ahead: see
    // request_pipeline): each of their tables is used with this lock.
    FastRecursiveMutex objects;
    VkDescriptorSetLayout set_layout(const gcn::Translation* t, uint32_t set, VkShaderStageFlags stage) {
        if (t == nullptr) return empty_layout;  // no pixel shader
        return stage_info_shared(t, set, stage).layout;
    }
    // (With the renderer: the last two are remembered.)
    StageInfo& stage_info(const gcn::Translation* t, uint32_t set, VkShaderStageFlags stage) {
        for (int k = 0; k < 2; ++k) {
            if (info_of[k] == t && info_set[k] == set) return *info_memo[k];
        }
        StageInfo& info = stage_info_shared(t, set, stage);
        info_memo[1] = info_memo[0];
        info_of[1] = info_of[0];
        info_set[1] = info_set[0];
        info_memo[0] = &info;
        info_of[0] = t;
        info_set[0] = set;
        return info;
    }
    StageInfo& stage_info_shared(const gcn::Translation* t, uint32_t set, VkShaderStageFlags stage) {
        const std::lock_guard<FastRecursiveMutex> shared(objects);
        const auto key = std::make_pair(t, set);
        auto it = stage_infos.find(key);
        if (it == stage_infos.end()) {
            StageInfo info;
            uint32_t buffers = 0;
            for (const auto& b : t->bindings) buffers += b.kind == gcn::ShaderBinding::Kind::Buffer ? 1u : 0u;
            // (A draw's two stages share the pipeline's allowance; dispatches' sets are not
            // remembered.)
            const auto& limits = d.properties.limits;
            info.dynamic = resolved_on && stage != VK_SHADER_STAGE_COMPUTE_BIT && limits.maxDescriptorSetUniformBuffersDynamic >= 2 &&
                           buffers <= limits.maxDescriptorSetStorageBuffersDynamic / 2;
            info.slot.assign(t->bindings.size(), 0xFFFF);
            if (info.dynamic) {
                std::vector<std::pair<uint32_t, uint32_t>> order;  // (binding number, index)
                for (std::size_t i = 0; i < t->bindings.size(); ++i) {
                    const auto kind = t->bindings[i].kind;
                    if (kind == gcn::ShaderBinding::Kind::Constants || kind == gcn::ShaderBinding::Kind::Buffer) {
                        order.emplace_back(t->bindings[i].binding, static_cast<uint32_t>(i));
                    }
                }
                std::sort(order.begin(), order.end());
                for (std::size_t k = 0; k < order.size(); ++k) info.slot[order[k].second] = static_cast<uint16_t>(k);
                info.offsets = static_cast<uint32_t>(order.size());
            }
            std::vector<VkDescriptorSetLayoutBinding> bindings;
            for (const auto& b : t->bindings) {
                VkDescriptorSetLayoutBinding lb{};
                lb.binding = b.binding;
                lb.descriptorCount = 1;
                lb.stageFlags = stage;
                switch (b.kind) {
                    case gcn::ShaderBinding::Kind::Constants:
                        lb.descriptorType = info.dynamic ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
                        break;
                    case gcn::ShaderBinding::Kind::Buffer:
                        lb.descriptorType = info.dynamic ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                        break;
                    case gcn::ShaderBinding::Kind::Gds: lb.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; break;
                    case gcn::ShaderBinding::Kind::Export: lb.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; break;
                    case gcn::ShaderBinding::Kind::Lds:
                    case gcn::ShaderBinding::Kind::Indices:
                    case gcn::ShaderBinding::Kind::TessFactors: lb.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; break;
                    case gcn::ShaderBinding::Kind::Image: lb.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; break;
                    case gcn::ShaderBinding::Kind::StorageImage: lb.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; break;
                    case gcn::ShaderBinding::Kind::Sampler: lb.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; break;
                }
                bindings.push_back(lb);
            }
            VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            ci.bindingCount = static_cast<uint32_t>(bindings.size());
            ci.pBindings = bindings.data();
            vk::check(d.vkCreateDescriptorSetLayout(d.device, &ci, nullptr, &info.layout), "vkCreateDescriptorSetLayout");
            it = stage_infos.emplace(key, std::move(info)).first;
        }
        return it->second;
    }

    VkPipelineLayout pipeline_layout(const gcn::Translation* vs, const gcn::Translation* ps) {
        const std::lock_guard<FastRecursiveMutex> shared(objects);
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

    // A tessellated draw's pipeline: set 0 the domain shader (tessellation evaluation), set 1
    // the pixel shader, set 2 the control shader's tess factors.
    std::map<std::pair<const gcn::Translation*, const gcn::Translation*>, VkPipelineLayout> tess_layouts;
    VkPipelineLayout pipeline_layout_tess(const gcn::Translation* ds, const gcn::Translation* ps) {
        const std::lock_guard<FastRecursiveMutex> shared(objects);
        const auto key = std::make_pair(ds, ps);
        if (const auto it = tess_layouts.find(key); it != tess_layouts.end()) return it->second;
        const VkDescriptorSetLayout sets[3] = {set_layout(ds, 0, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT),
                                               set_layout(ps, 1, VK_SHADER_STAGE_FRAGMENT_BIT), tess_control_layout()};
        VkPipelineLayoutCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        ci.setLayoutCount = 3;
        ci.pSetLayouts = sets;
        VkPipelineLayout layout;
        vk::check(d.vkCreatePipelineLayout(d.device, &ci, nullptr, &layout), "vkCreatePipelineLayout (tessellation)");
        tess_layouts.emplace(key, layout);
        return layout;
    }
    // The tessellation words of a pipeline key: they end the key, before its last word (the
    // draw's own-target sampling): VGT_TF_PARAM, the control points (input | output << 8), the
    // factor clamp's two floats. (A tessellated draw's topology is a patch list, which no
    // other draw has.)
    static constexpr uint32_t kTessKeyWords = 4;
    static void tess_key(const TessDraw& t, std::vector<uint32_t>* state) {
        state->push_back(t.tf_param);
        state->push_back(t.input_cp | (t.output_cp << 8));
        state->push_back(std::bit_cast<uint32_t>(t.min_level));
        state->push_back(std::bit_cast<uint32_t>(t.max_level));
    }
    // The pass-through vertex stage and the control shaders (by their key words), cached.
    VkShaderModule tess_vs_module = VK_NULL_HANDLE;
    std::map<std::vector<uint32_t>, VkShaderModule> tcs_modules;
    VkShaderModule make_module(const std::vector<uint32_t>& code, const char* what) {
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = code.size() * 4;
        ci.pCode = code.data();
        VkShaderModule m;
        vk::check(d.vkCreateShaderModule(d.device, &ci, nullptr, &m), what);
        return m;
    }
    VkShaderModule tess_control_module(const std::vector<uint32_t>& words) {  // the kTessKeyWords words
        const std::lock_guard<FastRecursiveMutex> shared(objects);
        if (const auto it = tcs_modules.find(words); it != tcs_modules.end()) return it->second;
        const VkShaderModule m = make_module(gcn::tess_control_shader(words[0], (words[1] >> 8) & 0xFFu, std::bit_cast<float>(words[2]),
                                                                       std::bit_cast<float>(words[3])),
                                             "vkCreateShaderModule (tessellation control)");
        tcs_modules.emplace(words, m);
        return m;
    }
    VkShaderModule tess_pass_module() {
        const std::lock_guard<FastRecursiveMutex> shared(objects);
        if (tess_vs_module == VK_NULL_HANDLE) tess_vs_module = make_module(gcn::tess_pass_vertex_shader(), "vkCreateShaderModule (tessellation vertex)");
        return tess_vs_module;
    }

    // The rectangle-list geometry shader for a vertex shader's parameters (cached by them).
    std::map<uint32_t, VkShaderModule> rect_modules;
    VkShaderModule rect_module(uint32_t param_exports) {
        if (!d.geometry_shader) throw std::runtime_error("rectangle lists need geometry shaders, which this GPU lacks");
        const std::lock_guard<FastRecursiveMutex> shared(objects);
        if (const auto it = rect_modules.find(param_exports); it != rect_modules.end()) return it->second;
        const std::vector<uint32_t> code = gcn::rect_list_geometry_shader(param_exports);
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = code.size() * 4;
        ci.pCode = code.data();
        VkShaderModule m;
        vk::check(d.vkCreateShaderModule(d.device, &ci, nullptr, &m), "vkCreateShaderModule (rectangle lists)");
        rect_modules.emplace(param_exports, m);
        return m;
    }
    VkShaderModule module(const gcn::Translation* t) {
        const std::lock_guard<FastRecursiveMutex> shared(objects);
        const auto it = modules.find(t);
        if (it != modules.end()) return it->second;
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = t->spirv.size() * 4;
        ci.pCode = t->spirv.data();
        // PS4RL_COLD_SHADERS=1: every module differs from any the driver has cached (its
        // generator word, which means nothing to it, is this run's own), so each pipeline is
        // compiled as on a first playthrough - to measure and test what that costs.
        static const uint32_t nonce = [] {
            const char* v = std::getenv("PS4RL_COLD_SHADERS");
            if (v == nullptr || *v == '0' || *v == 0) return 0u;
            return static_cast<uint32_t>(std::chrono::steady_clock::now().time_since_epoch().count()) | 1u;
        }();
        std::vector<uint32_t> cold;
        if (nonce != 0 && t->spirv.size() > 2) {
            cold = t->spirv;
            cold[2] = nonce;
            ci.pCode = cold.data();
        }
        VkShaderModule m;
        vk::check(d.vkCreateShaderModule(d.device, &ci, nullptr, &m), "vkCreateShaderModule");
        modules.emplace(t, m);
        return m;
    }

    // One face's stencil state from DB_STENCIL_CONTROL's three ops (shifted down) and the
    // function (CompareFrag: VkCompareOp's order). StencilOp: 0 keep, 1 zero, 2 ones,
    // 3 replace with the test value, 4 with the op value, 5 add-clamp, 6 sub-clamp, 7 invert,
    // 8 add-wrap, 9 sub-wrap, 10-15 logic ops. Vulkan has one reference and steps of 1: ones
    // and the logic ops are approximated (said once), the op value is taken as the reference
    // when an op replaces with it. Reference and masks are dynamic (set per draw).
    VkStencilOpState stencil_face(uint32_t ops, uint32_t func, uint32_t refmask) {
        auto op = [&](uint32_t v) {
            switch (v & 0xFu) {
                case 0: return VK_STENCIL_OP_KEEP;
                case 1: return VK_STENCIL_OP_ZERO;
                case 3:
                case 4: return VK_STENCIL_OP_REPLACE;
                case 5: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
                case 6: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
                case 7: return VK_STENCIL_OP_INVERT;
                case 8: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
                case 9: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
                default:
                    if (reasons.size() < 64 && reasons.insert("stencil op " + std::to_string(v & 0xFu)).second) {
                        std::fprintf(stderr, "[ps4] GPU: stencil op %u is approximated (kept / replaced)\n", v & 0xFu);
                    }
                    return (v & 0xFu) == 2 ? VK_STENCIL_OP_REPLACE : VK_STENCIL_OP_KEEP;
            }
        };
        VkStencilOpState f{};
        f.failOp = op(ops);
        f.passOp = op(ops >> 4);
        f.depthFailOp = op(ops >> 8);
        f.compareOp = static_cast<VkCompareOp>(func & 7u);
        f.compareMask = (refmask >> 8) & 0xFFu;  // dynamic: these are placeholders
        f.writeMask = (refmask >> 16) & 0xFFu;
        f.reference = refmask & 0xFFu;
        return f;
    }

    // Culling and polygon offset of a draw (ps4/gnm_raster.h): for triangles and quads, the
    // offset with a depth buffer only.
    static RasterState raster_of(const RenderState& s, const Attachments& at) {
        // (Patches: tessellated into triangles; a point or line topology draws no faces.)
        const bool polygons = s.primitive == kPrimTriList || s.primitive == kPrimTriFan || s.primitive == kPrimTriStrip ||
                              s.primitive == kPrimQuadList || s.primitive == kPrimPatch;
        if (!polygons) return {};
        RasterState r = raster_state(s.mode, s.poly_offset_format, s.poly_offset, at.depth != VK_FORMAT_D16_UNORM);
        if (at.depth == VK_FORMAT_UNDEFINED) r.bias = false;
        return r;
    }

    // k.state: [0] topology, [1..10] attachments key, then per colour slot blend and write mask,
    // then DB_DEPTH_CONTROL, then culling, front face and polygon offset enable.
    PipelineKey draw_key;       // draw()'s scratch
    // What this command buffer's graphics state was last set to: a draw sets only what differs
    // (a dozen calls a draw otherwise, most of them repeating the draw before). Every pipeline
    // has the same dynamic state, so values stay set across pipelines; a new command buffer
    // starts with nothing set (begin()).
    struct SetState {
        bool viewport = false, scissor = false, bias = false, bounds = false, stencil[2] = {false, false};
        VkViewport v{};
        VkRect2D sc{};
        float bias_values[3] = {}, bounds_values[2] = {};
        uint32_t stencil_values[2][3] = {};
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkBuffer index = VK_NULL_HANDLE;
        VkDeviceSize index_at = 0;
        VkIndexType index_type = VK_INDEX_TYPE_UINT16;
    } set_state;
    PipelineKey last_key{};     // the pipeline of the draw before, which the next one mostly uses too
    VkPipeline last_pipeline = VK_NULL_HANDLE;
    VkPipeline pipeline(const PipelineKey& k, const Attachments& at, const RenderState& s, VkPrimitiveTopology topo) {
        if (last_pipeline != VK_NULL_HANDLE && k.vs == last_key.vs && k.ps == last_key.ps && k.state == last_key.state) return last_pipeline;
        const VkPipeline found = pipeline_of(k, at, s, topo);
        last_key = k;
        last_pipeline = found;
        return found;
    }
    // ---- pipelines, compiled ahead and side by side ----
    // The driver compiles a pipeline when it is made: a fraction of a millisecond from its
    // cache, some 60 ms (and up to seconds) the first time it meets the shaders. Made where a
    // draw first needs it, on the thread that records, a scene's first frames stood still for
    // as long as its pipelines took one after the other: the test title's first cutscene, 1400
    // pipelines, 84 seconds of it at 0.2 to 4 fps on a first playthrough (PS4RL_COLD_SHADERS=1
    // plays one again).
    //
    // A queue's command processor is thousands of draws ahead of the thread that records them.
    // So the pipeline a draw will need is asked for as soon as the draw is decoded
    // (request_ahead, from Renderer::draw: its key is a function of the draw's state and
    // shaders alone), and made by one of kCompileThreads threads; recording waits only for one
    // that is not finished when its draw comes up (pipeline_of). A draw that samples its own
    // targets has another key than foreseen and asks when it is recorded, ahead of the line.
    struct Recipe {
        PipelineKey key;
        Attachments at;
        RenderState state;
        VkPrimitiveTopology topo;
        VkShaderModule vs, ps;  // (ps null: depth only)
        VkPipelineLayout layout;
        VkRenderPass pass;
        VkShaderModule gs = VK_NULL_HANDLE;  // rectangle lists (rect_list_geometry_shader)
        // Tessellated draws: the control and evaluation stages (vs is then the pass-through
        // vertex stage) and the patch's control points.
        VkShaderModule tcs = VK_NULL_HANDLE, tes = VK_NULL_HANDLE;
        uint32_t patch_points = 0;
    };
    struct Compiled {
        bool done = false;  // (with compile_lock)
        VkPipeline pipeline = VK_NULL_HANDLE;
        std::string error;  // why it could not be made (draws needing it say so)
    };
    static constexpr uint32_t kCompileThreads = 16;
    std::mutex compile_lock;  // `compiling`, `jobs`, Compiled::done
    std::condition_variable compile_wake, compile_done;
    HashMap<PipelineKey, std::shared_ptr<Compiled>> compiling;  // every pipeline asked for so far
    HashMap<const gcn::Translation*, std::shared_ptr<Compiled>> compiling_cs;  // and every compute one
    std::deque<std::pair<std::function<VkPipeline()>, std::shared_ptr<Compiled>>> jobs;
    bool compile_started = false;

    void compile_loop() {
        for (;;) {
            std::pair<std::function<VkPipeline()>, std::shared_ptr<Compiled>> job;
            {
                std::unique_lock<std::mutex> g(compile_lock);
                compile_wake.wait(g, [&] { return !jobs.empty(); });
                job = std::move(jobs.front());
                jobs.pop_front();
            }
            try {
                job.second->pipeline = job.first();
            } catch (const std::exception& e) {
                job.second->error = e.what();
            }
            {
                const std::lock_guard<std::mutex> g(compile_lock);
                job.second->done = true;
            }
            compile_done.notify_all();
        }
    }

    // Any thread, with or without the renderer. `ahead`: for a draw not recorded yet.
    std::shared_ptr<Compiled> request_pipeline(const PipelineKey& k, const Attachments& at, const RenderState& s, VkPrimitiveTopology topo, bool ahead) {
        {
            const std::lock_guard<std::mutex> g(compile_lock);
            if (const auto it = compiling.find(k); it != compiling.end()) return it->second;
        }
        const bool tess = topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
        if (tess && k.state.size() < kTessKeyWords + 1) throw std::runtime_error("a patch list without its tessellation key");
        Recipe recipe{k, at, s, topo, tess ? tess_pass_module() : module(k.vs), k.ps != nullptr ? module(k.ps) : VK_NULL_HANDLE,
                      tess ? pipeline_layout_tess(k.vs, k.ps) : pipeline_layout(k.vs, k.ps), pass(at)};
        if (s.primitive == kPrimRectList) recipe.gs = rect_module(k.vs->param_exports);
        if (tess) {
            const std::vector<uint32_t> words(k.state.end() - 1 - kTessKeyWords, k.state.end() - 1);
            recipe.tcs = tess_control_module(words);
            recipe.tes = module(k.vs);
            recipe.patch_points = words[1] & 0xFFu;
        }
        const std::lock_guard<std::mutex> g(compile_lock);
        const auto [it, fresh] = compiling.try_emplace(k);
        if (!fresh) return it->second;
        it->second = std::make_shared<Compiled>();
        enqueue([this, recipe = std::move(recipe)] { return create_pipeline(recipe); }, it->second, ahead);
        return it->second;
    }
    // (With compile_lock.)
    void enqueue(std::function<VkPipeline()> make, const std::shared_ptr<Compiled>& out, bool ahead) {
        if (ahead) {
            jobs.emplace_back(std::move(make), out);
            ++pipelines_ahead;
        } else {
            jobs.emplace_front(std::move(make), out);  // (its draw or dispatch is waiting for it)
        }
        if (!compile_started) {
            compile_started = true;
            const uint32_t n = std::clamp<uint32_t>(std::thread::hardware_concurrency(), 6, kCompileThreads + 4) - 4;
            for (uint32_t i = 0; i < n; ++i) std::thread([this] { compile_loop(); }).detach();  // the renderer lives as long as the process
        }
        compile_wake.notify_one();
    }
    // A compute program's pipeline: compiled like the others, asked for when a queue's scout
    // finds its dispatch in the commands submitted (Renderer::compile_ahead), or by the dispatch
    // itself. The largest take seconds the first time; found one after the other at their
    // dispatches, each stopped its queue - and everything else, the renderer being kept.
    std::shared_ptr<Compiled> request_compute(const gcn::Translation* t, bool ahead) {
        {
            const std::lock_guard<std::mutex> g(compile_lock);
            if (const auto it = compiling_cs.find(t); it != compiling_cs.end()) return it->second;
        }
        const VkShaderModule shader = module(t);
        const VkPipelineLayout layout = compute_layout(t);
        const std::lock_guard<std::mutex> g(compile_lock);
        const auto [it, fresh] = compiling_cs.try_emplace(t);
        if (!fresh) return it->second;
        it->second = std::make_shared<Compiled>();
        enqueue([this, shader, layout] {
            VkComputePipelineCreateInfo pci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            pci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            pci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            pci.stage.module = shader;
            pci.stage.pName = "main";
            pci.layout = layout;
            if (d.pipeline_statistics) pci.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
            VkPipeline pipe;
            const PipelineTimer timer(*this);
            const auto t0 = std::chrono::steady_clock::now();
            vk::check(d.vkCreateComputePipelines(d.device, VK_NULL_HANDLE, 1, &pci, nullptr, &pipe), "vkCreateComputePipelines");
            ++compute_made;
            compute_ns += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
            return pipe;
        }, it->second, ahead);
        return it->second;
    }
    bool compiled(const std::shared_ptr<Compiled>& made) {
        const std::lock_guard<std::mutex> g(compile_lock);
        return made->done;
    }
    void wait_compiled(const std::shared_ptr<Compiled>& made) {
        std::unique_lock<std::mutex> g(compile_lock);
        compile_done.wait(g, [&] { return made->done; });
    }
    VkPipelineLayout compute_layout(const gcn::Translation* t) {
        const std::lock_guard<FastRecursiveMutex> shared(objects);
        auto lit = compute_layouts.find(t);
        if (lit == compute_layouts.end()) {
            const VkDescriptorSetLayout set = set_layout(t, 0, VK_SHADER_STAGE_COMPUTE_BIT);
            VkPipelineLayoutCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            ci.setLayoutCount = 1;
            ci.pSetLayouts = &set;
            VkPipelineLayout layout;
            vk::check(d.vkCreatePipelineLayout(d.device, &ci, nullptr, &layout), "vkCreatePipelineLayout");
            lit = compute_layouts.emplace(t, layout).first;
        }
        return lit->second;
    }

    // The targets a draw writes or tests, and its pipeline's key but for the last word (see
    // draw(), which goes the same way and does what else follows from them). False when it
    // draws nothing or cannot be drawn: draw() says why.
    bool predict_key(const RenderState& s, const PreparedDraw& p, Attachments* at, PipelineKey* key, VkPrimitiveTopology* topo) {
        if (p.vs.translation == nullptr || p.tess.on) return false;  // (tessellated draws: compiled when drawn)
        if (p.ps.translation != nullptr) {
            for (uint32_t i = 0; i < 8; ++i) {
                if (((s.target_mask >> (4 * i)) & 0xFu) == 0 || s.targets[i].format == 0 || s.targets[i].address == 0) continue;
                if ((p.ps.translation->colour_targets & (1u << i)) == 0) continue;
                at->colour[i] = target_format(s.targets[i]);
                at->count = i + 1;
            }
        }
        const bool depth_clear = (s.render_control & 1u) != 0;
        const bool has_stencil = s.stencil_format != 0 && s.stencil_write != 0;
        const bool stencil_on = has_stencil && (s.depth_control & 1u) != 0;
        const bool stencil_clear = has_stencil && (s.render_control & 2u) != 0;
        const bool bounds_on = d.depth_bounds && (s.depth_control & 8u) != 0;
        const bool depth_used = s.z_format != 0 && ((s.depth_control & 6u) != 0 || bounds_on || depth_clear || stencil_on || stencil_clear);
        if (depth_used) at->depth = has_stencil ? VK_FORMAT_D32_SFLOAT_S8_UINT : depth_format(s.z_format);
        if (at->count == 0 && at->depth == VK_FORMAT_UNDEFINED && (p.ps.translation == nullptr || !p.ps.translation->writes_memory)) return false;
        *topo = s.primitive == kPrimQuadList ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST : topology(s.primitive);
        key->vs = p.vs.translation;
        key->ps = p.ps.translation;
        key_state(s, *at, *topo, &key->state);
        return true;
    }
    // A pipeline key's words for a draw's state and targets (all but the last: what the draw
    // samples of its own targets).
    void key_state(const RenderState& s, const Attachments& at, VkPrimitiveTopology topo, std::vector<uint32_t>* state) const {
        state->clear();
        state->push_back(static_cast<uint32_t>(topo) | (s.primitive == kPrimRectList ? 0x10000u : 0u));  // (rectangles: their own pipelines)
        for (const VkFormat f : at.colour) state->push_back(static_cast<uint32_t>(f));
        state->push_back(at.count);
        state->push_back(static_cast<uint32_t>(at.depth));
        for (uint32_t i = 0; i < at.count; ++i) {
            state->push_back(s.targets[i].blend);
            state->push_back((s.target_mask >> (4 * i)) & 0xFu);
            state->push_back(s.targets[i].number);
        }
        state->push_back(at.depth != VK_FORMAT_UNDEFINED ? (s.depth_control & (d.depth_bounds ? 0x7Eu : 0x76u)) : 0);
        if (at.depth == VK_FORMAT_D32_SFLOAT_S8_UINT) {  // stencil enable, functions, ops
            state->push_back(s.depth_control & 0x700781u);
            state->push_back(s.stencil_control & 0xFFFFFFu);
            state->push_back(((s.stencil_ref >> 24) == (s.stencil_ref & 0xFFu)) ? 0u : 1u);
        }
        const RasterState raster = raster_of(s, at);
        state->push_back((raster.cull_front ? 1u : 0u) | (raster.cull_back ? 2u : 0u) | (raster.front_clockwise ? 4u : 0u) |
                         (raster.bias ? 8u : 0u) | (d.depth_clamp && depth_clamp(s.clip_control) ? 16u : 0u));
    }
    // Without the renderer (the command processor's thread, for a draw it has just decoded).
    void request_ahead(const RenderState& s, const PreparedDraw& p) {
        thread_local PipelineKey key, last;
        Attachments at;
        VkPrimitiveTopology topo;
        try {
            if (!predict_key(s, p, &at, &key, &topo)) return;
            key.state.push_back(0);  // (sampling none of its own targets)
            if (key == last) return;
            last = key;
            request_pipeline(key, at, s, topo, true);
        } catch (const std::exception&) {
            // (Not drawable: recording the draw says why.)
        }
    }

    VkPipeline pipeline_of(const PipelineKey& k, const Attachments& at, const RenderState& s, VkPrimitiveTopology topo) {
        const auto it = pipelines.find(k);
        if (it != pipelines.end()) return it->second;
        const std::shared_ptr<Compiled> made = request_pipeline(k, at, s, topo, false);
        {
            std::unique_lock<std::mutex> g(compile_lock);
            if (!made->done) {
                const auto t0 = std::chrono::steady_clock::now();
                compile_done.wait(g, [&] { return made->done; });
                stats.pipeline_wait_ns += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
                ++stats.pipelines_waited;
            }
        }
        if (!made->error.empty()) throw std::runtime_error(made->error);
        pipelines.emplace(k, made->pipeline);
        return made->pipeline;
    }

    // What the driver compiles. Uses nothing of the renderer's but the device: the compile
    // threads call it.
    VkPipeline create_pipeline(const Recipe& recipe) {
        const PipelineKey& k = recipe.key;
        const Attachments& at = recipe.at;
        const RenderState& s = recipe.state;
        const VkPrimitiveTopology topo = recipe.topo;
        VkPipelineShaderStageCreateInfo stages[5]{};
        uint32_t stage_count = 0;
        auto add_stage = [&](VkShaderStageFlagBits stage, VkShaderModule m) {
            stages[stage_count] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            stages[stage_count].stage = stage;
            stages[stage_count].module = m;
            stages[stage_count].pName = "main";
            ++stage_count;
        };
        add_stage(VK_SHADER_STAGE_VERTEX_BIT, recipe.vs);
        if (recipe.tcs != VK_NULL_HANDLE) {
            add_stage(VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, recipe.tcs);
            add_stage(VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, recipe.tes);
        }
        if (recipe.gs != VK_NULL_HANDLE) add_stage(VK_SHADER_STAGE_GEOMETRY_BIT, recipe.gs);
        if (k.ps != nullptr) add_stage(VK_SHADER_STAGE_FRAGMENT_BIT, recipe.ps);
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = topo;
        VkPipelineTessellationStateCreateInfo ts{VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO};
        ts.patchControlPoints = std::max(recipe.patch_points, 1u);
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = 1;
        vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        // Faces are told apart in window coordinates, the same here as on the GPU (the viewport
        // is the title's). Triangles only: rectangles have no back.
        const RasterState raster = raster_of(s, at);
        rs.cullMode = (raster.cull_front ? VK_CULL_MODE_FRONT_BIT : 0u) | (raster.cull_back ? VK_CULL_MODE_BACK_BIT : 0u);
        if (recipe.gs != VK_NULL_HANDLE) rs.cullMode = VK_CULL_MODE_NONE;  // a rectangle's two triangles wind both ways
        rs.frontFace = raster.front_clockwise ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.depthBiasEnable = raster.bias ? VK_TRUE : VK_FALSE;  // (the values are dynamic)
        // Z clipping off (shadow maps: casters before the map's volume still cast): clamped.
        rs.depthClampEnable = d.depth_clamp && depth_clamp(s.clip_control) ? VK_TRUE : VK_FALSE;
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
            // DEPTH_BOUNDS_ENABLE bit 3; the bounds are dynamic (draw()).
            dss.depthBoundsTestEnable = d.depth_bounds && (s.depth_control & 8u) != 0;
            dss.minDepthBounds = 0.0f;
            dss.maxDepthBounds = 1.0f;
            if (at.depth == VK_FORMAT_D32_SFLOAT_S8_UINT && (s.depth_control & 1u) != 0) {
                dss.stencilTestEnable = VK_TRUE;
                const bool back = (s.depth_control & 0x80u) != 0;  // BACKFACE_ENABLE
                dss.front = stencil_face(s.stencil_control, (s.depth_control >> 8) & 7u, s.stencil_ref);
                dss.back = back ? stencil_face(s.stencil_control >> 12, (s.depth_control >> 20) & 7u, s.stencil_ref_bf) : dss.front;
            }
        }
        const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                                      VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
                                      VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_DEPTH_BIAS,
                                      VK_DYNAMIC_STATE_DEPTH_BOUNDS};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds.dynamicStateCount = d.depth_bounds ? 8 : 7;
        ds.pDynamicStates = dyn;
        VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        // A draw sampling its own targets (the key's last word, from draw()).
        if (k.state.back() & 1u) pci.flags |= VK_PIPELINE_CREATE_COLOR_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
        if (k.state.back() & 2u) pci.flags |= VK_PIPELINE_CREATE_DEPTH_STENCIL_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
        pci.stageCount = stage_count;
        pci.pStages = stages;
        pci.pVertexInputState = &vi;
        pci.pInputAssemblyState = &ia;
        pci.pTessellationState = recipe.tcs != VK_NULL_HANDLE ? &ts : nullptr;
        pci.pViewportState = &vp;
        pci.pRasterizationState = &rs;
        pci.pMultisampleState = &ms;
        pci.pColorBlendState = &cb;
        pci.pDepthStencilState = at.depth != VK_FORMAT_UNDEFINED ? &dss : nullptr;
        pci.pDynamicState = &ds;
        pci.layout = recipe.layout;
        pci.renderPass = recipe.pass;
        VkPipeline pipe;
        const PipelineTimer timer(*this);
        vk::check(d.vkCreateGraphicsPipelines(d.device, VK_NULL_HANDLE, 1, &pci, nullptr, &pipe), "vkCreateGraphicsPipelines");
        return pipe;
    }

    // Which entry point last took the lock, and the time draws waited behind each (stats).
    const char* holder = "nobody";
    std::map<std::string, uint64_t> lock_waits;

    // ---- indirect quad lists whose arguments the GPU writes (ps4/gnm_quads.h) ----
    VkBuffer quad_indices = VK_NULL_HANDLE;  // 0 1 2 0 2 3, 4 5 6 4 6 7, ... for kMaxIndirectQuads
    VkDescriptorSetLayout quad_args_set = VK_NULL_HANDLE;
    VkPipelineLayout quad_args_layout = VK_NULL_HANDLE;
    VkPipeline quad_args_pipeline = VK_NULL_HANDLE;

    void make_quad_arguments() {
        void* mapped = nullptr;
        make_buffer(VkDeviceSize{kMaxIndirectQuads} * 6 * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &quad_indices, &mapped);
        auto* index = static_cast<uint32_t*>(mapped);
        static const uint32_t order[6] = {0, 1, 2, 0, 2, 3};
        for (uint32_t q = 0; q < kMaxIndirectQuads; ++q) {
            for (uint32_t k = 0; k < 6; ++k) index[q * 6 + k] = q * 4 + order[k];
        }
        VkDescriptorSetLayoutBinding bindings[2] = {};
        for (uint32_t i = 0; i < 2; ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo sci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        sci.bindingCount = 2;
        sci.pBindings = bindings;
        vk::check(d.vkCreateDescriptorSetLayout(d.device, &sci, nullptr, &quad_args_set), "vkCreateDescriptorSetLayout");
        const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
        VkPipelineLayoutCreateInfo lci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        lci.setLayoutCount = 1;
        lci.pSetLayouts = &quad_args_set;
        lci.pushConstantRangeCount = 1;
        lci.pPushConstantRanges = &range;
        vk::check(d.vkCreatePipelineLayout(d.device, &lci, nullptr, &quad_args_layout), "vkCreatePipelineLayout");
        const std::vector<uint32_t> code = quad_list_arguments_spirv();
        VkShaderModuleCreateInfo mci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mci.codeSize = code.size() * 4;
        mci.pCode = code.data();
        VkShaderModule shader;
        vk::check(d.vkCreateShaderModule(d.device, &mci, nullptr, &shader), "vkCreateShaderModule");
        VkComputePipelineCreateInfo pci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        pci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        pci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        pci.stage.module = shader;
        pci.stage.pName = "main";
        pci.layout = quad_args_layout;
        vk::check(d.vkCreateComputePipelines(d.device, VK_NULL_HANDLE, 1, &pci, nullptr, &quad_args_pipeline), "vkCreateComputePipelines");
    }

    // A descriptor set of `layout` for this submission: one the slot made before and no longer
    // uses, else a new one.
    VkDescriptorSet take_set(VkDescriptorSetLayout layout) {
        if (sets_used >= kMaxSets / 2) throw std::runtime_error("descriptor sets exhausted for this submission");
        ++sets_used;
        VkDescriptorSet ds = VK_NULL_HANDLE;
        if (std::vector<VkDescriptorSet>& stock = free_sets[layout]; !stock.empty()) {
            ds = stock.back();
            stock.pop_back();
        } else {
            VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &layout;
            VkResult r = VK_ERROR_OUT_OF_POOL_MEMORY;
            if (!set_pools.empty()) {
                ai.descriptorPool = set_pools.back();
                r = d.vkAllocateDescriptorSets(d.device, &ai, &ds);
            }
            if (r == VK_ERROR_OUT_OF_POOL_MEMORY || r == VK_ERROR_FRAGMENTED_POOL) {  // the pool is used up: another
                const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kMaxSets},
                                                      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kMaxSets * 8},
                                                      {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, kMaxSets},
                                                      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, kMaxSets * 8},
                                                      {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxSets * 8},
                                                      {VK_DESCRIPTOR_TYPE_SAMPLER, kMaxSets * 8},
                                                      {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kMaxSets * 2}};
                VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
                dpi.maxSets = kMaxSets;
                dpi.poolSizeCount = 7;
                dpi.pPoolSizes = sizes;
                VkDescriptorPool pool;
                vk::check(d.vkCreateDescriptorPool(d.device, &dpi, nullptr, &pool), "vkCreateDescriptorPool");
                set_pools.push_back(pool);
                ai.descriptorPool = pool;
                r = d.vkAllocateDescriptorSets(d.device, &ai, &ds);
            }
            vk::check(r, "vkAllocateDescriptorSets");
        }
        slots[current].sets.emplace_back(layout, ds);
        return ds;
    }

    // Records the pass that turns the quad list arguments at `indirect` (which the GPU writes)
    // into an indexed draw's, and returns where in the ring they will be.
    VkDeviceSize convert_quad_arguments(uint64_t indirect, bool with_indices, uint32_t max_quads) {
        if (quad_args_pipeline == VK_NULL_HANDLE) make_quad_arguments();
        const uint64_t arg_bytes = with_indices ? 20 : 16;
        uint64_t bytes = arg_bytes;
        Span args = guest_span(indirect, &bytes);
        if (Span sh; args.buffer != ring && shadow_span(indirect, bytes, false, &sh)) args = sh;
        if (bytes < arg_bytes || args.offset % 4 != 0) throw std::runtime_error("indirect draw arguments not readable");
        const VkDeviceSize out = alloc(20);
        const VkDescriptorSet ds = take_set(quad_args_set);
        // Bound from an aligned offset; the push constants say where the dwords are.
        const VkDeviceSize align = std::max<VkDeviceSize>(d.properties.limits.minStorageBufferOffsetAlignment, 4);
        const VkDeviceSize in_extra = args.offset % align, out_extra = out % align;
        const VkDescriptorBufferInfo info[2] = {{args.buffer, args.offset - in_extra, in_extra + arg_bytes}, {ring, out - out_extra, out_extra + 20}};
        VkWriteDescriptorSet writes[2] = {};
        for (uint32_t i = 0; i < 2; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = ds;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &info[i];
        }
        d.vkUpdateDescriptorSets(d.device, 2, writes, 0, nullptr);
        end_pass();
        barrier();  // the arguments are written by work recorded before
        const uint32_t constants[4] = {static_cast<uint32_t>(in_extra / 4), static_cast<uint32_t>(out_extra / 4), max_quads,
                                       with_indices ? 1u : 0u};
        d.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, quad_args_pipeline);
        d.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, quad_args_layout, 0, 1, &ds, 0, nullptr);
        d.vkCmdPushConstants(cmd, quad_args_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, constants);
        d.vkCmdDispatch(cmd, 1, 1, 1);
        barrier();
        return out;
    }

    // Feedback loops: on where the device has them, unless PS4RL_FEEDBACK_COPIES=1 asks for the
    // copies (to compare). set_feedback: what the stages bound since it was cleared sample of
    // the draw's own targets (1 colour, 2 depth); the pipeline is made for it.
    bool feedback_loops = false;
    uint32_t set_feedback = 0;
    std::vector<uint64_t> draw_targets;        // draw()'s scratch
    std::vector<const Target*> draw_images;
    std::vector<VkDescriptorBufferInfo> set_buffers;  // stage_set's scratch
    std::vector<VkDescriptorImageInfo> set_images;
    std::vector<VkWriteDescriptorSet> set_writes;
    std::vector<uint32_t> set_offsets;  // the dynamic offsets of the sets a draw binds, stage after stage

    // ---- a stage's set, remembered ----
    // Most draws bind what an earlier draw bound: the same vertex buffers, textures and
    // samplers, named by the same descriptor words. Looking each of them up again (the buffer
    // copies' table, the shadows, the textures' map, the samplers') and writing a descriptor
    // set with what was found was half of what recording a draw cost. So a stage's set is
    // remembered by its translation and the descriptor words, and bound again while nothing
    // it rests on has changed:
    //  * `Stamp`: the guest watch's generation (a CPU write to watched memory; a fetched
    //    page), and counts of buffer copies dropped, of shadow changes (a window made, pages
    //    handed to the GPU or taken back), of images retired, and of addresses becoming render
    //    targets for the first time.
    //  * after kResolvedEpochs submissions it is looked up afresh anyway, which is when
    //    textures are checked for new contents and the choices made for pending GPU writes
    //    are made again.
    // Only what stays put is remembered: video-memory copies, shadows whose pages are all the
    // GPU's, guest memory outside every shadow window, tiled textures that are no targets,
    // samplers. The constants block and small buffers copied into the ring are written for
    // every draw: the set binds the ring from its start, and the place of each goes with the
    // bind as a dynamic offset (StageInfo::dynamic). A stage with anything else (stores,
    // targets, stand-ins, linear textures, storage images, the GDS) is looked up every time,
    // and so are dispatches (their accesses are tracked for barriers).
    //
    // Copied buffers are a draw's own data, at an address the title hands out anew every
    // frame: with the address in the key such a stage was never met again (nine in ten of the
    // stages that could be remembered). So which of a stage's buffers get copied is learned
    // (StageInfo::copied_mask), and those buffers' addresses are left out of the key: the copy
    // is made from wherever the descriptor points now, after checking that guest memory is
    // what the GPU would read there (guest_current) and no GPU write is pending.
    //
    // (Remembering the bindings alone, and writing a set with them for every draw, was slower
    // than looking them up: 37 frames a second for 40.)
    struct Stamp {
        uint64_t generation = 0, residents = 0, shadows = 0, images = 0, targets = 0;
        bool operator==(const Stamp&) const = default;
    };
    uint64_t residents_version = 1, shadow_version = 1, image_version = 1, targets_version = 1;
    std::unordered_set<uint64_t> target_bases;  // addresses that were ever a target
    void note_target_base(uint64_t base) {
        if (target_bases.insert(base).second) ++targets_version;
    }
    Stamp stamp_now() const {
        return {ps4::libkernel::guest_watch::generation(), residents_version, shadow_version, image_version, targets_version};
    }
    static constexpr uint64_t kResolvedEpochs = 256;
    static constexpr uint64_t kResolvedEpochsNoImage = 4096;  // (nothing of theirs is checked on a lookup that the stamp does not cover)
    static constexpr uint64_t kResolvedSweep = 256;  // submissions between sweeps of `resolved`, and how long an unused one stays
    uint64_t resolved_swept = 0;
    enum class Fresh : uint32_t { Constants, Zeros, Copy };  // what is written anew for every draw
    struct Resolved {
        VkDescriptorSet set = VK_NULL_HANDLE;  // its own: of no submission's (see take_set)
        VkDescriptorSetLayout layout = VK_NULL_HANDLE;
        // In one block (so that binding a remembered set reads two places in memory, not
        // five): the descriptor words, binding by binding; then (Fresh | binding index << 8,
        // bytes) for each binding written anew; then the constants' offset words as (slot,
        // value).
        std::vector<uint32_t> data;
        uint32_t words = 0, fresh = 0, offset_words = 0;
        uint64_t copied_mask = 0;  // the bindings whose address the key leaves out
        uint64_t epochs = 0;       // submissions it stays good for
        Stamp stamp;
        uint64_t made = 0, used = 0;  // submissions
    };
    std::unordered_map<uint64_t, Resolved> resolved;  // by hash of translation, set, mask and words
    // A remembered set that is no longer wanted: free when the current submission is done
    // (it may be bound in it), as that submission's own sets are.
    void retire_set(Resolved& r) {
        if (r.set != VK_NULL_HANDLE) slots[current].sets.emplace_back(r.layout, r.set);
        r.set = VK_NULL_HANDLE;
    }
    // Whether guest memory holds what the GPU would read at [address, address + bytes): no
    // shadow there is newer, and no record is waiting to be copied back.
    bool guest_current(uint64_t address, uint64_t bytes) {
        Shadow* sh = shadow_of(address, bytes, false);
        if (sh == nullptr) return shadows.empty() || !shadow_straddles(address, bytes);
        for (std::size_t p = (address - sh->base) / kShadowPage; p <= (address + bytes - 1 - sh->base) / kShadowPage; ++p) {
            const ShadowPage& pg = sh->pages[p];
            if ((pg.state != PageState::Host && pg.state != PageState::Both) || pg.records) return false;
        }
        return true;
    }
    // (shadow_of says null both for "no window" and for a range that runs past a window's end.)
    bool shadow_straddles(uint64_t address, uint64_t bytes) const {
        auto it = shadows.upper_bound(address + bytes - 1);
        if (it == shadows.begin()) return false;
        --it;
        return address < it->second.end && it->second.base < address + bytes;
    }
    std::vector<uint32_t> resolve_words;  // scratch
    struct Draft {                        // the stage being looked up
        std::vector<std::pair<uint32_t, uint32_t>> fresh;         // (Fresh | binding index << 8, bytes)
        std::vector<std::pair<uint32_t, uint32_t>> offset_words;  // (constants slot, value)
        uint64_t copied = 0;                                      // bit = binding index
    } draft;
    bool draft_ok = false, last_shadow_all_gpu = false;
    const bool resolved_on = [] {
        const char* v = std::getenv("PS4RL_REMEMBER_BINDINGS");
        return v == nullptr || *v != '0';
    }();
    // A stage's descriptor words into resolve_words; their hash with the translation and set.
    uint64_t resolve_key(const PreparedStage& st, uint32_t set, uint64_t mask) {
        std::vector<uint32_t>& words = resolve_words;
        words.clear();
        uint64_t h = hash_mix(hash_mix(reinterpret_cast<uintptr_t>(st.translation), set), mask);
        const auto& bindings = st.translation->bindings;
        for (std::size_t i = 0; i < bindings.size(); ++i) {
            const auto& b = bindings[i];
            if (b.kind == gcn::ShaderBinding::Kind::Constants) continue;
            const bool copied = i < 64 && ((mask >> i) & 1u) != 0;
            for (std::size_t k = 0; k < b.descriptor.size(); ++k) {
                uint32_t v = source_value(st, b.descriptor[k]);
                if (copied) v = gcn::buffer_word_without_base(static_cast<uint32_t>(k), v);
                words.push_back(v);
                h = hash_mix(h, v);
            }
        }
        return h;
    }
    // A binding in the upload ring at `at`: with dynamic offsets the set binds the ring from
    // its start, and `at` goes with the bind (offsets[info.slot[i]]).
    VkDescriptorBufferInfo ring_binding(const StageInfo& info, uint32_t* offsets, std::size_t i, VkDeviceSize at, VkDeviceSize bytes) {
        if (!info.dynamic) return {ring, at, bytes};
        offsets[info.slot[i]] = static_cast<uint32_t>(at);
        return {ring, 0, bytes};
    }
    // Writes what a remembered set needs anew for this draw, and its dynamic offsets (at
    // set_offsets[first]). False when the stage has to be looked up after all: a buffer that
    // would be copied is not what the GPU would read now, or not readable.
    bool reuse_resolved(Resolved& r, const PreparedStage& st, const StageInfo& info, std::size_t first) {
        const auto& bindings = st.translation->bindings;
        const uint32_t* fresh = r.data.data() + r.words;
        const uint32_t* offset_words = fresh + std::size_t{r.fresh} * 2;
        uint64_t bases[64];  // of the buffers copied, in order (their binding indices are below 64)
        uint32_t copies = 0;
        for (uint32_t k = 0; k < r.fresh; ++k) {
            if (static_cast<Fresh>(fresh[2 * k] & 0xFFu) != Fresh::Copy) continue;
            const auto& b = bindings[fresh[2 * k] >> 8];
            const uint64_t bytes = fresh[2 * k + 1];
            const uint64_t base = gcn::buffer_base(source_value(st, b.descriptor[0]), source_value(st, b.descriptor[1]));
            if (base == 0 || guest_write_pending(base, bytes) || !guest_current(base, bytes) || !guest_readable(base, bytes)) return false;
            bases[copies++] = base;
        }
        copies = 0;
        for (uint32_t k = 0; k < r.fresh; ++k) {
            const std::size_t i = fresh[2 * k] >> 8;
            const uint64_t bytes = fresh[2 * k + 1];
            VkDeviceSize at = 0;
            switch (static_cast<Fresh>(fresh[2 * k] & 0xFFu)) {
                case Fresh::Constants: {
                    at = alloc(gcn::kConstantBlockWords * 4);
                    auto* words = reinterpret_cast<uint32_t*>(ring_ptr + at);
                    std::memcpy(words, st.draw.user_data, sizeof st.draw.user_data);
                    std::memcpy(words + 16, st.words.data(), std::min<std::size_t>(st.words.size(), gcn::kConstantWords - 16) * 4);
                    for (uint32_t w = 0; w < r.offset_words; ++w) words[offset_words[2 * w]] = offset_words[2 * w + 1];
                    break;
                }
                case Fresh::Zeros:
                    at = alloc(16);
                    std::memset(ring_ptr + at, 0, 16);
                    break;
                case Fresh::Copy:
                    at = alloc((bytes + 3) & ~VkDeviceSize{3});
                    std::memcpy(ring_ptr + at, reinterpret_cast<const void*>(static_cast<uintptr_t>(bases[copies++])), bytes);
                    ++stats.ring_copies;
                    break;
            }
            set_offsets[first + info.slot[i]] = static_cast<uint32_t>(at);
        }
        r.used = epoch;
        ++stats.sets_reused;
        return true;
    }

    // The descriptor set of one stage: constants, buffers (copied guest memory), images
    // (placeholder) and samplers.
    VkDescriptorSet stage_set(const PreparedStage& st, uint32_t set, VkShaderStageFlags stage,
                              const std::vector<uint64_t>& drawing_to) {
        StageInfo& info = stage_info(st.translation, set, stage);
        const VkDescriptorSetLayout layout = info.layout;
        const std::size_t first = set_offsets.size();  // this set's dynamic offsets: zero unless set below
        set_offsets.resize(first + info.offsets, 0);
        const bool remember = info.dynamic && !traced_program(st.program) && !trace_textures_on();
        uint64_t resolved_key = 0;
        const uint64_t mask = info.copied_mask;
        if (remember) {
            resolved_key = resolve_key(st, set, mask);
            if (const auto it = resolved.find(resolved_key); it != resolved.end()) {
                Resolved& r = it->second;
                if (r.set != VK_NULL_HANDLE && r.copied_mask == mask && r.words == resolve_words.size() &&
                    std::memcmp(r.data.data(), resolve_words.data(), resolve_words.size() * 4) == 0 && r.stamp == stamp_now() &&
                    epoch - r.made < r.epochs && reuse_resolved(r, st, info, first)) {
                    return r.set;
                }
            }
        }
        ++stats.sets_resolved;
        draft_ok = remember;
        draft.fresh.clear();
        draft.offset_words.clear();
        draft.copied = 0;
        uint32_t* const offsets = set_offsets.data() + first;
        const VkDescriptorType constants_type = info.dynamic ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        const VkDescriptorType buffer_type = info.dynamic ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        const VkDescriptorSet ds = take_set(layout);
        const auto& bindings = st.translation->bindings;
        // (Kept between calls: three allocations a stage a draw otherwise, and the writes grew
        // one at a time.)
        std::vector<VkDescriptorBufferInfo>& buffers = set_buffers;
        std::vector<VkDescriptorImageInfo>& images = set_images;
        std::vector<VkWriteDescriptorSet>& writes = set_writes;
        if (set == 0) set_accesses.clear();  // (a draw's second stage adds to the first's)
        if (g_trace_program_every && traced_program(st.program)) {
            // The stage's scalar inputs, for replaying it elsewhere: its user-data SGPRs, then
            // each table load (where from, byte offset, dwords) with the words it read.
            std::string line;
            char item[48];
            for (uint32_t k = 0; k < 16; ++k) {
                std::snprintf(item, sizeof item, " %08x", st.draw.user_data[k]);
                line += item;
            }
            line += " |";
            for (const gcn::TableLoad& l : st.translation->loads) {
                std::snprintf(item, sizeof item, " [%c%u+0x%x x%u]", l.address_lo.kind == gcn::DwordSource::Kind::UserData ? 'u' : 'w',
                              l.address_lo.index, l.byte_offset, l.count);
                line += item;
                for (uint32_t k = 0; k < l.count && l.first_slot + k < st.words.size(); ++k) {
                    std::snprintf(item, sizeof item, " %08x", st.words[l.first_slot + k]);
                    line += item;
                }
            }
            std::fprintf(stderr, "[ps4] program %016llx sgprs:%s\n", static_cast<unsigned long long>(st.program), line.c_str());
        }
        buffers.assign(bindings.size(), VkDescriptorBufferInfo{});
        images.assign(bindings.size(), VkDescriptorImageInfo{});
        writes.clear();
        writes.reserve(bindings.size());
        uint32_t* constant_words = nullptr;  // the buffers' offset words are filled as they bind
        // A buffer this stage writes may alias one it reads: mark the writes first, so the read
        // stays in place (and sees them).
        for (const auto& b : bindings) {
            if (b.kind != gcn::ShaderBinding::Kind::Buffer || !b.written) continue;
            draft_ok = false;  // (a stage that stores is looked up every time)
            uint32_t v[4];
            for (int k = 0; k < 4; ++k) v[k] = source_value(st, b.descriptor[k]);
            const uint32_t stride = (v[1] >> 16) & 0x3FFFu;
            mark_gpu_written(gcn::buffer_base(v[0], v[1]), std::min<uint64_t>(stride != 0 ? uint64_t{stride} * v[2] : v[2], kMaxBufferBytes));
        }
        for (std::size_t i = 0; i < bindings.size(); ++i) {
            const auto& b = bindings[i];
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet = ds;
            w.dstBinding = b.binding;
            w.descriptorCount = 1;
            switch (b.kind) {
                case gcn::ShaderBinding::Kind::Constants: {
                    const VkDeviceSize at = alloc(gcn::kConstantBlockWords * 4);
                    auto* words = reinterpret_cast<uint32_t*>(ring_ptr + at);
                    // Only the words a shader reads are written (the ring is write-combined
                    // video memory, written for every stage of every draw): the user data, the
                    // table words it loaded, and each buffer's offset word as it binds.
                    std::memcpy(words, st.draw.user_data, sizeof st.draw.user_data);
                    std::memcpy(words + 16, st.words.data(), std::min<std::size_t>(st.words.size(), gcn::kConstantWords - 16) * 4);
                    constant_words = words;
                    draft.fresh.emplace_back(static_cast<uint32_t>(Fresh::Constants) | static_cast<uint32_t>(i) << 8, 0u);
                    buffers[i] = ring_binding(info, offsets, i, at, gcn::kConstantBlockWords * 4);
                    w.descriptorType = constants_type;
                    w.pBufferInfo = &buffers[i];
                    break;
                }
                case gcn::ShaderBinding::Kind::Buffer: {
                    uint32_t v[4];
                    for (int k = 0; k < 4; ++k) v[k] = source_value(st, b.descriptor[k]);
                    const uint64_t base = gcn::buffer_base(v[0], v[1]);  // 40-bit GPU address
                    const uint32_t stride = (v[1] >> 16) & 0x3FFFu;
                    uint64_t bytes = stride != 0 ? uint64_t{stride} * v[2] : v[2];
                    bytes = (bytes + 3) & ~uint64_t{3};
                    if (base != 0 && bytes != 0 && traced_program(st.program) && trace_program(st.program, i, base, "buffer")) {
                        std::string line;
                        char item[40];
                        for (uint64_t k = 0; k < std::min<uint64_t>(bytes / 4, g_trace_program_every ? 8192 : 96); ++k) {
                            uint32_t word;
                            float f;
                            std::memcpy(&word, reinterpret_cast<const uint8_t*>(base) + k * 4, 4);
                            std::memcpy(&f, &word, 4);
                            if (g_trace_program_every) {  // (every draw of a frame: the words alone)
                                if (k % 8 == 0) std::snprintf(item, sizeof item, "\n    %02llx: %08x", static_cast<unsigned long long>(k), word);
                                else std::snprintf(item, sizeof item, " %08x", word);
                            } else if (k % 4 == 0) {
                                std::snprintf(item, sizeof item, "\n    %02llx: %08x (%g)", static_cast<unsigned long long>(k), word, static_cast<double>(f));
                            } else {
                                std::snprintf(item, sizeof item, " %08x (%g)", word, static_cast<double>(f));
                            }
                            line += item;
                        }
                        // V#: stride [61:48], records (word 2), channel selects [107:96], number
                        // format [110:108], data format [114:111].
                        std::fprintf(stderr, "[ps4] program %016llx buffer %zu: 0x%llx, %llu bytes, stride %u, %u records, fmt %u num %u sel 0x%03x%s\n",
                                     static_cast<unsigned long long>(st.program), i, static_cast<unsigned long long>(base),
                                     static_cast<unsigned long long>(bytes), stride, v[2], (v[3] >> 15) & 0xFu, (v[3] >> 12) & 7u,
                                     v[3] & 0xFFFu, line.c_str());
                    }
                    if (base == 0 || bytes == 0) {  // an unbound buffer reads zeros
                        const VkDeviceSize at = alloc(16);
                        std::memset(ring_ptr + at, 0, 16);
                        buffers[i] = ring_binding(info, offsets, i, at, 16);
                        draft.fresh.emplace_back(static_cast<uint32_t>(Fresh::Zeros) | static_cast<uint32_t>(i) << 8, 16u);
                        if (constant_words != nullptr && b.offset_slot >= gcn::kConstantWords && b.offset_slot < gcn::kConstantBlockWords) {
                            constant_words[b.offset_slot] = 0;
                            draft.offset_words.emplace_back(b.offset_slot, 0u);
                        }
                    } else {
                        // Descriptor offsets are aligned down; the shader adds the rest (its
                        // offset word in the constants block).
                        bytes = std::min<uint64_t>(bytes, d.properties.limits.maxStorageBufferRange & ~uint64_t{3});
                        Span span = guest_span(base, &bytes);
                        Span shadowed;
                        // Whether the binding stays put (see Resolved), or is a copy made now.
                        bool stays = false, copied = false;
                        last_shadow_all_gpu = false;
                        if (span.buffer != ring && shadow_span(base, (bytes + 3) & ~VkDeviceSize{3}, b.written, &shadowed)) {
                            // In a window the GPU writes: its shadow (see shadow_span).
                            span = shadowed;
                            stays = !b.written && last_shadow_all_gpu;
                            if (b.written) mark_gpu_written(base, bytes);
                        } else if (buffer_cache && !b.written && bytes <= kCachedBufferBytes && span.buffer != ring && !guest_write_pending(base, bytes)) {
                            // Read only: a video-memory copy. It starts at the base, so a base that
                            // is not dword-aligned in memory is in the copy, and dword loads from it
                            // do not straddle two words.
                            Span copy;
                            if (buffer_copy(base, span, (bytes + 3) & ~VkDeviceSize{3}, &copy)) {
                                span = copy;
                                stays = true;
                            } else if (ring_vram && bytes <= kRingCopyBytes) {
                                copied = true;
                                // On pages that cannot be watched (the CPU writes them every
                                // frame: a job's parameters, a draw's constants): small ones
                                // are copied into the upload ring now. In place the GPU read
                                // each from system memory - several a compute job, hundreds of
                                // jobs a frame. (The bytes are the CPU's as of recording; GPU
                                // writes there are not pending, checked above.)
                                const VkDeviceSize at = alloc((bytes + 3) & ~VkDeviceSize{3});
                                std::memcpy(ring_ptr + at, reinterpret_cast<const void*>(static_cast<uintptr_t>(base)), bytes);
                                span = {ring, at};
                                ++stats.ring_copies;
                            } else {
                                stays = span.buffer != ring && shadow_of(base, bytes, false) == nullptr;  // in place
                                if (verify_inplace && span.buffer != ring) inplace_reads.push_back({base, bytes, bytes_hash(base, bytes)});
                            }
                        } else if (b.written) {
                            mark_gpu_written(base, bytes);
                            mark_inplace(base, bytes);
                        } else {
                            // In place (a GPU write is pending there, or it is large): guest
                            // memory itself, which stays what the GPU reads unless a shadow
                            // may come to hold newer bytes.
                            stays = span.buffer != ring && shadow_of(base, bytes, false) == nullptr;
                        }
                        access_buffer(base, bytes, b.read || !b.written, b.written);
                        if (g_trace_program_every && traced_program(st.program)) {
                            // How the binding reaches the GPU (every draw of a traced frame).
                            const Shadow* in_shadow = nullptr;
                            for (const auto& [sbase, sh] : shadows) {
                                if (sh.buffer == span.buffer) in_shadow = &sh;
                            }
                            bool resident = false;
                            for (const ResidentChunk& ch : resident_chunks) resident = resident || ch.buffer == span.buffer;
                            std::string pages;
                            if (const Shadow* sh = shadow_of(base, bytes, false)) {
                                static const char* const names[] = {"Host", "Both", "Gpu", "Hot"};
                                for (std::size_t p = (base - sh->base) / kShadowPage; p <= (base + bytes - 1 - sh->base) / kShadowPage && pages.size() < 80; ++p) {
                                    const ShadowPage& pg = sh->pages[p];
                                    pages += std::string(" ") + names[static_cast<int>(pg.state)] + (pg.hot ? "/hot" : "") + (pg.records ? "/records" : "") +
                                             (pg.back ? "/back" : "");
                                }
                            }
                            std::fprintf(stderr, "[ps4] program %016llx route %zu: 0x%llx %llu bytes -> %s%s%s; shadow pages:%s\n",
                                         static_cast<unsigned long long>(st.program), i, static_cast<unsigned long long>(base),
                                         static_cast<unsigned long long>(bytes),
                                         span.buffer == ring ? "the ring (copied now)" : in_shadow != nullptr ? "its shadow" : resident ? "a video-memory copy" : "in place",
                                         stays ? ", stays" : "", copied ? ", copied" : "", pages.empty() ? " none" : pages.c_str());
                        }
                        const VkDeviceSize align = std::max<VkDeviceSize>(d.properties.limits.minStorageBufferOffsetAlignment, 4);
                        const VkDeviceSize extra = span.offset % align;
                        buffers[i] = {span.buffer, span.offset - extra, bytes + extra};
                        if (copied && extra == 0 && i < 64) {
                            draft.fresh.emplace_back(static_cast<uint32_t>(Fresh::Copy) | static_cast<uint32_t>(i) << 8, static_cast<uint32_t>(bytes));
                            draft.copied |= uint64_t{1} << i;
                            buffers[i] = ring_binding(info, offsets, i, span.offset, bytes);
                        } else if (!stays) {
                            draft_ok = false;
                        }
                        if (constant_words != nullptr && b.offset_slot >= gcn::kConstantWords && b.offset_slot < gcn::kConstantBlockWords) {
                            constant_words[b.offset_slot] = static_cast<uint32_t>(extra);
                            draft.offset_words.emplace_back(b.offset_slot, static_cast<uint32_t>(extra));
                        }
                    }
                    w.descriptorType = buffer_type;
                    w.pBufferInfo = &buffers[i];
                    break;
                }
                case gcn::ShaderBinding::Kind::StorageImage: {
                    draft_ok = false;
                    uint32_t tw[8] = {};
                    for (std::size_t k = 0; k < b.descriptor.size() && k < 8; ++k) tw[k] = source_value(st, b.descriptor[k]);
                    trace_writer(gcn::image_base(tw[0], tw[1]), "compute (cs hash, 0)", st.program, 0);
                    access_image(gcn::image_base(tw[0], tw[1]), true);
                    images[i] = {VK_NULL_HANDLE, storage_view(tw, b.view, b.component, b.atomic), VK_IMAGE_LAYOUT_GENERAL};
                    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                    w.pImageInfo = &images[i];
                    break;
                }
                case gcn::ShaderBinding::Kind::Gds: {
                    draft_ok = false;
                    uint64_t gds_bytes = pm4::kGdsBytes;
                    const Span span = guest_span(reinterpret_cast<uintptr_t>(gds()), &gds_bytes);
                    set_accesses.push_back({kGdsKey, kGdsKey, false, true});  // (appends and consumes: atomic)
                    buffers[i] = {span.buffer, span.offset, pm4::kGdsBytes};
                    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                    w.pBufferInfo = &buffers[i];
                    break;
                }
                case gcn::ShaderBinding::Kind::Export: {  // PS4RL_SHADER_EXPORT
                    draft_ok = false;
                    buffers[i] = export_binding();
                    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                    w.pBufferInfo = &buffers[i];
                    break;
                }
                case gcn::ShaderBinding::Kind::Lds:
                case gcn::ShaderBinding::Kind::Indices:
                case gcn::ShaderBinding::Kind::TessFactors: {  // the tessellated draw's own buffers (tess_prepass)
                    draft_ok = false;
                    const TessBuffers::Part& part = b.kind == gcn::ShaderBinding::Kind::Lds       ? tess_buffers.lds
                                                    : b.kind == gcn::ShaderBinding::Kind::Indices ? tess_buffers.indices
                                                                                                  : tess_buffers.factors;
                    if (part.bytes == 0) throw std::runtime_error("a tessellation buffer bound outside a tessellated draw");
                    set_accesses.push_back({kTessKey, kTessKey, true, b.kind != gcn::ShaderBinding::Kind::Indices});
                    buffers[i] = {part.span.buffer, part.span.offset, part.bytes};
                    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                    w.pBufferInfo = &buffers[i];
                    break;
                }
                case gcn::ShaderBinding::Kind::Image: {
                    // T# base address: bits [39:0] of the descriptor, in 256-byte units. An image
                    // that is a render target drawn here samples it (render to texture); other
                    // images bind the placeholder until untiling is in place.
                    const uint32_t w0 = source_value(st, b.descriptor[0]), w1 = source_value(st, b.descriptor[1]);
                    const uint64_t base = gcn::image_base(w0, w1);
                    trace_reader(base, st.program, w1);
                    access_image(base, false);
                    const auto rt = targets.find(base);
                    VkImageView view = VK_NULL_HANDLE;
                    const uint32_t w2 = source_value(st, b.descriptor[2]), w3 = source_value(st, b.descriptor[3]);
                    const uint32_t tile = (w3 >> 20) & 0x1Fu;
                    const bool written = std::find(drawing_to.begin(), drawing_to.end(), base) != drawing_to.end();
                    auto dt = depth_targets.find(base);
                    bool stencil_read = false;
                    if (dt == depth_targets.end()) {  // a depth buffer's stencil, sampled
                        if (const auto so = stencil_of.find(base); so != stencil_of.end()) {
                            dt = depth_targets.find(so->second);
                            stencil_read = dt != depth_targets.end();
                        }
                    }
                    // A 2D descriptor's extent is the image's (see fit); not while this draw
                    // renders the target.
                    if (b.view == gcn::ImageView::D2 && !written && !stencil_read) {
                        const uint32_t tw = (w2 & 0x3FFFu) + 1, th = ((w2 >> 14) & 0x3FFFu) + 1;
                        const uint32_t tp = b.descriptor.size() >= 8 ? ((source_value(st, b.descriptor[4]) >> 13) & 0x3FFFu) + 1 : 0;
                        if (rt != targets.end()) fit(rt->second, tw, th, tp);
                        else if (dt != depth_targets.end()) fit(dt->second, tw, th, tp);
                    }
                    std::string why;  // when a stand-in is bound
                    VkImageView from_memory_view = VK_NULL_HANDLE;  // the view texture() gave, if it was asked
                    const auto one_d = (b.view == gcn::ImageView::D1 || b.view == gcn::ImageView::D1Array) && !b.compare ? images_1d.find(base)
                                                                                                                         : images_1d.end();
                    const auto volume = (b.view == gcn::ImageView::D3 || b.view == gcn::ImageView::D2Array) && !b.compare ? volumes.find(base)
                                                                                                                          : volumes.end();
                    if (one_d != images_1d.end() && component_of(one_d->second.format) == b.component) {
                        uint32_t tw[8] = {};  // (words 5: its slices)
                        if (b.descriptor.size() >= 8) tw[5] = source_value(st, b.descriptor[5]);
                        view = view_1d(one_d->second, b.view, tw);  // a 1D image a shader wrote (storage_view_1d)
                    } else if (volume != volumes.end() && volume->second.kind == b.view && component_of(volume->second.format) == b.component) {
                        uint32_t tw[8] = {};
                        if (b.descriptor.size() >= 8) tw[5] = source_value(st, b.descriptor[5]);
                        view = view_volume(volume->second, tw);  // a 3D or 2D-array image a shader wrote (storage_view_volume)
                    } else if (rt != targets.end() && !written) {
                        if (b.compare) audit("depth compare against a colour target", st.program);
                        view = target_view(rt->second, b.view, b.component, b.compare);
                        if (view == VK_NULL_HANDLE && b.view == gcn::ImageView::Cube && !b.compare) view = cube_view(base, rt->second, b.component);
                        if (view == VK_NULL_HANDLE) {
                            why = "render target (format " + std::to_string(rt->second.format) + ") seen as view " +
                                  std::to_string(static_cast<int>(b.view)) + ", component " + std::to_string(static_cast<int>(b.component)) +
                                  (b.compare ? ", compare" : "");
                        }
                    } else if (stencil_read && !written) {
                        // Stencil reads as uint; a float view of it is not possible.
                        if (dt->second.stencil_view != VK_NULL_HANDLE && b.view == gcn::ImageView::D2 &&
                            b.component == gcn::ImageComponent::Uint) {
                            view = dt->second.stencil_view;
                        } else {
                            why = "stencil sampled as view " + std::to_string(static_cast<int>(b.view)) + ", component " +
                                  std::to_string(static_cast<int>(b.component));
                        }
                    } else if (dt != depth_targets.end() && !written) {
                        view = target_view(dt->second, b.view, b.component, b.compare);  // shadow maps
                        if (view == VK_NULL_HANDLE) why = "depth target seen as another view";
                    } else if (written && rt != targets.end()) {
                        // Sampled by the draw that writes it: the target itself where the device
                        // has feedback loops (the GPU reads the memory it writes; a pixel reading
                        // its own texel sees what was there before), a copy taken before the
                        // draw otherwise.
                        if (feedback_loops) view = target_view(rt->second, b.view, b.component, b.compare);
                        if (view != VK_NULL_HANDLE) {
                            set_feedback |= 1u;
                        } else {
                            view = snapshot(rt->second, b.view, b.component, b.compare);
                            if (view == VK_NULL_HANDLE) why = "sampled by a draw that writes it (no copy of this kind)";
                        }
                    } else if (written && dt != depth_targets.end() && !stencil_read) {
                        if (feedback_loops) view = target_view(dt->second, b.view, b.component, b.compare);
                        if (view != VK_NULL_HANDLE) {
                            set_feedback |= 2u;
                        } else {
                            view = snapshot(dt->second, b.view, b.component, b.compare);
                            if (view == VK_NULL_HANDLE) why = "depth sampled by a draw that writes it (no copy of this kind)";
                        }
                    } else if (written) {
                        why = "sampled by a draw that writes it";
                    } else if (b.descriptor.size() >= 8 && !b.compare) {
                        uint32_t tw[8];
                        for (int k = 0; k < 8; ++k) tw[k] = source_value(st, b.descriptor[k]);
                        try {
                            view = texture(base, tw, b.view);
                            from_memory_view = view;
                        } catch (const std::runtime_error& e) {  // this texture only: the draw goes on
                            if (reasons.size() < 64 && reasons.insert(e.what()).second) {
                                std::fprintf(stderr, "[ps4] GPU: texture not rendered: %s\n", e.what());
                            }
                            why = e.what();
                        }
                    } else {
                        why = b.compare ? "depth compare on memory that is no depth target"
                                        : "tiling index " + std::to_string(tile) + " (not a target drawn here)";
                    }
                    // Remembered only as a 1D-tiled texture read from memory (kept until its
                    // memory changes): targets, linear textures (read every submission) and
                    // stand-ins are looked up every time.
                    if (!(from_memory_view == view && view != VK_NULL_HANDLE && tile == 13) || (from_memory_view != VK_NULL_HANDLE && texture_volatile)) {
                        draft_ok = false;
                    }
                    if (view == VK_NULL_HANDLE) {
                        char at[24];
                        std::snprintf(at, sizeof at, " at 0x%llx", static_cast<unsigned long long>(base));
                        ++standin_reasons[why + at];
                        ++stats.placeholder_textures;
                        dump_texture(base, w1, w2, w3, b.descriptor.size() >= 8 ? source_value(st, b.descriptor[4]) : 0);
                        view = placeholder_for(b.view, b.component, b.compare);
                    }
                    const bool traced = traced_program(st.program);
                    const std::string outcome = !traced && !trace_textures_on() ? std::string()
                                                : !why.empty() ? why : rt != targets.end() ? "render target"
                                                : dt != depth_targets.end() ? "depth target" : "uploaded";
                    // (The textures of a traced program are dumped whatever their number.)
                    if (traced) dump_texture(base, w1, w2, w3, b.descriptor.size() >= 8 ? source_value(st, b.descriptor[4]) : 0, true);
                    if (traced ? trace_program(st.program, i, base, outcome) : trace_textures()) {
                        // T#: width [77:64] + 1, height [91:78] + 1, data format [57:52], tiling
                        // index [120:116], type [127:124].
                        // The first 16 bytes there (512 of a texture no larger than 8 x 8).
                        char head[1032] = "?";
                        const int shown = ((w2 & 0x3FFFu) < 8 && ((w2 >> 14) & 0x3FFFu) < 8) ? 512 : 16;
                        if (guest_readable(base, static_cast<uint64_t>(shown))) {
                            const auto* m = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(base));
                            for (int k = 0; k < shown; ++k) std::snprintf(head + 2 * k, 3, "%02x", m[k]);
                        }
                        // (T# levels: BASE_LEVEL [111:108], LAST_LEVEL [115:112]; pow2pad [121];
                        // pitch [154:141] + 1; MIN_LOD [51:40] in 1/256.)
                        const uint32_t w4 = b.descriptor.size() >= 8 ? source_value(st, b.descriptor[4]) : 0;
                        std::fprintf(stderr, "[ps4] program %016llx image %zu: 0x%llx %ux%u fmt %u num %u tile %u type %u levels %u..%u pitch %u pow2pad %u minlod %u -> %s (target 0x%llx, memory %s)\n",
                                     static_cast<unsigned long long>(st.program), i, static_cast<unsigned long long>(base),
                                     (w2 & 0x3FFFu) + 1, ((w2 >> 14) & 0x3FFFu) + 1, (w1 >> 20) & 0x3Fu, (w1 >> 26) & 0xFu,
                                     (w3 >> 20) & 0x1Fu, w3 >> 28, (w3 >> 12) & 0xFu, (w3 >> 16) & 0xFu, ((w4 >> 13) & 0x3FFFu) + 1,
                                     (w3 >> 25) & 1u, (w1 >> 8) & 0xFFFu,
                                     outcome.c_str(),
                                     static_cast<unsigned long long>(drawing_to.empty() ? 0 : drawing_to.front()), head);
                    }
                    images[i] = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
                    w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
                    w.pImageInfo = &images[i];
                    break;
                }
                case gcn::ShaderBinding::Kind::Sampler: {
                    uint32_t v[4];
                    for (int k = 0; k < 4; ++k) v[k] = source_value(st, b.descriptor[k]);
                    if (traced_program(st.program) && trace_program(st.program, i, (uint64_t{v[0]} << 32) | v[2], "sampler")) {
                        std::fprintf(stderr, "[ps4] program %016llx sampler %zu: %08x %08x %08x %08x\n",
                                     static_cast<unsigned long long>(st.program), i, v[0], v[1], v[2], v[3]);
                    }
                    images[i] = {sampler_for(v, b.compare), VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
                    w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
                    w.pImageInfo = &images[i];
                    break;
                }
            }
            writes.push_back(w);
        }
        d.vkUpdateDescriptorSets(d.device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
        if (remember && draft_ok) {
            // The copied buffers must be exactly those the key left out: one more is learned
            // (the next key leaves it out too); one that stayed put this time is not remembered.
            info.copied_mask |= draft.copied;
            if (draft.copied != mask) draft_ok = false;
        }
        // The set becomes the remembered one's own, out of this submission's (the last it took).
        if (remember && draft_ok && !slots[current].sets.empty() && slots[current].sets.back().second == ds) {
            slots[current].sets.pop_back();  // (before any is retired: those join this list)
            --sets_used;
            // Those not used for a while are forgotten, now and then.
            if (epoch >= resolved_swept + kResolvedSweep) {
                resolved_swept = epoch;
                for (auto it = resolved.begin(); it != resolved.end();) {
                    if (it->second.used + kResolvedSweep < epoch) {
                        retire_set(it->second);
                        it = resolved.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            Resolved& r = resolved[resolved_key];
            retire_set(r);
            r.set = ds;
            r.layout = layout;
            r.data = resolve_words;
            r.words = static_cast<uint32_t>(resolve_words.size());
            r.fresh = static_cast<uint32_t>(draft.fresh.size());
            r.offset_words = static_cast<uint32_t>(draft.offset_words.size());
            for (const auto& [what, bytes] : draft.fresh) {
                r.data.push_back(what);
                r.data.push_back(bytes);
            }
            for (const auto& [slot, value] : draft.offset_words) {
                r.data.push_back(slot);
                r.data.push_back(value);
            }
            r.copied_mask = mask;
            r.epochs = kResolvedEpochsNoImage;
            for (const auto& b : bindings) {
                if (b.kind == gcn::ShaderBinding::Kind::Image) r.epochs = kResolvedEpochs;
            }
            r.stamp = stamp_now();
            r.made = r.used = epoch;
        }
        return ds;
    }

    // A tessellated draw's LS and HS (docs/gpu.md, "Tessellation"), as two dispatches of one
    // workgroup per HS threadgroup: the LS fills the threadgroups' LDS (a buffer) from the
    // control points' vertices, the HS reads it and writes its outputs there and each patch's
    // tess factors to the factor buffer the draw's control shader reads. Returns the number of
    // patches (0: nothing to draw).
    uint32_t tess_prepass(const PreparedDraw& p, const DrawCall& dc) {
        const TessDraw& t = p.tess;
        if (dc.indirect != 0) throw std::runtime_error("indirect tessellated draws are not rendered yet");
        if (p.ls.translation == nullptr || p.hs.translation == nullptr) throw std::runtime_error("tessellation without LS or HS");
        const uint32_t patches = dc.count / t.input_cp;
        if (patches == 0) return 0;
        const uint32_t groups = (patches + t.patches - 1) / t.patches;
        const uint64_t lanes = uint64_t{groups} * t.patches * t.input_cp;
        // The control points' vertex indices, for every LS lane (those past the draw: 0).
        tess_buffers.indices.bytes = lanes * 4;
        tess_buffers.indices.span = {ring, alloc(lanes * 4)};
        auto* index = reinterpret_cast<uint32_t*>(ring_ptr + tess_buffers.indices.span.offset);
        const uint64_t points = std::min<uint64_t>(dc.count, lanes);
        if (dc.indexed) {
            const uint32_t size = dc.index_type != 0 ? 4 : 2;
            if (!guest_readable(dc.index_address, points * size)) throw std::runtime_error("index memory is not readable");
            const auto* from = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(dc.index_address));
            for (uint64_t i = 0; i < points; ++i) {
                uint32_t v = 0;
                std::memcpy(&v, from + i * size, size);
                index[i] = v;
            }
        } else {
            for (uint64_t i = 0; i < points; ++i) index[i] = static_cast<uint32_t>(i);
        }
        for (uint64_t i = points; i < lanes; ++i) index[i] = 0;
        tess_buffers.lds.bytes = uint64_t{groups} * t.lds_bytes;
        tess_buffers.lds.span = {ring, alloc(tess_buffers.lds.bytes)};
        tess_buffers.factors.bytes = uint64_t{groups} * t.patches * gcn::factors_per_patch(t.tf_param) * 4;
        tess_buffers.factors.span = {ring, alloc(tess_buffers.factors.bytes)};
        dispatch(p.ls, groups, 1, 1, 0);
        dispatch(p.hs, groups, 1, 1, 0);
        ++stats.tessellated;
        return patches;
    }

    // The tessellated draw's control shader set (set 2): its tess factors.
    VkDescriptorSetLayout tcs_set_layout = VK_NULL_HANDLE;
    VkDescriptorSetLayout tess_control_layout() {
        const std::lock_guard<FastRecursiveMutex> shared(objects);
        if (tcs_set_layout == VK_NULL_HANDLE) {
            VkDescriptorSetLayoutBinding b{};
            b.binding = 0;
            b.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            b.descriptorCount = 1;
            b.stageFlags = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
            VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            ci.bindingCount = 1;
            ci.pBindings = &b;
            vk::check(d.vkCreateDescriptorSetLayout(d.device, &ci, nullptr, &tcs_set_layout), "vkCreateDescriptorSetLayout (tessellation)");
        }
        return tcs_set_layout;
    }
    VkDescriptorSet tess_control_set() {
        const VkDescriptorSet ds = take_set(tess_control_layout());
        const VkDescriptorBufferInfo info{tess_buffers.factors.span.buffer, tess_buffers.factors.span.offset, tess_buffers.factors.bytes};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = ds;
        w.dstBinding = 0;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.pBufferInfo = &info;
        d.vkUpdateDescriptorSets(d.device, 1, &w, 0, nullptr);
        return ds;
    }

    void draw(const RenderState& s, const PreparedDraw& p, const DrawCall& call) {
        // PS4RL_SKIP_PROGRAMS=<hash>[,<hash>...]: draws running one of these programs (vertex or
        // pixel, the hashes of PS4RL_DUMP_SHADERS) are left out, to find which pass misdraws.
        static const std::set<uint64_t> skipped = [] {
            std::set<uint64_t> out;
            if (const char* v = std::getenv("PS4RL_SKIP_PROGRAMS")) {
                for (const char* at = v; *at != '\0';) {
                    char* end = nullptr;
                    const uint64_t h = std::strtoull(at, &end, 16);
                    if (end == at) break;
                    out.insert(h);
                    at = *end == ',' ? end + 1 : end;
                }
            }
            return out;
        }();
        if (!skipped.empty() && (skipped.count(p.vs.program) != 0 || skipped.count(p.ps.program) != 0)) return;
        dump_before(p.vs.program, p.ps.program);
        if (frame_traced()) trace_pass(p.vs.program, p.ps.program, s.targets[0].address, &s, call.indirect != 0);
        if (g_trace_program_every && (traced_program(p.vs.program) || traced_program(p.ps.program))) {
            // The call of each traced draw of a traced frame, and its indices (up to 2048).
            std::string indices;
            if (call.indexed && call.indirect == 0) {
                const uint32_t n = std::min<uint32_t>(call.count, 2048);
                const uint32_t size = call.index_type ? 4 : 2;
                if (guest_readable(call.index_address, uint64_t{n} * size)) {
                    char item[16];
                    for (uint32_t i = 0; i < n; ++i) {
                        uint32_t v = 0;
                        std::memcpy(&v, reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(call.index_address)) + i * size, size);
                        std::snprintf(item, sizeof item, " %x", v);
                        indices += item;
                    }
                } else {
                    indices = " (not readable)";
                }
            }
            std::fprintf(stderr, "[ps4] program %016llx draw: count %u indexed %d type %u at 0x%llx instances %u indirect 0x%llx prim 0x%x:%s\n",
                         static_cast<unsigned long long>(p.vs.program), call.count, call.indexed ? 1 : 0, call.index_type,
                         static_cast<unsigned long long>(call.index_address), call.instances, static_cast<unsigned long long>(call.indirect),
                         s.primitive, indices.c_str());
        }
        // Colour targets the draw writes: a CB_TARGET_MASK nibble, a format and an address.
        Attachments at;
        std::vector<uint64_t>& drawing_to = draw_targets;  // (kept between draws)
        drawing_to.clear();
        if (p.ps.translation != nullptr) {
            for (uint32_t i = 0; i < 8; ++i) {
                if (((s.target_mask >> (4 * i)) & 0xFu) == 0 || s.targets[i].format == 0 || s.targets[i].address == 0) continue;
                // A target the pixel shader does not export to is not written (its colour
                // format is ZERO on the GPU; in Vulkan it would get undefined values).
                if ((p.ps.translation->colour_targets & (1u << i)) == 0) continue;
                at.colour[i] = target_format(s.targets[i]);
                at.count = i + 1;
                drawing_to.push_back(s.targets[i].address);
            }
        }
        // Depth and stencil: used when tested, written or cleared, and the buffer has a format.
        // A depth buffer with stencil (DB_STENCIL_INFO) is D32_SFLOAT_S8_UINT; its stencil
        // address is remembered, so the stencil can be sampled.
        const bool depth_clear = (s.render_control & 1u) != 0;
        const bool has_stencil = s.stencil_format != 0 && s.stencil_write != 0;
        const bool stencil_on = has_stencil && (s.depth_control & 1u) != 0;
        const bool stencil_clear = has_stencil && (s.render_control & 2u) != 0;
        // (Depth bounds, bit 3, read the stored depth too.)
        const bool bounds_on = d.depth_bounds && (s.depth_control & 8u) != 0;
        const bool depth_used = s.z_format != 0 && ((s.depth_control & 6u) != 0 || bounds_on || depth_clear || stencil_on || stencil_clear);
        if (depth_used) {
            at.depth = has_stencil ? VK_FORMAT_D32_SFLOAT_S8_UINT : depth_format(s.z_format);
            // Tested but not written, depth may be sampled in the same draw (read only).
            if ((s.depth_control & 6u) == 6u || depth_clear) drawing_to.push_back(s.z_write);
            if (has_stencil) {
                note_target_base(s.stencil_write);
                note_target_base(s.stencil_read);
                stencil_of[s.stencil_write] = s.z_write;
                stencil_of[s.stencil_read] = s.z_write;
                if ((stencil_on && ((s.stencil_ref >> 16) & 0xFFu) != 0) || stencil_clear) drawing_to.push_back(s.stencil_write);
            }
        }
        // No colour or depth target: only a pixel shader's memory stores are visible (particles,
        // decals written through buffers and images), and the draw runs in a render pass without
        // attachments as large as its viewport. Without stores it has no effect here
        // (occlusion-counting draws).
        const bool stores_only = at.count == 0 && at.depth == VK_FORMAT_UNDEFINED;
        if (stores_only && (p.ps.translation == nullptr || !p.ps.translation->writes_memory)) {
            throw std::runtime_error("draws that write no target and no memory have no effect");
        }
        // Quad lists have no Vulkan topology: each quad (0 1 2 3) becomes triangles 0 1 2, 0 2 3.
        // (Drawing them through a geometry shader as lines with adjacency stalled the test
        // title, its draws empty.)
        const bool quads = s.primitive == kPrimQuadList;
        // An indirect quad list's counts are read here when they are in memory already and the
        // draw is split like a direct one. When the GPU still has to write them (work recorded
        // but not finished), the list is drawn on the GPU from converted arguments
        // (ps4/gnm_quads.h): over a fixed index pattern, or over the title's indices rearranged
        // here - all INDEX_BUFFER_SIZE of them; without that size the work is waited for.
        DrawCall dc = call;
        uint32_t first_vertex = 0, first_instance = 0;
        int32_t base_vertex = 0;
        bool gpu_quads = false;
        if (quads && call.indirect != 0) {
            const bool pending = gpu_write_pending(call.indirect, call.indexed ? 20 : 16);
            gpu_quads = pending && (!call.indexed || call.count >= 4);
            if (pending && !gpu_quads) finish();
        }
        if (quads && call.indirect != 0 && !gpu_quads) {
            const uint32_t words = call.indexed ? 5 : 4;
            if (!guest_readable(call.indirect, words * 4)) throw std::runtime_error("indirect draw arguments not readable");
            uint32_t a[5] = {};
            std::memcpy(a, reinterpret_cast<const void*>(static_cast<uintptr_t>(call.indirect)), words * 4);
            dc.indirect = 0;
            dc.count = a[0];
            dc.instances = a[1];
            if (call.indexed) {
                dc.index_address = call.index_address + uint64_t{a[2]} * (call.index_type ? 4 : 2);
                base_vertex = static_cast<int32_t>(a[3]);
                first_instance = a[4];
            } else {
                first_vertex = a[2];
                first_instance = a[3];
            }
            if (dc.count < 4 || dc.instances == 0) return;  // nothing to draw
        }
        const VkPrimitiveTopology topo = quads ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST : topology(s.primitive);
        if (p.tess.on != (topo == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST)) throw std::runtime_error("patches drawn without tessellation, or the reverse");
        PipelineKey& key = draw_key;  // (kept between draws: no allocation)
        key.vs = p.vs.translation;
        key.ps = p.ps.translation;
        key_state(s, at, topo, &key.state);
        if (p.tess.on) tess_key(p.tess, &key.state);
        // A tessellated draw's LS and HS run first, outside the render pass (room for their
        // buffers in the ring made now: the draw must not flush after them).
        uint32_t tess_patches = 0;
        if (p.tess.on) {
            if (!d.tessellation) throw std::runtime_error("tessellation: the GPU has no tessellation shaders");
            if (ring_used > kRingBytes / 2 || sets_used + 8 > kMaxSets / 2) flush();
            begin();
            tess_patches = tess_prepass(p, dc);
            if (tess_patches == 0) return;
        }
        const RasterState raster = raster_of(s, at);
        // PA_CL_CLIP_CNTL.DX_CLIP_SPACE_DEF (bit 19) clear: clip z from -w (OpenGL's), which is
        // not modelled - said once; the draw is clipped from 0 as Vulkan does.
        if ((s.clip_control & (1u << 19)) == 0 && reasons.size() < 64 &&
            reasons.insert("PA_CL_CLIP_CNTL without DX_CLIP_SPACE_DEF").second) {
            std::fprintf(stderr, "[ps4] GPU: a draw clips z from -w (PA_CL_CLIP_CNTL 0x%x): not modelled, clipped from 0\n", s.clip_control);
        }
        // Room for this draw's uploads and sets: flush now, never in the middle of the draw.
        if (!p.tess.on && (ring_used > kRingBytes / 2 || sets_used + 3 > kMaxSets / 2)) flush();
        begin();
        struct Guard {
            bool& flag;
            explicit Guard(bool& f) : flag(f) { flag = true; }
            ~Guard() { flag = false; }
        } guard(in_draw);
        // Resources first: uploads end the render pass.
        set_feedback = 0;
        set_offsets.clear();
        VkDescriptorSet sets[2] = {stage_set(p.vs, 0, p.tess.on ? VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT : VK_SHADER_STAGE_VERTEX_BIT, drawing_to),
                                   VK_NULL_HANDLE};
        if (p.ps.translation != nullptr) sets[1] = stage_set(p.ps, 1, VK_SHADER_STAGE_FRAGMENT_BIT, drawing_to);
        const VkDescriptorSet tcs_set = p.tess.on ? tess_control_set() : VK_NULL_HANDLE;
        key.state.push_back(set_feedback);  // (last: pipeline_of reads it)
        VkDeviceSize index_at = 0;
        VkBuffer index_buffer = ring;
        uint32_t index_count = dc.count;
        bool indexed = dc.indexed;
        bool index32 = dc.index_type != 0;
        VkDeviceSize quad_arguments = 0;
        if (gpu_quads && !call.indexed) {
            quad_arguments = convert_quad_arguments(call.indirect, false, kMaxIndirectQuads);
            index_buffer = quad_indices;
            indexed = true;
            index32 = true;
        } else if (quads && (dc.indirect == 0 || gpu_quads)) {
            const uint32_t n = dc.count / 4;
            std::vector<uint32_t> source(n * 4);
            if (dc.indexed) {
                const uint64_t bytes = uint64_t{n} * 4 * (index32 ? 4 : 2);
                if (!guest_readable(dc.index_address, bytes)) throw std::runtime_error("index memory is not readable");
                const auto* base = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(dc.index_address));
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
                for (uint32_t i = 0; i < n * 4; ++i) source[i] = first_vertex + i;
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
            if (gpu_quads) quad_arguments = convert_quad_arguments(call.indirect, true, n);
        } else if (p.tess.on) {
            indexed = false;  // (the LS read the control points' indices: tess_prepass)
        } else if (dc.indexed) {
            // (An indirect draw without INDEX_BUFFER_SIZE may index up to its allocation's end.)
            uint64_t index_bytes = dc.indirect != 0 && dc.count == 0 ? kMaxBufferBytes : uint64_t{dc.count} * (dc.index_type ? 4 : 2);
            Span span = guest_span(dc.index_address, &index_bytes);
            Span shadowed;
            if (span.buffer != ring && shadow_span(dc.index_address, (index_bytes + 3) & ~uint64_t{3}, false, &shadowed)) {
                span = shadowed;
            } else if (buffer_cache && dc.indirect == 0 && index_bytes <= kCachedBufferBytes && span.buffer != ring &&
                !guest_write_pending(dc.index_address, index_bytes)) {
                Span copy;
                if (buffer_copy(dc.index_address, span, (index_bytes + 3) & ~uint64_t{3}, &copy)) span = copy;
            }
            index_buffer = span.buffer;
            index_at = span.offset;
        }
        const VkPipeline pipe = pipeline(key, at, s, topo);
        // The images, and a framebuffer as large as all of them.
        std::vector<const Target*>& images = draw_images;  // (kept between draws)
        images.clear();
        uint32_t w = UINT32_MAX, h = UINT32_MAX;
        for (uint32_t i = 0; i < at.count; ++i) {
            if (at.colour[i] == VK_FORMAT_UNDEFINED) continue;
            Target& t = target(s.targets[i]);
            ++t.version;  // written by this draw
            trace_writer(s.targets[i].address, "draw (vs, ps)", p.vs.program, p.ps.program);
            images.push_back(&t);
            w = std::min(w, t.width);
            h = std::min(h, t.height);
        }
        if (at.depth != VK_FORMAT_UNDEFINED) {
            Target& t = depth_target(s.z_write, s.depth_pitch, s.depth_height, at.depth);
            if ((s.depth_control & 6u) == 6u) ++t.version;  // depth written by this draw (for snapshot)
            images.push_back(&t);
            w = std::min(w, t.width);
            h = std::min(h, t.height);
        }
        if (stores_only) {  // the viewport's extent (offset + |scale| on each axis)
            const float vw = std::fabs(s.viewport[1]) + std::fabs(s.viewport[0]), vh = std::fabs(s.viewport[3]) + std::fabs(s.viewport[2]);
            w = std::clamp<uint32_t>(static_cast<uint32_t>(std::ceil(vw)), 1, d.properties.limits.maxFramebufferWidth);
            h = std::clamp<uint32_t>(static_cast<uint32_t>(std::ceil(vh)), 1, d.properties.limits.maxFramebufferHeight);
        }
        const VkFramebuffer fb = framebuffer(at, images, w, h);
        if (open_fb != fb) {
            end_pass();
            barrier();
            VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            rb.renderPass = pass(at);
            rb.framebuffer = fb;
            rb.renderArea = {{0, 0}, {w, h}};
            pass_width = w;
            pass_height = h;
            ++stats.passes;
            d.vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
            if (d.vkCmdSetCheckpointNV != nullptr) checkpoint("pass %ux%u, %u colour, target 0x%llx", w, h, at.count, static_cast<unsigned long long>(s.targets[0].address));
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
        // The title's scissors (screen, window, generic, viewport), within the framebuffer.
        const ScissorRect clip = scissor_rect(s.screen_scissor, s.window_offset, s.window_scissor, s.generic_scissor, s.vport_scissor,
                                              s.sc_mode_cntl_0, w, h);
        const VkRect2D scissor = clip.empty() ? VkRect2D{{0, 0}, {0, 0}}
                                              : VkRect2D{{clip.x0, clip.y0},
                                                         {static_cast<uint32_t>(clip.x1 - clip.x0), static_cast<uint32_t>(clip.y1 - clip.y0)}};
        if (at.depth != VK_FORMAT_UNDEFINED && s.htile != 0) {
            // (See htile_written.) The target is known with its HTILE from here on; a fill
            // since the last draw using it cleared the whole surface.
            const Target* dt = nullptr;
            if (const auto f = depth_targets.find(s.z_write); f != depth_targets.end()) dt = &f->second;
            if (dt != nullptr) {
                Htile& h = htiles[s.htile];
                h.depth = s.z_write;
                h.bytes = uint64_t{(dt->width + 7) / 8} * ((dt->height + 7) / 8) * 4;
                if (h.cleared) {
                    h.cleared = false;
                    if (trace_htile()) {
                        std::fprintf(stderr, "[ps4] HTILE trace: depth 0x%llx cleared to %g at a draw (%ux%u)\n",
                                     static_cast<unsigned long long>(s.z_write), s.depth_clear, pass_width, pass_height);
                    }
                    VkClearAttachment ca{};
                    ca.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | (has_stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
                    ca.clearValue.depthStencil = {std::clamp(s.depth_clear, 0.0f, 1.0f), s.stencil_clear};
                    VkClearRect cr{{{0, 0}, {pass_width, pass_height}}, 0, 1};
                    d.vkCmdClearAttachments(cmd, 1, &ca, 1, &cr);
                }
            }
        }
        if ((depth_clear || stencil_clear) && at.depth != VK_FORMAT_UNDEFINED && !clip.empty()) {
            // DB_RENDER_CONTROL.DEPTH_CLEAR_ENABLE / STENCIL_CLEAR_ENABLE: the draw writes
            // DB_DEPTH_CLEAR / DB_STENCIL_CLEAR.
            VkClearAttachment ca{};
            ca.aspectMask = (depth_clear ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u) | (stencil_clear ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u);
            ca.clearValue.depthStencil = {std::clamp(s.depth_clear, 0.0f, 1.0f), s.stencil_clear};
            VkClearRect cr{scissor, 0, 1};
            d.vkCmdClearAttachments(cmd, 1, &ca, 1, &cr);
            if (at.count == 0) {
                ++stats.drawn;
                return;
            }
        }
        if (set_state.pipeline != pipe) {
            d.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
            set_state.pipeline = pipe;
        }
        const VkPipelineLayout draw_layout = p.tess.on ? pipeline_layout_tess(key.vs, key.ps) : pipeline_layout(key.vs, key.ps);
        d.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, draw_layout, 0, p.ps.translation != nullptr ? 2 : 1, sets,
                                  static_cast<uint32_t>(set_offsets.size()), set_offsets.data());
        if (p.tess.on) d.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, draw_layout, 2, 1, &tcs_set, 0, nullptr);
        if (!set_state.viewport || std::memcmp(&set_state.v, &v, sizeof v) != 0) {
            d.vkCmdSetViewport(cmd, 0, 1, &v);
            set_state.v = v;
            set_state.viewport = true;
        }
        if (!set_state.scissor || std::memcmp(&set_state.sc, &scissor, sizeof scissor) != 0) {
            d.vkCmdSetScissor(cmd, 0, 1, &scissor);
            set_state.sc = scissor;
            set_state.scissor = true;
        }
        if (raster.bias) {
            static const float bias_scale = [] {  // (diagnosis: PS4RL_BIAS_SCALE multiplies every depth bias)
                const char* v = std::getenv("PS4RL_BIAS_SCALE");
                return v != nullptr ? static_cast<float>(std::atof(v)) : 1.0f;
            }();
            const float values[3] = {raster.bias_constant * bias_scale, d.depth_bias_clamp ? raster.bias_clamp : 0.0f,
                                     raster.bias_slope * bias_scale};
            if (!set_state.bias || std::memcmp(set_state.bias_values, values, sizeof values) != 0) {
                d.vkCmdSetDepthBias(cmd, values[0], values[1], values[2]);
                std::memcpy(set_state.bias_values, values, sizeof values);
                set_state.bias = true;
            }
        }
        if (d.depth_bounds) {
            const DepthBounds bounds = depth_bounds(s.depth_bounds[0], s.depth_bounds[1]);
            const float values[2] = {bounds.min, bounds.max};
            if (!set_state.bounds || std::memcmp(set_state.bounds_values, values, sizeof values) != 0) {
                d.vkCmdSetDepthBounds(cmd, bounds.min, bounds.max);
                std::memcpy(set_state.bounds_values, values, sizeof values);
                set_state.bounds = true;
            }
        }
        // Stencil reference (the op value when an op replaces with it) and masks, per face.
        for (int face = 0; face < 2; ++face) {
            const uint32_t rm = face == 0 || (s.depth_control & 0x80u) == 0 ? s.stencil_ref : s.stencil_ref_bf;
            const uint32_t ops = face == 0 ? s.stencil_control : s.stencil_control >> 12;
            const bool op_value = ((ops & 0xFu) == 4) || (((ops >> 4) & 0xFu) == 4) || (((ops >> 8) & 0xFu) == 4);
            const VkStencilFaceFlags f = face == 0 ? VK_STENCIL_FACE_FRONT_BIT : VK_STENCIL_FACE_BACK_BIT;
            const uint32_t values[3] = {op_value ? (rm >> 24) & 0xFFu : rm & 0xFFu, (rm >> 8) & 0xFFu, (rm >> 16) & 0xFFu};
            if (set_state.stencil[face] && std::memcmp(set_state.stencil_values[face], values, sizeof values) == 0) continue;
            d.vkCmdSetStencilReference(cmd, f, values[0]);
            d.vkCmdSetStencilCompareMask(cmd, f, values[1]);
            d.vkCmdSetStencilWriteMask(cmd, f, values[2]);
            std::memcpy(set_state.stencil_values[face], values, sizeof values);
            set_state.stencil[face] = true;
        }
        Slot& sl = slots[current];
        const bool timed = profiling && sl.profiled.size() < kProfiledDraws;
        if (timed) d.vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, sl.queries, static_cast<uint32_t>(sl.profiled.size() * 2));
        if (indexed) {
            const VkIndexType index_type = index32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
            if (set_state.index != index_buffer || set_state.index_at != index_at || set_state.index_type != index_type) {
                d.vkCmdBindIndexBuffer(cmd, index_buffer, index_at, index_type);
                set_state.index = index_buffer;
                set_state.index_at = index_at;
                set_state.index_type = index_type;
            }
        }
        if (d.vkCmdSetCheckpointNV != nullptr) {
            checkpoint("draw vs %016llx ps %016llx prim %u count %u x%u%s%s", static_cast<unsigned long long>(p.vs.program),
                       static_cast<unsigned long long>(p.ps.program), s.primitive, indexed ? index_count : dc.count, std::max(dc.instances, 1u),
                       dc.indirect != 0 ? " indirect" : "", gpu_quads ? " quads" : "");
        }
        if (p.tess.on) {  // the patches: their control points' data is in the LDS buffer
            d.vkCmdDraw(cmd, tess_patches * p.tess.input_cp, 1, 0, 0);
        } else if (gpu_quads) {
            d.vkCmdDrawIndexedIndirect(cmd, ring, quad_arguments, 1, 20);
        } else if (dc.indirect != 0) {  // the arguments, in place (the GPU wrote them)
            uint64_t arg_bytes = indexed ? 20 : 16;
            Span args = guest_span(dc.indirect, &arg_bytes);
            if (Span sh; args.buffer != ring && shadow_span(dc.indirect, arg_bytes, false, &sh)) args = sh;
            if (arg_bytes < (indexed ? 20u : 16u) || args.offset % 4 != 0) throw std::runtime_error("indirect draw arguments not readable");
            if (indexed) d.vkCmdDrawIndexedIndirect(cmd, args.buffer, args.offset, 1, 20);
            else d.vkCmdDrawIndirect(cmd, args.buffer, args.offset, 1, 16);
        } else if (indexed) {
            d.vkCmdDrawIndexed(cmd, index_count, std::max(dc.instances, 1u), 0, base_vertex, first_instance);
        } else {
            d.vkCmdDraw(cmd, dc.count, std::max(dc.instances, 1u), 0, 0);
        }
        if (d.vkCmdSetCheckpointNV != nullptr) checkpoint("draw done");
        if (timed) {
            d.vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, sl.queries, static_cast<uint32_t>(sl.profiled.size() * 2 + 1));
            sl.profiled.emplace_back(p.vs.program, p.ps.program);
        }
        ++stats.drawn;
    }

    // PS4RL_DUMP_TARGETS: every colour and depth target as a PNG in `dir`, named by address and
    // Vulkan format. Floats are scaled by the image's largest magnitude; depth by its range.
    void dump_targets(const std::string& dir) {
        auto half = [](uint16_t h) {
            const uint32_t sign = (h >> 15) & 1u, exp = (h >> 10) & 0x1Fu, man = h & 0x3FFu;
            float v = exp == 0 ? std::ldexp(static_cast<float>(man), -24)
                    : exp == 31 ? (man ? NAN : INFINITY)
                                : std::ldexp(static_cast<float>(man | 0x400u), static_cast<int>(exp) - 25);
            return sign ? -v : v;
        };
        int written = 0;
        // PS4RL_DUMP_TARGETS_ONLY=<address>[,<address>...]: those targets only.
        static const std::vector<uint64_t> only_list = [] {
            std::vector<uint64_t> r;
            const char* v = std::getenv("PS4RL_DUMP_TARGETS_ONLY");
            while (v != nullptr && *v != '\0') {
                char* end = nullptr;
                r.push_back(std::strtoull(v, &end, 16));
                v = end != nullptr && *end == ',' ? end + 1 : nullptr;
            }
            return r;
        }();
        std::error_code made;
        std::filesystem::create_directories(dir, made);
        for (auto* map : {&targets, &depth_targets}) {
            for (auto& [address, t] : *map) {
                if (!only_list.empty() && std::find(only_list.begin(), only_list.end(), address) == only_list.end()) continue;
                uint32_t bytes = 0, channels = 0;
                bool floats = false, halves = false, words = false;
                switch (t.format) {
                    case VK_FORMAT_R16_UNORM: bytes = 2; channels = 1; words = true; break;
                    case VK_FORMAT_R16G16_UNORM: bytes = 4; channels = 2; words = true; break;
                    case VK_FORMAT_R16G16B16A16_UNORM: bytes = 8; channels = 4; words = true; break;
                    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_R8G8B8A8_SNORM:
                    case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_A2B10G10R10_UNORM_PACK32: bytes = 4; channels = 4; break;
                    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_UINT: bytes = 1; channels = 1; break;
                    case VK_FORMAT_R8G8_UNORM: bytes = 2; channels = 2; break;
                    case VK_FORMAT_R16_SFLOAT: bytes = 2; channels = 1; halves = true; break;
                    case VK_FORMAT_R16G16_SFLOAT: bytes = 4; channels = 2; halves = true; break;
                    case VK_FORMAT_R16G16B16A16_SFLOAT: bytes = 8; channels = 4; halves = true; break;
                    case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_D32_SFLOAT: case VK_FORMAT_D32_SFLOAT_S8_UINT: bytes = 4; channels = 1; floats = true; break;
                    case VK_FORMAT_R32G32_SFLOAT: bytes = 8; channels = 2; floats = true; break;
                    case VK_FORMAT_R32G32B32A32_SFLOAT: bytes = 16; channels = 4; floats = true; break;
                    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: bytes = 4; channels = 3; halves = true; break;  // (decoded below)
                    default: continue;
                }
                const VkDeviceSize size = VkDeviceSize{t.width} * t.height * bytes;
                if (size > readback_size) make_readback(size);
                begin();
                end_pass();
                barrier();
                VkBufferImageCopy copy{};
                copy.bufferRowLength = t.width;
                copy.imageSubresource = {static_cast<VkImageAspectFlags>(t.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, 0, 1};
                copy.imageExtent = {t.width, t.height, 1};
                d.vkCmdCopyImageToBuffer(cmd, t.image, VK_IMAGE_LAYOUT_GENERAL, readback, 1, &copy);
                finish();
                if (!readback_coherent) {
                    VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
                    range.memory = readback_memory;
                    range.size = VK_WHOLE_SIZE;
                    d.vkInvalidateMappedMemoryRanges(d.device, 1, &range);
                }
                const uint8_t* src = readback_ptr;
                const std::size_t n = std::size_t{t.width} * t.height;
                std::vector<float> v(n * channels);
                for (std::size_t i = 0; i < n; ++i) {
                    const uint8_t* p = src + i * bytes;
                    for (uint32_t c = 0; c < channels; ++c) {
                        float x;
                        if (t.format == VK_FORMAT_B10G11R11_UFLOAT_PACK32) {
                            // Unsigned floats, 5 exponent bits: R and G with 6 mantissa bits, B with 5.
                            uint32_t w;
                            std::memcpy(&w, p, 4);
                            const uint32_t bits = c == 0 ? w & 0x7FFu : c == 1 ? (w >> 11) & 0x7FFu : w >> 22;
                            const uint32_t mb = c == 2 ? 5 : 6;
                            const uint32_t exp = bits >> mb, man = bits & ((1u << mb) - 1);
                            x = exp == 0 ? std::ldexp(static_cast<float>(man), -14 - static_cast<int>(mb))
                              : exp == 31 ? (man ? NAN : INFINITY)
                                          : std::ldexp(static_cast<float>(man | (1u << mb)), static_cast<int>(exp) - 15 - static_cast<int>(mb));
                        } else if (halves) {
                            uint16_t h;
                            std::memcpy(&h, p + 2 * c, 2);
                            x = half(h);
                        } else if (words) {
                            uint16_t h;
                            std::memcpy(&h, p + 2 * c, 2);
                            x = static_cast<float>(h) / 65535.0f;
                        } else if (floats) {
                            std::memcpy(&x, p + 4 * c, 4);
                        } else if (t.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32) {
                            uint32_t w;
                            std::memcpy(&w, p, 4);
                            x = c < 3 ? static_cast<float>((w >> (10 * c)) & 0x3FFu) / 1023.0f : static_cast<float>(w >> 30) / 3.0f;
                        } else {
                            x = static_cast<float>(p[c]) / 255.0f;
                        }
                        v[i * channels + c] = x;
                    }
                }
                float lo = 0.0f, hi = 1.0f;
                if (floats || halves) {
                    lo = t.depth ? INFINITY : 0.0f;
                    hi = t.depth ? -INFINITY : 0.0f;
                    for (float x : v) {
                        if (!std::isfinite(x)) continue;
                        if (t.depth) {
                            lo = std::min(lo, x);
                            hi = std::max(hi, x);
                        } else {
                            hi = std::max(hi, std::fabs(x));
                        }
                    }
                    if (!(hi > lo)) hi = lo + 1.0f;
                }
                // PS4RL_DUMP_TARGETS_WHITE=<value>: float colour targets show that value as white,
                // square-root encoded (HDR lighting, whose peaks would leave the rest black).
                static const float white = [] {
                    const char* w = std::getenv("PS4RL_DUMP_TARGETS_WHITE");
                    return w != nullptr ? std::strtof(w, nullptr) : 0.0f;
                }();
                const bool toned = (floats || halves) && !t.depth && white > 0.0f && channels == 4;
                if (toned) hi = white;
                std::vector<uint32_t> rgba(n);
                for (std::size_t i = 0; i < n; ++i) {
                    uint32_t px[4] = {0, 0, 0, 255};
                    for (uint32_t c = 0; c < channels && c < 4; ++c) {
                        float x = v[i * channels + c];
                        x = std::isfinite(x) ? (x - lo) / (hi - lo) : 1.0f;  // NaN / inf show white
                        x = std::clamp(x, 0.0f, 1.0f);
                        if (toned) x = std::sqrt(x);
                        px[c] = static_cast<uint32_t>(x * 255.0f + 0.5f);
                    }
                    if (channels == 1) px[1] = px[2] = px[0];
                    if (channels == 4 && !t.depth) px[3] = 255;
                    rgba[i] = px[0] | (px[1] << 8) | (px[2] << 16) | (px[3] << 24);
                }
                // Float images: the scale (lo..hi maps to black..white) is in the name, so values
                // can be read back from the PNG.
                char name[128];
                char range[48] = "";
                if (floats || halves) std::snprintf(range, sizeof range, toned ? "_sqrt%g..%g" : "_range%g..%g", lo, hi);
                std::snprintf(name, sizeof name, "%s_%llx_f%d_%ux%u%s.png", t.depth ? "depth" : "target",
                              static_cast<unsigned long long>(address), static_cast<int>(t.format), t.width, t.height, range);
                write_png(dir + "/" + name, rgba, t.width, t.height);
                // PS4RL_DUMP_TARGETS_RAW=1: every target also as its values in 32-bit floats
                // (<name>.f32: width x height x channels; normalized formats as 0..1), to read
                // exact values.
                static const bool raw = std::getenv("PS4RL_DUMP_TARGETS_RAW") != nullptr;
                if (raw) {
                    if (FILE* f = std::fopen((dir + "/" + name + ".f32").c_str(), "wb"); f != nullptr) {
                        std::fwrite(v.data(), sizeof(float), v.size(), f);
                        std::fclose(f);
                    }
                }
                ++written;
            }
        }
        std::fprintf(stderr, "[ps4] GPU: %d render targets written to %s\n", written, dir.c_str());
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

    // Host buffers for read_target_async, one per read in flight (returned when it is done).
    struct HostBuffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint8_t* ptr = nullptr;
        VkDeviceSize size = 0;
        bool coherent = true;
    };
    std::vector<HostBuffer> spare_readbacks;  // guarded by done_lock

    HostBuffer make_host_buffer(VkDeviceSize size) {
        HostBuffer h;
        h.size = size;
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = size;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        vk::check(d.vkCreateBuffer(d.device, &bci, nullptr, &h.buffer), "vkCreateBuffer");
        VkMemoryRequirements req;
        d.vkGetBufferMemoryRequirements(d.device, h.buffer, &req);
        const VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, cached = VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                                    coherent = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        uint32_t type = 0;
        try {
            type = d.memory_type(req.memoryTypeBits, visible | cached | coherent);
        } catch (const std::exception&) {
            try {
                type = d.memory_type(req.memoryTypeBits, visible | cached);
                h.coherent = false;
            } catch (const std::exception&) {
                type = d.memory_type(req.memoryTypeBits, visible | coherent);
            }
        }
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = type;
        vk::check(d.vkAllocateMemory(d.device, &mai, nullptr, &h.memory), "vkAllocateMemory");
        vk::check(d.vkBindBufferMemory(d.device, h.buffer, h.memory, 0), "vkBindBufferMemory");
        void* mapped = nullptr;
        vk::check(d.vkMapMemory(d.device, h.memory, 0, VK_WHOLE_SIZE, 0, &mapped), "vkMapMemory");
        h.ptr = static_cast<uint8_t*>(mapped);
        return h;
    }

    // RGBA8 display pixels from `t.width`-pitched read-back words (opaque). 8-bit targets: B and
    // R swapped for BGRA buffers (the VideoOut pixel format says). 2_10_10_10 targets: channel
    // order from the swap the title drew them with (gnm::display_pixel_10).
    static void to_display(const uint8_t* words, uint32_t pitch, uint32_t w, uint32_t h, uint32_t width, uint32_t height, bool bgra,
                           VkFormat format, uint32_t swap, std::vector<uint32_t>& rgba) {
        rgba.assign(std::size_t{width} * height, 0xFF000000u);
        const bool ten = format == VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        for (uint32_t y = 0; y < h; ++y) {
            const auto* src = reinterpret_cast<const uint32_t*>(words) + std::size_t{y} * pitch;
            uint32_t* dst = rgba.data() + std::size_t{y} * width;
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t p = src[x];
                if (ten) {
                    dst[x] = display_pixel_10(p, swap == 1);
                } else {
                    dst[x] = (bgra ? ((p & 0x0000FF00u) | ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16)) : (p & 0x00FFFFFFu)) | 0xFF000000u;
                }
            }
        }
    }

    bool read_target_async(uint64_t address, uint32_t width, uint32_t height, bool bgra, std::function<void(std::vector<uint32_t>)> done) {
        count_frame();
        const auto it = targets.find(address);
        if (it == targets.end()) return false;
        const Target& t = it->second;
        const uint32_t w = std::min(width, t.width), h = std::min(height, t.height), pitch = t.width;
        const VkDeviceSize bytes = VkDeviceSize{t.width} * h * 4;
        HostBuffer hb;
        {
            const std::lock_guard<std::mutex> g(done_lock);
            for (std::size_t k = 0; k < spare_readbacks.size(); ++k) {
                if (spare_readbacks[k].size >= bytes) {
                    hb = spare_readbacks[k];
                    spare_readbacks.erase(spare_readbacks.begin() + static_cast<std::ptrdiff_t>(k));
                    break;
                }
            }
        }
        if (hb.buffer == VK_NULL_HANDLE) hb = make_host_buffer(bytes);
        begin();
        end_pass();
        barrier();
        VkBufferImageCopy copy{};
        copy.bufferRowLength = t.width;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {w, h, 1};
        d.vkCmdCopyImageToBuffer(cmd, t.image, VK_IMAGE_LAYOUT_GENERAL, hb.buffer, 1, &copy);
        after_transfer();
        const VkFormat format = t.format;
        const uint32_t swap = t.swap;
        after_gpu([this, hb, pitch, w, h, width, height, bgra, format, swap, done = std::move(done)] {
            if (!hb.coherent) {
                VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
                range.memory = hb.memory;
                range.size = VK_WHOLE_SIZE;
                d.vkInvalidateMappedMemoryRanges(d.device, 1, &range);
            }
            std::vector<uint32_t> rgba;
            to_display(hb.ptr, pitch, w, h, width, height, bgra, format, swap, rgba);
            {
                const std::lock_guard<std::mutex> g(done_lock);
                spare_readbacks.push_back(hb);
            }
            done(std::move(rgba));
        });
        return true;
    }

    bool read_target(uint64_t address, uint32_t width, uint32_t height, bool bgra, std::vector<uint32_t>& rgba) {
        count_frame();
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
        to_display(readback_ptr + at, t.width, w, h, width, height, bgra, t.format, t.swap, rgba);
        return true;
    }

    void init() {
        if (const char* v = std::getenv("PS4RL_GPU_PROFILE")) profiling = *v != '\0' && *v != '0';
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
        // Upload rings (constants, read-only buffer copies) in video memory the host can write
        // when the device has enough of it (resizable BAR); a 256 MiB window would not hold them.
        const VkMemoryPropertyFlags rebar = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (uint32_t i = 0; i < d.memory.memoryTypeCount; ++i) {
            const VkMemoryType& t = d.memory.memoryTypes[i];
            if ((t.propertyFlags & rebar) == rebar && d.memory.memoryHeaps[t.heapIndex].size >= 2 * kRingTotal) ring_vram = true;
        }
        if (std::getenv("PS4RL_RING_IN_HOST") != nullptr) ring_vram = false;
        feedback_loops = d.feedback_loops && std::getenv("PS4RL_FEEDBACK_COPIES") == nullptr;
        stats.ring_in_vram = ring_vram;
        void* mapped = nullptr;
        make_buffer(kRingTotal,
                    VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | (ring_vram ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT : 0u),
                    &ring, &mapped);
        ring_ptr = static_cast<uint8_t*>(mapped);
        // Video-memory copies of read-only buffers: up to 1.5 GiB, a quarter of the largest
        // device-local heap at most (PS4RL_RESIDENT_MB overrides).
        if (buffer_cache) {
            resident_budget = std::min<VkDeviceSize>(heap / 4, 1536ull << 20);
            if (const char* v = std::getenv("PS4RL_RESIDENT_MB")) resident_budget = std::strtoull(v, nullptr, 10) << 20;
            resident_budget = std::max<VkDeviceSize>(resident_budget, kResidentChunk);
        }
        // Shadows of GPU-written guest memory: video memory the host maps (the fetch of an owned
        // page copies from it), up to 40% of its heap (PS4RL_SHADOW_MB overrides).
        {
            const char* v = std::getenv("PS4RL_GPU_SHADOWS");
            const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                               VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            VkDeviceSize best = 0;
            for (uint32_t i = 0; i < d.memory.memoryTypeCount; ++i) {
                const VkMemoryType& t = d.memory.memoryTypes[i];
                const VkDeviceSize size = d.memory.memoryHeaps[t.heapIndex].size;
                if ((t.propertyFlags & want) == want && size > best) {
                    best = size;
                    shadow_type = i;
                }
            }
            shadow_budget = best / 5 * 2;
            if (const char* mb = std::getenv("PS4RL_SHADOW_MB")) shadow_budget = std::strtoull(mb, nullptr, 10) << 20;
            // A frame capture (PS4RL_CAPTURE_FRAME) writes guest memory as it is: bytes only a
            // shadow holds (what the GPU wrote in earlier frames, an exposure the replay then
            // starts from) would be missing from it, so capture runs leave GPU writes in guest
            // memory unless PS4RL_GPU_SHADOWS=1 asks otherwise.
            const char* capture = std::getenv("PS4RL_CAPTURE_FRAME");
            const bool capturing = capture != nullptr && *capture != '\0' && std::strtol(capture, nullptr, 10) >= 0;
            const bool wanted = v != nullptr ? *v != '0' : !capturing;
            shadows_on = wanted && best >= (2ull << 30) && shadow_budget >= kShadowWindow / 4;
            if (shadows_on) ps4::libkernel::guest_watch::set_owner(&Renderer::fetch_owned);
        }
        for (Slot& sl : slots) {
            VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            cai.commandPool = pool;
            cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            cai.commandBufferCount = 1;
            vk::check(d.vkAllocateCommandBuffers(d.device, &cai, &sl.cmd), "vkAllocateCommandBuffers");
            VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            vk::check(d.vkCreateFence(d.device, &fci, nullptr, &sl.fence), "vkCreateFence");
            if (buffer_cache || shadows_on) vk::check(d.vkAllocateCommandBuffers(d.device, &cai, &sl.prologue), "vkAllocateCommandBuffers");
            if (profiling) {
                VkQueryPoolCreateInfo qpi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
                qpi.queryType = VK_QUERY_TYPE_TIMESTAMP;
                qpi.queryCount = kProfiledDraws * 2;
                vk::check(d.vkCreateQueryPool(d.device, &qpi, nullptr, &sl.queries), "vkCreateQueryPool");
            }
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
        placeholders.emplace(static_cast<uint32_t>(gcn::ImageView::D2), placeholder_view);
        flush();
    }
};

Renderer::Renderer(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Renderer::~Renderer() = default;

namespace {
std::atomic<Renderer*> g_existing{nullptr};
}

Renderer* Renderer::existing() { return g_existing.load(std::memory_order_acquire); }

uint32_t host_subgroup_size() { return Renderer::existing() != nullptr ? vk::device().subgroup_size : 64; }
bool host_tessellation() { return Renderer::existing() != nullptr && vk::device().tessellation; }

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
            auto* r = new Renderer(std::move(impl));  // process-lifetime
            g_existing.store(r, std::memory_order_release);
            return r;
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[ps4] GPU: rendering is off: %s\n", e.what());
            return nullptr;
        }
    }();
    return renderer;
}

void Renderer::draw(const std::vector<uint32_t>& regs, PreparedDraw prepared, const DrawCall& call) {
    static const bool threaded = [] {
        const char* v = std::getenv("PS4RL_DRAW_THREAD");
        return v == nullptr || *v != '0';
    }();
    if (!threaded) {
        draw_now(decode_render_state(regs), prepared, call);
        return;
    }
    if (t_draws == nullptr) {
        {
            const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
            if (impl_->draw_queue == nullptr) {
                impl_->draw_queue = std::make_unique<DrawQueue>([this](const QueuedDraw& d) { draw_now(d.state, d.prepared, d.call); });
            }
        }
        t_draws = impl_->draw_queue.get();
    }
    QueuedDraw queued{decode_render_state(regs), std::move(prepared), call};
    impl_->request_ahead(queued.state, queued.prepared);  // its pipeline is compiled while it waits its turn
    t_draws->push(std::move(queued));
}

void Renderer::settle() {
    if (t_draws != nullptr) t_draws->wait_empty();
}

void Renderer::draw_now(const RenderState& state, const PreparedDraw& prepared, const DrawCall& call) {
    // The recording and lock-wait times are for PS4RL_STATS: three clock readings a draw were
    // a few percent of recording, so they are taken only then.
    static const bool timed = [] {
        const char* v = std::getenv("PS4RL_STATS");
        return v != nullptr && *v == '1';
    }();
    const auto t0 = timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    struct Timer {
        bool on;
        std::chrono::steady_clock::time_point t0;
        uint64_t& sum;
        ~Timer() {
            if (on) sum += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        }
    } timer{timed, t0, impl_->stats.record_ns};
    // (Read without the lock, and only once it was found taken - its holder has said who it is
    // by then, mostly: it only names who had it.)
    const char* behind = "";
    if (!impl_->lock.try_lock()) {
        behind = impl_->holder;
        impl_->lock.lock();
    }
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock, std::adopt_lock);
    if (timed) {
        const uint64_t waited = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        impl_->stats.lock_ns += waited;
        if (waited > 50000) impl_->lock_waits[behind] += waited;
    }
    impl_->holder = "draw";
    try {
        impl_->draw(state, prepared, call);
    } catch (const std::exception& e) {
        ++impl_->stats.skipped;
        if (impl_->reasons.size() < 64 && impl_->reasons.insert(e.what()).second) {
            std::fprintf(stderr, "[ps4] GPU: draw not rendered: %s\n", e.what());
        }
    }
    // A long run of draws is submitted in pieces, so the GPU starts on it while the rest is
    // recorded: titles wait for the GPU's labels at the end of such runs, and with one submission
    // there recording and GPU work ran one after the other (test title: 23.8 -> 25.9 fps with
    // 512; 150 and 1000 were slower).
    if (++impl_->draws_unsubmitted >= kDrawsPerSubmission) impl_->flush();
}

void Renderer::compile_ahead(const PreparedStage& cs) { impl_->request_compute(cs.translation, true); }

void Renderer::dispatch(const PreparedStage& cs, uint32_t x, uint32_t y, uint32_t z, uint64_t indirect) {
    // Its pipeline, if it is still being compiled, is waited for without the renderer (a queue
    // that holds it for a batch gives it up meanwhile): the other queues go on.
    if (const auto made = impl_->request_compute(cs.translation, false); !impl_->compiled(made)) {
        const auto t0 = std::chrono::steady_clock::now();
        waiting([&] { impl_->wait_compiled(made); });
        impl_->compute_wait_ns += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
    }
    settle();
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "dispatch";
    try {
        impl_->dispatch(cs, x, y, z, indirect);
    } catch (const std::exception& e) {
        ++impl_->stats.skipped;
        if (impl_->dispatch_reasons.size() < 64 && impl_->dispatch_reasons.insert(e.what()).second) {
            std::fprintf(stderr, "[ps4] GPU: dispatch not run: %s\n", e.what());
        }
    }
}

void Renderer::set_frame_number(long frame) {
    settle();
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->frames_read = frame;
}

void Renderer::dump_targets(const std::string& dir) {
    settle();
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "dump_targets";
    try {
        impl_->dump_targets(dir);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[ps4] GPU: render target dump failed: %s\n", e.what());
    }
}

void Renderer::flush() {
    settle();
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "flush";
    impl_->flush();
}

namespace {
thread_local int t_holds = 0;  // this thread's hold()s
}

void Renderer::hold() {
    settle();
    impl_->lock.lock();
    impl_->holder = "a batch";
    ++t_holds;
}

void Renderer::release() {
    if (t_holds == 0) return;
    --t_holds;
    impl_->lock.unlock();
}

void Renderer::waiting(const std::function<void()>& wait) {
    const int holds = t_holds;
    for (int i = 0; i < holds; ++i) impl_->lock.unlock();
    t_holds = 0;
    wait();
    for (int i = 0; i < holds; ++i) impl_->lock.lock();
    t_holds = holds;
}

bool Renderer::write_after(uint64_t address, const uint32_t* words, uint32_t count) {
    settle();
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "write_after";
    return impl_->write_after(address, words, count);
}

void Renderer::occlusion_dump(uint64_t address) {
    settle();
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "occlusion_dump";
    impl_->occlusion_dump(address);
}

bool Renderer::fill_after(uint64_t address, uint32_t value, uint64_t bytes) {
    settle();
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "fill_after";
    return impl_->fill_after(address, value, bytes);
}

ps4::libkernel::guest_watch::Fetched Renderer::fetch_owned(uint64_t begin, uint64_t end, void* out) {
    Renderer* r = existing();
    if (r == nullptr) return ps4::libkernel::guest_watch::Fetched::Nothing;
    const std::lock_guard<FastRecursiveMutex> guard(r->impl_->lock);
    const char* was = r->impl_->holder;
    r->impl_->holder = "fetch_owned";
    const auto got = r->impl_->fetch_owned(begin, end, out);
    r->impl_->holder = was;
    return got;
}

bool Renderer::copy_after(uint64_t dst, uint64_t src, uint64_t bytes) {
    settle();
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "copy_after";
    return impl_->copy_after(dst, src, bytes);
}

void Renderer::after_gpu(std::function<void()> done) {
    settle();
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "after_gpu";
    impl_->after_gpu(std::move(done));
}

bool Renderer::pending_write(uint64_t address, uint32_t* value) {
    settle();
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "pending_write";
    const auto it = impl_->pending_words.find(address);
    if (it == impl_->pending_words.end()) return false;
    *value = it->second;
    return true;
}

void Renderer::drain() {
    settle();
    {
        const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "drain";
        impl_->finish();
    }
    impl_->wait_callbacks();
}

void Renderer::sync(const char* why) {
    settle();
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "sync";
    if (impl_->dirty) {
        ++impl_->stats.syncs;
        ++impl_->copy_reasons[std::string("sync at ") + why];
        impl_->finish();
    }
}

uint64_t Renderer::last_completion_ns() { return g_last_completion_ns.load(std::memory_order_relaxed); }

bool Renderer::gpu_busy() {
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    if (impl_->recording) return true;
    const auto& last = impl_->slots[(impl_->current + kSlots - 1) % kSlots];  // (submissions finish in order)
    return last.pending && impl_->d.vkWaitForFences(impl_->d.device, 1, &last.fence, VK_TRUE, 0) == VK_TIMEOUT;
}

std::vector<std::pair<std::string, uint64_t>> Renderer::take_lock_waits() {
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    std::vector<std::pair<std::string, uint64_t>> out(impl_->lock_waits.begin(), impl_->lock_waits.end());
    impl_->lock_waits.clear();
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    return out;
}

std::vector<std::pair<std::string, uint64_t>> Renderer::take_audits() {
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "take_audits";
    std::vector<std::pair<std::string, uint64_t>> out;
    for (auto& [key, entry] : impl_->audits) {
        if (entry.second == 0) continue;
        out.push_back(entry);
        entry.second = 0;  // (counted anew until the next report)
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    return out;
}

std::vector<std::pair<std::string, uint64_t>> Renderer::take_standin_reasons(std::size_t count) {
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "take_standin_reasons";
    std::vector<std::pair<std::string, uint64_t>> out(impl_->standin_reasons.begin(), impl_->standin_reasons.end());
    impl_->standin_reasons.clear();
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    if (out.size() > count) out.resize(count);
    return out;
}

std::vector<std::pair<std::string, uint64_t>> Renderer::take_copy_reasons() {
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "take_copy_reasons";
    std::vector<std::pair<std::string, uint64_t>> out(impl_->copy_reasons.begin(), impl_->copy_reasons.end());
    impl_->copy_reasons.clear();
    return out;
}

bool Renderer::read_target(uint64_t address, uint32_t width, uint32_t height, bool bgra, std::vector<uint32_t>& rgba) {
    settle();
    const auto t0 = std::chrono::steady_clock::now();
    struct Timer {
        std::chrono::steady_clock::time_point t0;
        uint64_t& sum;
        ~Timer() { sum += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()); }
    } timer{t0, impl_->stats.readback_ns};
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "read_target";
    try {
        return impl_->read_target(address, width, height, bgra, rgba);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[ps4] GPU: display read-back failed: %s\n", e.what());
        return false;
    }
}

bool Renderer::read_target_async(uint64_t address, uint32_t width, uint32_t height, bool bgra,
                                 std::function<void(std::vector<uint32_t>)> done) {
    settle();
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "read_target_async";
    try {
        return impl_->read_target_async(address, width, height, bgra, std::move(done));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[ps4] GPU: display read-back failed: %s\n", e.what());
        return false;
    }
}

RendererStats Renderer::stats() const {
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "stats";
    RendererStats out = impl_->stats;
    out.pipelines_made = impl_->pipelines_made.load();
    out.pipeline_ns = impl_->pipeline_ns.load();
    out.pipeline_longest_ns = impl_->pipeline_longest_ns.load();
    out.pipelines_ahead = impl_->pipelines_ahead.load();
    out.compute_wait_ns = impl_->compute_wait_ns.load();
    out.compute_made = impl_->compute_made.load();
    out.compute_ns = impl_->compute_ns.load();
    out.resident_bytes = impl_->resident_used;
    out.shadow_bytes = impl_->shadow_bytes;
    for (const auto& [key, t] : impl_->textures) {
        if (t.image == VK_NULL_HANDLE || t.used + 256 < impl_->epoch) continue;
        const uint32_t side = std::max(std::get<1>(key), std::get<2>(key));
        ++out.textures_by_size[side <= 64 ? 0 : side <= 128 ? 1 : side <= 256 ? 2 : side <= 512 ? 3 : side <= 1024 ? 4 : 5];
        const uint32_t read_levels = std::get<5>(key) >> 24;
        ++(t.named_levels <= 1 ? out.textures_one_level : read_levels >= t.named_levels ? out.textures_all_levels : out.textures_first_level_only);
        if (t.first_level != 0) ++out.textures_base_level;
        ++out.textures_by_tile[std::get<5>(key) & 31u];
    }
    return out;
}

}  // namespace ps4::gnm

namespace ps4::gnm {
std::vector<ProgramTime> Renderer::take_profile(std::size_t count) {
    const std::lock_guard<FastRecursiveMutex> guard(impl_->lock);
    impl_->holder = "take_profile";
    std::vector<ProgramTime> out;
    for (const auto& [key, t] : impl_->profile) out.push_back(t);
    impl_->profile.clear();
    std::sort(out.begin(), out.end(), [](const ProgramTime& a, const ProgramTime& b) { return a.ms > b.ms; });
    if (out.size() > count) out.resize(count);
    return out;
}
}  // namespace ps4::gnm
