// GPU back end: PM4 command processor and queue threads (see gpu.hpp).

#include "gpu.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "pm4.hpp"
#include "capture.hpp"
#include "draw_shaders.hpp"
#include "profiler.hpp"
#include "renderer.hpp"
#include "shaders.hpp"
#include "ps4/common.hpp"

#include <cstdlib>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace ps4::gnm {
namespace {

std::atomic<bool> g_errors_fatal{true};
std::mutex g_interrupt_lock;
std::map<int, InterruptListener> g_listeners;
std::map<uint32_t, uint64_t> g_interrupts;
int g_next_listener = 1;
std::mutex g_gds_lock;
// Page-aligned host memory of its own, so the renderer can import it: shaders and the command
// processor then use the same counters.
uint8_t* new_gds() {
#if defined(_WIN32)
    void* p = VirtualAlloc(nullptr, pm4::kGdsBytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    void* p = std::aligned_alloc(4096, pm4::kGdsBytes);
    if (p != nullptr) std::memset(p, 0, pm4::kGdsBytes);
#endif
    if (p == nullptr) throw std::runtime_error("cannot allocate the GDS");
    return static_cast<uint8_t*>(p);
}
uint8_t* const g_gds = new_gds();

// Commands that read or write memory on the CPU (labels, DMA, waits) happen after the GPU work
// recorded before them: zero-copy buffers are shared with the renderer.
void sync_renderer(const char* why) {
    if (Renderer* r = Renderer::existing()) r->sync(why);
}

std::string hex(uint64_t v) {
    char buf[24];
    std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
    return buf;
}

constexpr int kMaxIndirectDepth = 8;
constexpr std::size_t kRegisterCount = 0x10000;

}  // namespace

void set_errors_fatal(bool fatal) { g_errors_fatal = fatal; }

uint64_t gpu_clock(uint64_t hz) {
    // Counted from the host clock's epoch (boot), as GPU counters count from power-on.
    const auto ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const auto n = static_cast<uint64_t>(ns);
    return n / 1000000000u * hz + n % 1000000000u * hz / 1000000000u;  // no overflow for hz < 9 GHz
}
uint8_t* gds() { return g_gds; }

int add_interrupt_listener(InterruptListener listener) {
    const std::lock_guard<std::mutex> guard(g_interrupt_lock);
    const int id = g_next_listener++;
    g_listeners.emplace(id, std::move(listener));
    return id;
}

void remove_interrupt_listener(int id) {
    const std::lock_guard<std::mutex> guard(g_interrupt_lock);
    g_listeners.erase(id);
}

void raise_interrupt(uint32_t source) {
    std::vector<InterruptListener> listeners;
    {
        const std::lock_guard<std::mutex> guard(g_interrupt_lock);
        ++g_interrupts[source];
        for (const auto& [id, l] : g_listeners) listeners.push_back(l);
    }
    for (const auto& l : listeners) l(source);
}

uint64_t interrupts_raised(uint32_t source) {
    const std::lock_guard<std::mutex> guard(g_interrupt_lock);
    const auto it = g_interrupts.find(source);
    return it == g_interrupts.end() ? 0 : it->second;
}
bool errors_fatal() { return g_errors_fatal; }

// ---- CommandProcessor --------------------------------------------------------

CommandProcessor::CommandProcessor(std::string name, const std::atomic<bool>* stop, uint32_t interrupt_source)
    : name_(std::move(name)), stop_(stop), interrupt_source_(interrupt_source), regs_(kRegisterCount, 0) {}

void CommandProcessor::fail(const std::string& what) const {
    throw std::runtime_error("GPU " + name_ + ": " + what + " (PM4 opcode " + hex(current_op_) + ")");
}

void CommandProcessor::execute(const uint32_t* dwords, std::size_t count) { execute_at_depth(dwords, count, 0); }

capture::ProcessorState CommandProcessor::save_state() const {
    capture::ProcessorState s;
    s.regs = regs_;
    s.ce_ram = ce_ram_;
    s.occlusion_count = occlusion_count_;
    s.pipeline_stat_count = pipeline_stat_count_;
    s.indirect_args = indirect_args_;
    s.index_base = index_base_;
    s.draws = draws_skipped_;
    s.dispatches = dispatches_skipped_;
    s.index_type = index_type_;
    s.instances = instances_;
    s.index_count = index_count_;
    return s;
}

void CommandProcessor::restore_state(const capture::ProcessorState& s) {
    if (s.regs.size() != kRegisterCount) throw std::runtime_error("GPU " + name_ + ": a saved register file of " + std::to_string(s.regs.size()) + " registers");
    if (!s.ce_ram.empty() && s.ce_ram.size() != pm4::kCeRamBytes / 4) throw std::runtime_error("GPU " + name_ + ": a saved CE RAM of the wrong size");
    regs_ = s.regs;
    ce_ram_ = s.ce_ram;
    occlusion_count_ = s.occlusion_count;
    pipeline_stat_count_ = s.pipeline_stat_count;
    indirect_args_ = s.indirect_args;
    index_base_ = s.index_base;
    draws_skipped_ = s.draws;
    dispatches_skipped_ = s.dispatches;
    index_type_ = s.index_type;
    instances_ = s.instances;
    index_count_ = s.index_count;
}

void CommandProcessor::execute_pair(const uint32_t* ccb, std::size_t ccb_count, const uint32_t* dcb, std::size_t dcb_count,
                                    const uint32_t* dcb_guest) {
    // (The copy is this driver's own vector: the CE may patch it.)
    de_guest_ = dcb_guest != nullptr && dcb_guest != dcb && !scout_ ? static_cast<uint64_t>(reinterpret_cast<uintptr_t>(dcb_guest)) : 0;
    de_copy_ = de_guest_ != 0 ? const_cast<uint32_t*>(dcb) : nullptr;
    de_count_ = dcb_count;
    if (ccb == nullptr || ccb_count == 0 || scout_) {  // (a scout follows the draw engine's registers only)
        try {
            execute(dcb, dcb_count);
        } catch (...) {
            de_copy_ = nullptr;
            throw;
        }
        de_copy_ = nullptr;
        return;
    }
    if (ce_ram_.empty()) ce_ram_.assign(pm4::kCeRamBytes / 4, 0);
    // Each submission pairs its own CE and DE work: the counters start level.
    ce_counter_ = de_counter_ = 0;
    ce_dwords_ = ccb;
    ce_count_ = ccb_count;
    ce_pos_ = 0;
    try {
        execute_at_depth(dcb, dcb_count, 0);
        run_ce(true);
    } catch (...) {
        ce_dwords_ = nullptr;
        de_copy_ = nullptr;
        throw;
    }
    ce_dwords_ = nullptr;
    de_copy_ = nullptr;
}

void CommandProcessor::run_ce(bool to_end) {
    while (ce_dwords_ != nullptr && ce_pos_ < ce_count_) {
        const uint32_t header = ce_dwords_[ce_pos_];
        if (pm4::type(header) == 2) {
            ++ce_pos_;
            continue;
        }
        if (pm4::type(header) != 3) {
            current_op_ = 0;
            fail("constant engine: type-" + std::to_string(pm4::type(header)) + " packet " + hex(header) + " at dword " +
                 std::to_string(ce_pos_) + " is not modelled" + where(ce_dwords_, ce_count_, ce_pos_, 0));
        }
        const uint32_t n = pm4::body_dwords(header);
        if (ce_pos_ + 1 + n > ce_count_) fail("constant engine: packet at dword " + std::to_string(ce_pos_) + " runs past the end of its buffer");
        const uint32_t op = pm4::opcode(header);
        const uint32_t* body = ce_dwords_ + ce_pos_ + 1;
        if (op == pm4::kWaitOnDeCounterDiff && !to_end) {
            if (n < 1) fail("WAIT_ON_DE_COUNTER_DIFF without a difference");
            if (ce_counter_ - de_counter_ >= body[0]) return;  // (the draw engine goes on; this packet runs later)
        }
        ce_pos_ += 1 + n;
        current_op_ = op;
        ce_packet(op, body, n);
    }
}

// CE RAM byte offset and dword count of a LOAD / WRITE / DUMP, checked against its size.
static uint32_t ce_range(uint32_t offset_bytes, uint32_t dwords, const char* what) {
    if (offset_bytes % 4 != 0 || offset_bytes + uint64_t{dwords} * 4 > pm4::kCeRamBytes) {
        throw std::runtime_error(std::string(what) + ": CE RAM range " + std::to_string(offset_bytes) + " + " + std::to_string(dwords) +
                                 " dwords is outside its " + std::to_string(pm4::kCeRamBytes) + " bytes");
    }
    return offset_bytes / 4;
}

void CommandProcessor::ce_packet(uint32_t op, const uint32_t* body, uint32_t n) {
    switch (op) {
        case pm4::kNop:
        case pm4::kWaitOnDeCounterDiff: return;  // (to the end: the draw engine is done)
        case pm4::kIncrementCeCounter: ++ce_counter_; return;
        case pm4::kWriteConstRam: {
            if (n < 1) fail("WRITE_CONST_RAM without an offset");
            const uint32_t at = ce_range(body[0] & 0xFFFFu, n - 1, "WRITE_CONST_RAM");
            std::copy(body + 1, body + n, ce_ram_.begin() + at);
            return;
        }
        case pm4::kLoadConstRam: {
            if (n < 4) fail("LOAD_CONST_RAM with " + std::to_string(n) + " body dwords");
            const uint64_t address = (static_cast<uint64_t>(body[1] & 0xFFFFu) << 32) | (body[0] & ~3u);
            const uint32_t dwords = body[2] & 0x7FFFu;
            const uint32_t at = ce_range(body[3] & 0xFFFFu, dwords, "LOAD_CONST_RAM");
            if (dwords == 0) return;
            sync_renderer("LOAD_CONST_RAM");  // (after the GPU work before it that writes there)
            const auto* from = gpu_pointer<const uint32_t>(address);
            std::copy(from, from + dwords, ce_ram_.begin() + at);
            return;
        }
        case pm4::kDumpConstRam: {
            if (n < 4) fail("DUMP_CONST_RAM with " + std::to_string(n) + " body dwords");
            const uint32_t dwords = body[1] & 0x7FFFu;
            const uint32_t at = ce_range(body[0] & 0xFFFFu, dwords, "DUMP_CONST_RAM");
            const uint64_t address = (static_cast<uint64_t>(body[3] & 0xFFFFu) << 32) | (body[2] & ~3u);
            if (dwords == 0) return;
            // Into guest memory now, in command order: what the CE dumps are the descriptor
            // tables and constants of the draws that follow, which the renderer reads when it
            // records them (a write on the GPU timeline would land after those reads - they saw
            // stale tables: all-ones descriptors, null pointers). The CE / DE counters keep the
            // title from overwriting a slot before the draws reading it were recorded.
            auto* out = gpu_pointer<uint32_t>(address);
            std::copy(ce_ram_.begin() + at, ce_ram_.begin() + at + dwords, out);
            // Into the draw command buffer being run: its copy gets the words too.
            if (de_copy_ != nullptr) {
                const uint64_t end = address + uint64_t{dwords} * 4, de_end = de_guest_ + uint64_t{de_count_} * 4;
                const uint64_t lo = std::max(address, de_guest_), hi = std::min(end, de_end);
                if (lo < hi) {
                    static bool said = false;
                    if (!said) {
                        said = true;
                        std::fprintf(stderr, "[ps4] constant engine: DUMP_CONST_RAM into the draw command buffer being run (dword %llu, %llu dwords)\n",
                                     static_cast<unsigned long long>((lo - de_guest_) / 4), static_cast<unsigned long long>((hi - lo) / 4));
                    }
                    std::copy(ce_ram_.begin() + at + (lo - address) / 4, ce_ram_.begin() + at + (hi - address) / 4, de_copy_ + (lo - de_guest_) / 4);
                }
            }
            return;
        }
        default:
            fail("constant engine: packet is not modelled yet (PM4 opcode " + hex(op) + ")");
    }
}

// For a malformed packet: which buffer (address, dwords, submitted or an indirect buffer), the
// packet headers before it and the dwords around it - enough to tell a buffer still being
// written (zeros, a half packet) from a miscounted size.
std::string CommandProcessor::where(const uint32_t* dwords, std::size_t count, std::size_t at, int depth) {
    char text[96];
    std::snprintf(text, sizeof text, "; buffer 0x%llx of %zu dwords (%s)", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(dwords)),
                  count, depth == 0 ? "submitted" : "indirect");
    std::string s = text;
    s += "; packets before:";
    std::vector<std::size_t> starts;
    for (std::size_t i = 0; i < at && i < count;) {
        starts.push_back(i);
        const uint32_t h = dwords[i];
        i += pm4::type(h) == 3 ? 1 + pm4::body_dwords(h) : 1;
    }
    for (std::size_t k = starts.size() > 6 ? starts.size() - 6 : 0; k < starts.size(); ++k) {
        std::snprintf(text, sizeof text, " @%zu %s", starts[k], hex(dwords[starts[k]]).c_str());
        s += text;
    }
    s += "; dwords from there:";
    const std::size_t first = starts.size() > 6 ? starts[starts.size() - 6] : 0;
    for (std::size_t i = std::max(first, at > 24 ? at - 24 : std::size_t{0}); i < count && i < at + 4; ++i) s += " " + hex(dwords[i]);
    // What lies in memory just past the end: the rest of a packet the size cut short, or not.
    const auto after = reinterpret_cast<uintptr_t>(dwords + count);
    if (guest_readable(after, 16)) {
        s += "; past the end:";
        for (std::size_t i = 0; i < 4; ++i) s += " " + hex(dwords[count + i]);
    }
    return s;
}

void CommandProcessor::execute_at_depth(const uint32_t* dwords, std::size_t count, int depth) {
    std::size_t i = 0;
    while (i < count) {
        const uint32_t header = dwords[i];
        switch (pm4::type(header)) {
            case 2:  // filler
                ++i;
                continue;
            case 3: break;
            default:
                current_op_ = 0;
                fail("type-" + std::to_string(pm4::type(header)) + " packet " + hex(header) + " at dword " +
                     std::to_string(i) + " is not modelled" + where(dwords, count, i, depth));
        }
        const uint32_t n = pm4::body_dwords(header);
        if (i + 1 + n > count) {
            current_op_ = pm4::opcode(header);
            fail("packet at dword " + std::to_string(i) + " runs past the end of its buffer (" + std::to_string(n) +
                 " body dwords, " + std::to_string(count - i - 1) + " left)" + where(dwords, count, i, depth));
        }
        current_op_ = pm4::opcode(header);
        cur_dwords_ = dwords;
        cur_pos_ = i;
        cur_depth_ = depth;
        packet(current_op_, dwords + i + 1, n, depth);
        i += 1 + n;
    }
}

void CommandProcessor::set_regs(uint32_t base, const uint32_t* body, uint32_t n, const char* what) {
    if (n < 2) fail(std::string(what) + " without a value");
    const uint32_t first = base + (body[0] & 0xFFFFu);
    if (first + (n - 1) > regs_.size()) fail(std::string(what) + " past the register file");
    std::memcpy(&regs_[first], body + 1, (n - 1) * sizeof(uint32_t));
    // PS4RL_TRACE_REGS=<first hex>-<last hex>[:<from draw>]: each write touching those
    // registers, with the values and the draw count (the first 400), to find who sets what.
    static const auto traced = [] {
        struct R {
            uint32_t lo = 1, hi = 0;
            uint64_t from = 0;
        } r;
        if (const char* v = std::getenv("PS4RL_TRACE_REGS")) {
            unsigned long long f = 0;
            std::sscanf(v, "%x-%x:%llu", &r.lo, &r.hi, &f);
            r.from = f;
        }
        return r;
    }();
    note_reg_write(what, first, body + 1, n - 1);
    static int traced_count = 0;
    if (traced.lo <= traced.hi && first <= traced.hi && first + n - 2 >= traced.lo && draws_skipped_ >= traced.from && traced_count < 400 && !scout_) {
        ++traced_count;
        std::string values;
        for (uint32_t k = 0; k + 1 < n && k < 16; ++k) {
            char t[16];
            std::snprintf(t, sizeof t, " %x", body[1 + k]);
            values += t;
        }
        std::fprintf(stderr, "[ps4] %s regs: %s 0x%x..0x%x =%s (draw %llu)\n", name_.c_str(), what, first, first + n - 2, values.c_str(),
                     static_cast<unsigned long long>(draws_skipped_));
    }
}

namespace {
bool trace_null_user_data() {
    static const bool on = [] {
        const char* v = std::getenv("PS4RL_TRACE_NULL_UD");
        return v != nullptr && *v != '\0' && *v != '0';
    }();
    return on;
}
}  // namespace

void CommandProcessor::note_reg_write(const char* what, uint32_t first, const uint32_t* values, uint32_t count) {
    if (!trace_null_user_data() || scout_) return;
    const uint32_t last = first + count - 1;
    const bool vs = first <= 0x2C5Bu && last >= 0x2C48u, stages = first <= pm4::kVgtShaderStagesEn && last >= pm4::kVgtShaderStagesEn;
    if (!vs && !stages) return;
    std::string line = std::string(what) + " 0x";
    char t[24];
    std::snprintf(t, sizeof t, "%x =", first);
    line += t;
    for (uint32_t k = 0; k < count && k < 8; ++k) {
        std::snprintf(t, sizeof t, " %x", values[k]);
        line += t;
    }
    std::snprintf(t, sizeof t, " (draw %llu)", static_cast<unsigned long long>(draws_skipped_));
    line += t;
    if (reg_history_.size() < 48) {
        reg_history_.push_back(line);
    } else {
        reg_history_[reg_history_next_] = line;
        reg_history_next_ = (reg_history_next_ + 1) % reg_history_.size();
    }
}

void CommandProcessor::check_null_user_data() {
    static int shown = 0;
    if (!trace_null_user_data() || scout_ || shown >= 3) return;
    if (regs_[0x2C4C] == 0 || regs_[0x2C4E] != 0 || regs_[0x2C4F] != 0) return;
    ++shown;
    std::fprintf(stderr, "[ps4] NULL_UD: draw %llu: VS 0x%x%08x, user data s0 0x%x, s2:3 null; the last writes before it:\n",
                 static_cast<unsigned long long>(draws_skipped_), regs_[pm4::kSpiShaderPgmLoVs + 1], regs_[pm4::kSpiShaderPgmLoVs], regs_[0x2C4C]);
    for (std::size_t k = 0; k < reg_history_.size(); ++k) {
        std::fprintf(stderr, "[ps4]   %s\n", reg_history_[(reg_history_next_ + k) % reg_history_.size()].c_str());
    }
    // The packets before the draw, as the processor read them.
    if (cur_dwords_ != nullptr) {
        std::string text;
        const std::size_t from = cur_pos_ > 96 ? cur_pos_ - 96 : 0;
        for (std::size_t k = from; k <= cur_pos_ + 8; ++k) {
            char t[24];
            std::snprintf(t, sizeof t, "%s%zu:%x", (k - from) % 8 == 0 ? "\n[ps4]   " : " ", k, cur_dwords_[k]);
            text += t;
        }
        std::fprintf(stderr, "[ps4]   in buffer 0x%llx (depth %d) at dword %zu:%s\n",
                     static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(cur_dwords_)), cur_depth_, cur_pos_, text.c_str());
        // The SET_SH_REG that wrote s[2:3] as 0: what its words hold in guest memory once the
        // GPU is through (non-zero: something fills them after the title submits).
        for (std::size_t k = cur_pos_; k-- > from;) {
            if (cur_dwords_[k] != 0xC0027600u || cur_dwords_[k + 1] != 0x4Eu) continue;
            const uint64_t guest = cur_depth_ == 0 && de_guest_ != 0 && cur_dwords_ == de_copy_
                                       ? de_guest_ + 4 * (k + 2)
                                       : static_cast<uint64_t>(reinterpret_cast<uintptr_t>(cur_dwords_ + k + 2));
            if (Renderer* r = Renderer::existing()) {
                r->after_gpu([guest] {
                    const auto* w = reinterpret_cast<const volatile uint32_t*>(static_cast<uintptr_t>(guest));
                    std::fprintf(stderr, "[ps4] NULL_UD: s[2:3] words at 0x%llx after the GPU: %x %x\n",
                                 static_cast<unsigned long long>(guest), w[0], w[1]);
                });
            }
            break;
        }
    }
}

void CommandProcessor::wait_reg_mem(const uint32_t* body, uint32_t n) {
    if (n < 6) fail("WAIT_REG_MEM with " + std::to_string(n) + " body dwords");
    const uint32_t control = body[0];
    if ((control & 0x10u) == 0) fail("WAIT_REG_MEM on a register is not modelled yet");
    const uint64_t address = (static_cast<uint64_t>(body[2] & 0xFFFFu) << 32) | (body[1] & ~3u);
    const uint32_t reference = body[3];
    const uint32_t mask = body[4];
    const auto func = static_cast<pm4::Compare>(control & 7u);
    const auto* word = gpu_pointer<const volatile uint32_t>(address);
    auto met = [&](uint32_t value) {
        const uint32_t v = value & mask;
        switch (func) {
            case pm4::Compare::Always: return true;
            case pm4::Compare::Less: return v < reference;
            case pm4::Compare::LessEqual: return v <= reference;
            case pm4::Compare::Equal: return v == reference;
            case pm4::Compare::NotEqual: return v != reference;
            case pm4::Compare::GreaterEqual: return v >= reference;
            case pm4::Compare::Greater: return v > reference;
        }
        fail("WAIT_REG_MEM compare function 7 is reserved");
    };
    auto done = [&] { return met(*word); };
    // A frame replay (capture.cpp) does not look at memory: its queues take turns as the live
    // run's did, and a wait that held its queue there holds it until the schedule says.
    switch (capture::wait_point()) {
        case capture::WaitPoint::Live: break;
        case capture::WaitPoint::Met: return;
        case capture::WaitPoint::Blocked:
            sync_renderer("WAIT_REG_MEM");  // (as the live run did once it found the wait unmet)
            capture::wait_turn();
            return;
        case capture::WaitPoint::Turn:
            capture::wait_turn();
            return;
    }
    // Met already: go on, as the GPU's command processor does (it waits for memory, not for
    // earlier work). Otherwise the value may come from GPU work recorded before (a label
    // written on the GPU), so that runs first.
    if (done()) {
        capture::waited(false);
        return;
    }
    // A label the GPU will write before anything recorded from here on (end-of-pipe, EOS,
    // WRITE_DATA on the GPU timeline): met for the work that follows.
    if (Renderer* r = Renderer::existing(); r != nullptr) {
        uint32_t pending = 0;
        if (r->pending_write(address, &pending) && met(pending)) {
            capture::waited(false);
            return;
        }
    }
    sync_renderer("WAIT_REG_MEM");
    const auto start = std::chrono::steady_clock::now();
    bool warned = false;
    // The value comes from another queue or the title: this queue's hold on the renderer is
    // given up while it waits.
    auto sleep = [] { std::this_thread::sleep_for(std::chrono::microseconds(50)); };
    while (!done()) {
        if (stop_ != nullptr && *stop_) fail("queue stopped during WAIT_REG_MEM on " + hex(address));
        if (!warned && std::chrono::steady_clock::now() - start > std::chrono::seconds(5)) {
            std::fprintf(stderr, "[ps4] GPU %s: still waiting on %s (reference %s, mask %s) after 5 s\n",
                         name_.c_str(), hex(address).c_str(), hex(reference).c_str(), hex(mask).c_str());
            warned = true;
        }
        if (Renderer* r = Renderer::existing(); r != nullptr) {
            r->waiting(sleep);
        } else {
            sleep();
        }
    }
    capture::waited(true);  // (a capture records when the queue went on)
}

void CommandProcessor::end_of_pipe(uint32_t data_sel, uint32_t int_sel, uint64_t address, uint32_t lo, uint32_t hi) {
    // The value is written once the work recorded before the packet is done. Counters are read
    // when the packet is processed.
    uint64_t value = 0;
    uint32_t dwords = 0;
    switch (data_sel) {
        case pm4::kDataSelNone: break;
        case pm4::kDataSelLow32: value = lo, dwords = 1; break;
        case pm4::kDataSel64: value = (static_cast<uint64_t>(hi) << 32) | lo, dwords = 2; break;
        case pm4::kDataSelGpuCounter: value = gpu_clock(pm4::kGpuCounterHz), dwords = 2; break;
        case pm4::kDataSelSystemCounter: value = gpu_clock(pm4::kSystemCounterHz), dwords = 2; break;
        default: fail("end-of-pipe data select " + std::to_string(data_sel) + " is not modelled yet");
    }
    if (int_sel == pm4::kIntSelNone && dwords == 0) return;  // nothing written and nothing raised
    if (Renderer* r = Renderer::existing(); r != nullptr) {
        // The label is written by the GPU after that work and the interrupt raised once the GPU
        // finished it (the renderer's completion thread), so nothing waits for it here.
        const uint32_t words[2] = {static_cast<uint32_t>(value), static_cast<uint32_t>(value >> 32)};
        if (dwords == 0 || r->write_after(address, words, dwords)) {
            if (int_sel != pm4::kIntSelNone) {
                const uint32_t source = interrupt_source_;
                r->after_gpu([source] { raise_interrupt(source); });
            }
            return;
        }
    }
    // Memory that is not imported (or no renderer): wait for the work, then write and raise.
    sync_renderer("end of pipe");
    if (dwords == 1) *gpu_pointer<volatile uint32_t>(address) = static_cast<uint32_t>(value);
    if (dwords == 2) *gpu_pointer<volatile uint64_t>(address) = value;
    if (int_sel != pm4::kIntSelNone) raise_interrupt(interrupt_source_);  // after the data write
}

void CommandProcessor::driver_command(uint32_t command) {
    // Register defaults are zero until the rendering stage gives registers meaning (docs/gpu.md).
    auto clear = [&](uint32_t begin, uint32_t end) { std::fill(regs_.begin() + begin, regs_.begin() + end, 0u); };
    switch (static_cast<pm4::DriverCommand>(command)) {
        case pm4::DriverCommand::ResetComputeState: clear(pm4::kComputeShRegBegin, pm4::kComputeShRegEnd); return;
        case pm4::DriverCommand::ResetGraphicsState:
            clear(pm4::kGraphicsShRegBegin, pm4::kGraphicsShRegEnd);
            clear(pm4::kContextRegBegin, pm4::kContextRegEnd);
            return;
        case pm4::DriverCommand::ResetContextState: clear(pm4::kContextRegBegin, pm4::kContextRegEnd); return;
    }
    fail("unknown driver command " + std::to_string(command));
}

void CommandProcessor::dma_data(const uint32_t* body, uint32_t n) {
    if (n < 6) fail("DMA_DATA with " + std::to_string(n) + " body dwords");
    auto fail = [&](const std::string& what) {
        std::string dump = what + "; body:";
        for (uint32_t k = 0; k < n; ++k) dump += " " + hex(body[k]);
        this->fail(dump);
    };
    const uint32_t control = body[0], command = body[5];
    const uint32_t src_sel = (control >> 29) & 3u, dst_sel = (control >> 20) & 3u;
    const uint32_t bytes = command & 0x1FFFFFu;
    const uint64_t dst_reg = (static_cast<uint64_t>(body[4]) << 32) | body[3];
    if ((command & (1u << 27)) != 0 && (command & (1u << 26)) == 0 && dst_reg == pm4::kCpDmaReadTagsByte &&
        (src_sel == pm4::kDmaSrcAddress || src_sel == pm4::kDmaSrcAddressL2)) {
        return;  // prefetch into L2: memory is coherent here, so there is nothing to do
    }
    if ((command & ((1u << 26) | (1u << 27))) != 0) fail("DMA_DATA to or from registers is not modelled yet");
    if ((command & (1u << 29)) != 0) fail("DMA_DATA without destination increment is not modelled yet");
    if ((command & (1u << 28)) != 0 && src_sel != pm4::kDmaSrcData) {
        fail("DMA_DATA without source increment is not modelled yet");
    }
    const uint64_t src = (static_cast<uint64_t>(body[2]) << 32) | body[1];
    const uint64_t dst = (static_cast<uint64_t>(body[4]) << 32) | body[3];
    // On the GPU after the work recorded before, when both ends are imported memory (the GDS is).
    if (Renderer* r = Renderer::existing(); r != nullptr && bytes != 0) {
        auto host = [&](bool gds_end, uint64_t a, uint64_t* out_address) {
            if (!gds_end) {
                *out_address = a;
                return true;
            }
            if (a > pm4::kGdsBytes || bytes > pm4::kGdsBytes - a) return false;  // the CPU path says so
            *out_address = reinterpret_cast<uintptr_t>(g_gds + a);
            return true;
        };
        const bool dst_known = dst_sel == pm4::kDmaDstAddress || dst_sel == pm4::kDmaDstAddressL2 || dst_sel == pm4::kDmaDstGds;
        uint64_t to = 0, from = 0;
        if (dst_known && host(dst_sel == pm4::kDmaDstGds, dst, &to)) {
            if (src_sel == pm4::kDmaSrcData) {
                if (bytes % 4 == 0 && r->fill_after(to, body[1], bytes)) return;
            } else if (host(src_sel == pm4::kDmaSrcGds, src, &from) && r->copy_after(to, from, bytes)) {
                return;
            }
        }
    }
    sync_renderer("DMA_DATA");  // (after prefetches, which touch no memory)
    uint8_t* out = nullptr;
    std::unique_lock<std::mutex> gds_guard(g_gds_lock, std::defer_lock);
    auto gds_range = [&](uint64_t offset, const char* what) {
        if (offset > pm4::kGdsBytes || bytes > pm4::kGdsBytes - offset) {
            fail(std::string("DMA_DATA ") + what + " GDS range " + hex(offset) + "+" + hex(bytes) + " is outside GDS");
        }
        if (!gds_guard.owns_lock()) gds_guard.lock();
        return g_gds + offset;
    };
    switch (dst_sel) {
        case pm4::kDmaDstAddress:
        case pm4::kDmaDstAddressL2: out = gpu_pointer<uint8_t>(dst); break;
        case pm4::kDmaDstGds: out = gds_range(dst, "destination"); break;
        default: fail("DMA_DATA destination select " + std::to_string(dst_sel) + " is not modelled yet");
    }
    switch (src_sel) {
        case pm4::kDmaSrcData:
            for (uint32_t k = 0; k + 4 <= bytes; k += 4) std::memcpy(out + k, &body[1], 4);
            if (bytes % 4 != 0) fail("DMA_DATA fill of " + std::to_string(bytes) + " bytes (not whole dwords)");
            return;
        case pm4::kDmaSrcAddress:
        case pm4::kDmaSrcAddressL2: std::memmove(out, gpu_pointer<const uint8_t>(src), bytes); return;
        case pm4::kDmaSrcGds: std::memmove(out, gds_range(src, "source"), bytes); return;
    }
}

void CommandProcessor::count_draw(const DrawCall* call) {
    check_null_user_data();
    // The programs this draw would run (stage G3 translates them).
    try {
        shader_at(ShaderStage::Vertex, shader_address(regs_[pm4::kSpiShaderPgmLoVs], regs_[pm4::kSpiShaderPgmLoVs + 1]));
        const uint64_t ps = shader_address(regs_[pm4::kSpiShaderPgmLoPs], regs_[pm4::kSpiShaderPgmLoPs + 1]);
        if (ps != 0) shader_at(ShaderStage::Pixel, ps);  // no pixel shader: depth-only draw
    } catch (const std::runtime_error& e) {
        fail(std::string("draw: ") + e.what());
    }
    // Translate the draw's shaders (stage G3) and, on the graphics queue, render it.
    Renderer* renderer = name_ == "graphics" && call != nullptr ? Renderer::get() : nullptr;
    PreparedDraw prepared;
    if (prepare_draw_shaders(regs_, renderer != nullptr ? &prepared : nullptr) && renderer != nullptr) {
        DrawCall c = *call;
        c.instances = instances_;
        renderer->draw(regs_, std::move(prepared), c);
    }
    ++draws_skipped_;
}

void CommandProcessor::count_dispatch(uint32_t x, uint32_t y, uint32_t z, uint64_t indirect) {
    if (scout_) {
        // The program this dispatch will run, translated now and its pipeline asked for.
        Renderer* renderer = Renderer::existing();
        const uint64_t address = shader_address(regs_[pm4::kComputePgmLo], regs_[pm4::kComputePgmLo + 1]);
        if (renderer == nullptr || !guest_readable(address, 64)) return;
        shader_at(ShaderStage::Compute, address);
        PreparedStage cs;
        if (prepare_dispatch_shader(regs_, &cs)) renderer->compile_ahead(cs);
        return;
    }
    try {
        shader_at(ShaderStage::Compute, shader_address(regs_[pm4::kComputePgmLo], regs_[pm4::kComputePgmLo + 1]));
    } catch (const std::runtime_error& e) {
        fail(std::string("dispatch: ") + e.what());
    }
    // Translate the compute shader and run it (any queue: they share the renderer).
    Renderer* renderer = Renderer::get();
    PreparedStage cs;
    const bool ok = prepare_dispatch_shader(regs_, renderer != nullptr ? &cs : nullptr);
    if (ok && renderer != nullptr) {
        renderer->dispatch(cs, x, y, z, indirect);
    }
    ++dispatches_skipped_;
}

void CommandProcessor::note_skipped(const char* kind, const std::string& first) {
    // Without a renderer (headless runs, tests, a machine with no Vulkan driver) draws and
    // dispatches are only counted. Said once per queue and kind, so a run's log shows the GPU
    // work that is being dropped; with a renderer nothing is said (it reports what it skips).
    if (!scout_ && Renderer::existing() != nullptr) return;
    if ((std::string(kind) == "draw" ? draws_skipped_ : dispatches_skipped_) == 0) {
        const bool draw = std::string(kind) == "draw";
        std::fprintf(stderr, "[ps4] GPU %s: %s are not rendered (no renderer in this run); first: %s\n", name_.c_str(),
                     draw ? "draws" : "dispatches", first.c_str());
    }
}

void CommandProcessor::packet(uint32_t op, const uint32_t* body, uint32_t n, int depth) {
    if (scout_) {
        // Only what the registers and the dispatches' programs depend on.
        switch (op) {
            case pm4::kNop:
            case pm4::kIndirectBuffer:
            case pm4::kWriteData:
            case pm4::kClearState:
            case pm4::kSetBase:
            case pm4::kDispatchIndirect:
            case pm4::kDispatchDirect:
            case pm4::kSetConfigReg:
            case pm4::kSetContextReg:
            case pm4::kSetShReg:
            case pm4::kSetUconfigReg: break;
            default: return;
        }
    }
    switch (op) {
        case pm4::kNop:
            if (n >= 2 && body[0] == pm4::kDriverTag) driver_command(body[1]);
            return;  // other NOPs (title markers, padding) have no effect
        case pm4::kIndirectBuffer: {
            if (n < 3) fail("INDIRECT_BUFFER with " + std::to_string(n) + " body dwords");
            if (depth >= kMaxIndirectDepth) fail("indirect buffers nested deeper than " + std::to_string(kMaxIndirectDepth));
            const uint64_t address = (static_cast<uint64_t>(body[1] & 0xFFFFu) << 32) | (body[0] & ~3u);
            const uint32_t size = body[2] & 0xFFFFFu;
            if (scout_ && !guest_readable(address, uint64_t{size} * 4)) return;  // (not what the queue will run)
            if (!scout_) capture::indirect(address, gpu_pointer<const uint32_t>(address), size);
            execute_at_depth(gpu_pointer<const uint32_t>(address), size, depth + 1);
            current_op_ = op;
            return;
        }
        case pm4::kWriteData: {
            if (n < 4) fail("WRITE_DATA with " + std::to_string(n) + " body dwords");
            const uint32_t dst = (body[0] >> 8) & 0xFu;
            const bool one_address = (body[0] & (1u << 16)) != 0;
            const uint32_t values = n - 3;
            if (dst == pm4::kWriteDstRegister) {
                const uint32_t reg = body[1] & 0xFFFFu;
                if (reg + (one_address ? 1 : values) > regs_.size()) fail("WRITE_DATA past the register file");
                for (uint32_t k = 0; k < values; ++k) regs_[reg + (one_address ? 0 : k)] = body[3 + k];
                return;
            }
            if (scout_) return;
            if (dst != pm4::kWriteDstMemorySync && dst != pm4::kWriteDstTcL2 && dst != pm4::kWriteDstMemoryAsync) {
                fail("WRITE_DATA destination " + std::to_string(dst) + " is not modelled yet");
            }
            const uint64_t address = (static_cast<uint64_t>(body[2]) << 32) | (body[1] & ~3u);
            // In order after the work recorded before (on the GPU when the memory is imported;
            // to one address, only the last value stays).
            if (Renderer* r = Renderer::existing();
                r != nullptr && values != 0 && r->write_after(address, one_address ? &body[3 + values - 1] : &body[3], one_address ? 1 : values)) {
                return;
            }
            sync_renderer("WRITE_DATA");
            auto* out = gpu_pointer<volatile uint32_t>(address);
            for (uint32_t k = 0; k < values; ++k) out[one_address ? 0 : k] = body[3 + k];
            return;
        }
        case pm4::kWaitRegMem: wait_reg_mem(body, n); return;
        case pm4::kIncrementDeCounter: ++de_counter_; return;
        case pm4::kWaitOnCeCounter:
            // The draws after this read what the constant engine dumped: it runs until its
            // counter is past this one's (or to the end of its buffer).
            while (ce_dwords_ != nullptr && ce_pos_ < ce_count_ && ce_counter_ <= de_counter_) {
                const std::size_t was = ce_pos_;
                run_ce(false);
                if (ce_pos_ == was) break;  // (waiting on the DE counter: nothing more to run)
            }
            return;
        case pm4::kEventWrite: {
            const uint32_t index = (body[0] >> 8) & 0xFu;
            // Index 0 (other), 4 (partial flushes) and 7 (cache flushes) only order or flush
            // work; this processor runs in order on coherent memory, so they have no effect.
            if (index == 0 || index == 4 || index == 7) return;
            const uint32_t type = body[0] & 0x3Fu;
            if (index == 1) {
                // Occlusion counters (VGT_EVENT_TYPE): PIXEL_PIPE_STAT_CONTROL (56) and _RESET
                // (58) configure them; ZPASS_DONE (21) and PIXEL_PIPE_STAT_DUMP (57) write each
                // depth block's 64-bit count, bit 63 marking it written, at 16-byte steps from
                // the address (8 depth blocks: Gnm's OcclusionQueryResults holds 8 begin/end
                // pairs). The renderer counts the samples that pass between dumps with GPU
                // occlusion queries (Renderer::occlusion_dump).
                if (type == 56 || type == 58) return;
                if (type == 21 || type == 57) {
                    if (n < 3) fail("EVENT_WRITE occlusion dump with " + std::to_string(n) + " body dwords");
                    const uint64_t address = (static_cast<uint64_t>(body[2] & 0xFFFFu) << 32) | (body[1] & ~7u);
                    occlusion_count_ += 1u << 16;
                    // Counted by GPU occlusion queries and written once the work before is done.
                    // PS4RL_OCCLUSION=fake: made-up counts, growing at every dump (every query
                    // then sees its objects as visible).
                    static const bool fake = [] {
                        const char* e = std::getenv("PS4RL_OCCLUSION");
                        return e != nullptr && std::string(e) == "fake";
                    }();
                    if (Renderer* r = Renderer::existing(); r != nullptr && !fake) {
                        r->occlusion_dump(address);
                        return;
                    }
                    // Without a renderer nothing is drawn: no samples pass, the count stays.
                    const uint64_t count = fake ? occlusion_count_ : 0;
                    if (Renderer* r = Renderer::existing(); r != nullptr) {
                        const uint64_t v = count | (1ull << 63);
                        const uint32_t words[2] = {static_cast<uint32_t>(v), static_cast<uint32_t>(v >> 32)};
                        bool all = true;
                        for (uint32_t db = 0; db < 8 && all; ++db) all = r->write_after(address + db * 16, words, 2);
                        if (all) return;
                    }
                    sync_renderer("occlusion dump");
                    auto* out = gpu_pointer<volatile uint64_t>(address);
                    for (uint32_t db = 0; db < 8; ++db) out[db * 2] = count | (1ull << 63);
                    return;
                }
            }
            if (index == 2 && type == 30) {
                // SAMPLE_PIPELINESTAT (God of War): the pipeline statistics counters, eleven
                // 64-bit values, written at the address. Nothing is counted here, so - as the
                // occlusion dumps above - every sample reports counts larger than the last:
                // a title subtracting a begin sample from an end one sees work done.
                if (n < 3) fail("EVENT_WRITE pipeline statistics sample with " + std::to_string(n) + " body dwords");
                const uint64_t address = (static_cast<uint64_t>(body[2] & 0xFFFFu) << 32) | (body[1] & ~7u);
                pipeline_stat_count_ += 1u << 16;
                uint32_t words[22];
                for (uint32_t k = 0; k < 11; ++k) {
                    words[2 * k] = static_cast<uint32_t>(pipeline_stat_count_);
                    words[2 * k + 1] = static_cast<uint32_t>(pipeline_stat_count_ >> 32);
                }
                if (Renderer* r = Renderer::existing(); r != nullptr && r->write_after(address, words, 22)) return;
                sync_renderer("pipeline statistics sample");
                std::memcpy(gpu_pointer<uint32_t>(address), words, sizeof words);
                return;
            }
            fail("EVENT_WRITE with event index " + std::to_string(index) + " (event type " +
                 std::to_string(body[0] & 0x3Fu) + ") is not modelled yet");
        }
        case pm4::kEventWriteEop: {
            if (n < 5) fail("EVENT_WRITE_EOP with " + std::to_string(n) + " body dwords");
            const uint64_t address = (static_cast<uint64_t>(body[2] & 0xFFFFu) << 32) | (body[1] & ~3u);
            end_of_pipe((body[2] >> 29) & 7u, (body[2] >> 24) & 3u, address, body[3], body[4]);
            return;
        }
        case pm4::kEventWriteEos: {
            // End of shader work: in order here, the earlier shader work is done when it runs.
            if (n < 4) fail("EVENT_WRITE_EOS with " + std::to_string(n) + " body dwords");
            const uint32_t command = body[2] >> 29;
            if (command != pm4::kEosStoreData) {
                fail("EVENT_WRITE_EOS command " + std::to_string(command) + " (GDS data) is not modelled yet");
            }
            const uint64_t address = (static_cast<uint64_t>(body[2] & 0xFFFFu) << 32) | (body[1] & ~3u);
            if (Renderer* r = Renderer::existing(); r != nullptr && r->write_after(address, &body[3], 1)) return;
            sync_renderer("EVENT_WRITE_EOS");
            *gpu_pointer<volatile uint32_t>(address) = body[3];
            return;
        }
        case pm4::kReleaseMem: {
            if (n < 6) fail("RELEASE_MEM with " + std::to_string(n) + " body dwords");
            const uint64_t address = (static_cast<uint64_t>(body[3]) << 32) | (body[2] & ~3u);
            end_of_pipe((body[1] >> 29) & 7u, (body[1] >> 24) & 7u, address, body[4], body[5]);
            return;
        }
        case pm4::kDmaData: dma_data(body, n); return;
        case pm4::kNumInstances: instances_ = body[0]; return;
        case pm4::kIndexBase: index_base_ = (static_cast<uint64_t>(body[1] & 0xFFFFu) << 32) | (body[0] & ~1u); return;
        case pm4::kIndexBufferSize: index_count_ = body[0]; return;
        case pm4::kClearState: driver_command(static_cast<uint32_t>(pm4::DriverCommand::ResetContextState)); return;
        // Register shadowing, PFP/ME and cache synchronisation: this processor runs in order on
        // coherent memory without shadowed state, so they have no effect.
        case pm4::kContextControl:
        case pm4::kPfpSyncMe:
        case pm4::kSurfaceSync: return;
        case pm4::kDrawIndex2:
        case pm4::kDrawIndexOffset2:
        case pm4::kDrawIndexIndirect: {
            if (op == pm4::kDrawIndexIndirect && n < 4) fail("DRAW_INDEX_INDIRECT with " + std::to_string(n) + " body dwords");
            const char* name = op == pm4::kDrawIndex2 ? "DRAW_INDEX_2" : op == pm4::kDrawIndexOffset2 ? "DRAW_INDEX_OFFSET_2"
                                                                                                    : "DRAW_INDEX_INDIRECT";
            note_skipped("draw", name);
            if (op == pm4::kDrawIndex2 && n >= 4) {  // max size, address lo, hi, count, initiator
                DrawCall call;
                call.count = body[3];
                call.indexed = true;
                call.index_address = (static_cast<uint64_t>(body[2] & 0xFFFFu) << 32) | body[1];
                call.index_type = index_type_;
                count_draw(&call);
            } else if (op == pm4::kDrawIndexOffset2 && n >= 3) {  // max size, offset (indices), count, initiator
                DrawCall call;
                call.count = body[2];
                call.indexed = true;
                call.index_address = index_base_ + uint64_t{body[1]} * (index_type_ ? 4 : 2);
                call.index_type = index_type_;
                count_draw(&call);
            } else if ((body[1] & 0xFFu) == 0 && (body[2] & 0xFFu) == 0) {
                // DRAW_INDEX_INDIRECT: arguments at the SET_BASE address + offset, indices from
                // INDEX_BASE (INDEX_BUFFER_SIZE of them). No base vertex / instance SGPRs asked
                // for (the packet's (stage << 8 | SGPR) fields are 0): the GPU applies both.
                DrawCall call;
                call.count = index_count_;
                call.indexed = true;
                call.index_address = index_base_;
                call.index_type = index_type_;
                call.indirect = indirect_args_ + body[0];
                count_draw(&call);
            } else {
                count_draw();  // the arguments go to SGPRs the GPU writes: not rendered yet
            }
            return;
        }
        case pm4::kDispatchIndirect: {
            // Group counts x, y, z (written by earlier GPU work, so read by the GPU) at the
            // SET_BASE address + offset - or, in the compute-engine form (three body dwords,
            // sceGnmDispatchIndirectOnMec), at the address the packet names.
            if (n < 2) fail("DISPATCH_INDIRECT with " + std::to_string(n) + " body dwords");
            const uint64_t args = n >= 3 ? (static_cast<uint64_t>(body[1] & 0xFFFFu) << 32) | (body[0] & ~3u) : indirect_args_ + body[0];
            if (!scout_ && Renderer::get() == nullptr) note_skipped("dispatch", "DISPATCH_INDIRECT of the arguments at " + hex(args));
            count_dispatch(0, 0, 0, args);
            return;
        }
        case pm4::kSetBase: {
            if (n < 3) fail("SET_BASE with " + std::to_string(n) + " body dwords");
            if ((body[0] & 0xFu) != pm4::kBaseIndirectArgs) {
                fail("SET_BASE index " + std::to_string(body[0] & 0xFu) + " is not modelled yet");
            }
            indirect_args_ = (static_cast<uint64_t>(body[2] & 0xFFFFu) << 32) | body[1];
            return;
        }
        case pm4::kDrawIndirect: {
            if (n < 4) fail("DRAW_INDIRECT with " + std::to_string(n) + " body dwords");
            if ((body[1] & 0xFFu) == 0 && (body[2] & 0xFFu) == 0) {  // as DRAW_INDEX_INDIRECT, auto indices
                DrawCall call;
                call.indirect = indirect_args_ + body[0];
                count_draw(&call);
                return;
            }
            note_skipped("draw", "DRAW_INDIRECT at argument offset " + std::to_string(body[0]));
            count_draw();
            return;
        }
        case pm4::kDispatchDirect: {
            if (n < 4) fail("DISPATCH_DIRECT with " + std::to_string(n) + " body dwords");
            if (!scout_ && Renderer::get() == nullptr) {
                note_skipped("dispatch", "DISPATCH_DIRECT of " + std::to_string(body[0]) + "x" + std::to_string(body[1]) + "x" +
                                             std::to_string(body[2]) + " groups");
            }
            count_dispatch(body[0], body[1], body[2], 0);
            return;
        }
        case pm4::kIndexType:
            if ((body[0] & 3u) > 1) fail("INDEX_TYPE " + std::to_string(body[0] & 3u) + " (8-bit indices) is not modelled yet");
            index_type_ = body[0] & 1u;
            return;
        case pm4::kDrawIndexAuto: {
            if (n < 2) fail("DRAW_INDEX_AUTO with " + std::to_string(n) + " body dwords");
            note_skipped("draw", "DRAW_INDEX_AUTO of " + std::to_string(body[0]) + " indices");
            DrawCall call;
            call.count = body[0];
            count_draw(&call);
            return;
        }
        case pm4::kAcquireMem: return;  // cache invalidation: memory is coherent here
        case pm4::kSetConfigReg: set_regs(pm4::kConfigRegBase, body, n, "SET_CONFIG_REG"); return;
        case pm4::kSetContextReg: set_regs(pm4::kContextRegBase, body, n, "SET_CONTEXT_REG"); return;
        case pm4::kSetShReg: set_regs(pm4::kShRegBase, body, n, "SET_SH_REG"); return;
        case pm4::kSetUconfigReg: set_regs(pm4::kUconfigRegBase, body, n, "SET_UCONFIG_REG"); return;
        case pm4::kSetQueueReg: {
            // A compute queue's own scheduling state. God of War writes register 0xb of the
            // queue it is submitted to, value 0, around each dispatch. This processor runs
            // each queue in order with no hardware scheduling, so that has no effect here;
            // any other register is not understood yet and says which.
            if (n < 2) fail("SET_QUEUE_REG with " + std::to_string(n) + " body dwords");
            const uint32_t reg = body[0] & 0xFFFFu;
            if (reg != 0xBu) {
                fail("SET_QUEUE_REG of queue " + std::to_string(body[0] >> 16) + " register " + hex(reg) + " (value " +
                     hex(body[1]) + ") is not modelled yet");
            }
            return;
        }
        default: {
            std::string dump = "packet is not modelled yet; body:";
            for (uint32_t k = 0; k < n && k < 12; ++k) dump += " " + hex(body[k]);
            if (n > 12) dump += " ...";
            fail(dump);
        }
    }
}

// ---- GpuQueue ----------------------------------------------------------------

GpuQueue::GpuQueue(std::string name, uint32_t interrupt_source)
    : name_(std::move(name)), cp_(name_, &stop_, interrupt_source), thread_([this] { run(); }) {}

GpuQueue::~GpuQueue() {
    {
        const std::lock_guard<std::mutex> guard(lock_);
        stop_ = true;
    }
    changed_.notify_all();
    thread_.join();
}

struct GpuQueue::Scout {
    explicit Scout(const std::string& name) : cp(name + " (scout)", &never, 0) {
        cp.scout_only();
        std::thread([this] { run(); }).detach();
    }
    void run() {
        for (;;) {
            Job look;
            {
                std::unique_lock<std::mutex> guard(lock);
                changed.wait(guard, [&] { return !jobs.empty(); });
                look = std::move(jobs.front());
                jobs.pop_front();
            }
            try {
                look(cp);
            } catch (const std::exception&) {
                // (Commands it cannot follow: the queue's own processor says what is wrong.)
            }
        }
    }
    std::atomic<bool> never{false};
    CommandProcessor cp;
    std::mutex lock;
    std::condition_variable changed;
    std::deque<Job> jobs;
};

void GpuQueue::scout(Job look) {
    static const bool on = [] {
        const char* v = std::getenv("PS4RL_SCOUT");
        return v == nullptr || *v != '0';
    }();
    if (!on) return;
    {
        const std::lock_guard<std::mutex> guard(lock_);
        if (scout_ == nullptr) scout_ = new Scout(name_);
    }
    {
        const std::lock_guard<std::mutex> guard(scout_->lock);
        scout_->jobs.push_back(std::move(look));
    }
    scout_->changed.notify_one();
}

void GpuQueue::submit(Job job) {
    {
        const std::lock_guard<std::mutex> guard(lock_);
        jobs_.push_back(std::move(job));
    }
    changed_.notify_all();
}

void GpuQueue::wait_idle() {
    std::unique_lock<std::mutex> guard(lock_);
    changed_.wait(guard, [&] { return (jobs_.empty() && !busy_) || error_ != nullptr; });
    if (error_ != nullptr) {
        auto e = error_;
        error_ = nullptr;
        jobs_.clear();
        std::rethrow_exception(e);
    }
}

// PS4RL_STATS: what a queue's idle time was (see GpuQueue::run).
std::atomic<uint64_t> g_idle_gpu_ns{0}, g_idle_title_ns{0}, g_idle_overlap_ns{0};

QueueIdle take_queue_idle() {
    return {g_idle_gpu_ns.exchange(0), g_idle_title_ns.exchange(0), g_idle_overlap_ns.exchange(0)};
}

void GpuQueue::run() {
    profiler::sample_this_thread(name_);  // PS4RL_PROFILE=1
    static const bool stats = [] {
        const char* v = std::getenv("PS4RL_STATS");
        return v != nullptr && *v == '1';
    }();
    auto now_ns = [] {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    };
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> guard(lock_);
            const bool idle = stats && jobs_.empty() && name_ == "graphics";
            const uint64_t t0 = idle ? now_ns() : 0;
            changed_.wait(guard, [&] { return stop_ || (!jobs_.empty() && error_ == nullptr); });
            if (idle && !stop_) {
                // With PS4RL_STATS, the time this queue had nothing to run is told apart: the
                // title waiting for the GPU (new work came once submitted work finished), the
                // title busy itself after that, or busy while the GPU still worked.
                guard.unlock();
                const uint64_t t1 = now_ns();
                Renderer* r = Renderer::existing();
                if (r != nullptr && r->gpu_busy()) {
                    g_idle_overlap_ns += t1 - t0;
                } else {
                    const uint64_t done = std::clamp(Renderer::last_completion_ns(), t0, t1);
                    g_idle_gpu_ns += done - t0;
                    g_idle_title_ns += t1 - done;
                }
                guard.lock();
            }
            if (stop_) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
            busy_ = true;
        }
        try {
            job(cp_);
        } catch (const std::exception& e) {
            if (errors_fatal()) ps4::guest_fatal(("GPU queue " + name_).c_str(), e.what());
            const std::lock_guard<std::mutex> guard(lock_);
            error_ = std::current_exception();
        }
        {
            const std::lock_guard<std::mutex> guard(lock_);
            busy_ = false;
        }
        changed_.notify_all();
    }
}

}  // namespace ps4::gnm
