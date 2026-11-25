#pragma once
// ATRAC9 tables, generated from docs/audio/atrac9.md (Appendix A and B) into
// atrac9_tables.gen.cpp by tools/atrac9_tables.py.

#include <cstdint>

namespace ps4::atrac9 {

/// One Huffman code: the code bits (first transmitted bit is the most significant of `length`
/// bits) and its length; length 0 = the symbol has no code.
struct Code {
    uint16_t bits;
    uint8_t length;
};

struct CodebookData {
    const char* key;  // "U1".."U6", "S2".."S5", "spectrum_<set>_<P>_<group>"
    const Code* codes;
    int symbols;
    int values_per_symbol;
    int bits_per_value;
    int longest;
};

struct TableRow {
    const double* values;
    int size;
};

extern const int kWeightCurves[8][32];   // T1
extern const int kAllocCurve[48];        // T2
extern const double kStep[16];           // T3 coarse
extern const double kFineStep[16];       // T3 fine
extern const TableRow kBex3[];           // T4 (band-extension mode 0, nb = 3)
extern const int kBex3Rows;
extern const TableRow kBex4[];           // T5 (nb = 4)
extern const int kBex4Rows;
extern const TableRow kBex5[];           // T6 (nb = 5)
extern const int kBex5Rows;
extern const double kBexMode2Scale[64];       // T7
extern const double kBexMode3Initial[16];     // T8
extern const double kBexMode3Rate[16];        // T9
extern const double kBexMode4Multiplier[8];   // T10
extern const CodebookData kCodebooks[];
extern const int kCodebookCount;

}  // namespace ps4::atrac9
