#pragma once
// Frame capture and replay (docs/gpu.md, "Frame capture and replay"; the files: ps4/gnm_capture.h).
//
// Live run, PS4RL_CAPTURE_FRAME=<n> with PS4RL_CAPTURE_DIR=<dir>: every submission made for
// frames n-k+1 .. n (k = PS4RL_CAPTURE_FRAMES, 1) is recorded with its command words, each
// queue's processor state at its first one, and the order in which the queues took turns:
// when each submission started on its queue and when a wait that held a queue let it go on.
// When the title submits frame n's flip, guest memory is written out; once the queues have
// run everything recorded, the commands are.
//
// Replay (ps4_gnm_replay): every queue of the capture gets a processor with that state and a
// thread; the threads take turns exactly as the live run's queues started and went on (one
// at a time), so the renderer records the same work in the same order each time.

#include <cstdint>
#include <memory>
#include <vector>

#include "ps4/gnm_capture.h"

namespace ps4::gnm {
class CommandProcessor;
}

namespace ps4::gnm::capture {

/// A submission being recorded (null when nothing is captured).
struct Record;
using Token = std::shared_ptr<Record>;

/// Whether submissions may be recorded at all (PS4RL_CAPTURE_FRAME set, capture not over).
bool armed();

/// A command buffer as submitted: its words (the driver's copy) and where the title wrote it.
struct Words {
    const uint32_t* words = nullptr;
    uint32_t count = 0;
    uint64_t guest = 0;
};

/// The display buffer a flip shows.
struct Flip {
    uint64_t display = 0;
    uint32_t width = 0, height = 0;
    bool bgra = false;
};

/// A graphics submission (title thread, before it goes to the queue): (ccb, dcb) pairs and,
/// for SubmitAndFlip, the flip. Counts frames; writes guest memory at the last captured flip.
Token graphics(const std::vector<std::pair<Words, Words>>& pairs, const Flip* flip);
/// A compute queue's doorbell: the ring's new packets, and the read offset published after.
Token compute(uint32_t pipe, uint32_t queue, uint64_t read_ptr, const std::vector<uint32_t>& packets, uint32_t ring_offset);
/// A flip whose display buffer had nothing drawn: not a frame (frames are numbered as
/// PS4RL_DUMP_FRAMES numbers them).
void flip_not_drawn();

/// Around a recorded submission's run on its queue thread.
class Running {
public:
    Running(const Token& token, const CommandProcessor& cp);
    ~Running();
    Running(const Running&) = delete;
    Running& operator=(const Running&) = delete;

private:
    Token token_;
};

/// At every WAIT_REG_MEM a queue's processor runs. Live: counts the wait. Replay: Met when the
/// live run did not record it (go on), Turn when it was met at once there (wait_turn), Blocked
/// when it held its queue there (sync the renderer as the live run did, then wait_turn).
enum class WaitPoint { Live, Met, Turn, Blocked };
WaitPoint wait_point();
/// Replay, WaitPoint::Turn or Blocked: hands the turn on and waits until the schedule resumes
/// this queue.
void wait_turn();
/// Live: the wait wait_point counted goes on now; `held`: it was not met at once.
void waited(bool held);
/// Live: the processor is about to run the indirect buffer of `count` dwords at `address`.
void indirect(uint64_t address, const uint32_t* words, uint32_t count);

}  // namespace ps4::gnm::capture
