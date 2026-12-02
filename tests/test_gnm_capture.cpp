// Frame capture files (ps4/gnm_capture.h): written and read back with synthetic data.

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "ps4/gnm_capture.h"
#include "test_framework.hpp"

namespace cap = ps4::gnm::capture;
namespace fs = std::filesystem;

namespace {

std::string temp_file(const char* name) {
    const fs::path dir = fs::temp_directory_path() / "ps4rl_test_gnm_capture";
    fs::create_directories(dir);
    return (dir / name).string();
}

void truncate_file(const std::string& path, uintmax_t size) { fs::resize_file(path, size); }

template <typename F>
bool throws(F f) {
    try {
        f();
    } catch (const std::exception&) {
        return true;
    }
    return false;
}

cap::ProcessorState sample_state(uint32_t seed) {
    cap::ProcessorState s;
    s.regs.assign(0x10000, 0);
    for (uint32_t i = 0; i < s.regs.size(); i += 97) s.regs[i] = seed * 131u + i;
    s.ce_ram.assign(48 * 1024 / 4, seed);
    s.occlusion_count = 0x30000ull + seed;
    s.pipeline_stat_count = 0x20000ull + seed;
    s.indirect_args = 0x2'0000'1000ull;
    s.index_base = 0x2'0000'2000ull;
    s.draws = 1234 + seed;
    s.dispatches = 56 + seed;
    s.index_type = 1;
    s.instances = 3;
    s.index_count = 999;
    return s;
}

}  // namespace

TEST_CASE(memory_file_round_trips_runs_into_their_regions) {
    const std::string path = temp_file("memory.bin");
    std::vector<cap::Region> regions{{0x2'0000'0000ull, 0x20000}, {0x3'0001'0000ull, 0x10000}};
    std::vector<uint8_t> a(0x1000), b(0x2000), c(0x800);
    for (std::size_t i = 0; i < a.size(); ++i) a[i] = static_cast<uint8_t>(i * 7 + 1);
    for (std::size_t i = 0; i < b.size(); ++i) b[i] = static_cast<uint8_t>(i * 13 + 5);
    for (std::size_t i = 0; i < c.size(); ++i) c[i] = static_cast<uint8_t>(0xA0 ^ i);
    {
        cap::MemoryWriter w(path, regions);
        w.run(0x1000, a.data(), a.size());
        w.run(0x8000, b.data(), b.size());
        w.end_region();
        w.run(0xF800, c.data(), c.size());  // up to the region's last byte
        w.end_region();
        w.finish();
        CHECK_EQ(w.bytes_written(), uint64_t{a.size() + b.size() + c.size()});
    }
    cap::MemoryReader r(path);
    CHECK_EQ(r.regions().size(), std::size_t{2});
    CHECK_EQ(r.regions()[0].base, uint64_t{0x2'0000'0000ull});
    CHECK_EQ(r.regions()[1].size, uint64_t{0x10000});
    // The replay maps each region whole (zeroed) and reads every run to its place.
    std::vector<std::vector<uint8_t>> mapped{std::vector<uint8_t>(0x20000, 0), std::vector<uint8_t>(0x10000, 0)};
    const uint64_t total = r.read_runs([&](std::size_t k, uint64_t offset, uint64_t) { return mapped[k].data() + offset; });
    CHECK_EQ(total, uint64_t{a.size() + b.size() + c.size()});
    CHECK(std::memcmp(mapped[0].data() + 0x1000, a.data(), a.size()) == 0);
    CHECK(std::memcmp(mapped[0].data() + 0x8000, b.data(), b.size()) == 0);
    CHECK(std::memcmp(mapped[1].data() + 0xF800, c.data(), c.size()) == 0);
    CHECK_EQ(mapped[0][0x0FFF], uint8_t{0});  // left out: zeros
    CHECK_EQ(mapped[0][0x2000], uint8_t{0});
    CHECK_EQ(mapped[1][0], uint8_t{0});
}

TEST_CASE(memory_reader_skips_runs_it_is_not_given_a_place_for) {
    const std::string path = temp_file("memory_skip.bin");
    std::vector<uint8_t> a(64, 0x11), b(32, 0x22);
    {
        cap::MemoryWriter w(path, {{0x10000, 0x10000}, {0x40000, 0x10000}});
        w.run(0, a.data(), a.size());
        w.end_region();
        w.run(16, b.data(), b.size());
        w.end_region();
        w.finish();
    }
    cap::MemoryReader r(path);
    std::vector<uint8_t> second(0x10000, 0);
    r.read_runs([&](std::size_t k, uint64_t offset, uint64_t) -> void* { return k == 0 ? nullptr : second.data() + offset; });
    CHECK_EQ(second[16], uint8_t{0x22});
    CHECK_EQ(second[47], uint8_t{0x22});
    CHECK_EQ(second[48], uint8_t{0});
}

TEST_CASE(memory_writer_refuses_bad_regions_and_runs) {
    const std::string path = temp_file("memory_bad.bin");
    CHECK(throws([&] { cap::MemoryWriter w(path, {{0x10001, 0x10000}}); }));  // not 64 KiB aligned
    CHECK(throws([&] { cap::MemoryWriter w(path, {{0x10000, 0x8000}}); }));   // not whole granules
    uint8_t byte = 1;
    CHECK(throws([&] {
        cap::MemoryWriter w(path, {{0x10000, 0x10000}});
        w.run(0xFFFF, &byte, 2);  // past the region
    }));
    CHECK(throws([&] {
        cap::MemoryWriter w(path, {{0x10000, 0x10000}});
        w.run(0x100, &byte, 1);
        w.run(0x80, &byte, 1);  // out of order
    }));
    CHECK(throws([&] {
        cap::MemoryWriter w(path, {{0x10000, 0x10000}});
        w.finish();  // a region not written
    }));
}

TEST_CASE(memory_reader_refuses_cut_and_foreign_files) {
    const std::string path = temp_file("memory_cut.bin");
    std::vector<uint8_t> a(0x1000, 0x5A);
    {
        cap::MemoryWriter w(path, {{0x10000, 0x10000}});
        w.run(0, a.data(), a.size());
        w.end_region();
        w.finish();
    }
    truncate_file(path, 8 + 4 + 4 + 16 + 16 + 0x800);  // header, table, run header, half the run
    std::vector<uint8_t> to(0x10000);
    CHECK(throws([&] {
        cap::MemoryReader r(path);
        r.read_runs([&](std::size_t, uint64_t offset, uint64_t) { return to.data() + offset; });
    }));
    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f << "NOTACAPTUREFILE.";
    }
    CHECK(throws([&] { cap::MemoryReader r(path); }));
    // A run claiming bytes beyond its region.
    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        const uint32_t version = cap::kVersion, count = 1;
        const uint64_t region[2] = {0x10000, 0x10000}, run[2] = {0xFF00, 0x200};
        f.write("PS4RLMEM", 8);
        f.write(reinterpret_cast<const char*>(&version), 4);
        f.write(reinterpret_cast<const char*>(&count), 4);
        f.write(reinterpret_cast<const char*>(region), sizeof region);
        f.write(reinterpret_cast<const char*>(run), sizeof run);
        f.write(std::string(0x200, 'x').data(), 0x200);
    }
    CHECK(throws([&] {
        cap::MemoryReader r(path);
        r.read_runs([&](std::size_t, uint64_t offset, uint64_t) { return to.data() + offset; });
    }));
}

TEST_CASE(commands_file_round_trips_queues_submissions_and_schedule) {
    cap::Capture c;
    c.first_frame = 1200;
    c.last_frame = 1201;
    cap::Queue g;
    g.graphics = true;
    g.state = sample_state(1);
    cap::Queue q;
    q.graphics = false;
    q.pipe = 2;
    q.queue = 5;
    q.read_ptr = 0x2'1234'5670ull;
    q.state = sample_state(2);
    q.state.ce_ram.clear();  // (a queue whose constant engine never ran)
    c.queues = {g, q};
    cap::Job draw;
    draw.queue = 0;
    draw.start = 0;
    draw.pairs.push_back({cap::Buffer{0x2'0000'8000ull, {0xC0001000u, 0}}, cap::Buffer{0x2'0000'9000ull, {0xC0012900u, 1, 2, 3}}});
    draw.pairs.push_back({cap::Buffer{}, cap::Buffer{0x2'0000'A000ull, {0x80000000u}}});
    draw.waits = {{0, 2, false}, {3, 4, true}};
    draw.indirect.push_back(cap::Buffer{0x2'0001'0000ull, {0xC0002F00u, 7}});
    cap::Job doorbell;
    doorbell.queue = 1;
    doorbell.start = 1;
    doorbell.pairs.push_back({cap::Buffer{}, cap::Buffer{0, {0xC0031500u, 8, 1, 1, 1}}});
    doorbell.ring_offset = 40;
    cap::Job flip;
    flip.queue = 0;
    flip.start = 3;
    flip.pairs.push_back({cap::Buffer{}, cap::Buffer{0x2'0000'B000ull, {0xC0001000u, 7}}});
    flip.flip = true;
    flip.frame = 1201;
    flip.display = 0x2'4000'0000ull;
    flip.width = 1920;
    flip.height = 1080;
    flip.bgra = true;
    c.jobs = {draw, doorbell, flip};
    c.gds.assign(64 * 1024, 0);
    c.gds[100] = 0x42;

    const std::string path = temp_file("commands.bin");
    cap::write_commands(path, c);
    const cap::Capture r = cap::read_commands(path);
    CHECK_EQ(r.first_frame, uint64_t{1200});
    CHECK_EQ(r.last_frame, uint64_t{1201});
    CHECK_EQ(r.queues.size(), std::size_t{2});
    CHECK(r.queues[0].graphics);
    CHECK(!r.queues[1].graphics);
    CHECK_EQ(r.queues[1].pipe, uint32_t{2});
    CHECK_EQ(r.queues[1].queue, uint32_t{5});
    CHECK_EQ(r.queues[1].read_ptr, uint64_t{0x2'1234'5670ull});
    CHECK(r.queues[0].state.regs == g.state.regs);
    CHECK(r.queues[0].state.ce_ram == g.state.ce_ram);
    CHECK(r.queues[1].state.ce_ram.empty());
    CHECK_EQ(r.queues[0].state.occlusion_count, g.state.occlusion_count);
    CHECK_EQ(r.queues[0].state.pipeline_stat_count, g.state.pipeline_stat_count);
    CHECK_EQ(r.queues[0].state.indirect_args, g.state.indirect_args);
    CHECK_EQ(r.queues[0].state.index_base, g.state.index_base);
    CHECK_EQ(r.queues[0].state.draws, g.state.draws);
    CHECK_EQ(r.queues[0].state.dispatches, g.state.dispatches);
    CHECK_EQ(r.queues[0].state.index_type, uint32_t{1});
    CHECK_EQ(r.queues[0].state.instances, uint32_t{3});
    CHECK_EQ(r.queues[0].state.index_count, uint32_t{999});
    CHECK_EQ(r.jobs.size(), std::size_t{3});
    CHECK_EQ(r.jobs[0].pairs.size(), std::size_t{2});
    CHECK_EQ(r.jobs[0].pairs[0].first.guest, uint64_t{0x2'0000'8000ull});
    CHECK(r.jobs[0].pairs[0].first.words == draw.pairs[0].first.words);
    CHECK(r.jobs[0].pairs[0].second.words == draw.pairs[0].second.words);
    CHECK(r.jobs[0].pairs[1].first.words.empty());
    CHECK_EQ(r.jobs[0].pairs[1].second.guest, uint64_t{0x2'0000'A000ull});
    CHECK_EQ(r.jobs[0].waits.size(), std::size_t{2});
    CHECK_EQ(r.jobs[0].waits[1].ordinal, uint32_t{3});
    CHECK_EQ(r.jobs[0].waits[1].resume, uint64_t{4});
    CHECK(!r.jobs[0].waits[0].held);
    CHECK(r.jobs[0].waits[1].held);
    CHECK_EQ(r.jobs[0].indirect.size(), std::size_t{1});
    CHECK_EQ(r.jobs[0].indirect[0].guest, uint64_t{0x2'0001'0000ull});
    CHECK(r.jobs[0].indirect[0].words == draw.indirect[0].words);
    CHECK(r.jobs[1].indirect.empty());
    CHECK_EQ(r.jobs[1].queue, uint32_t{1});
    CHECK_EQ(r.jobs[1].start, uint64_t{1});
    CHECK_EQ(r.jobs[1].ring_offset, uint32_t{40});
    CHECK(!r.jobs[1].flip);
    CHECK(r.jobs[2].flip);
    CHECK_EQ(r.jobs[2].frame, uint64_t{1201});
    CHECK_EQ(r.jobs[2].display, uint64_t{0x2'4000'0000ull});
    CHECK_EQ(r.jobs[2].width, uint32_t{1920});
    CHECK_EQ(r.jobs[2].height, uint32_t{1080});
    CHECK(r.jobs[2].bgra);
    CHECK(r.gds == c.gds);
}

TEST_CASE(commands_reader_refuses_cut_foreign_and_inconsistent_files) {
    cap::Capture c;
    cap::Queue g;
    g.state = sample_state(3);
    c.queues = {g};
    cap::Job j;
    j.pairs.push_back({cap::Buffer{}, cap::Buffer{0x1000, std::vector<uint32_t>(64, 0xC0001000u)}});
    c.jobs = {j};
    const std::string path = temp_file("commands_cut.bin");
    cap::write_commands(path, c);
    const uintmax_t size = fs::file_size(path);
    truncate_file(path, size - 9);
    CHECK(throws([&] { cap::read_commands(path); }));
    // A submission on a queue the capture does not have.
    c.jobs[0].queue = 1;
    cap::write_commands(path, c);
    CHECK(throws([&] { cap::read_commands(path); }));
    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f << "PS4RLMEM and more";
    }
    CHECK(throws([&] { cap::read_commands(path); }));
}

int main() { return tf::run_all(); }
