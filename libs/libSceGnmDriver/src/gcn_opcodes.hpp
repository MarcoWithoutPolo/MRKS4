#pragma once
// Opcode names of the GCN microcode formats (generated table, see tools/gcn_opcodes.py).

#include <cstddef>
#include <cstdint>

#include "ps4/gcn.h"

namespace ps4::gcn {

struct OpcodeName {
    Format format;
    uint16_t opcode;
    const char* name;
};

extern const OpcodeName kOpcodeNames[];
extern const std::size_t kOpcodeNameCount;

}  // namespace ps4::gcn
