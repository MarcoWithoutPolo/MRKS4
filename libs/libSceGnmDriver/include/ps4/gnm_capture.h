#pragma once
// Frame captures (docs/gpu.md, "Frame capture and replay"): what PS4RL_CAPTURE_FRAME writes and
// ps4rl_replay reads. Our own format, little-endian as this host writes it. Header-only and
// free of this repository's other headers: the replay launcher maps guest memory with it
// before it loads any library (whose own allocations could otherwise take those addresses).
//
// A capture is a directory of two files:
//  * memory.bin - guest memory as it was when the last captured frame was submitted:
//      "PS4RLMEM", u32 version, u32 region count, regions {u64 base, u64 size},
//      then for each region in order its runs {u64 offset, u64 bytes, bytes...}, ended by a
//      run whose offset is kEndOfRegion. Pages of zeros are left out (a region reads as zero
//      where no run covers it).
//  * commands.bin - what the queues ran: each queue's command-processor state at the start
//      of the capture, every submission in order with its command words and guest addresses,
//      the order the live run's queues took turns in (the schedule), and the GDS.
//      "PS4RLCMD", u32 version, then the fields of Capture as written by write_commands.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ps4::gnm::capture {

inline constexpr char kMemoryFile[] = "memory.bin";
inline constexpr char kCommandsFile[] = "commands.bin";
inline constexpr uint32_t kVersion = 3;
inline constexpr uint64_t kEndOfRegion = ~0ull;

/// The replay entry point libSceGnmDriver exports (C linkage, host ABI):
/// int ps4_gnm_replay(const char* capture_dir, const char* output_dir). 0 on success.
inline constexpr char kReplayEntry[] = "ps4_gnm_replay";
using ReplayEntry = int (*)(const char* capture_dir, const char* output_dir);

// ---- memory.bin ----------------------------------------------------------------------------

/// A guest address range, 64 KiB aligned (the host's allocation granularity), mapped whole
/// by the replay.
struct Region {
    uint64_t base = 0;
    uint64_t size = 0;
};

namespace detail {
struct File {
    std::FILE* f = nullptr;
    File(const std::string& path, const char* mode) : f(std::fopen(path.c_str(), mode)) {
        if (f == nullptr) throw std::runtime_error("capture: cannot open " + path);
    }
    ~File() {
        if (f != nullptr) std::fclose(f);
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
};
inline void put(std::FILE* f, const void* data, std::size_t n, const char* what) {
    if (n != 0 && std::fwrite(data, 1, n, f) != n) throw std::runtime_error(std::string("capture: cannot write ") + what);
}
inline void get(std::FILE* f, void* data, std::size_t n, const char* what) {
    if (n != 0 && std::fread(data, 1, n, f) != n) throw std::runtime_error(std::string("capture: ") + what + " is cut short");
}
inline uint64_t file_size(std::FILE* f) {
#if defined(_WIN32)
    const long long here = _ftelli64(f);
    _fseeki64(f, 0, SEEK_END);
    const long long size = _ftelli64(f);
    _fseeki64(f, here, SEEK_SET);
#else
    const long long here = ftello(f);
    fseeko(f, 0, SEEK_END);
    const long long size = ftello(f);
    fseeko(f, here, SEEK_SET);
#endif
    return size < 0 ? 0 : static_cast<uint64_t>(size);
}
}  // namespace detail

/// Writes memory.bin: the regions first, then each region's runs in region order.
class MemoryWriter {
public:
    MemoryWriter(const std::string& path, std::vector<Region> regions) : file_(path, "wb"), regions_(std::move(regions)) {
        for (const Region& r : regions_) {
            if (r.base % 0x10000 != 0 || r.size % 0x10000 != 0 || r.size == 0) {
                throw std::invalid_argument("capture: memory regions must be whole 64 KiB granules");
            }
        }
        const uint32_t count = static_cast<uint32_t>(regions_.size());
        detail::put(file_.f, "PS4RLMEM", 8, "the memory header");
        detail::put(file_.f, &kVersion, 4, "the memory header");
        detail::put(file_.f, &count, 4, "the memory header");
        for (const Region& r : regions_) {
            detail::put(file_.f, &r.base, 8, "the region table");
            detail::put(file_.f, &r.size, 8, "the region table");
        }
    }
    /// `bytes` at `offset` into the current region (regions are written in the order given,
    /// runs in increasing order inside one).
    void run(uint64_t offset, const void* data, uint64_t bytes) {
        if (current_ >= regions_.size()) throw std::logic_error("capture: run past the last region");
        if (offset < next_ || offset + bytes > regions_[current_].size || offset + bytes < offset) {
            throw std::logic_error("capture: run outside its region or out of order");
        }
        if (bytes == 0) return;
        detail::put(file_.f, &offset, 8, "a run");
        detail::put(file_.f, &bytes, 8, "a run");
        detail::put(file_.f, data, static_cast<std::size_t>(bytes), "a run");
        next_ = offset + bytes;
        written_ += bytes;
    }
    void end_region() {
        if (current_ >= regions_.size()) throw std::logic_error("capture: more regions ended than given");
        const uint64_t end[2] = {kEndOfRegion, 0};
        detail::put(file_.f, end, sizeof end, "a region's end");
        ++current_;
        next_ = 0;
    }
    /// Every region must have been ended.
    void finish() {
        if (current_ != regions_.size()) throw std::logic_error("capture: not every region was written");
        if (std::fflush(file_.f) != 0) throw std::runtime_error("capture: cannot write the memory file");
    }
    uint64_t bytes_written() const { return written_; }

private:
    detail::File file_;
    std::vector<Region> regions_;
    std::size_t current_ = 0;
    uint64_t next_ = 0, written_ = 0;
};

/// Reads memory.bin: regions() first, then read_runs() places every run.
class MemoryReader {
public:
    explicit MemoryReader(const std::string& path) : file_(path, "rb"), size_(detail::file_size(file_.f)) {
        char magic[8];
        uint32_t version = 0, count = 0;
        detail::get(file_.f, magic, 8, "the memory header");
        detail::get(file_.f, &version, 4, "the memory header");
        detail::get(file_.f, &count, 4, "the memory header");
        if (std::memcmp(magic, "PS4RLMEM", 8) != 0) throw std::runtime_error("capture: " + path + " is not a memory capture");
        if (version != kVersion) {
            throw std::runtime_error("capture: " + path + " has format version " + std::to_string(version) + ", this build reads " +
                                     std::to_string(kVersion));
        }
        if (uint64_t{count} * 16 > size_) throw std::runtime_error("capture: the region table is cut short");
        regions_.resize(count);
        for (Region& r : regions_) {
            detail::get(file_.f, &r.base, 8, "the region table");
            detail::get(file_.f, &r.size, 8, "the region table");
            if (r.base % 0x10000 != 0 || r.size % 0x10000 != 0 || r.size == 0 || r.base + r.size < r.base) {
                throw std::runtime_error("capture: a region is not whole 64 KiB granules");
            }
        }
    }
    const std::vector<Region>& regions() const { return regions_; }
    /// For each run: `place(region index, offset, bytes)` returns where its bytes go (they are
    /// read there), or nullptr to skip them. Runs are checked against their region.
    template <typename Place>
    uint64_t read_runs(Place place) {
        uint64_t total = 0;
        for (std::size_t k = 0; k < regions_.size(); ++k) {
            for (;;) {
                uint64_t head[2];
                detail::get(file_.f, head, sizeof head, "a run header");
                if (head[0] == kEndOfRegion) break;
                const uint64_t offset = head[0], bytes = head[1];
                if (bytes == 0 || offset + bytes < offset || offset + bytes > regions_[k].size || bytes > size_) {
                    throw std::runtime_error("capture: a run lies outside its region");
                }
                if (void* to = place(k, offset, bytes); to != nullptr) {
                    detail::get(file_.f, to, static_cast<std::size_t>(bytes), "a run");
                } else {
#if defined(_WIN32)
                    _fseeki64(file_.f, static_cast<long long>(bytes), SEEK_CUR);
#else
                    fseeko(file_.f, static_cast<off_t>(bytes), SEEK_CUR);
#endif
                }
                total += bytes;
            }
        }
        return total;
    }

private:
    detail::File file_;
    uint64_t size_ = 0;
    std::vector<Region> regions_;
};

// ---- commands.bin --------------------------------------------------------------------------

/// A command processor's state between packets (gnm::CommandProcessor::save_state).
struct ProcessorState {
    std::vector<uint32_t> regs;    // the register file (0x10000 dwords)
    std::vector<uint32_t> ce_ram;  // the constant engine's RAM (empty until first used)
    uint64_t occlusion_count = 0, pipeline_stat_count = 0, indirect_args = 0, index_base = 0;
    uint64_t draws = 0, dispatches = 0;
    uint32_t index_type = 0, instances = 1, index_count = 0;
};

/// One hardware queue the capture used.
struct Queue {
    bool graphics = true;
    uint32_t pipe = 0, queue = 0;  // compute
    uint64_t read_ptr = 0;         // compute: where the ring's read offset is published
    ProcessorState state;          // at its first captured submission
};

/// A command buffer: the words as submitted, and where the title wrote them.
struct Buffer {
    uint64_t guest = 0;
    std::vector<uint32_t> words;
};

/// A wait (WAIT_REG_MEM) in the live run: the ordinal-th wait of its submission, the schedule
/// position at which the queue went on past it, and whether it held the queue (its value was
/// not there yet) or was met at once. Every wait is a turn: work another queue did before a
/// wait was met may be what the wait was for.
struct Wait {
    uint32_t ordinal = 0;
    uint64_t resume = 0;
    bool held = false;
};

/// One submission: a graphics submission (pairs of constant and draw command buffers, maybe
/// ending in a flip) or a compute queue's doorbell (one buffer, the ring's new packets).
struct Job {
    uint32_t queue = 0;   // index into Capture::queues
    uint64_t start = 0;   // schedule position at which the live run started it
    std::vector<std::pair<Buffer, Buffer>> pairs;  // (ccb, dcb); compute: (empty, packets)
    std::vector<Wait> waits;
    // The indirect buffers its processor ran, as it read them then: the title rewrites command
    // memory from frame to frame, and memory.bin holds it as it was at the last frame.
    std::vector<Buffer> indirect;
    uint32_t ring_offset = 0;  // compute: the read offset published once it ran
    bool flip = false;
    uint64_t frame = 0;  // flip: the frame number (as PS4RL_DUMP_FRAMES counts frames)
    uint64_t display = 0;  // flip: the display buffer's address
    uint32_t width = 0, height = 0;
    bool bgra = false;  // flip: the buffer is stored B G R A
};

struct Capture {
    uint64_t first_frame = 0, last_frame = 0;
    std::vector<Queue> queues;
    std::vector<Job> jobs;  // in the order they were submitted
    std::vector<uint8_t> gds;
};

namespace detail {
struct Out {
    std::FILE* f;
    void u32(uint32_t v) { put(f, &v, 4, "the commands"); }
    void u64(uint64_t v) { put(f, &v, 8, "the commands"); }
    template <typename T>
    void vec(const std::vector<T>& v) {
        u64(v.size());
        put(f, v.data(), v.size() * sizeof(T), "the commands");
    }
};
struct In {
    std::FILE* f;
    uint64_t left;  // bytes of the file not read yet: bounds every count
    void take(void* to, uint64_t n) {
        if (n > left) throw std::runtime_error("capture: the commands file is cut short");
        get(f, to, static_cast<std::size_t>(n), "the commands file");
        left -= n;
    }
    uint32_t u32() {
        uint32_t v = 0;
        take(&v, 4);
        return v;
    }
    uint64_t u64() {
        uint64_t v = 0;
        take(&v, 8);
        return v;
    }
    template <typename T>
    std::vector<T> vec() {
        const uint64_t n = u64();
        if (n > left / sizeof(T)) throw std::runtime_error("capture: a count in the commands file runs past its end");
        std::vector<T> v(static_cast<std::size_t>(n));
        take(v.data(), n * sizeof(T));
        return v;
    }
    uint64_t count(uint64_t least_bytes_each) {
        const uint64_t n = u64();
        if (least_bytes_each != 0 && n > left / least_bytes_each) throw std::runtime_error("capture: a count in the commands file runs past its end");
        return n;
    }
};
inline void write_state(Out& o, const ProcessorState& s) {
    o.vec(s.regs);
    o.vec(s.ce_ram);
    for (uint64_t v : {s.occlusion_count, s.pipeline_stat_count, s.indirect_args, s.index_base, s.draws, s.dispatches}) o.u64(v);
    for (uint32_t v : {s.index_type, s.instances, s.index_count}) o.u32(v);
}
inline ProcessorState read_state(In& i) {
    ProcessorState s;
    s.regs = i.vec<uint32_t>();
    s.ce_ram = i.vec<uint32_t>();
    s.occlusion_count = i.u64();
    s.pipeline_stat_count = i.u64();
    s.indirect_args = i.u64();
    s.index_base = i.u64();
    s.draws = i.u64();
    s.dispatches = i.u64();
    s.index_type = i.u32();
    s.instances = i.u32();
    s.index_count = i.u32();
    return s;
}
}  // namespace detail

inline void write_commands(const std::string& path, const Capture& c) {
    detail::File file(path, "wb");
    detail::Out o{file.f};
    detail::put(file.f, "PS4RLCMD", 8, "the commands");
    o.u32(kVersion);
    o.u64(c.first_frame);
    o.u64(c.last_frame);
    o.u64(c.queues.size());
    for (const Queue& q : c.queues) {
        o.u32(q.graphics ? 1 : 0);
        o.u32(q.pipe);
        o.u32(q.queue);
        o.u64(q.read_ptr);
        detail::write_state(o, q.state);
    }
    o.u64(c.jobs.size());
    for (const Job& j : c.jobs) {
        o.u32(j.queue);
        o.u64(j.start);
        o.u64(j.pairs.size());
        for (const auto& [ccb, dcb] : j.pairs) {
            o.u64(ccb.guest);
            o.vec(ccb.words);
            o.u64(dcb.guest);
            o.vec(dcb.words);
        }
        o.u64(j.waits.size());
        for (const Wait& w : j.waits) {
            o.u32(w.ordinal);
            o.u64(w.resume);
            o.u32(w.held ? 1 : 0);
        }
        o.u64(j.indirect.size());
        for (const Buffer& b : j.indirect) {
            o.u64(b.guest);
            o.vec(b.words);
        }
        o.u32(j.ring_offset);
        o.u32(j.flip ? 1 : 0);
        o.u64(j.frame);
        o.u64(j.display);
        o.u32(j.width);
        o.u32(j.height);
        o.u32(j.bgra ? 1 : 0);
    }
    o.vec(c.gds);
    if (std::fflush(file.f) != 0) throw std::runtime_error("capture: cannot write " + path);
}

/// Throws std::runtime_error for a file that is not a capture of this version or is cut short,
/// and for a submission naming a queue the capture does not have.
inline Capture read_commands(const std::string& path) {
    detail::File file(path, "rb");
    detail::In i{file.f, detail::file_size(file.f)};
    char magic[8];
    i.take(magic, 8);
    if (std::memcmp(magic, "PS4RLCMD", 8) != 0) throw std::runtime_error("capture: " + path + " is not a commands capture");
    if (const uint32_t v = i.u32(); v != kVersion) {
        throw std::runtime_error("capture: " + path + " has format version " + std::to_string(v) + ", this build reads " +
                                 std::to_string(kVersion));
    }
    Capture c;
    c.first_frame = i.u64();
    c.last_frame = i.u64();
    c.queues.resize(static_cast<std::size_t>(i.count(20)));
    for (Queue& q : c.queues) {
        q.graphics = i.u32() != 0;
        q.pipe = i.u32();
        q.queue = i.u32();
        q.read_ptr = i.u64();
        q.state = detail::read_state(i);
    }
    c.jobs.resize(static_cast<std::size_t>(i.count(20)));
    for (Job& j : c.jobs) {
        j.queue = i.u32();
        if (j.queue >= c.queues.size()) throw std::runtime_error("capture: a submission names a queue the capture does not have");
        j.start = i.u64();
        j.pairs.resize(static_cast<std::size_t>(i.count(32)));
        for (auto& [ccb, dcb] : j.pairs) {
            ccb.guest = i.u64();
            ccb.words = i.vec<uint32_t>();
            dcb.guest = i.u64();
            dcb.words = i.vec<uint32_t>();
        }
        j.waits.resize(static_cast<std::size_t>(i.count(16)));
        for (Wait& w : j.waits) {
            w.ordinal = i.u32();
            w.resume = i.u64();
            w.held = i.u32() != 0;
        }
        j.indirect.resize(static_cast<std::size_t>(i.count(16)));
        for (Buffer& b : j.indirect) {
            b.guest = i.u64();
            b.words = i.vec<uint32_t>();
        }
        j.ring_offset = i.u32();
        j.flip = i.u32() != 0;
        j.frame = i.u64();
        j.display = i.u64();
        j.width = i.u32();
        j.height = i.u32();
        j.bgra = i.u32() != 0;
    }
    c.gds = i.vec<uint8_t>();
    return c;
}

}  // namespace ps4::gnm::capture
