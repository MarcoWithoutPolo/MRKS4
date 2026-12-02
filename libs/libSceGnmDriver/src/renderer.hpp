#pragma once
// The renderer (stage G3): turns draws whose shaders translated into Vulkan draws.
//
// First version: colour target 0 in 8_8_8_8 formats, no depth, triangles / lines / points,
// blending from CB_BLEND0_CONTROL, the viewport from PA_CL_VPORT_*. Buffers a draw's shaders
// read are copied into an upload ring per submission (de-duplicated); importing guest memory
// directly (VK_EXT_external_memory_host) is the planned replacement. Textures bind a magenta
// placeholder until untiling (docs/gpu/tiling.md) and the PS4 tile-mode table are in place.
// Render targets live on the GPU, keyed by guest address; a flip reads the displayed one back.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "draw_shaders.hpp"
#include "ps4/guest_watch.h"

namespace ps4::gnm {

struct DrawCall {
    uint32_t count = 0;          // vertices (auto) or indices
    bool indexed = false;
    uint64_t index_address = 0;  // guest address of the first index
    uint32_t index_type = 0;     // 0: 16-bit, 1: 32-bit
    uint32_t instances = 1;
    /// Indirect draws: the guest address of the arguments (written by earlier GPU work, so read
    /// by the GPU): vertex count, instance count, first vertex, first instance; indexed: index
    /// count, instance count, first index, base vertex, first instance. `count` is then the
    /// index buffer's size in indices (INDEX_BUFFER_SIZE).
    uint64_t indirect = 0;
};

struct RendererStats {
    uint64_t drawn = 0;
    uint64_t skipped = 0;
    uint64_t placeholder_textures = 0;
    uint64_t record_ns = 0;    // time recording draws (CPU)
    uint64_t lock_ns = 0;      // ... of which waiting for the renderer (another thread recording or waiting)
    uint64_t snapshots = 0;        // copies of a target for draws that sample what they write
    uint64_t snapshot_texels = 0;  // ... and their size
    uint64_t passes = 0;           // render passes begun
    uint64_t barriers_spared = 0;  // dispatches recorded without a barrier (independent of those before)
    uint64_t wait_ns = 0;      // time waiting for submitted work (GPU)
    uint64_t readback_ns = 0;  // time reading the displayed target back
    uint64_t image_bytes = 0;      // GPU memory held by images now
    uint64_t images = 0;           // images (memory allocations) held now
    uint64_t evicted_textures = 0; // textures freed to stay within the budget
    uint64_t reloaded_textures = 0; // tiled textures read again because their memory changed
    // Textures bound in the last 256 submissions, by their longer side: up to 64, 128, 256,
    // 512, 1024, and larger (what resolution the title is streaming in).
    uint32_t textures_by_size[6] = {};
    // Of the textures in use: those whose descriptor names one level; several, all read; several,
    // of which only the first is read (shapes whose level layout is not known); and those
    // whose descriptor starts at a level other than 0 (BASE_LEVEL).
    uint32_t textures_one_level = 0, textures_all_levels = 0, textures_first_level_only = 0, textures_base_level = 0;
    uint32_t textures_by_tile[32] = {};  // by tiling index (T# TILING_IDX)
    uint64_t dispatched = 0;        // compute dispatches recorded
    uint64_t imported_bytes = 0;    // guest memory the GPU uses in place
    uint64_t copied_buffers = 0;    // buffers copied because their memory could not be imported
    uint64_t syncs = 0;             // waits for the GPU at command-processor memory operations
    uint64_t gpu_writes = 0;        // command-processor memory writes done on the GPU instead
    uint64_t occlusion_dumps = 0;   // occlusion counter dumps counted by GPU queries
    uint64_t htile_clears = 0;      // depth fast clears: GPU writes over a known HTILE buffer
    uint64_t buffer_copies = 0;     // copy programs' dispatches done as buffer copies
    uint64_t target_copies = 0;     // of those, render or depth targets copied with the memory
    uint64_t cube_copies = 0;       // cubes assembled from targets drawn face by face
    uint64_t gpu_texels = 0;        // one-texel textures copied from GPU-written memory at their draw
    uint64_t tessellated = 0;       // tessellated draws drawn (LS and HS dispatched, then the patches)
    uint64_t buffer_fills = 0;      // fill programs' dispatches done as memory fills
    uint64_t target_clears = 0;     // of those, colour targets cleared with the memory
    uint64_t cached_bytes = 0;      // read-only buffer bytes copied into video memory
    uint64_t resident_hits = 0;     // bindings served by a video-memory copy made before
    uint64_t ring_copies = 0;       // small read-only buffers on unwatchable pages copied into the upload ring
    uint64_t sets_reused = 0;       // stages whose bindings were taken from an earlier draw's (Impl::resolved)
    uint64_t sets_resolved = 0;     // stages whose bindings were looked up one by one
    uint64_t targets_parked = 0;    // targets set aside when their memory took another shape
    uint64_t shadows = 0;           // windows of GPU-written guest memory shadowed in video memory
    uint64_t shadow_bytes = 0;      // their size
    uint64_t shadow_uploaded = 0;   // bytes copied guest memory -> shadow
    uint64_t shadow_fetched = 0;    // owned pages the CPU touched (copied back)
    uint64_t shadow_fetched_early = 0;  // of those, read mid-draw before the GPU wrote them
    uint64_t shadow_fetched_ranged = 0;  // of those, copied back only where bindings write
    uint64_t shadow_unowned = 0;    // GPU-written pages guest memory could not be handed over for
    uint64_t shadow_pages_back = 0; // GPU-written pages copied back to guest memory (in-place writes, wide reads)
    uint64_t shadow_wide_reads = 0; // reads made in place although pages in them were the GPU's (Impl::kWideRead)
    uint64_t shadow_kept_out = 0;   // pages left in guest memory for good after going back and forth (Impl::kBounces)
    uint64_t shadow_records = 0;    // of those, small ranges written in the shadow and copied back (records)
    uint64_t resident_bytes = 0;    // video memory holding such copies now
    uint64_t submissions = 0;       // command buffers submitted (flushes)
    uint64_t pipelines_made = 0;    // pipelines the driver was asked to make
    uint64_t pipeline_ns = 0;       //   and the time that took, summed over the threads making them
    uint64_t pipeline_longest_ns = 0;
    uint64_t pipelines_ahead = 0;   // of them, asked for before their first draw was recorded
    uint64_t pipelines_waited = 0;  // pipelines not finished when a draw needed them
    uint64_t pipeline_wait_ns = 0;  //   and how long recording waited for those
    uint64_t compute_wait_ns = 0;   // time queues waited for a dispatch's pipeline (without the renderer)
    uint64_t compute_made = 0;      // of the pipelines made, the compute ones
    uint64_t compute_ns = 0;        //   and their share of the compiling
    bool ring_in_vram = false;      // upload rings in device-local (host-writable) memory
};

/// PS4RL_GPU_PROFILE=1: GPU time per (vertex, pixel) program pair, named by the programs'
/// content hashes (as in PS4RL_DUMP_SHADERS), most expensive first.
/// ProgramTime::ps of a compute dispatch (vs is then the compute program).
inline constexpr uint64_t kComputeMark = ~0ull;
struct ProgramTime {
    uint64_t vs = 0, ps = 0;
    double ms = 0;
    uint64_t draws = 0;
};

/// The rendering GPU's subgroup size (64 when there is no renderer).
uint32_t host_subgroup_size();
/// Whether the rendering GPU draws tessellated draws (false when there is no renderer).
bool host_tessellation();

class Renderer {
public:
    /// The process's renderer, or null when rendering is off: PS4RL_HEADLESS or PS4RL_NO_RENDER
    /// set, or no usable Vulkan device (said once on stderr).
    static Renderer* get();
    /// The renderer if get() already made one (never makes it): for the command processor's
    /// sync points, which have nothing to wait for otherwise.
    static Renderer* existing();

    /// Records a draw. Never throws: a draw that cannot be rendered yet is skipped, its reason
    /// said once. The draw is handed to the renderer's draw thread (unless PS4RL_DRAW_THREAD=0)
    /// and recorded there, in order; every other call made by the thread that draws first
    /// waits for the draws it handed over, so the order of a queue's work is kept.
    void draw(const std::vector<uint32_t>& regs, PreparedDraw prepared, const DrawCall& call);
    /// Records a compute dispatch of x * y * z groups, or with the group counts at guest address
    /// `indirect` (when not 0). Never throws, like draw().
    void dispatch(const PreparedStage& cs, uint32_t x, uint32_t y, uint32_t z, uint64_t indirect);
    /// A dispatch of `cs` is coming (found by a queue's scout in the commands submitted): its
    /// pipeline is compiled now, on the renderer's compile threads. Any thread.
    void compile_ahead(const PreparedStage& cs);
    /// Submits what was recorded and waits for it.
    void flush();
    /// Keeps the renderer for the calling thread until release(): a queue running a batch of
    /// packets records them in one piece instead of between another queue's draws, each of
    /// which would otherwise end the render pass the other had open. Nests. A thread that has
    /// to wait for another queue's work meanwhile gives it up for that time (waiting()).
    void hold();
    void release();
    /// Runs `wait` with this thread's holds given up.
    void waiting(const std::function<void()>& wait);
    /// Writes every render and depth target as a PNG into `dir` (PS4RL_DUMP_TARGETS).
    void dump_targets(const std::string& dir);
    /// Frame replay (capture.cpp): the work from here on is frame `frame` for the diagnostics
    /// that count frames (PS4RL_TRACE_FRAME and those keyed to it), as in the live run.
    void set_frame_number(long frame);
    /// Waits until every recorded draw and dispatch has run on the GPU (nothing to do when none
    /// is pending). Guest memory the GPU uses in place is then the CPU's again.
    void sync(const char* why);
    /// Memory writes of the command processor (end-of-pipe labels, EOS stores, WRITE_DATA,
    /// DMA_DATA) done on the GPU after the work recorded before them, instead of waiting for
    /// that work on the CPU: `count` dwords at `address`, `bytes` of `value`, or a copy of
    /// `bytes`. False (nothing recorded) when the memory is not imported or a copy overlaps;
    /// the caller then syncs and writes on the CPU.
    bool write_after(uint64_t address, const uint32_t* words, uint32_t count);
    /// An occlusion counter dump (EVENT_WRITE ZPASS_DONE) at `address`: the samples that passed
    /// so far, counted by GPU queries, written there once the GPU has finished the work before it.
    void occlusion_dump(uint64_t address);
    bool fill_after(uint64_t address, uint32_t value, uint64_t bytes);
    bool copy_after(uint64_t dst, uint64_t src, uint64_t bytes);
    /// libkernel's guest watch fetching a GPU-owned page (see the renderer's shadows): its
    /// current bytes into `out`, once the GPU work that wrote it is done. On any thread.
    static ps4::libkernel::guest_watch::Fetched fetch_owned(uint64_t begin, uint64_t end, void* out);
    /// Submits what was recorded and runs `done` on the renderer's completion thread once the
    /// GPU has finished it (in submission order): an end-of-pipe interrupt is raised from there,
    /// so the command processor goes on recording instead of waiting.
    void after_gpu(std::function<void()> done);
    /// Waits until every recorded command ran and every after_gpu callback returned.
    void drain();
    /// The last dword write_after recorded at `address` that the GPU has not been waited for
    /// yet. Work recorded later runs after it (one in-order stream), so a WAIT_REG_MEM on that
    /// value is met for what follows.
    bool pending_write(uint64_t address, uint32_t* value);
    /// RGBA8 pixels (rows of `width`) of the render target at `address`, after flushing; false
    /// when nothing was drawn there. `bgra`: the buffer's memory order is B G R A.
    bool read_target(uint64_t address, uint32_t width, uint32_t height, bool bgra, std::vector<uint32_t>& rgba);
    /// read_target without waiting: the copy is recorded, and `done` gets the pixels on the
    /// completion thread once the GPU finished the work before it. False (and `done` not
    /// called) when nothing was drawn there.
    bool read_target_async(uint64_t address, uint32_t width, uint32_t height, bool bgra,
                           std::function<void(std::vector<uint32_t>)> done);
    RendererStats stats() const;
    /// The most expensive program pairs since the last call (empty unless PS4RL_GPU_PROFILE).
    std::vector<ProgramTime> take_profile(std::size_t count);
    /// Why buffers were copied instead of used in place, since the last call.
    std::vector<std::pair<std::string, uint64_t>> take_copy_reasons();
    /// The most frequent reasons (with the image address) a stand-in image was bound, since
    /// the last call.
    std::vector<std::pair<std::string, uint64_t>> take_standin_reasons(std::size_t count);
    /// Bindings drawn with since the last call that make no sense as their shader uses them
    /// (Impl::audits), most frequent first: what, with the program, and how often.
    std::vector<std::pair<std::string, uint64_t>> take_audits();
    /// Nanoseconds draws waited for the renderer since the last call, by the entry point that
    /// held it (the largest first).
    std::vector<std::pair<std::string, uint64_t>> take_lock_waits();
    /// For PS4RL_STATS: whether recorded or submitted work is not finished yet, and when the
    /// completion thread last saw submitted work finish (steady clock, ns since its epoch).
    bool gpu_busy();
    static uint64_t last_completion_ns();

    struct Impl;
    ~Renderer();

private:
    explicit Renderer(std::unique_ptr<Impl> impl);
    void draw_now(const struct RenderState& state, const PreparedDraw& prepared, const DrawCall& call);
    void settle();  // the calling thread's queued draws are recorded
    std::unique_ptr<Impl> impl_;
};

}  // namespace ps4::gnm
