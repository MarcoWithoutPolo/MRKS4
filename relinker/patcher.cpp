#include "patcher.hpp"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <cstdio>
#include <set>
#include <string>

#include "ps4/runtime_abi.hpp"
#include "x86_code.hpp"

namespace ps4rl {
namespace {

std::string hex(std::uint64_t v) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
    return buf;
}

const ZydisDecoder& decoder() {
    static const ZydisDecoder d = [] {
        ZydisDecoder dec;
        ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
        return dec;
    }();
    return d;
}

bool decode_raw(std::span<const std::uint8_t> code, ZydisDecodedInstruction& insn) {
    return ZYAN_SUCCESS(
        ZydisDecoderDecodeInstruction(&decoder(), nullptr, code.data(), code.size(), &insn));
}

Instruction to_instruction(const ZydisDecodedInstruction& insn, std::uint64_t vaddr) {
    Instruction out;
    out.vaddr = vaddr;
    out.length = insn.length;
    if (insn.attributes & ZYDIS_ATTRIB_IS_RELATIVE) {
        if (insn.raw.imm[0].is_relative || insn.raw.imm[1].is_relative) {
            const auto& imm = insn.raw.imm[0].is_relative ? insn.raw.imm[0] : insn.raw.imm[1];
            out.relative_branch = true;
            out.branch_target = vaddr + insn.length + static_cast<std::uint64_t>(imm.value.s);
        } else {
            out.rip_relative = true;
            out.disp_offset = insn.raw.disp.offset;
        }
    }
    out.is_call = insn.meta.category == ZYDIS_CATEGORY_CALL;
    out.ends_flow = insn.meta.category == ZYDIS_CATEGORY_RET ||
                    insn.meta.category == ZYDIS_CATEGORY_UNCOND_BR ||
                    insn.mnemonic == ZYDIS_MNEMONIC_UD2 || insn.mnemonic == ZYDIS_MNEMONIC_INT3 ||
                    insn.mnemonic == ZYDIS_MNEMONIC_HLT;
    return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// 1. Byte scan
// ---------------------------------------------------------------------------
std::vector<PatchSite> scan_code(std::span<const std::uint8_t> code, std::uint64_t vaddr,
                                 std::uint64_t file_offset) {
    std::vector<PatchSite> sites;
    const std::size_t n = code.size();
    std::size_t i = 0;
    while (i < n) {
        // syscall: 0F 05
        if (i + 1 < n && code[i] == 0x0F && code[i + 1] == 0x05) {
            sites.push_back({PatchKind::Syscall, vaddr + i, file_offset + i, 2, 0, 0});
            i += 2;
            continue;
        }

        // fs-segment load: 64 [REX.W 48-4F] 8B ModRM(mod=00, rm=100) SIB(0x25) disp32
        if (code[i] == 0x64) {
            std::size_t p = i + 1;
            std::uint8_t rex = 0;
            if (p < n && (code[p] & 0xF0) == 0x40) rex = code[p++];
            const bool rex_w = (rex & 0x08) != 0;
            // Need opcode, ModRM, SIB and a 4-byte displacement: p .. p+6 inclusive.
            if (rex_w && p + 7 <= n && code[p] == 0x8B) {
                const std::uint8_t modrm = code[p + 1];
                const std::uint8_t sib = code[p + 2];
                if ((modrm & 0xC7) == 0x04 && sib == 0x25) {
                    const std::uint32_t disp = static_cast<std::uint32_t>(code[p + 3]) |
                                               (static_cast<std::uint32_t>(code[p + 4]) << 8) |
                                               (static_cast<std::uint32_t>(code[p + 5]) << 16) |
                                               (static_cast<std::uint32_t>(code[p + 6]) << 24);
                    PatchSite s;
                    s.kind = PatchKind::FsTlsLoad;
                    s.vaddr = vaddr + i;
                    s.file_offset = file_offset + i;
                    s.length = static_cast<std::uint8_t>(p + 7 - i);
                    // REX.R (bit 2) extends ModRM.reg to r8-r15.
                    s.dest_reg = static_cast<std::uint8_t>(((modrm >> 3) & 7) | ((rex & 0x04) << 1));
                    s.displacement = static_cast<std::int32_t>(disp);
                    sites.push_back(s);
                    i += s.length;
                    continue;
                }
            }
        }
        ++i;
    }
    return sites;
}

std::vector<PatchSite> scan_image(const ElfImage& image) {
    std::vector<PatchSite> all;
    for (const auto& ph : image.program_headers()) {
        if (!ph.is_mapped() || !ph.is_executable() || ph.filesz == 0) continue;
        auto sites = scan_code(image.segment_data(ph), ph.vaddr, ph.offset);
        all.insert(all.end(), sites.begin(), sites.end());
    }
    return all;
}

std::string_view patch_kind_name(PatchKind kind) {
    switch (kind) {
        case PatchKind::Syscall: return "syscall";
        case PatchKind::FsTlsLoad: return "fs-tls-load";
    }
    return "unknown";
}

// ---------------------------------------------------------------------------
// 2. Linear sweep
// ---------------------------------------------------------------------------
CodeMap CodeMap::build(const ElfImage& image) {
    CodeMap map;
    for (const auto& ph : image.program_headers()) {
        if (!ph.is_mapped() || !ph.is_executable() || ph.filesz == 0) continue;
        const auto data = image.segment_data(ph);
        Region r;
        r.vaddr = ph.vaddr;
        r.code.assign(data.begin(), data.end());
        map.regions_.push_back(std::move(r));
    }
    std::sort(map.regions_.begin(), map.regions_.end(),
              [](const Region& a, const Region& b) { return a.vaddr < b.vaddr; });
    for (auto& r : map.regions_) map.sweep(r);

    // Addresses reached indirectly that the sweep cannot see.
    map.add_branch_target(image.header().entry);
    for (const auto& rel : image.relocations()) {
        if (rel.type == elf::R_X86_64_RELATIVE) {
            map.add_branch_target(static_cast<std::uint64_t>(rel.addend));
        } else if (rel.symbol_defined && rel.symbol_type == elf::STT_FUNC) {
            map.add_branch_target(rel.symbol_value);
        }
    }
    return map;
}

CodeMap CodeMap::from_code(std::span<const std::uint8_t> code, std::uint64_t vaddr) {
    CodeMap map;
    Region r;
    r.vaddr = vaddr;
    r.code.assign(code.begin(), code.end());
    map.regions_.push_back(std::move(r));
    map.sweep(map.regions_.back());
    return map;
}

void CodeMap::sweep(Region& r) {
    const std::size_t n = r.code.size();
    r.starts.assign(n, false);
    r.targets.assign(n, false);
    std::vector<std::uint64_t> targets;
    std::size_t off = 0;
    while (off < n) {
        ZydisDecodedInstruction insn;
        if (!decode_raw(std::span(r.code).subspan(off), insn)) {
            ++undecodable_bytes_;  // data in code or padding: resynchronise on the next byte
            ++off;
            continue;
        }
        r.starts[off] = true;
        ++instruction_count_;
        const Instruction i = to_instruction(insn, r.vaddr + off);
        if (i.relative_branch) targets.push_back(i.branch_target);
        off += insn.length;
    }
    for (std::uint64_t t : targets) {
        if (t >= r.vaddr && t - r.vaddr < n) r.targets[t - r.vaddr] = true;
    }
    // Branches from one executable segment into another.
    for (std::uint64_t t : targets) {
        if (!(t >= r.vaddr && t - r.vaddr < n)) add_branch_target(t);
    }
}

const CodeMap::Region* CodeMap::region_for(std::uint64_t vaddr) const {
    for (const auto& r : regions_) {
        if (vaddr >= r.vaddr && vaddr - r.vaddr < r.code.size()) return &r;
    }
    return nullptr;
}

void CodeMap::add_branch_target(std::uint64_t vaddr) {
    for (auto& r : regions_) {
        if (vaddr >= r.vaddr && vaddr - r.vaddr < r.code.size()) {
            if (!r.targets.empty()) r.targets[vaddr - r.vaddr] = true;
            return;
        }
    }
}

bool CodeMap::is_instruction_start(std::uint64_t vaddr) const {
    const Region* r = region_for(vaddr);
    return r != nullptr && r->starts[vaddr - r->vaddr];
}

bool CodeMap::is_branch_target(std::uint64_t vaddr) const {
    const Region* r = region_for(vaddr);
    return r != nullptr && r->targets[vaddr - r->vaddr];
}

std::optional<Instruction> CodeMap::decode(std::uint64_t vaddr) const {
    const Region* r = region_for(vaddr);
    if (r == nullptr || !r->starts[vaddr - r->vaddr]) return std::nullopt;
    ZydisDecodedInstruction insn;
    if (!decode_raw(std::span(r->code).subspan(vaddr - r->vaddr), insn)) return std::nullopt;
    return to_instruction(insn, vaddr);
}

std::optional<std::uint64_t> CodeMap::previous_instruction(std::uint64_t vaddr) const {
    const Region* r = region_for(vaddr);
    if (r == nullptr) return std::nullopt;
    const std::uint64_t off = vaddr - r->vaddr;
    // x86 instructions are at most 15 bytes long.
    for (std::uint64_t back = 1; back <= 15 && back <= off; ++back) {
        if (r->starts[off - back]) {
            const auto prev = decode(vaddr - back);
            if (prev && prev->length == back) return vaddr - back;
            return std::nullopt;  // undecodable gap before vaddr
        }
    }
    return std::nullopt;
}

std::span<const std::uint8_t> CodeMap::bytes(std::uint64_t vaddr, std::size_t size) const {
    const Region* r = region_for(vaddr);
    if (r == nullptr) return {};
    const std::uint64_t off = vaddr - r->vaddr;
    if (size > r->code.size() - off) return {};
    return std::span(r->code).subspan(off, size);
}

// ---------------------------------------------------------------------------
// 3. Verification
// ---------------------------------------------------------------------------
SiteVerification verify_patch_sites(const CodeMap& map, std::span<const PatchSite> candidates) {
    SiteVerification out;
    for (const PatchSite& c : candidates) {
        auto reject = [&](std::string why) { out.rejected.push_back({c, std::move(why)}); };
        if (!map.contains(c.vaddr)) {
            reject("outside the disassembled code");
            continue;
        }
        if (!map.is_instruction_start(c.vaddr)) {
            reject("not an instruction boundary (bytes belong to another instruction)");
            continue;
        }
        // Up to 15 bytes (the x86 maximum), fewer at the end of the segment.
        std::size_t avail = 15;
        while (avail > 0 && map.bytes(c.vaddr, avail).empty()) --avail;
        const auto code = map.bytes(c.vaddr, avail);
        ZydisDecodedInstruction insn;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (code.empty() ||
            !ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder(), code.data(), code.size(), &insn, ops))) {
            reject("Zydis could not decode the instruction");
            continue;
        }

        PatchSite s = c;
        s.length = insn.length;
        if (c.kind == PatchKind::Syscall) {
            if (insn.mnemonic != ZYDIS_MNEMONIC_SYSCALL) {
                reject("decodes as a different instruction");
                continue;
            }
        } else {
            const bool ok = insn.mnemonic == ZYDIS_MNEMONIC_MOV && insn.operand_width == 64 &&
                            insn.operand_count_visible == 2 &&
                            ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                            ZydisRegisterGetClass(ops[0].reg.value) == ZYDIS_REGCLASS_GPR64 &&
                            ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY &&
                            ops[1].mem.segment == ZYDIS_REGISTER_FS &&
                            ops[1].mem.base == ZYDIS_REGISTER_NONE &&
                            ops[1].mem.index == ZYDIS_REGISTER_NONE && insn.raw.disp.size == 32;
            if (!ok) {
                reject("not a `mov r64, qword ptr fs:[disp32]`");
                continue;
            }
            s.dest_reg = static_cast<std::uint8_t>(ZydisRegisterGetId(ops[0].reg.value));
            s.displacement = static_cast<std::int32_t>(ops[1].mem.disp.value);
        }
        out.confirmed.push_back(s);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 4. Rewriting
// ---------------------------------------------------------------------------
namespace {

constexpr std::size_t kJmpSize = 5;

struct Window {
    std::vector<Instruction> insns;  // consecutive, includes the site
    std::size_t site = 0;            // index of the patch site in insns
    std::uint64_t begin() const { return insns.front().vaddr; }
    std::uint64_t end() const { return insns.back().vaddr + insns.back().length; }
};

/// Emits the call into a libkernel trap hook. Saves every GPR, rflags and xmm0-15 (the
/// hook is ordinary compiled code for either host ABI), skips the System V red zone, aligns
/// the stack and passes (GuestFrame*, info) in both rcx/rdx (Win64) and rdi/rsi (SysV).
void emit_hook_call(x86::CodeBuffer& c, std::uint64_t hook_slot, std::uint64_t info) {
    c.raw({0x48, 0x8D, 0x64, 0x24, 0x80});  // lea rsp, [rsp-128]
    c.u8(0x9C);                             // pushfq
    for (unsigned r : ps4::rt::kPushOrder) c.push(r);
    c.raw({0x48, 0x81, 0xEC, 0x00, 0x01, 0x00, 0x00});  // sub rsp, 256
    for (unsigned x = 0; x < 16; ++x) c.movdqu_rsp(x, 16 * x, /*store=*/true);
    c.raw({0x48, 0x89, 0xE3});  // mov rbx, rsp      (frame; rbx is callee-saved)
    c.raw({0x48, 0x83, 0xE4, 0xF0});  // and rsp, -16
    c.raw({0x48, 0x83, 0xEC, 0x20});  // sub rsp, 32    (Win64 shadow space)
    c.raw({0x48, 0x89, 0xD9});  // mov rcx, rbx
    c.raw({0x48, 0x89, 0xDF});  // mov rdi, rbx
    c.mov_imm64(2, info);       // mov rdx, info
    c.raw({0x48, 0x89, 0xD6});  // mov rsi, rdx
    c.mov_imm64(0, hook_slot);  // mov rax, &slot
    c.raw({0xFF, 0x10});        // call qword ptr [rax]
    c.raw({0x48, 0x89, 0xDC});  // mov rsp, rbx
    for (unsigned x = 0; x < 16; ++x) c.movdqu_rsp(x, 16 * x, /*store=*/false);
    c.raw({0x48, 0x81, 0xC4, 0x00, 0x01, 0x00, 0x00});  // add rsp, 256
    for (int i = 14; i >= 0; --i) c.pop(ps4::rt::kPushOrder[i]);
    c.u8(0x9D);                                             // popfq
    c.raw({0x48, 0x8D, 0xA4, 0x24, 0x80, 0x00, 0x00, 0x00});  // lea rsp, [rsp+128]
}

/// Checks that a window can be moved into a trampoline. Returns an error or "".
std::string window_problem(const CodeMap& map, const Window& w,
                           const std::set<std::uint64_t>& site_addrs) {
    std::size_t len = 0;
    for (std::size_t i = 0; i < w.insns.size(); ++i) {
        const Instruction& in = w.insns[i];
        len += in.length;
        if (i > 0 && map.is_branch_target(in.vaddr)) {
            return "branch target " + hex(in.vaddr) + " inside the replaced bytes";
        }
        if (i == w.site) continue;
        if (site_addrs.count(in.vaddr)) return "neighbouring patch site in the window";
        if (in.relative_branch || in.is_call) {
            return "neighbouring relative branch/call at " + hex(in.vaddr);
        }
        if (in.ends_flow && i + 1 != w.insns.size()) return "control flow ends inside the window";
    }
    if (w.insns[w.site].ends_flow && w.site + 1 != w.insns.size()) {
        return "control flow ends inside the window";
    }
    if (len < kJmpSize) return "window shorter than a 5-byte jmp";
    return {};
}

std::optional<Window> make_window(const CodeMap& map, const Instruction& site, int back,
                                  int forward) {
    Window w;
    std::vector<Instruction> before;
    std::uint64_t cur = site.vaddr;
    for (int i = 0; i < back; ++i) {
        const auto prev = map.previous_instruction(cur);
        if (!prev) return std::nullopt;
        const auto insn = map.decode(*prev);
        if (!insn) return std::nullopt;
        before.insert(before.begin(), *insn);
        cur = *prev;
    }
    w.insns = before;
    w.site = w.insns.size();
    w.insns.push_back(site);
    std::uint64_t next = site.vaddr + site.length;
    for (int i = 0; i < forward; ++i) {
        const auto insn = map.decode(next);
        if (!insn) return std::nullopt;
        w.insns.push_back(*insn);
        next += insn->length;
    }
    return w;
}

}  // namespace

RewriteResult rewrite_patch_sites(const CodeMap& map, std::span<const PatchSite> confirmed,
                                  const TrampolineConfig& cfg) {
    RewriteResult out;
    x86::CodeBuffer code;

    std::vector<PatchSite> sites(confirmed.begin(), confirmed.end());
    std::sort(sites.begin(), sites.end(),
              [](const PatchSite& a, const PatchSite& b) { return a.vaddr < b.vaddr; });
    std::set<std::uint64_t> site_addrs;
    for (const auto& s : sites) site_addrs.insert(s.vaddr);

    std::uint64_t claimed_until = 0;  // windows must not overlap
    for (const PatchSite& s : sites) {
        auto reject = [&](std::string why) { out.unpatchable.push_back({s, std::move(why)}); };
        const auto site_insn = map.decode(s.vaddr);
        if (!site_insn || site_insn->length != s.length) {
            reject("site is not a decoded instruction of the expected length");
            continue;
        }
        if (s.kind == PatchKind::FsTlsLoad && s.dest_reg == 4) {
            reject("fs load into rsp is not supported");
            continue;
        }

        // Candidate windows, preferring instructions *before* the site (syscall wrappers
        // are typically `mov eax, N; mov r10, rcx; syscall; jb error`).
        static constexpr std::pair<int, int> kShapes[] = {
            {0, 0}, {1, 0}, {2, 0}, {3, 0}, {0, 1}, {0, 2}, {0, 3}, {1, 1}, {1, 2}, {2, 1}};
        std::optional<Window> chosen;
        std::string last_problem = "no window found";
        for (auto [back, fwd] : kShapes) {
            if (site_insn->length >= kJmpSize && (back != 0 || fwd != 0)) break;
            auto w = make_window(map, *site_insn, back, fwd);
            if (!w) continue;
            std::size_t len = w->end() - w->begin();
            if (len < kJmpSize) continue;
            if (w->begin() < claimed_until) {
                last_problem = "overlaps the previous patch window";
                continue;
            }
            const std::string problem = window_problem(map, *w, site_addrs);
            if (problem.empty()) {
                chosen = std::move(w);
                break;
            }
            last_problem = problem;
        }
        if (!chosen) {
            reject(last_problem);
            continue;
        }

        // Trampoline: displaced instructions with the site replaced by the hook call.
        const std::uint64_t tramp = cfg.base + code.size();
        for (std::size_t i = 0; i < chosen->insns.size(); ++i) {
            const Instruction& in = chosen->insns[i];
            if (i == chosen->site) {
                if (s.kind == PatchKind::Syscall) {
                    emit_hook_call(code, cfg.syscall_hook_slot, s.vaddr + cfg.load_bias);
                } else {
                    emit_hook_call(code, cfg.fs_load_hook_slot,
                                   ps4::rt::encode_fs_load(s.dest_reg, s.displacement));
                }
                continue;
            }
            const auto original = map.bytes(in.vaddr, in.length);
            const std::size_t at = code.size();
            code.raw(original);
            if (in.rip_relative) {
                // Keep [rip + disp] pointing at the same absolute address.
                std::int32_t disp = 0;
                for (int b = 0; b < 4; ++b) {
                    disp |= static_cast<std::int32_t>(original[in.disp_offset + b]) << (8 * b);
                }
                const std::uint64_t target = in.vaddr + cfg.load_bias + in.length +
                                             static_cast<std::uint64_t>(static_cast<std::int64_t>(disp));
                const std::uint64_t new_next = cfg.base + at + in.length;
                const std::int32_t new_disp = x86::CodeBuffer::rel32(new_next, target);
                for (int b = 0; b < 4; ++b) {
                    code.bytes[at + in.disp_offset + b] =
                        static_cast<std::uint8_t>(static_cast<std::uint32_t>(new_disp) >> (8 * b));
                }
            }
        }
        if (!chosen->insns.back().ends_flow) {
            code.jmp_abs(cfg.base + code.size(), chosen->end() + cfg.load_bias);
        }
        code.align(16);

        CodeEdit edit;
        edit.vaddr = chosen->begin();
        edit.bytes = x86::jmp_rel32(chosen->begin() + cfg.load_bias, tramp);
        edit.bytes.resize(chosen->end() - chosen->begin(), 0xCC);  // int3: unreachable filler
        out.edits.push_back(std::move(edit));
        out.patched.push_back(s);
        claimed_until = chosen->end();
    }
    out.trampolines = std::move(code.bytes);
    return out;
}

}  // namespace ps4rl
