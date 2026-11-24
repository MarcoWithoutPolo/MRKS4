#pragma once
// Tiny x86-64 machine-code writer for the fixed instruction sequences the relinker emits
// (trampolines, entry and import stubs). Encodings are written out by hand and checked by
// tests that execute the generated code.

#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

namespace ps4rl::x86 {

class CodeBuffer {
public:
    std::vector<std::uint8_t> bytes;

    std::size_t size() const { return bytes.size(); }

    void u8(std::uint8_t v) { bytes.push_back(v); }
    void raw(std::initializer_list<std::uint8_t> v) { bytes.insert(bytes.end(), v); }
    void raw(std::span<const std::uint8_t> v) { bytes.insert(bytes.end(), v.begin(), v.end()); }
    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) u8(static_cast<std::uint8_t>(v >> (8 * i)));
    }
    void u64(std::uint64_t v) {
        for (int i = 0; i < 8; ++i) u8(static_cast<std::uint8_t>(v >> (8 * i)));
    }

    /// push r64 (x86 register number 0-15)
    void push(unsigned reg) {
        if (reg >= 8) u8(0x41);
        u8(static_cast<std::uint8_t>(0x50 + (reg & 7)));
    }
    /// pop r64
    void pop(unsigned reg) {
        if (reg >= 8) u8(0x41);
        u8(static_cast<std::uint8_t>(0x58 + (reg & 7)));
    }
    /// mov r64, imm64 (movabs)
    void mov_imm64(unsigned reg, std::uint64_t imm) {
        u8(static_cast<std::uint8_t>(0x48 | (reg >= 8 ? 1 : 0)));
        u8(static_cast<std::uint8_t>(0xB8 + (reg & 7)));
        u64(imm);
    }
    /// movdqu [rsp + disp32], xmm(n)   (store = true)  /  movdqu xmm(n), [rsp + disp32]
    void movdqu_rsp(unsigned xmm, std::uint32_t disp, bool store) {
        u8(0xF3);
        if (xmm >= 8) u8(0x44);  // REX.R
        u8(0x0F);
        u8(store ? 0x7F : 0x6F);
        u8(static_cast<std::uint8_t>(0x84 | ((xmm & 7) << 3)));  // mod=10 rm=100 (SIB)
        u8(0x24);                                                // SIB: base=rsp, no index
        u32(disp);
    }
    /// jmp rel32 to an absolute target, given the absolute address of this instruction.
    void jmp_abs(std::uint64_t here, std::uint64_t target) {
        u8(0xE9);
        u32(static_cast<std::uint32_t>(rel32(here + 5, target)));
    }
    /// Pads with int3 up to a multiple of `align`.
    void align(std::size_t align) {
        while (bytes.size() % align != 0) u8(0xCC);
    }

    static std::int32_t rel32(std::uint64_t next_ip, std::uint64_t target) {
        const std::int64_t d = static_cast<std::int64_t>(target - next_ip);
        if (d < INT32_MIN || d > INT32_MAX) {
            throw std::runtime_error("relative branch target out of +/-2 GiB range");
        }
        return static_cast<std::int32_t>(d);
    }
};

/// Encoded `jmp rel32` (5 bytes) from `from` to `to`.
inline std::vector<std::uint8_t> jmp_rel32(std::uint64_t from, std::uint64_t to) {
    CodeBuffer c;
    c.jmp_abs(from, to);
    return c.bytes;
}

}  // namespace ps4rl::x86
