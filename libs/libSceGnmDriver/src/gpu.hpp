#pragma once
// The GPU back end of libSceGnmDriver: reads PM4 command streams the title builds and carries
// out their effects. Stage G1 (docs/gpu.md): memory writes, waits and register state are
// modelled; draws and dispatches are counted but not rendered yet.
//
// GPU addresses are guest virtual addresses: the PS4 CPU and GPU share one address space, and
// relinked titles keep their guest addresses, so a GPU address is directly a host pointer.

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ps4/gnm_capture.h"

namespace ps4::gnm {

/// Executes PM4 packets. Unknown or unsupported packets throw std::runtime_error naming the
/// opcode and where it was found.
class CommandProcessor {
public:
    /// `stop` (may be null) aborts a WAIT_REG_MEM that is still waiting when it turns true.
    /// `interrupt_source`: the event id this queue's end-of-pipe interrupts raise
    /// (pm4::kInterruptCompute0 + pipe, or pm4::kInterruptGfxEop).
    CommandProcessor(std::string name, const std::atomic<bool>* stop, uint32_t interrupt_source);

    void execute(const uint32_t* dwords, std::size_t count);
    /// A draw command buffer with its constant command buffer: the constant engine runs the
    /// latter alongside, as far as the CE / DE counters let it (it fills a ring the draws read,
    /// and must not run ahead of them by more than the ring holds), and to its end after.
    /// `dcb_guest`: where the title wrote the draw command buffer, when `dcb` is a copy of it:
    /// CE dumps into that memory reach the copy too (Bloodborne's constant engine writes the
    /// draws' table pointers into the draw command buffer ahead of the draw engine).
    void execute_pair(const uint32_t* ccb, std::size_t ccb_count, const uint32_t* dcb, std::size_t dcb_count,
                      const uint32_t* dcb_guest = nullptr);
    /// A scout looks ahead of the queue's own processor (GpuQueue::scout): it follows the
    /// registers through the same commands and tells the renderer which compute programs they
    /// dispatch (Renderer::compile_ahead), and does nothing else - no draw, no write, no wait.
    void scout_only() { scout_ = true; }
    bool scout() const { return scout_; }

    /// Register file value (dword register index, e.g. 0xA000 + n for context registers).
    uint32_t reg(uint32_t index) const { return regs_.at(index); }
    uint64_t draws_skipped() const { return draws_skipped_; }
    uint64_t occlusion_dumps() const { return occlusion_count_ >> 16; }  // occlusion counter dumps so far
    /// Index size of indexed draws: 0 = 16-bit, 1 = 32-bit (INDEX_TYPE).
    uint32_t index_type() const { return index_type_; }
    /// Base address of indirect draw / dispatch arguments (SET_BASE index 1).
    uint64_t indirect_args() const { return indirect_args_; }
    uint64_t dispatches_skipped() const { return dispatches_skipped_; }
    /// Frame capture and replay (capture.cpp): the state the processor carries from one
    /// submission to the next, saved at a capture's start and restored before it is replayed.
    capture::ProcessorState save_state() const;
    void restore_state(const capture::ProcessorState& state);

private:
    void execute_at_depth(const uint32_t* dwords, std::size_t count, int depth);
    /// Runs the constant engine until it waits on the DE counter (WAIT_ON_DE_COUNTER_DIFF), or
    /// to its end with `to_end` (its waits then pass: the draw engine is done).
    void run_ce(bool to_end);
    void ce_packet(uint32_t op, const uint32_t* body, uint32_t n);
    static std::string where(const uint32_t* dwords, std::size_t count, std::size_t at, int depth);
    void packet(uint32_t op, const uint32_t* body, uint32_t n, int depth);
    void set_regs(uint32_t base, const uint32_t* body, uint32_t n, const char* what);
    // PS4RL_TRACE_NULL_UD=1: the last register writes to the VS program / user data and the
    // stage enables, printed at the first draws whose VS has a fetch shader but a null s[2:3].
    void note_reg_write(const char* what, uint32_t first, const uint32_t* values, uint32_t count);
    void check_null_user_data();
    std::vector<std::string> reg_history_;
    const uint32_t* cur_dwords_ = nullptr;  // the buffer the processor is in, and where (diagnostics)
    std::size_t cur_pos_ = 0;
    int cur_depth_ = 0;
    std::size_t reg_history_next_ = 0;
    void wait_reg_mem(const uint32_t* body, uint32_t n);
    void driver_command(uint32_t command);
    void dma_data(const uint32_t* body, uint32_t n);
    void note_skipped(const char* kind, const std::string& first);
    void count_draw(const struct DrawCall* call = nullptr);
    void count_dispatch(uint32_t x, uint32_t y, uint32_t z, uint64_t indirect);
    void end_of_pipe(uint32_t data_sel, uint32_t int_sel, uint64_t address, uint32_t lo, uint32_t hi);
    [[noreturn]] void fail(const std::string& what) const;

    std::string name_;
    const std::atomic<bool>* stop_;
    uint32_t interrupt_source_;
    std::vector<uint32_t> regs_;
    uint64_t occlusion_count_ = 0;  // last occlusion dump's count (EVENT_WRITE ZPASS_DONE)
    uint64_t pipeline_stat_count_ = 0;  // last pipeline statistics sample (EVENT_WRITE SAMPLE_PIPELINESTAT)
    uint64_t draws_skipped_ = 0;
    uint32_t index_type_ = 0;
    uint64_t indirect_args_ = 0;
    uint32_t instances_ = 1;     // NUM_INSTANCES
    uint64_t index_base_ = 0;    // INDEX_BASE
    uint32_t index_count_ = 0;   // INDEX_BUFFER_SIZE
    uint64_t dispatches_skipped_ = 0;
    uint32_t current_op_ = 0;
    bool scout_ = false;
    // The constant engine: its RAM, the counters, and where it is in its buffer.
    std::vector<uint32_t> ce_ram_;
    uint64_t ce_counter_ = 0, de_counter_ = 0;
    const uint32_t* ce_dwords_ = nullptr;
    std::size_t ce_count_ = 0, ce_pos_ = 0;
    uint64_t de_guest_ = 0;         // the submitted draw command buffer in guest memory
    uint32_t* de_copy_ = nullptr;   // and the copy the draw engine runs
    std::size_t de_count_ = 0;
};

/// One hardware queue: jobs run in submission order on the queue's own thread, the way a GPU
/// ring is consumed asynchronously from the CPU that fills it.
class GpuQueue {
public:
    using Job = std::function<void(CommandProcessor&)>;

    GpuQueue(std::string name, uint32_t interrupt_source);
    ~GpuQueue();
    GpuQueue(const GpuQueue&) = delete;
    GpuQueue& operator=(const GpuQueue&) = delete;

    void submit(Job job);
    /// Runs `look` on the queue's scout thread, with a command processor that only looks ahead
    /// (CommandProcessor::scout_only). Called before submit() with the same commands, in the
    /// same order: the scout then sees the registers as the queue's own processor will, well
    /// before it gets there. What a scout cannot follow it drops.
    void scout(Job look);
    /// Blocks until every submitted job ran. Rethrows the first job failure when GPU errors
    /// are not fatal (tests); with fatal errors (the default) a failure already aborted.
    void wait_idle();

private:
    void run();

    std::string name_;
    std::atomic<bool> stop_{false};
    CommandProcessor cp_;
    std::mutex lock_;
    std::condition_variable changed_;
    std::deque<Job> jobs_;
    bool busy_ = false;
    std::exception_ptr error_;
    std::thread thread_;
    // The scout: never joined (it only reads, and ends with the process).
    struct Scout;
    Scout* scout_ = nullptr;
};

/// PS4RL_STATS: the time the queues had nothing to run since the last call, in nanoseconds:
/// until submitted GPU work finished (the title waited for the GPU), after that (the title was
/// busy itself), and while the GPU still worked.
struct QueueIdle {
    uint64_t gpu, title, overlap;
};
QueueIdle take_queue_idle();

/// End-of-pipe interrupts. A queue raises its source id when a packet asks for an
/// interrupt; listeners registered for that id (sceGnmAddEqEvent) are told. With no listener
/// an interrupt has no effect, as on the hardware. Counted per source for tests.
using InterruptListener = std::function<void(uint32_t source)>;
int add_interrupt_listener(InterruptListener listener);
void remove_interrupt_listener(int id);
void raise_interrupt(uint32_t source);
uint64_t interrupts_raised(uint32_t source);

/// A GPU clock counter running at `hz` since the host clock's epoch (boot).
uint64_t gpu_clock(uint64_t hz);

/// The GPU's global data share (shared by every queue; see pm4::kGdsBytes). Tests read it.
uint8_t* gds();

/// Whether a GPU job failure aborts the process (default) like a guest-side failure, or is
/// kept for wait_idle() to rethrow (unit tests).
void set_errors_fatal(bool fatal);
bool errors_fatal();

template <typename T>
T* gpu_pointer(uint64_t address) {
    return reinterpret_cast<T*>(static_cast<uintptr_t>(address));
}

}  // namespace ps4::gnm
