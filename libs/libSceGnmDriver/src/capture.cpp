// Frame capture and replay (see capture.hpp and docs/gpu.md). Our own design.

#include "capture.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

#include "draw_shaders.hpp"
#include "frame_dump.hpp"
#include "gpu.hpp"
#include "pm4.hpp"
#include "renderer.hpp"
#include "ps4/common.hpp"
#include "ps4/guest_watch.h"
#include "ps4/libkernel.h"

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <unistd.h>
#endif

namespace ps4::gnm::capture {
namespace {

using clock = std::chrono::steady_clock;

double seconds_since(clock::time_point t) { return std::chrono::duration<double>(clock::now() - t).count(); }

// What the thread running a submission is doing, for the WAIT_REG_MEM hooks.
struct ReplayJob;
struct Context {
    Record* live = nullptr;        // a live submission being recorded
    ReplayJob* replay = nullptr;   // a submission being replayed
    uint32_t waits = 0;            // WAIT_REG_MEM packets met in it so far
    uint32_t current = 0;          // the ordinal of the one being run
    std::size_t blocked = 0;       // replay: the schedule segment that resumes it
};
thread_local Context t_ctx;

// ---- Live capture -------------------------------------------------------------------------

struct Config {
    long frame = -1;  // PS4RL_CAPTURE_FRAME: the last frame captured
    long frames = 1;  // PS4RL_CAPTURE_FRAMES: how many, ending there
    std::string dir;  // PS4RL_CAPTURE_DIR
    bool exit = false;  // PS4RL_CAPTURE_EXIT=1: end the process once the capture is written
};

const Config& config() {
    static const Config c = [] {
        Config c;
        const char* frame = std::getenv("PS4RL_CAPTURE_FRAME");
        if (frame == nullptr || *frame == '\0') return c;
        const char* dir = std::getenv("PS4RL_CAPTURE_DIR");
        if (dir == nullptr || *dir == '\0') {
            std::fprintf(stderr, "[ps4] capture: PS4RL_CAPTURE_FRAME without PS4RL_CAPTURE_DIR: nothing is captured\n");
            return c;
        }
        c.frame = std::strtol(frame, nullptr, 10);
        if (const char* n = std::getenv("PS4RL_CAPTURE_FRAMES")) c.frames = std::max(1L, std::strtol(n, nullptr, 10));
        c.frames = std::min(c.frames, c.frame + 1);
        c.dir = dir;
        const char* e = std::getenv("PS4RL_CAPTURE_EXIT");
        c.exit = e != nullptr && *e != '\0' && *e != '0';
        return c;
    }();
    return c;
}

}  // namespace

struct Record {
    Job job;
    uint64_t key = 0;  // the queue: 0 graphics, 1 + pipe * 64 + queue compute
};

namespace {

struct Live {
    std::mutex lock;
    enum class Phase { Waiting, Recording, Closed, Done } phase = Phase::Waiting;
    std::atomic<bool> armed{true};
    uint64_t flips = 0;                  // flips submitted
    std::atomic<uint64_t> not_drawn{0};  // of them, with nothing drawn (not frames)
    // Schedule positions handed out. Atomic, so a queue thread never takes `lock` while it
    // holds the renderer (compute jobs do throughout): the title thread may fault on a page
    // the renderer owns while it holds `lock`, and the fetch needs the renderer.
    std::atomic<uint64_t> seq{0};
    std::vector<Token> records;          // in submission order
    std::map<uint64_t, std::size_t> queues;  // queue key -> index in cap.queues
    std::vector<bool> state_saved;
    Capture cap;
    std::size_t pending = 0;  // recorded submissions their queue has not finished
};

Live& live() {
    static Live* l = new Live();  // never destroyed: queue threads outlive static destructors
    return *l;
}

std::string hex(uint64_t v) {
    char b[24];
    std::snprintf(b, sizeof b, "0x%llx", static_cast<unsigned long long>(v));
    return b;
}

// Records a submission (Live::lock held).
Token record(Live& L, uint64_t key, const Queue& queue) {
    auto it = L.queues.find(key);
    if (it == L.queues.end()) {
        it = L.queues.emplace(key, L.cap.queues.size()).first;
        L.cap.queues.push_back(queue);
        L.state_saved.push_back(false);
    }
    auto token = std::make_shared<Record>();
    token->key = key;
    token->job.queue = static_cast<uint32_t>(it->second);
    L.records.push_back(token);
    ++L.pending;
    return token;
}

Buffer buffer_of(const Words& w) {
    Buffer b;
    b.guest = w.guest;
    if (w.words != nullptr && w.count != 0) b.words.assign(w.words, w.words + w.count);
    return b;
}

// ---- Guest memory -------------------------------------------------------------------------

struct Range {
    uint64_t begin, end;
};

// Every committed guest range libkernel knows (its mappings and the executable's sections), in
// address order.
std::vector<Range> guest_ranges() {
    std::vector<Range> out;
    uint64_t at = 0;
    for (;;) {
        libkernel::SceKernelVirtualQueryInfo info{};
        if (libkernel::sceKernelVirtualQuery(reinterpret_cast<const void*>(at), libkernel::kVirtualQueryFindNext, &info, sizeof info) != 0) break;
        const auto begin = reinterpret_cast<uint64_t>(info.start), end = reinterpret_cast<uint64_t>(info.end);
        if (end <= at || end <= begin) break;
        if (info.is_committed) {
            if (!out.empty() && out.back().end == begin) {
                out.back().end = end;
            } else {
                out.push_back({begin, end});
            }
        }
        at = end;
    }
    return out;
}

constexpr uint64_t kGranule = 0x10000;
constexpr uint64_t kPage = 0x1000;

bool page_zero(const uint8_t* p) {
    const auto* w = reinterpret_cast<const uint64_t*>(p);
    uint64_t any = 0;
    for (std::size_t i = 0; i < kPage / 8; ++i) any |= w[i];
    return any == 0;
}

// The parts of [begin, end) this process can read now: committed and readable, or owned by the
// GPU library (guest_watch: no access until touched, which fetches the GPU's bytes).
std::vector<Range> readable_parts(uint64_t begin, uint64_t end) {
    std::vector<Range> out;
#if defined(_WIN32)
    for (uint64_t at = begin; at < end;) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(at), &mbi, sizeof mbi) == 0) break;
        const uint64_t stop = std::min(end, reinterpret_cast<uint64_t>(mbi.BaseAddress) + mbi.RegionSize);
        if (stop <= at) break;
        if (mbi.State == MEM_COMMIT && (mbi.Protect & PAGE_GUARD) == 0) {
            if ((mbi.Protect & 0xFF) != PAGE_NOACCESS) {
                out.push_back({at, stop});
            } else {
                for (uint64_t u = at / libkernel::guest_watch::kUnit * libkernel::guest_watch::kUnit; u < stop; u += libkernel::guest_watch::kUnit) {
                    const uint64_t b = std::max(u, at), e = std::min(stop, u + libkernel::guest_watch::kUnit);
                    if (libkernel::guest_watch::owned_since(u, u + libkernel::guest_watch::kUnit, ~0ull)) out.push_back({b, e});
                }
            }
        }
        at = stop;
    }
#else
    out.push_back({begin, end});
#endif
    return out;
}

// Writes memory.bin; returns the bytes of non-zero pages written.
uint64_t write_memory(const std::string& path, uint64_t* mapped, std::size_t* region_count) {
    const std::vector<Range> ranges = guest_ranges();
    std::vector<Region> regions;
    for (const Range& r : ranges) {
        const uint64_t b = r.begin / kGranule * kGranule, e = (r.end + kGranule - 1) / kGranule * kGranule;
        if (!regions.empty() && b <= regions.back().base + regions.back().size) {
            regions.back().size = std::max(regions.back().size, e - regions.back().base);
        } else {
            regions.push_back({b, e - b});
        }
    }
    *mapped = 0;
    for (const Region& r : regions) *mapped += r.size;
    *region_count = regions.size();
    MemoryWriter out(path, regions);
    std::size_t next = 0;
    for (const Region& region : regions) {
        for (; next < ranges.size() && ranges[next].begin < region.base + region.size; ++next) {
            for (const Range& part : readable_parts(ranges[next].begin, ranges[next].end)) {
                // Runs of pages that hold anything (whole pages: guest pages are 16 KiB).
                const uint64_t first = part.begin / kPage * kPage;
                uint64_t run = 0;  // start of the current run, 0 = none
                for (uint64_t p = first; p < part.end; p += kPage) {
                    const bool zero = page_zero(reinterpret_cast<const uint8_t*>(p));
                    if (!zero && run == 0) run = p;
                    // A run ends at a page of zeros, the end of the part, or 64 MiB.
                    if (run != 0 && (zero || p + kPage >= part.end || p + kPage - run >= (64ull << 20))) {
                        const uint64_t stop = zero ? p : p + kPage;
                        out.run(run - region.base, reinterpret_cast<const void*>(run), stop - run);
                        run = 0;
                    }
                }
            }
        }
        out.end_region();
    }
    out.finish();
    return out.bytes_written();
}

void write_summary(const std::string& path, const Capture& c) {
    std::FILE* f = std::fopen(path.c_str(), "w");
    if (f == nullptr) return;
    std::fprintf(f, "ps4-relinker frame capture, format %u\nframes %llu..%llu\n", kVersion,
                 static_cast<unsigned long long>(c.first_frame), static_cast<unsigned long long>(c.last_frame));
    for (std::size_t q = 0; q < c.queues.size(); ++q) {
        std::size_t jobs = 0, words = 0, waits = 0, held = 0;
        for (const Job& j : c.jobs) {
            if (j.queue != q) continue;
            ++jobs;
            waits += j.waits.size();
            for (const Wait& w : j.waits) held += w.held ? 1 : 0;
            for (const auto& [ccb, dcb] : j.pairs) words += ccb.words.size() + dcb.words.size();
        }
        if (c.queues[q].graphics) {
            std::fprintf(f, "queue %zu: graphics, %zu submissions, %zu command dwords, %zu waits (%zu held it)\n", q, jobs, words, waits,
                         held);
        } else {
            std::fprintf(f, "queue %zu: compute pipe %u queue %u, %zu doorbells, %zu command dwords, %zu waits (%zu held it)\n", q,
                         c.queues[q].pipe, c.queues[q].queue, jobs, words, waits, held);
        }
    }
    for (const Job& j : c.jobs) {
        if (j.flip) {
            std::fprintf(f, "flip: frame %llu, display buffer %s %ux%u%s\n", static_cast<unsigned long long>(j.frame), hex(j.display).c_str(),
                         j.width, j.height, j.bgra ? " BGRA" : " RGBA");
        }
    }
    std::fclose(f);
}

[[noreturn]] void end_process() {
    std::fflush(stderr);
    std::fflush(stdout);
#if defined(_WIN32)
    TerminateProcess(GetCurrentProcess(), 0);
#endif
    std::_Exit(0);
}

// Live::lock held: everything recorded has run.
void write_commands_now(Live& L) {
    const Config& cfg = config();
    L.cap.jobs.clear();
    for (const Token& t : L.records) L.cap.jobs.push_back(t->job);
    const auto t0 = clock::now();
    try {
        write_commands((std::filesystem::path(cfg.dir) / kCommandsFile).string(), L.cap);
        write_summary((std::filesystem::path(cfg.dir) / "capture.txt").string(), L.cap);
        std::fprintf(stderr, "[ps4] capture: complete in %s: frames %llu..%llu, %zu submissions on %zu queues (commands %.2f s)\n",
                     cfg.dir.c_str(), static_cast<unsigned long long>(L.cap.first_frame),
                     static_cast<unsigned long long>(L.cap.last_frame), L.cap.jobs.size(), L.cap.queues.size(), seconds_since(t0));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[ps4] capture: FAILED writing the commands: %s\n", e.what());
    }
    std::fflush(stderr);
    if (cfg.exit) {
        // The frames shown meanwhile (PS4RL_DUMP_FRAMES of the same frame) get a moment.
        std::thread([] {
            std::this_thread::sleep_for(std::chrono::seconds(3));
            std::fprintf(stderr, "[ps4] capture: PS4RL_CAPTURE_EXIT: ending the process\n");
            end_process();
        }).detach();
    }
}

// The title's flip of the last captured frame: guest memory and the GDS, now (title thread).
void write_memory_now(Live& L, uint64_t frame) {
    const Config& cfg = config();
    const auto t0 = clock::now();
    try {
        std::filesystem::create_directories(cfg.dir);
        uint64_t mapped = 0;
        std::size_t regions = 0;
        const uint64_t bytes = write_memory((std::filesystem::path(cfg.dir) / kMemoryFile).string(), &mapped, &regions);
        std::fprintf(stderr, "[ps4] capture: frame %llu: guest memory written, %.0f MiB of %.0f MiB in %zu regions (%.1f s)\n",
                     static_cast<unsigned long long>(frame), bytes / 1048576.0, mapped / 1048576.0, regions, seconds_since(t0));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[ps4] capture: FAILED writing guest memory: %s\n", e.what());
    }
    std::fflush(stderr);
    const std::lock_guard<std::mutex> g(L.lock);
    L.cap.gds.assign(gds(), gds() + pm4::kGdsBytes);
}

}  // namespace

bool armed() { return config().frame >= 0 && live().armed.load(std::memory_order_relaxed); }

Token graphics(const std::vector<std::pair<Words, Words>>& pairs, const Flip* flip) {
    if (!armed()) return nullptr;
    const Config& cfg = config();
    Live& L = live();
    Token token;
    bool snapshot = false;
    uint64_t frame = 0;
    {
        const std::lock_guard<std::mutex> g(L.lock);
        const long first = cfg.frame - cfg.frames + 1;
        if (L.phase == Live::Phase::Waiting && first <= 0) {
            L.phase = Live::Phase::Recording;
            L.cap.first_frame = 0;
        }
        if (flip != nullptr) frame = L.flips++ - L.not_drawn.load();
        if (L.phase == Live::Phase::Recording) {
            Queue q;
            q.graphics = true;
            token = record(L, 0, q);
            if (flip != nullptr) {
                token->job.flip = true;
                token->job.frame = frame;
                token->job.display = flip->display;
                token->job.width = flip->width;
                token->job.height = flip->height;
                token->job.bgra = flip->bgra;
                if (static_cast<long>(frame) >= cfg.frame) {
                    L.phase = Live::Phase::Closed;
                    L.armed = false;
                    L.cap.last_frame = frame;
                    snapshot = true;
                }
            }
        } else if (L.phase == Live::Phase::Waiting && flip != nullptr && static_cast<long>(frame) + 1 >= first) {
            L.phase = Live::Phase::Recording;
            L.cap.first_frame = frame + 1;
            std::fprintf(stderr, "[ps4] capture: recording frames %llu..%ld into %s\n", static_cast<unsigned long long>(frame + 1), cfg.frame,
                         cfg.dir.c_str());
        }
    }
    // The command words are guest memory: read without `lock` (see Live::seq). The record is
    // ours until the queue runs it, after this returns.
    if (token != nullptr) {
        for (const auto& [ccb, dcb] : pairs) token->job.pairs.emplace_back(buffer_of(ccb), buffer_of(dcb));
    }
    if (snapshot) write_memory_now(L, frame);
    return token;
}

Token compute(uint32_t pipe, uint32_t queue, uint64_t read_ptr, const std::vector<uint32_t>& packets, uint32_t ring_offset) {
    if (!armed()) return nullptr;
    Live& L = live();
    const std::lock_guard<std::mutex> g(L.lock);
    if (L.phase != Live::Phase::Recording) return nullptr;
    Queue q;
    q.graphics = false;
    q.pipe = pipe;
    q.queue = queue;
    q.read_ptr = read_ptr;
    Token token = record(L, 1 + uint64_t{pipe} * 64 + queue, q);
    Buffer b;
    b.words = packets;
    token->job.pairs.emplace_back(Buffer{}, std::move(b));
    token->job.ring_offset = ring_offset;
    return token;
}

void flip_not_drawn() {
    if (config().frame >= 0) ++live().not_drawn;
}

Running::Running(const Token& token, const CommandProcessor& cp) : token_(token) {
    if (token_ == nullptr) return;
    Live& L = live();
    const std::lock_guard<std::mutex> g(L.lock);
    const uint32_t q = token_->job.queue;
    if (!L.state_saved[q]) {
        L.cap.queues[q].state = cp.save_state();
        L.state_saved[q] = true;
    }
    token_->job.start = L.seq.fetch_add(1);
    t_ctx = Context{};
    t_ctx.live = token_.get();
}

Running::~Running() {
    if (token_ == nullptr) return;
    t_ctx = Context{};
    Live& L = live();
    const std::lock_guard<std::mutex> g(L.lock);
    if (--L.pending == 0 && L.phase == Live::Phase::Closed) {
        L.phase = Live::Phase::Done;
        write_commands_now(L);
    }
}

void waited(bool held) {
    if (t_ctx.live == nullptr) return;
    // (no lock: see Live::seq; the record is only this thread's while its submission runs)
    t_ctx.live->job.waits.push_back({t_ctx.current, live().seq.fetch_add(1), held});
}

void indirect(uint64_t address, const uint32_t* words, uint32_t count) {
    if (t_ctx.live == nullptr || count == 0) return;
    // (only this queue's thread touches its record until the submission is through)
    Buffer b;
    b.guest = address;
    b.words.assign(words, words + count);
    t_ctx.live->job.indirect.push_back(std::move(b));
}

// ---- Replay -------------------------------------------------------------------------------

namespace {

// A stretch of one queue's work in the live run: from a submission's start, or from a wait
// that held the queue, to the next such point. The live run's segments, in the order they
// began, are the order the replay's queues take turns in.
struct Segment {
    uint64_t seq = 0;
    std::size_t job = 0;
    bool skipped = false;  // a wait the replay did not meet (passed over)
    bool reached = false;
};

struct Replay;

struct ReplayJob {
    Replay* replay = nullptr;
    std::size_t index = 0;
    std::size_t start = 0;                                // its first segment
    struct Point {
        uint32_t ordinal;
        std::size_t seg;
        bool held;
    };
    std::vector<Point> waits;
};

struct Replay {
    Capture cap;
    std::vector<Segment> segs;  // in live order
    std::vector<ReplayJob> jobs;
    std::mutex lock;
    std::condition_variable turn;
    std::size_t cursor = 0;
    bool failed = false;
    std::string error;

    void build() {
        segs.clear();
        jobs.assign(cap.jobs.size(), ReplayJob{});
        for (std::size_t j = 0; j < cap.jobs.size(); ++j) {
            segs.push_back({cap.jobs[j].start, j});
            for (const Wait& w : cap.jobs[j].waits) segs.push_back({w.resume, j});
        }
        std::sort(segs.begin(), segs.end(), [](const Segment& a, const Segment& b) { return a.seq < b.seq; });
        for (std::size_t s = 1; s < segs.size(); ++s) {
            if (segs[s].seq == segs[s - 1].seq) throw std::runtime_error("capture: two turns at schedule position " + std::to_string(segs[s].seq));
        }
        std::map<uint64_t, std::size_t> at;
        for (std::size_t s = 0; s < segs.size(); ++s) at[segs[s].seq] = s;
        for (std::size_t j = 0; j < cap.jobs.size(); ++j) {
            jobs[j].replay = this;
            jobs[j].index = j;
            jobs[j].start = at[cap.jobs[j].start];
            for (const Wait& w : cap.jobs[j].waits) jobs[j].waits.push_back({w.ordinal, at[w.resume], w.held});
        }
    }
    void reset() {
        const std::lock_guard<std::mutex> g(lock);
        for (Segment& s : segs) s.skipped = s.reached = false;
        cursor = 0;
    }
    // Until segment `s` has its turn; throws when the replay failed meanwhile.
    void wait_for(std::size_t s) {
        std::unique_lock<std::mutex> g(lock);
        const auto start = clock::now();
        bool said = false;
        while (!failed && cursor != s) {
            if (turn.wait_for(g, std::chrono::seconds(30)) == std::cv_status::timeout && !said) {
                said = true;
                std::fprintf(stderr, "[ps4] replay: a queue has waited %.0f s for its turn (segment %zu, the turn is at %zu of %zu)\n",
                             seconds_since(start), s, cursor, segs.size());
            }
        }
        if (failed) throw std::runtime_error("replay stopped");
        segs[s].reached = true;
    }
    // The running segment is over: the next one not passed over has the turn.
    void advance() {
        {
            const std::lock_guard<std::mutex> g(lock);
            ++cursor;
            while (cursor < segs.size() && segs[cursor].skipped) ++cursor;
        }
        turn.notify_all();
    }
    // A submission is through: its waits the replay did not meet are passed over.
    void job_done(const ReplayJob& job) {
        {
            const std::lock_guard<std::mutex> g(lock);
            for (const ReplayJob::Point& w : job.waits) {
                if (!segs[w.seg].reached) segs[w.seg].skipped = true;
            }
        }
        advance();
    }
    void fail(const std::string& what) {
        {
            const std::lock_guard<std::mutex> g(lock);
            if (!failed) error = what;
            failed = true;
        }
        turn.notify_all();
    }
};

struct Output {
    std::string dir;
    long dump_targets_at = -1;  // the frame whose targets PS4RL_DUMP_TARGETS writes
    uint32_t repetition = 0;
    bool last_repetition = true;
    uint64_t frames_written = 0;
};

void replay_flip(Renderer& r, const Job& job, Output& out) {
    std::vector<uint32_t> rgba;
    char name[64];
    if (out.repetition == 0) {
        std::snprintf(name, sizeof name, "frame_%05llu.png", static_cast<unsigned long long>(job.frame));
    } else {
        std::snprintf(name, sizeof name, "frame_%05llu_r%u.png", static_cast<unsigned long long>(job.frame), out.repetition);
    }
    if (r.read_target(job.display, job.width, job.height, job.bgra, rgba)) {
        const std::string path = (std::filesystem::path(out.dir) / name).string();
        if (!write_png(path, rgba, job.width, job.height)) throw std::runtime_error("cannot write " + path);
        ++out.frames_written;
        std::fprintf(stderr, "[ps4] replay: frame %llu -> %s\n", static_cast<unsigned long long>(job.frame), path.c_str());
    } else {
        std::fprintf(stderr, "[ps4] replay: frame %llu: nothing drawn at the display buffer %s\n", static_cast<unsigned long long>(job.frame),
                     hex(job.display).c_str());
    }
    // PS4RL_DUMP_TARGETS=<dir> (without _BEFORE): every target at the frame PS4RL_DUMP_TARGETS_AT
    // names, when it is a captured one, else at the last.
    static const char* targets = std::getenv("PS4RL_DUMP_TARGETS");
    if (targets != nullptr && *targets != '\0' && std::getenv("PS4RL_DUMP_TARGETS_BEFORE") == nullptr && out.last_repetition &&
        static_cast<long>(job.frame) == out.dump_targets_at) {
        r.dump_targets(targets);
        std::fprintf(stderr, "[ps4] replay: frame %llu: targets written to %s\n", static_cast<unsigned long long>(job.frame), targets);
    }
}

void run_queue(Replay& rp, Renderer& r, std::size_t q, CommandProcessor& cp, Output& out) {
    const Queue& queue = rp.cap.queues[q];
    for (std::size_t j = 0; j < rp.cap.jobs.size(); ++j) {
        const Job& job = rp.cap.jobs[j];
        if (job.queue != q) continue;
        ReplayJob& rj = rp.jobs[j];
        try {
            rp.wait_for(rj.start);
        } catch (const std::exception&) {
            return;
        }
        t_ctx = Context{};
        t_ctx.replay = &rj;
        try {
            // Command memory as this submission's processor read it in the live run.
            for (const Buffer& b : job.indirect) {
                const uint64_t bytes = b.words.size() * uint64_t{4};
                if (!guest_readable(b.guest, bytes)) throw std::runtime_error("indirect buffer " + hex(b.guest) + " is not in the capture");
                std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(b.guest)), b.words.data(), static_cast<std::size_t>(bytes));
            }
            if (queue.graphics) {
                for (const auto& [ccb, dcb] : job.pairs) {
                    std::vector<uint32_t> words = dcb.words;  // (the constant engine may write into it)
                    const auto* guest = reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(dcb.guest));
                    cp.execute_pair(ccb.words.empty() ? nullptr : ccb.words.data(), ccb.words.size(), words.data(), words.size(),
                                    dcb.guest != 0 ? guest : nullptr);
                }
                r.flush();
                if (job.flip) replay_flip(r, job, out);
            } else {
                r.hold();
                try {
                    for (const auto& [unused, packets] : job.pairs) cp.execute(packets.words.data(), packets.words.size());
                } catch (...) {
                    r.release();
                    throw;
                }
                r.flush();
                r.release();
                if (queue.read_ptr != 0 && guest_readable(queue.read_ptr, 4)) {
                    *reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(queue.read_ptr)) = job.ring_offset;
                }
            }
        } catch (const std::exception& e) {
            t_ctx = Context{};
            rp.fail(std::string(e.what()) + " (submission " + std::to_string(j) + ")");
            return;
        }
        t_ctx = Context{};
        rp.job_done(rj);
    }
}

}  // namespace

WaitPoint wait_point() {
    if (t_ctx.live != nullptr) {
        t_ctx.current = t_ctx.waits++;
        return WaitPoint::Live;
    }
    if (t_ctx.replay == nullptr) return WaitPoint::Live;
    const uint32_t ordinal = t_ctx.waits++;
    for (const ReplayJob::Point& w : t_ctx.replay->waits) {
        if (w.ordinal == ordinal) {
            t_ctx.blocked = w.seg;
            return w.held ? WaitPoint::Blocked : WaitPoint::Turn;
        }
    }
    return WaitPoint::Met;
}

void wait_turn() {
    if (t_ctx.replay == nullptr) return;
    Replay& rp = *t_ctx.replay->replay;
    const std::size_t s = t_ctx.blocked;
    auto body = [&] {
        rp.advance();
        rp.wait_for(s);
    };
    if (Renderer* r = Renderer::existing(); r != nullptr) {
        r->waiting(body);
    } else {
        body();
    }
}

}  // namespace ps4::gnm::capture

// ---- The replay entry point (host ABI; ps4rl_replay calls it once memory is mapped) --------

namespace cap = ps4::gnm::capture;

extern "C" PS4_API int ps4_gnm_replay(const char* capture_dir, const char* output_dir) {
    using namespace ps4::gnm;
    try {
        if (capture_dir == nullptr || output_dir == nullptr) throw std::invalid_argument("no capture or output directory");
        const auto t0 = cap::clock::now();
        cap::Replay rp;
        rp.cap = cap::read_commands((std::filesystem::path(capture_dir) / cap::kCommandsFile).string());
        rp.build();
        std::filesystem::create_directories(output_dir);
        Renderer* r = Renderer::get();
        if (r == nullptr) throw std::runtime_error("no renderer (a Vulkan device is needed; PS4RL_HEADLESS / PS4RL_NO_RENDER unset)");
        std::fprintf(stderr, "[ps4] replay: frames %llu..%llu, %zu submissions on %zu queues, %zu turns\n",
                     static_cast<unsigned long long>(rp.cap.first_frame), static_cast<unsigned long long>(rp.cap.last_frame),
                     rp.cap.jobs.size(), rp.cap.queues.size(), rp.segs.size());
        cap::Output out;
        out.dir = output_dir;
        out.dump_targets_at = static_cast<long>(rp.cap.last_frame);
        if (const char* at = std::getenv("PS4RL_DUMP_TARGETS_AT")) {
            const long n = std::strtol(at, nullptr, 10);
            if (n >= static_cast<long>(rp.cap.first_frame) && n <= static_cast<long>(rp.cap.last_frame)) out.dump_targets_at = n;
        }
        // PS4RL_REPLAY_REPEAT=<n>: the captured frames n times in a row (guest memory as the
        // ones before left it): what needs a frame to arm, such as PS4RL_SHADER_EXPORT.
        uint32_t repeat = 1;
        if (const char* v = std::getenv("PS4RL_REPLAY_REPEAT")) repeat = static_cast<uint32_t>(std::max(1L, std::strtol(v, nullptr, 10)));
        r->set_frame_number(static_cast<long>(rp.cap.first_frame));
        std::fprintf(stderr, "[ps4] replay: ready in %.2f s\n", cap::seconds_since(t0));
        for (uint32_t k = 0; k < repeat; ++k) {
            const auto t1 = cap::clock::now();
            out.repetition = k;
            out.last_repetition = k + 1 == repeat;
            rp.reset();
            if (!rp.cap.gds.empty()) std::memcpy(gds(), rp.cap.gds.data(), std::min<std::size_t>(rp.cap.gds.size(), pm4::kGdsBytes));
            std::vector<std::unique_ptr<CommandProcessor>> cps;
            std::vector<std::unique_ptr<std::atomic<bool>>> stops;
            for (const cap::Queue& q : rp.cap.queues) {
                stops.push_back(std::make_unique<std::atomic<bool>>(false));
                const std::string name = q.graphics ? std::string("graphics") : "compute " + std::to_string(q.pipe) + "." + std::to_string(q.queue);
                cps.push_back(std::make_unique<CommandProcessor>(name, stops.back().get(),
                                                                 q.graphics ? pm4::kInterruptGfxEop : pm4::kInterruptCompute0 + q.pipe));
                cps.back()->restore_state(q.state);
            }
            std::vector<std::thread> threads;
            for (std::size_t q = 0; q < cps.size(); ++q) {
                threads.emplace_back([&, q] { cap::run_queue(rp, *r, q, *cps[q], out); });
            }
            for (std::thread& t : threads) t.join();
            if (rp.failed) throw std::runtime_error(rp.error);
            r->drain();
            std::fprintf(stderr, "[ps4] replay: frames %llu..%llu replayed in %.2f s%s\n", static_cast<unsigned long long>(rp.cap.first_frame),
                         static_cast<unsigned long long>(rp.cap.last_frame), cap::seconds_since(t1),
                         repeat > 1 ? (" (repetition " + std::to_string(k + 1) + ")").c_str() : "");
            // PS4RL_GPU_PROFILE=1: GPU time per program over the replayed frames, longest first.
            const auto profile = r->take_profile(SIZE_MAX);
            double total_ms = 0;
            for (const ProgramTime& p : profile) total_ms += p.ms;
            if (!profile.empty()) std::fprintf(stderr, "[ps4] replay: GPU time %.1f ms (timed draws and dispatches)\n", total_ms);
            for (std::size_t n = 0; n < profile.size() && n < 25; ++n) {
                const ProgramTime& p = profile[n];
                if (p.ps == kComputeMark) {
                    std::fprintf(stderr, "[ps4] replay:   %7.2f ms in %5llu dispatches: cs_%016llx\n", p.ms, static_cast<unsigned long long>(p.draws),
                                 static_cast<unsigned long long>(p.vs));
                } else {
                    std::fprintf(stderr, "[ps4] replay:   %7.2f ms in %5llu draws: vs_%016llx ps_%016llx\n", p.ms, static_cast<unsigned long long>(p.draws),
                                 static_cast<unsigned long long>(p.vs), static_cast<unsigned long long>(p.ps));
                }
            }
        }
        if (out.frames_written == 0) throw std::runtime_error("no frame was drawn at a display buffer");
        std::fflush(stderr);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[ps4] replay: FAILED: %s\n", e.what());
        std::fflush(stderr);
        return 1;
    }
}
