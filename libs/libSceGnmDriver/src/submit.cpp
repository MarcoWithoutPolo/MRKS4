// libSceGnmDriver: the graphics ring (sceGnmSubmitCommandBuffers / SubmitAndFlipCommandBuffers).
//
// Each submission's command buffers run in order on the graphics queue thread: a constant
// buffer (if any) first, then the draw buffer. A flip is queued at submit time (the display
// buffer's flip becomes pending) and completed by the queue once the commands ran.

#include <chrono>
#include <cstdarg>
#include <condition_variable>
#include <deque>
#include <functional>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <set>
#include <string>
#include <vector>

#include "capture.hpp"
#include "draw_shaders.hpp"
#include "shaders.hpp"
#include "gpu.hpp"
#include "frame_dump.hpp"
#include "renderer.hpp"
#include "pm4.hpp"
#include "profiler.hpp"
#include "ps4/guest_watch.h"
#include "ps4/libkernel.h"
#include "ps4/libSceGnmDriver.h"
#include "ps4/libSceVideoOut.h"

namespace gnm = ps4::gnm;

namespace {

// Flips whose frame the GPU has finished go to the display from this thread, in order:
// completing one waits for the vertical blank, which must hold up neither the command
// processor nor the renderer's completion thread.
class FlipWorker {
public:
    void post(std::function<void()> job) {
        {
            const std::lock_guard<std::mutex> g(lock_);
            jobs_.push_back(std::move(job));
            if (!started_) {
                started_ = true;
                std::thread([this] { loop(); }).detach();  // lives as long as the process
            }
        }
        cv_.notify_one();
    }
    void wait_idle() {
        std::unique_lock<std::mutex> g(lock_);
        idle_.wait(g, [&] { return jobs_.empty() && !running_; });
    }

private:
    void loop() {
        gnm::profiler::sample_this_thread("flip");  // PS4RL_PROFILE=1
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> g(lock_);
                cv_.wait(g, [&] { return !jobs_.empty(); });
                job = std::move(jobs_.front());
                jobs_.pop_front();
                running_ = true;
            }
            job();
            {
                const std::lock_guard<std::mutex> g(lock_);
                running_ = false;
            }
            idle_.notify_all();
        }
    }
    std::mutex lock_;
    std::condition_variable cv_, idle_;
    std::deque<std::function<void()>> jobs_;
    bool started_ = false, running_ = false;
};

FlipWorker& flip_worker() {
    static FlipWorker* w = new FlipWorker();  // never destroyed: its thread is detached
    return *w;
}

struct Buffer {
    const uint32_t* dwords;
    uint32_t count;
    const uint32_t* guest = nullptr;                   // where the title wrote it
    std::shared_ptr<const std::vector<uint32_t>> copy;  // the words as submitted (see collect)
};

// PS4RL_CHECK_SUBMIT=1: each submitted buffer's packet headers are walked as it is submitted;
// a malformed one is reported with the submitting thread, and the title's memory is read again
// 20 ms later - dwords that changed since were still being written by someone (another thread
// writing the same command buffer, or a copy landing on it).
void check_at_submit(const uint32_t* guest, const std::vector<uint32_t>& copy, uint32_t count) {
    static const bool enabled = [] {
        const char* v = std::getenv("PS4RL_CHECK_SUBMIT");
        return v != nullptr && *v != '\0' && *v != '0';
    }();
    // PS4RL_DUMP_DCB=<hex address>:<first dword>:<count>: the words of a buffer submitted from
    // that address, as submitted (the first 3 times).
    static const auto dump = [] {
        struct D {
            unsigned long long address = 0;
            unsigned first = 0, count = 0;
        } d;
        if (const char* v = std::getenv("PS4RL_DUMP_DCB")) std::sscanf(v, "%llx:%u:%u", &d.address, &d.first, &d.count);
        return d;
    }();
    static int dumped = 0;
    if (dump.address != 0 && reinterpret_cast<uintptr_t>(guest) == dump.address && dumped < 3) {
        ++dumped;
        std::string text;
        for (uint32_t k = dump.first; k < count && k < dump.first + dump.count; ++k) {
            char t[24];
            std::snprintf(t, sizeof t, "%s%u:%x", (k - dump.first) % 8 == 0 ? "\n[ps4]   " : " ", k, copy[k]);
            text += t;
        }
        std::fprintf(stderr, "[ps4] DUMP_DCB 0x%llx (%u dwords):%s\n", dump.address, count, text.c_str());
    }
    if (!enabled) return;
    uint32_t i = 0;
    while (i < count) {
        const uint32_t h = copy[i];
        if (gnm::pm4::type(h) == 2) {
            ++i;
        } else if (gnm::pm4::type(h) == 3) {
            i += 1 + gnm::pm4::body_dwords(h);
        } else {
            break;
        }
    }
    if (i == count) return;
    const char* who = ps4::libkernel::pthread_name(ps4::libkernel::pthread_self());
    std::fprintf(stderr, "[ps4] CHECK_SUBMIT: buffer 0x%llx (%u dwords) submitted by '%s' is malformed at dword %u (0x%08x)\n",
                 static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(guest)), count, who, i, i < count ? copy[i] : 0u);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    uint32_t changed = 0;
    std::string diffs;
    for (uint32_t k = 0; k < count; ++k) {
        if (guest[k] == copy[k]) continue;
        if (++changed <= 48) {
            char t[48];
            std::snprintf(t, sizeof t, " @%u %x->%x", k, copy[k], guest[k]);
            diffs += t;
        }
    }
    std::fprintf(stderr, "[ps4] CHECK_SUBMIT: 20 ms later %u dwords of it differ:%s\n", changed, diffs.c_str());
    std::string around;
    for (uint32_t k = i > 40 ? i - 40 : 0; k < count && k < i + 8; ++k) {
        char t[16];
        std::snprintf(t, sizeof t, " %x", copy[k]);
        around += t;
    }
    std::fprintf(stderr, "[ps4] CHECK_SUBMIT: dwords %u.. as submitted:%s\n", i > 40 ? i - 40 : 0, around.c_str());
    std::fflush(stderr);
}

// The words of a submitted command buffer as they were when the title submitted it. Titles
// reuse a command buffer's memory once they think the GPU is done with it - Bloodborne after
// at most a 100 ms wait, whether or not it is - so the queue, which may run a submission
// later, reads this copy. Four words past the end come along when readable (diagnostics
// show them). PS4RL_SUBMIT_IN_PLACE=1 reads the title's memory as the queue gets to it.
Buffer snapshot(const uint32_t* words, uint32_t count) {
    static const bool in_place = [] {
        const char* v = std::getenv("PS4RL_SUBMIT_IN_PLACE");
        return v != nullptr && *v != '\0' && *v != '0';
    }();
    Buffer b{words, count, words, nullptr};
    if (in_place || words == nullptr || count == 0) return b;
    const auto address = reinterpret_cast<uintptr_t>(words);
    const uint32_t extra = gnm::guest_readable(address + uint64_t{count} * 4, 16) ? 4u : 0u;
    auto copy = std::make_shared<std::vector<uint32_t>>(words, words + count + extra);
    b.dwords = copy->data();
    b.copy = std::move(copy);
    check_at_submit(words, *b.copy, count);
    return b;
}

gnm::GpuQueue& graphics_queue() {
    // Never destroyed: at process exit Windows ends its thread before static destructors run,
    // and joining it then would hang. The process exit reclaims it.
    static gnm::GpuQueue* queue = new gnm::GpuQueue("graphics", gnm::pm4::kInterruptGfxEop);
    return *queue;
}

// Text made with printf formats, to be written at once.
struct Lines {
    std::string text;
    __attribute__((format(printf, 2, 3))) void add(const char* format, ...) {
        char line[1024];
        va_list args;
        va_start(args, format);
        std::vsnprintf(line, sizeof line, format, args);
        va_end(args);
        text += line;
    }
};

/// With PS4RL_STATS=1, prints the frame rate and the graphics queue's draw / dispatch counts
/// every 5 seconds of flipping (diagnostic for the stages before frames are rendered).
void report_stats(const gnm::CommandProcessor& cp) {
    static const bool enabled = [] {
        const char* v = std::getenv("PS4RL_STATS");
        return v != nullptr && *v != '\0' && *v != '0';
    }();
    if (!enabled) return;
    using clock = std::chrono::steady_clock;
    static clock::time_point last = clock::now();
    static uint64_t flips = 0, last_draws = 0;
    ++flips;
    const auto now = clock::now();
    const double seconds = std::chrono::duration<double>(now - last).count();
    if (seconds < 5.0) return;
    Lines out;  // written at once: stderr is unbuffered, and formatting into it is slow
    const gnm::DrawShaderStats sh = gnm::draw_shader_stats();
    const uint64_t prepared = sh.draws_ready + sh.draws_blocked;
    out.add(
                 "[ps4] stats: %.1f flips/s, %llu draws (+%llu), %llu dispatches on the graphics queue; shaders ready "
                 "for %.1f%% of draws (%llu translations, %llu programs not translated, %.1f us/draw)\n",
                 static_cast<double>(flips) / seconds, static_cast<unsigned long long>(cp.draws_skipped()),
                 static_cast<unsigned long long>(cp.draws_skipped() - last_draws),
                 static_cast<unsigned long long>(cp.dispatches_skipped()),
                 prepared == 0 ? 0.0 : 100.0 * static_cast<double>(sh.draws_ready) / static_cast<double>(prepared),
                 static_cast<unsigned long long>(sh.translations), static_cast<unsigned long long>(sh.failures),
                 prepared == 0 ? 0.0 : static_cast<double>(sh.nanoseconds) / 1000.0 / static_cast<double>(prepared));
    // Programs replaced in place: an address that held another program (or fetch program) than
    // the last time it was bound - each recognized by its words (shaders.hpp).
    if (const uint64_t replaced = gnm::shaders_replaced(); replaced != 0 || sh.fetch_replaced != 0) {
        out.add("[ps4]   programs found replaced at their address: %llu shaders, %llu fetch programs\n",
                static_cast<unsigned long long>(replaced), static_cast<unsigned long long>(sh.fetch_replaced));
    }
    {
        static uint64_t last_dumps = 0;
        if (cp.occlusion_dumps() != last_dumps) {
            out.add("[ps4]   occlusion counter dumps: %llu (+%llu)\n", static_cast<unsigned long long>(cp.occlusion_dumps()),
                    static_cast<unsigned long long>(cp.occlusion_dumps() - last_dumps));
            last_dumps = cp.occlusion_dumps();
        }
    }
    if (auto* r = gnm::Renderer::get()) {
        static gnm::RendererStats last_r;
        const gnm::RendererStats rs = r->stats();
        if (rs.htile_clears != 0) out.add("[ps4]   renderer: %llu depth fast clears through HTILE\n", static_cast<unsigned long long>(rs.htile_clears));
        if (rs.buffer_copies != 0) {
            out.add("[ps4]   renderer: %llu copy-shader dispatches done as buffer copies, %llu carrying a render or depth target\n",
                    static_cast<unsigned long long>(rs.buffer_copies), static_cast<unsigned long long>(rs.target_copies));
        }
        if (rs.buffer_fills != 0) {
            out.add("[ps4]   renderer: %llu fill-shader dispatches done as memory fills, %llu clearing a colour target\n",
                    static_cast<unsigned long long>(rs.buffer_fills), static_cast<unsigned long long>(rs.target_clears));
        }
        if (rs.cube_copies != 0) {
            out.add("[ps4]   renderer: %llu cubes assembled from targets drawn face by face\n", static_cast<unsigned long long>(rs.cube_copies));
        }
        out.add("[ps4]   renderer: %llu drawn (+%llu), record %.0f ms (%.0f ms of it waiting for the renderer), GPU wait %.0f ms, read-back %.0f ms in %.1f s, %llu submissions\n",
                     static_cast<unsigned long long>(rs.drawn), static_cast<unsigned long long>(rs.drawn - last_r.drawn),
                     (rs.record_ns - last_r.record_ns) / 1e6, (rs.lock_ns - last_r.lock_ns) / 1e6, (rs.wait_ns - last_r.wait_ns) / 1e6,
                     (rs.readback_ns - last_r.readback_ns) / 1e6, seconds,
                     static_cast<unsigned long long>(rs.submissions - last_r.submissions));
        out.add("[ps4]   renderer: %llu dispatches (+%llu), %.0f MiB of guest memory imported, %llu buffers copied, %llu syncs (+%llu), %llu memory writes on the GPU (+%llu)\n",
                     static_cast<unsigned long long>(rs.dispatched), static_cast<unsigned long long>(rs.dispatched - last_r.dispatched),
                     rs.imported_bytes / 1048576.0, static_cast<unsigned long long>(rs.copied_buffers),
                     static_cast<unsigned long long>(rs.syncs), static_cast<unsigned long long>(rs.syncs - last_r.syncs),
                     static_cast<unsigned long long>(rs.gpu_writes), static_cast<unsigned long long>(rs.gpu_writes - last_r.gpu_writes));
        out.add("[ps4]   renderer: read-only buffers in video memory: %.1f MiB held, %.1f MiB copied (+%.1f), %llu bindings served (+%llu), %llu small ones copied into the ring (+%llu); upload ring in %s memory\n",
                rs.resident_bytes / 1048576.0, rs.cached_bytes / 1048576.0, (rs.cached_bytes - last_r.cached_bytes) / 1048576.0,
                static_cast<unsigned long long>(rs.resident_hits), static_cast<unsigned long long>(rs.resident_hits - last_r.resident_hits),
                static_cast<unsigned long long>(rs.ring_copies), static_cast<unsigned long long>(rs.ring_copies - last_r.ring_copies),
                rs.ring_in_vram ? "video" : "host");
        out.add("[ps4]   renderer: %llu pipelines made (+%llu) in %.0f ms of compiling (+%.0f), the longest %.0f ms; %llu asked for ahead of their draws; "
                "recording waited %.0f ms (+%.0f) for %llu, dispatches %.0f ms (+%.0f); %llu of the pipelines are compute ones, %.0f ms of the compiling\n",
                static_cast<unsigned long long>(rs.pipelines_made), static_cast<unsigned long long>(rs.pipelines_made - last_r.pipelines_made),
                static_cast<double>(rs.pipeline_ns) / 1e6, static_cast<double>(rs.pipeline_ns - last_r.pipeline_ns) / 1e6,
                static_cast<double>(rs.pipeline_longest_ns) / 1e6, static_cast<unsigned long long>(rs.pipelines_ahead),
                static_cast<double>(rs.pipeline_wait_ns) / 1e6, static_cast<double>(rs.pipeline_wait_ns - last_r.pipeline_wait_ns) / 1e6,
                static_cast<unsigned long long>(rs.pipelines_waited), static_cast<double>(rs.compute_wait_ns) / 1e6,
                static_cast<double>(rs.compute_wait_ns - last_r.compute_wait_ns) / 1e6,
                static_cast<unsigned long long>(rs.compute_made), static_cast<double>(rs.compute_ns) / 1e6);
        out.add("[ps4]   renderer: GPU-written memory shadowed: %llu windows, %.0f MiB; %.1f MiB uploaded (+%.1f), %llu pages fetched back (+%llu, %llu early, %llu of them ranged), %llu writes left in place (hot pages), %llu records, %llu wide reads made in place (+%llu), %llu pages copied back (+%llu), %llu kept in guest memory after bouncing\n",
                static_cast<unsigned long long>(rs.shadows), rs.shadow_bytes / 1048576.0, rs.shadow_uploaded / 1048576.0,
                (rs.shadow_uploaded - last_r.shadow_uploaded) / 1048576.0, static_cast<unsigned long long>(rs.shadow_fetched),
                static_cast<unsigned long long>(rs.shadow_fetched - last_r.shadow_fetched),
                static_cast<unsigned long long>(rs.shadow_fetched_early), static_cast<unsigned long long>(rs.shadow_fetched_ranged), static_cast<unsigned long long>(rs.shadow_unowned),
                static_cast<unsigned long long>(rs.shadow_records), static_cast<unsigned long long>(rs.shadow_wide_reads),
                static_cast<unsigned long long>(rs.shadow_wide_reads - last_r.shadow_wide_reads),
                static_cast<unsigned long long>(rs.shadow_pages_back),
                static_cast<unsigned long long>(rs.shadow_pages_back - last_r.shadow_pages_back),
                static_cast<unsigned long long>(rs.shadow_kept_out));
        {
            const auto ws = ps4::libkernel::guest_watch::stats();
            out.add("[ps4]   guest watch: %llu units watched, %llu CPU writes caught, %llu noted, %llu hot units, %llu owned (%llu given back, %llu left readable), %llu ranges refused (%llu shared or not writable, %llu hot)\n",
                    static_cast<unsigned long long>(ws.watched), static_cast<unsigned long long>(ws.faults),
                    static_cast<unsigned long long>(ws.noted), static_cast<unsigned long long>(ws.hot),
                    static_cast<unsigned long long>(ws.owned), static_cast<unsigned long long>(ws.fetched), static_cast<unsigned long long>(ws.read_only),
                    static_cast<unsigned long long>(ws.refused), static_cast<unsigned long long>(ws.refused_view),
                    static_cast<unsigned long long>(ws.refused_hot));
        }
        out.add("[ps4]   renderer: %llu render passes, %llu target copies for draws sampling what they write (%.0f megatexels), %llu dispatches without a barrier\n",
                static_cast<unsigned long long>(rs.passes - last_r.passes), static_cast<unsigned long long>(rs.snapshots - last_r.snapshots),
                static_cast<double>(rs.snapshot_texels - last_r.snapshot_texels) / 1e6,
                static_cast<unsigned long long>(rs.barriers_spared - last_r.barriers_spared));
        {
            const gnm::QueueIdle idle = gnm::take_queue_idle();
            out.add("[ps4]   queues idle: %.0f ms until the GPU finished, %.0f ms after it (the title's own time), %.0f ms with the GPU still busy\n",
                    static_cast<double>(idle.gpu) / 1e6, static_cast<double>(idle.title) / 1e6, static_cast<double>(idle.overlap) / 1e6);
        }
        out.add("[ps4]   renderer: stage bindings reused from an earlier draw %llu (+%llu), looked up %llu (+%llu)\n",
                static_cast<unsigned long long>(rs.sets_reused), static_cast<unsigned long long>(rs.sets_reused - last_r.sets_reused),
                static_cast<unsigned long long>(rs.sets_resolved), static_cast<unsigned long long>(rs.sets_resolved - last_r.sets_resolved));
        for (const auto& [who, ns] : r->take_lock_waits()) {
            if (ns >= 1000000) out.add("[ps4]   draws waited %.0f ms for the renderer behind %s\n", static_cast<double>(ns) / 1e6, who.c_str());
        }
        for (const auto& [what, n] : r->take_audits()) {
            out.add("[ps4]   AUDIT %llu times: %s\n", static_cast<unsigned long long>(n), what.c_str());
        }
        for (const auto& [why, n] : r->take_standin_reasons(6)) {
            out.add("[ps4]   stand-in image %llu times: %s\n", static_cast<unsigned long long>(n), why.c_str());
        }
        for (const auto& [why, n] : r->take_copy_reasons()) {
            out.add("[ps4]   copied %llu buffers: %s\n", static_cast<unsigned long long>(n), why.c_str());
        }
        out.add("[ps4]   renderer memory: %llu images, %.0f MiB; textures evicted %llu, reloaded %llu\n",
                     static_cast<unsigned long long>(rs.images), rs.image_bytes / 1048576.0,
                     static_cast<unsigned long long>(rs.evicted_textures), static_cast<unsigned long long>(rs.reloaded_textures));
        out.add("[ps4]   textures in use by longer side: %u up to 64, %u of 128, %u of 256, %u of 512, %u of 1024, %u larger\n",
                rs.textures_by_size[0], rs.textures_by_size[1], rs.textures_by_size[2], rs.textures_by_size[3], rs.textures_by_size[4],
                rs.textures_by_size[5]);
        {
            std::string tiles;
            for (uint32_t i = 0; i < 32; ++i) {
                if (rs.textures_by_tile[i] != 0) tiles += " " + std::to_string(i) + ":" + std::to_string(rs.textures_by_tile[i]);
            }
            out.add("[ps4]   their mip levels: %u name one, %u several (all read), %u several (only the first read), %u start past level 0; by tiling index:%s\n",
                    rs.textures_one_level, rs.textures_all_levels, rs.textures_first_level_only, rs.textures_base_level, tiles.c_str());
        }
        const auto profile = r->take_profile(SIZE_MAX);
        if (!profile.empty()) {
            double draw_ms = 0, compute_ms = 0;
            for (const gnm::ProgramTime& p : profile) (p.ps == gnm::kComputeMark ? compute_ms : draw_ms) += p.ms;
            out.add("[ps4]   GPU time %.0f ms: draws %.0f ms, dispatches %.0f ms (timed ones)\n", draw_ms + compute_ms,
                         draw_ms, compute_ms);
        }
        for (std::size_t k = 0; k < profile.size() && k < 8; ++k) {
            const gnm::ProgramTime& p = profile[k];
            if (p.ps == gnm::kComputeMark) {
                out.add("[ps4]   GPU time %.1f ms in %llu dispatches: cs_%016llx\n", p.ms,
                             static_cast<unsigned long long>(p.draws), static_cast<unsigned long long>(p.vs));
                continue;
            }
            out.add("[ps4]   GPU time %.1f ms in %llu draws: vs_%016llx ps_%016llx\n", p.ms,
                         static_cast<unsigned long long>(p.draws), static_cast<unsigned long long>(p.vs),
                         static_cast<unsigned long long>(p.ps));
        }
        last_r = rs;
    }
    for (const auto& [what, programs] : sh.audits) {
        out.add("[ps4]   AUDIT %llu programs: %s (one: %016llx)\n", static_cast<unsigned long long>(programs.first), what.c_str(),
                static_cast<unsigned long long>(programs.second));
    }
    for (const auto& [reason, draws] : sh.top_blockers) {
        out.add("[ps4]   blocks %llu draws: %s\n", static_cast<unsigned long long>(draws), reason.c_str());
    }
    for (const std::string& line : gnm::profiler::take_report(12)) out.add("[ps4]   profile: %s\n", line.c_str());
    std::fputs(out.text.c_str(), stderr);
    std::fflush(stderr);
    last = now;
    flips = 0;
    last_draws = cp.draws_skipped();
}

/// Validates and collects the submission's buffers (byte sizes must be whole dwords).
std::vector<std::pair<Buffer, Buffer>> collect(const char* fn, uint32_t count, void* const* dcb, const uint32_t* dcb_sizes,
                                               void* const* ccb, const uint32_t* ccb_sizes) {
    if (count == 0 || dcb == nullptr || dcb_sizes == nullptr) {
        throw std::invalid_argument(std::string(fn) + ": no draw command buffers");
    }
    std::vector<std::pair<Buffer, Buffer>> out;
    for (uint32_t i = 0; i < count; ++i) {
        if (dcb[i] == nullptr || dcb_sizes[i] % 4 != 0) {
            throw std::invalid_argument(std::string(fn) + ": draw command buffer " + std::to_string(i) + " is invalid");
        }
        Buffer d = snapshot(static_cast<const uint32_t*>(dcb[i]), dcb_sizes[i] / 4);
        Buffer c{nullptr, 0};
        if (ccb != nullptr && ccb_sizes != nullptr && ccb[i] != nullptr && ccb_sizes[i] != 0) {
            if (ccb_sizes[i] % 4 != 0) {
                throw std::invalid_argument(std::string(fn) + ": constant command buffer " + std::to_string(i) +
                                            " is not whole dwords");
            }
            c = snapshot(static_cast<const uint32_t*>(ccb[i]), ccb_sizes[i] / 4);
        }
        out.emplace_back(d, c);
    }
    return out;
}

// PS4RL_CHECK_PATCHED=1: once the GPU is through a submission, dwords of its draw command
// buffers that were 0 when submitted and are not now (the first 6 submissions with any): who
// fills placeholders after submitting - the CPU, or GPU work writing the command buffer.
void check_patched(const Buffer& d) {
    static const bool enabled = [] {
        const char* v = std::getenv("PS4RL_CHECK_PATCHED");
        return v != nullptr && *v != '\0' && *v != '0';
    }();
    if (!enabled || d.copy == nullptr || d.guest == nullptr) return;
    gnm::Renderer* r = gnm::Renderer::existing();
    if (r == nullptr) return;
    auto copy = d.copy;
    const uint32_t* guest = d.guest;
    const uint32_t count = d.count;
    r->after_gpu([copy, guest, count] {
        static std::atomic<int> shown{0};
        if (shown.load() >= 6) return;
        std::string found;
        int n = 0;
        for (uint32_t k = 0; k < count && n < 24; ++k) {
            if ((*copy)[k] == 0 && guest[k] != 0) {
                char t[40];
                std::snprintf(t, sizeof t, " @%u=%x", k, guest[k]);
                found += t;
                ++n;
            }
        }
        if (n == 0 || shown.fetch_add(1) >= 6) return;
        std::fprintf(stderr, "[ps4] CHECK_PATCHED: dcb 0x%llx (%u dwords): 0 when submitted, set after:%s\n",
                     static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(guest)), count, found.c_str());
    });
}

void run(gnm::CommandProcessor& cp, const std::vector<std::pair<Buffer, Buffer>>& buffers) {
    try {
        for (const auto& [d, c] : buffers) {
            cp.execute_pair(c.dwords, c.count, d.dwords, d.count, d.guest);
            if (!cp.scout()) check_patched(d);
        }
    } catch (const std::runtime_error& e) {
        // Which submission it was: every buffer's address and size as the title passed them.
        std::string what = std::string(e.what()) + "; in a submission of " + std::to_string(buffers.size()) + ":";
        char text[96];
        for (const auto& [d, c] : buffers) {
            std::snprintf(text, sizeof text, " dcb 0x%llx %u dwords", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(d.guest)), d.count);
            what += text;
            if (c.dwords != nullptr) {
                std::snprintf(text, sizeof text, " (ccb 0x%llx %u dwords)", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(c.guest)), c.count);
                what += text;
            }
        }
        throw std::runtime_error(what);
    }
}

/// PS4RL_CAPTURE_FRAME: the submission for a frame capture (capture.hpp), or null.
gnm::capture::Token capture_submission(const std::vector<std::pair<Buffer, Buffer>>& buffers, const gnm::capture::Flip* flip) {
    if (!gnm::capture::armed()) return nullptr;
    std::vector<std::pair<gnm::capture::Words, gnm::capture::Words>> pairs;
    for (const auto& [d, c] : buffers) {
        pairs.push_back({{c.dwords, c.count, reinterpret_cast<uintptr_t>(c.guest)}, {d.dwords, d.count, reinterpret_cast<uintptr_t>(d.guest)}});
    }
    return gnm::capture::graphics(pairs, flip);
}

}  // namespace

namespace ps4::libSceGnmDriver {

int32_t sceGnmSubmitCommandBuffers(uint32_t count, void* dcb[], uint32_t* dcb_sizes, void* ccb[], uint32_t* ccb_sizes) {
    auto buffers = collect("sceGnmSubmitCommandBuffers", count, dcb, dcb_sizes, ccb, ccb_sizes);
    auto captured = capture_submission(buffers, nullptr);
    graphics_queue().scout([buffers](gnm::CommandProcessor& cp) { run(cp, buffers); });
    graphics_queue().submit([buffers = std::move(buffers), captured](gnm::CommandProcessor& cp) {
        const gnm::capture::Running running(captured, cp);
        run(cp, buffers);
        if (auto* r = gnm::Renderer::get()) r->flush();
    });
    return PS4_OK;
}

int32_t sceGnmSubmitAndFlipCommandBuffers(uint32_t count, void* dcb[], uint32_t* dcb_sizes, void* ccb[],
                                          uint32_t* ccb_sizes, uint32_t video_out_handle, uint32_t display_buffer_index,
                                          uint32_t flip_mode, int64_t flip_arg) {
    auto buffers = collect("sceGnmSubmitAndFlipCommandBuffers", count, dcb, dcb_sizes, ccb, ccb_sizes);
    const auto handle = static_cast<int32_t>(video_out_handle);
    const auto slot = static_cast<int32_t>(display_buffer_index);
    const int32_t queued = libSceVideoOut::queue_flip(handle, slot, flip_mode, flip_arg);
    if (queued != PS4_OK) return queued;
    gnm::capture::Token captured;
    if (gnm::capture::armed()) {
        void* display = nullptr;
        libSceVideoOut::BufferAttribute attr{};
        gnm::capture::Flip flip;
        if (libSceVideoOut::registered_buffer(handle, slot, &display, &attr)) {
            flip = {reinterpret_cast<uintptr_t>(display), attr.width, attr.height, attr.pixel_format != libSceVideoOut::kPixelFormatA8B8G8R8Srgb};
        }
        captured = capture_submission(buffers, &flip);  // (the last captured frame's: guest memory is written now)
    }
    graphics_queue().scout([buffers](gnm::CommandProcessor& cp) { run(cp, buffers); });
    graphics_queue().submit([buffers = std::move(buffers), handle, slot, flip_arg, captured](gnm::CommandProcessor& cp) {
        const gnm::capture::Running running(captured, cp);
        run(cp, buffers);
        // The display buffer's render target, read back for the presenter (black if none).
        std::vector<uint32_t> rgba;
        void* address = nullptr;
        libSceVideoOut::BufferAttribute attr{};
        auto* r = gnm::Renderer::get();
        static const char* targets_dir = std::getenv("PS4RL_DUMP_TARGETS");
        // (With PS4RL_DUMP_TARGETS_BEFORE the renderer dumps mid-frame instead.)
        const bool dump_targets = targets_dir != nullptr && *targets_dir != '\0' && std::getenv("PS4RL_DUMP_TARGETS_BEFORE") == nullptr;
        // PS4RL_DUMP_TARGETS=<dir>: every render target at flip PS4RL_DUMP_TARGETS_AT (900).
        static const long targets_at = [] {
            const char* v = std::getenv("PS4RL_DUMP_TARGETS_AT");
            return v != nullptr ? std::strtol(v, nullptr, 10) : 900L;
        }();
        static long flips = 0;
        const bool dump_now = dump_targets && ++flips == targets_at;
        // Without waiting: the frame is read back once the GPU finished it and goes to the
        // display from the flip thread, while this queue records the next frame (all but the
        // frame whose targets are dumped).
        if (r != nullptr && !dump_now && libSceVideoOut::registered_buffer(handle, slot, &address, &attr)) {
            const uint32_t w = attr.width, h = attr.height;
            const bool queued = r->read_target_async(
                reinterpret_cast<uintptr_t>(address), w, h, attr.pixel_format != libSceVideoOut::kPixelFormatA8B8G8R8Srgb,
                [handle, slot, flip_arg, w, h](std::vector<uint32_t> rgba) {
                    flip_worker().post([handle, slot, flip_arg, w, h, rgba = std::move(rgba)] {
                        gnm::maybe_dump_frame(rgba, w, h);
                        libSceVideoOut::complete_flip(handle, slot, flip_arg, rgba.data(), w, h);
                    });
                });
            if (queued) {
                report_stats(cp);
                return;
            }
        }
        if (r != nullptr && libSceVideoOut::registered_buffer(handle, slot, &address, &attr) &&
            r->read_target(reinterpret_cast<uintptr_t>(address), attr.width, attr.height,
                           // A8R8G8B8 is stored B G R A; A8B8G8R8 R G B A.
                           attr.pixel_format != libSceVideoOut::kPixelFormatA8B8G8R8Srgb, rgba)) {
            gnm::maybe_dump_frame(rgba, attr.width, attr.height);
            if (dump_now) r->dump_targets(targets_dir);
            libSceVideoOut::complete_flip(handle, slot, flip_arg, rgba.data(), attr.width, attr.height);
        } else {
            // Nothing drawn there: shown (black) after the work submitted before it. Said once
            // per display buffer: where the title's picture was expected. Not a frame.
            gnm::capture::flip_not_drawn();
            static std::set<void*> said;
            if (address != nullptr && said.insert(address).second) {
                std::fprintf(stderr, "[ps4] GPU: flip of display buffer %d at %p (%ux%u, pixel format 0x%x): nothing drawn there, shown black\n",
                             slot, address, attr.width, attr.height, attr.pixel_format);
            }
            if (r != nullptr) {
                r->after_gpu([handle, slot, flip_arg] {
                    flip_worker().post([handle, slot, flip_arg] { libSceVideoOut::complete_flip(handle, slot, flip_arg); });
                });
                report_stats(cp);
                return;
            }
            libSceVideoOut::complete_flip(handle, slot, flip_arg);
        }
        report_stats(cp);
    });
    return PS4_OK;
}

void wait_graphics_idle() {
    graphics_queue().wait_idle();
    // Then what the GPU still runs, the interrupts and read-backs waiting on it, and the flips.
    if (auto* r = gnm::Renderer::existing()) r->drain();
    flip_worker().wait_idle();
}

}  // namespace ps4::libSceGnmDriver

// ---- Guest entry points -------------------------------------------------------
namespace gd = ps4::libSceGnmDriver;

extern "C" {

PS4_API int32_t PS4_SYSV_ABI sceGnmSubmitCommandBuffers(uint32_t count, void* dcb[], uint32_t* dcb_sizes, void* ccb[],
                                                        uint32_t* ccb_sizes) {
    return ps4::guest_call<&gd::sceGnmSubmitCommandBuffers>("sceGnmSubmitCommandBuffers", count, dcb, dcb_sizes, ccb,
                                                            ccb_sizes);
}
PS4_REGISTER_NID("zwY0YV91TTI", "sceGnmSubmitCommandBuffers", sceGnmSubmitCommandBuffers);

PS4_API int32_t PS4_SYSV_ABI sceGnmSubmitAndFlipCommandBuffers(uint32_t count, void* dcb[], uint32_t* dcb_sizes,
                                                               void* ccb[], uint32_t* ccb_sizes,
                                                               uint32_t video_out_handle, uint32_t display_buffer_index,
                                                               uint32_t flip_mode, int64_t flip_arg) {
    return ps4::guest_call<&gd::sceGnmSubmitAndFlipCommandBuffers>("sceGnmSubmitAndFlipCommandBuffers", count, dcb,
                                                                   dcb_sizes, ccb, ccb_sizes, video_out_handle,
                                                                   display_buffer_index, flip_mode, flip_arg);
}
PS4_REGISTER_NID("xbxNatawohc", "sceGnmSubmitAndFlipCommandBuffers", sceGnmSubmitAndFlipCommandBuffers);

}  // extern "C"
