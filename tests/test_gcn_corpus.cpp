// Tests for the offline shader-corpus survey (tools/gcn_corpus.hpp, the ps4rl_gcn_corpus tool).
//
// The programs are synthetic: each stands for one way a dumped program can fare - translated,
// blocked by a missing instruction behind a table load, blocked by a descriptor the shader
// computes, blocked for one descriptor shape only, a vertex shader whose fetch shader was not
// dumped, and one that does not decode.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "../tools/gcn_corpus.hpp"
#include "test_framework.hpp"

namespace corpus = ps4rl::gcn_corpus;

namespace {

constexpr uint32_t kEndpgm = 0xBF810000u;
uint32_t sop1(uint32_t op, uint32_t sdst, uint32_t ssrc0) { return (0x17Du << 23) | (sdst << 16) | (op << 8) | ssrc0; }
uint32_t sop2(uint32_t op, uint32_t sdst, uint32_t s0, uint32_t s1) { return (2u << 30) | (op << 23) | (sdst << 16) | (s1 << 8) | s0; }
uint32_t sopp(uint32_t op, uint16_t imm) { return (0x17Fu << 23) | (op << 16) | imm; }
uint32_t smrd(uint32_t op, uint32_t sdst, uint32_t sbase_pair, uint32_t offset) {
    return (0x18u << 27) | (op << 22) | (sdst << 15) | (sbase_pair << 9) | (1u << 8) | offset;
}
uint32_t vop1(uint32_t op, uint32_t vdst, uint32_t src0) { return (0x3Fu << 25) | (vdst << 17) | (op << 9) | src0; }
uint32_t vintrp(uint32_t op, uint32_t vdst, uint32_t vsrc, uint32_t attr, uint32_t chan) {
    return (0x32u << 26) | (vdst << 18) | (op << 16) | (attr << 10) | (chan << 8) | vsrc;
}
std::vector<uint32_t> exp(uint32_t target, uint32_t en, std::vector<uint32_t> v) {
    v.resize(4, 0);
    return {(0x3Eu << 26) | (1u << 12) | (1u << 11) | (target << 4) | en, (v[3] << 24) | (v[2] << 16) | (v[1] << 8) | v[0]};
}
// T# in s[4 * srsrc_quad ...], S# in s[8:11].
std::vector<uint32_t> mimg(uint32_t op, uint32_t dmask, uint32_t vdata, uint32_t vaddr, uint32_t srsrc_quad = 0) {
    return {(0x3Cu << 26) | (op << 18) | (dmask << 8), (2u << 21) | (srsrc_quad << 16) | (vdata << 8) | vaddr};
}
void append(std::vector<uint32_t>& v, const std::vector<uint32_t>& w) { v.insert(v.end(), w.begin(), w.end()); }

// A pixel shader: v2, v3 = attribute 0 x, y; `body`; v8..v11 to MRT 0.
std::vector<uint32_t> pixel(const std::vector<uint32_t>& body) {
    std::vector<uint32_t> w = {vintrp(0, 2, 0, 0, 0), vintrp(1, 2, 1, 0, 0), vintrp(0, 3, 0, 0, 1), vintrp(1, 3, 1, 0, 1)};
    append(w, body);
    append(w, exp(0, 0xF, {8, 9, 10, 11}));
    w.push_back(kEndpgm);
    return w;
}

corpus::Corpus synthetic() {
    corpus::Corpus c;
    // Translates: v_mov_b32 v1, 1.0; exp pos0.
    std::vector<uint32_t> plain = {vop1(1, 1, 242)};
    append(plain, exp(12, 0xF, {1, 1, 1, 1}));
    plain.push_back(kEndpgm);
    c.add_program("vs_0000000000000001", "a", plain);
    // Translates: a sample through the T# in s[0:7] and the S# in s[8:11].
    c.add_program("ps_0000000000000002", "a", pixel(mimg(32, 0xF, 8, 2)));
    // A texel load: fine on every image type but a cube.
    c.add_program("ps_0000000000000003", "a", pixel(mimg(0, 0xF, 8, 2)));
    // A table load through the user-data pointer s[0:1], then S_SETHALT, which has no
    // translation: the survey gets past the load to it.
    c.add_program("cs_0000000000000004", "a", {smrd(2, 4, 0, 0), sopp(12, 0x7F), sopp(13, 0), kEndpgm});
    // A T# in s[16:23] whose first word the shader computes (s_add_u32 s16, s0, 1).
    c.add_program("cs_0000000000000005", "b", {sop2(0, 16, 0, 129), mimg(0, 1, 1, 0, 4)[0], mimg(0, 1, 1, 0, 4)[1], kEndpgm});
    // Calls a fetch shader that was not dumped.
    std::vector<uint32_t> calls = {sop1(33, 0, 0)};  // s_swappc_b64 s[0:1], s[0:1]
    append(calls, exp(12, 0xF, {4, 5, 6, 7}));
    calls.push_back(kEndpgm);
    c.add_program("vs_0000000000000006", "b", calls);
    // The same call, with its fetch shader: a V# from the table at s[2:3], one attribute, return.
    c.add_program("vs_0000000000000007", "b", calls);
    c.add_fetch("0000000000000007", {smrd(2, 8, 1, 0), (0x38u << 26) | (3u << 18) | (1u << 13), (128u << 24) | (2u << 16) | (4u << 8) | 0u,
                                     sopp(12, 0x0F70), sop1(32, 0, 0)});
    // No S_ENDPGM: does not decode.
    c.add_program("ps_0000000000000008", "b", {vop1(1, 1, 242)});
    // The same program found again in another folder counts once.
    c.add_program("vs_0000000000000001", "c", plain);
    return c;
}

const corpus::Group* find(const std::vector<corpus::Group>& groups, const std::string& what) {
    for (const auto& g : groups) {
        if (g.what == what) return &g;
    }
    return nullptr;
}

bool names(const corpus::Group* g, const std::string& program) {
    return g != nullptr && std::any_of(g->entries.begin(), g->entries.end(), [&](const corpus::Entry& e) { return e.program == program; });
}

}  // namespace

TEST_CASE(reason_kind_and_detail) {
    const std::string r = "GCN translate: IMAGE_SAMPLE_LZ is not translated yet (image descriptor in s24 was computed by the shader)";
    CHECK_EQ(corpus::reason_kind(r), std::string("GCN translate: IMAGE_SAMPLE_LZ is not translated yet"));
    CHECK_EQ(corpus::reason_detail(r), std::string("image descriptor in sNN was computed by the shader"));
    CHECK_EQ(corpus::reason_detail("table of 4 dwords at 0x1234abc is not readable (at 0x10)"), std::string("at 0x.."));
    CHECK_EQ(corpus::reason_detail("no detail"), std::string());
    CHECK_EQ(corpus::reason_detail("x (s_load in vs1)"), std::string("s_load in vs1"));  // not a register: kept
}

TEST_CASE(shape_word_fields) {
    // A 2D float image of data format 4: T# type, number and data format, V# format, selects.
    const uint32_t w = corpus::shape_word(9, 3, 4, 14, 7);
    CHECK_EQ(w >> 28, 9u);                 // T# word 3 type
    CHECK_EQ((w >> 26) & 0xFu, 7u);        // T# word 1 number format: float
    CHECK_EQ((w >> 20) & 0x3Fu, 4u);       // T# word 1 data format
    CHECK_EQ((w >> 15) & 0xFu, 14u);       // V# data format 32_32_32_32
    CHECK_EQ((w >> 12) & 7u, 7u);          // V# number format float; S# compare: always
    CHECK_EQ(w & 0xFFFu, 04u | 05u << 3 | 06u << 6 | 07u << 9);
    CHECK_EQ((corpus::shape_word(9, 0, 4, 14, 7) >> 26) & 0xFu, 4u);  // uint
    CHECK_EQ((corpus::shape_word(9, 1, 4, 14, 7) >> 26) & 0xFu, 5u);  // sint
}

TEST_CASE(survey_ranks_what_blocks_programs) {
    const corpus::Corpus c = synthetic();
    const auto programs = c.programs();
    CHECK_EQ(programs.size(), 8u);
    corpus::Options options;
    options.jobs = 2;
    // (Three of the profiles, so that the counts below do not move with the default set.)
    options.profiles.erase(std::remove_if(options.profiles.begin(), options.profiles.end(),
                                          [](const corpus::Profile& p) { return p.name != "zeros" && p.name != "tex2d" && p.name != "cube"; }),
                           options.profiles.end());
    CHECK_EQ(options.profiles.size(), 3u);
#ifdef PS4RL_SPIRV_VAL
    options.spirv_val = PS4RL_SPIRV_VAL;
    options.scratch = (std::filesystem::temp_directory_path() / "ps4rl_gcn_corpus_test").string();
#endif
    const corpus::Report r = corpus::survey(programs, options);
    CHECK_EQ(r.programs, 8u);
    CHECK_EQ(r.by_kind[0], 3u);
    CHECK_EQ(r.by_kind[1], 3u);
    CHECK_EQ(r.by_kind[2], 2u);
    CHECK_EQ(r.with_fetch, 1u);
    CHECK_EQ(r.translated, 3u);  // vs 1, ps 2, vs 7
    CHECK_EQ(r.blocked, 4u);     // ps 3, cs 4, cs 5, vs 6

    // Gaps: what fails for null descriptors or for every bound shape.
    const corpus::Group* halt = find(r.gaps, "GCN translate: S_SETHALT is not translated yet");
    CHECK(names(halt, "cs_0000000000000004"));
    const corpus::Group* computed = find(r.gaps, "GCN translate: IMAGE_LOAD is not translated yet");
    CHECK(names(computed, "cs_0000000000000005"));
    CHECK(computed != nullptr && corpus::reason_detail(computed->entries[0].reason) == "image descriptor in sNN was computed by the shader");
    // A failure for one shape only needs a real draw's values; it is not a gap.
    CHECK(!names(computed, "ps_0000000000000003"));
    const corpus::Group* cube = find(r.needs_draw_values, "loads from cube images");
    CHECK(names(cube, "ps_0000000000000003"));
    CHECK(cube != nullptr && cube->entries[0].profiles == "cube");
    CHECK(cube != nullptr && cube->entries[0].reason.find("IMAGE_LOAD") != std::string::npos);
    // The missing fetch shader and the undecodable program are reported apart.
    CHECK_EQ(r.missing_inputs.size(), 1u);
    CHECK(names(&r.missing_inputs[0], "vs_0000000000000006"));
    CHECK_EQ(r.undecodable.size(), 1u);
    CHECK(names(&r.undecodable[0], "ps_0000000000000008"));

    // The histogram counts instructions with no translation at all, not those refused for a
    // reason (IMAGE_LOAD above).
    CHECK_EQ(r.untranslated.size(), 1u);
    CHECK_EQ(r.untranslated[0].name, std::string("S_SETHALT"));
    CHECK_EQ(r.untranslated[0].programs, 1u);

    // One row per program and profile (one for the undecodable program).
    CHECK_EQ(r.rows.size(), 7 * r.profiles.size() + 1);
#ifdef PS4RL_SPIRV_VAL
    CHECK(r.modules_validated > 0);
    for (const auto& g : r.invalid_spirv) std::fprintf(stderr, "invalid: %s (%s)\n", g.what.c_str(), g.entries[0].program.c_str());
    CHECK(r.invalid_spirv.empty());
#endif

    const std::string text = corpus::format(r);
    CHECK(text.find("S_SETHALT") != std::string::npos);
    CHECK(text.find("(image descriptor in sNN was computed by the shader)") != std::string::npos);
    CHECK(text.find("Needs real draw values") != std::string::npos);
    CHECK(text.find("ps_0000000000000003 [a: cube]") != std::string::npos);
}

TEST_CASE(corpus_reads_dump_folders) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "ps4rl_gcn_corpus_folders";
    fs::remove_all(root);
    fs::create_directories(root / "one");
    fs::create_directories(root / "two");
    auto write = [](const fs::path& p, const std::vector<uint32_t>& words) {
        std::ofstream out(p, std::ios::binary);
        for (const uint32_t w : words) {
            const char b[4] = {static_cast<char>(w), static_cast<char>(w >> 8), static_cast<char>(w >> 16), static_cast<char>(w >> 24)};
            out.write(b, 4);
        }
    };
    const std::vector<uint32_t> plain = {vop1(1, 1, 242), exp(12, 0xF, {1, 1, 1, 1})[0], exp(12, 0xF, {1, 1, 1, 1})[1], kEndpgm};
    write(root / "one" / "vs_00000000000000aa.bin", plain);
    write(root / "two" / "vs_00000000000000aa.bin", plain);  // the same program: once
    write(root / "two" / "ps_00000000000000bb.bin", pixel({}));
    write(root / "two" / "fetch_00000000000000aa.bin", {sop1(32, 0, 0)});
    write(root / "two" / "notes_00000000000000cc.bin", plain);  // not a program dump: skipped
    { std::ofstream(root / "two" / "vs_00000000000000aa.dis") << "text"; }
    corpus::Corpus c;
    c.add_folder(root / "one");
    c.add_folder(root / "two");
    c.add_folder(root / "missing");
    CHECK_EQ(c.folders, 2u);
    CHECK_EQ(c.program_files, 3u);
    CHECK_EQ(c.fetch_files, 1u);
    CHECK_EQ(c.problems.size(), 1u);
    const auto programs = c.programs();
    CHECK_EQ(programs.size(), 2u);
    CHECK_EQ(programs[1].name, std::string("vs_00000000000000aa"));
    CHECK(programs[1].has_fetch);
    CHECK(programs[1].origin.find("one") != std::string::npos);
    CHECK(programs[1].words == plain);
    fs::remove_all(root);
}

int main() { return tf::run_all(); }
